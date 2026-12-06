#if !defined(LITE_VERSION)
#include "host_names.h"

#include "core/display.h"
#include "core/mykeyboard.h"
#include <WiFiUdp.h>
#include <globals.h>

namespace {

constexpr uint16_t PORT_MDNS = 5353;
constexpr uint16_t PORT_DNS = 53;
constexpr uint16_t PORT_NBNS = 137;
constexpr uint16_t LOCAL_MDNS = 45353;
constexpr uint16_t LOCAL_DNS = 45053;
constexpr uint16_t LOCAL_NBNS = 45137;
constexpr size_t PKT_MAX = 600;
constexpr uint32_t PER_HOST_TIMEOUT_MS = 350;

size_t putLabel(uint8_t *buf, size_t n, const char *label) {
    size_t l = strlen(label);
    buf[n++] = (uint8_t)l;
    memcpy(buf + n, label, l);
    return n + l;
}

size_t buildPtrQuery(uint8_t *buf, const IPAddress &ip, uint16_t id, uint16_t flags, uint16_t qclass) {
    size_t n = 0;
    buf[n++] = id >> 8;
    buf[n++] = id & 0xFF;
    buf[n++] = flags >> 8;
    buf[n++] = flags & 0xFF;
    buf[n++] = 0;
    buf[n++] = 1;
    for (int i = 0; i < 6; i++) buf[n++] = 0;
    for (int i = 3; i >= 0; i--) {
        char tmp[4];
        snprintf(tmp, sizeof(tmp), "%u", (unsigned)ip[i]);
        n = putLabel(buf, n, tmp);
    }
    n = putLabel(buf, n, "in-addr");
    n = putLabel(buf, n, "arpa");
    buf[n++] = 0;
    buf[n++] = 0;
    buf[n++] = 12;
    buf[n++] = qclass >> 8;
    buf[n++] = qclass & 0xFF;
    return n;
}

size_t buildNbnsQuery(uint8_t *buf, uint16_t id) {
    size_t n = 0;
    buf[n++] = id >> 8;
    buf[n++] = id & 0xFF;
    buf[n++] = 0;
    buf[n++] = 0;
    buf[n++] = 0;
    buf[n++] = 1;
    for (int i = 0; i < 6; i++) buf[n++] = 0;
    buf[n++] = 0x20;
    buf[n++] = 'C';
    buf[n++] = 'K';
    for (int i = 0; i < 30; i++) buf[n++] = 'A';
    buf[n++] = 0;
    buf[n++] = 0x00;
    buf[n++] = 0x21;
    buf[n++] = 0x00;
    buf[n++] = 0x01;
    return n;
}

bool readName(const uint8_t *pkt, size_t len, size_t pos, String &out, size_t &endPos) {
    out = "";
    endPos = pos;
    bool jumped = false;
    int hops = 0;
    size_t p = pos;
    while (true) {
        if (p >= len) return false;
        uint8_t l = pkt[p];
        if (l == 0) {
            if (!jumped) endPos = p + 1;
            return true;
        }
        if ((l & 0xC0) == 0xC0) {
            if (p + 1 >= len) return false;
            size_t off = ((size_t)(l & 0x3F) << 8) | pkt[p + 1];
            if (!jumped) endPos = p + 2;
            jumped = true;
            if (++hops > 8 || off >= len) return false;
            p = off;
            continue;
        }
        if (l > 63 || p + 1 + l > len) return false;
        if (out.length()) out += '.';
        for (uint8_t i = 0; i < l; i++) out += (char)pkt[p + 1 + i];
        p += 1 + l;
    }
}

String cleanName(String name) {
    name.trim();
    int dot = name.indexOf('.');
    if (dot > 0) name = name.substring(0, dot);
    String out = "";
    for (size_t i = 0; i < name.length(); i++) {
        char c = name[i];
        if (c >= 32 && c < 127) out += c;
    }
    out.trim();
    return out;
}

String parsePtrResponse(const uint8_t *pkt, size_t len) {
    if (len < 12 || !(pkt[2] & 0x80)) return "";
    uint16_t qd = ((uint16_t)pkt[4] << 8) | pkt[5];
    uint16_t an = ((uint16_t)pkt[6] << 8) | pkt[7];
    size_t pos = 12;
    String name;
    size_t endPos;
    for (uint16_t i = 0; i < qd; i++) {
        if (!readName(pkt, len, pos, name, endPos)) return "";
        pos = endPos + 4;
    }
    for (uint16_t i = 0; i < an; i++) {
        if (!readName(pkt, len, pos, name, endPos)) return "";
        pos = endPos;
        if (pos + 10 > len) return "";
        uint16_t type = ((uint16_t)pkt[pos] << 8) | pkt[pos + 1];
        uint16_t rdlen = ((uint16_t)pkt[pos + 8] << 8) | pkt[pos + 9];
        pos += 10;
        if (type == 12) {
            String target;
            if (!readName(pkt, len, pos, target, endPos)) return "";
            if (target.endsWith("in-addr.arpa")) return "";
            return cleanName(target);
        }
        pos += rdlen;
    }
    return "";
}

String parseNbnsResponse(const uint8_t *pkt, size_t len) {
    if (len < 57 || !(pkt[2] & 0x80)) return "";
    size_t pos = (pkt[12] == 0xC0) ? 14 : 12 + 34;
    if (pos + 11 > len) return "";
    pos += 10;
    uint8_t count = pkt[pos++];
    for (uint8_t i = 0; i < count; i++) {
        if (pos + 18 > len) return "";
        uint8_t suffix = pkt[pos + 15];
        uint8_t flagHi = pkt[pos + 16];
        if (suffix == 0x00 && !(flagHi & 0x80)) {
            String name = "";
            for (int k = 0; k < 15; k++) name += (char)pkt[pos + k];
            return cleanName(name);
        }
        pos += 18;
    }
    return "";
}

class Resolver {
public:
    bool begin(const IPAddress &dns) {
        dns_ = dns;
        ok_ = mdns_.begin(LOCAL_MDNS) && dnsUdp_.begin(LOCAL_DNS) && nbns_.begin(LOCAL_NBNS);
        return ok_;
    }

    void end() {
        mdns_.stop();
        dnsUdp_.stop();
        nbns_.stop();
    }

    String resolve(const IPAddress &ip) {
        if (!ok_) return "";
        drain();
        uint8_t buf[PKT_MAX];
        size_t n;

        n = buildPtrQuery(buf, ip, 0x4D44, 0x0000, 0x0001);
        mdns_.beginPacket(ip, PORT_MDNS);
        mdns_.write(buf, n);
        mdns_.endPacket();

        n = buildNbnsQuery(buf, 0x4E42);
        nbns_.beginPacket(ip, PORT_NBNS);
        nbns_.write(buf, n);
        nbns_.endPacket();

        n = buildPtrQuery(buf, ip, 0x444E, 0x0100, 0x0001);
        dnsUdp_.beginPacket(dns_, PORT_DNS);
        dnsUdp_.write(buf, n);
        dnsUdp_.endPacket();

        uint32_t start = millis();
        while (millis() - start < PER_HOST_TIMEOUT_MS) {
            String r = poll(mdns_, false);
            if (r.length()) return r;
            r = poll(nbns_, true);
            if (r.length()) return r;
            r = poll(dnsUdp_, false);
            if (r.length()) return r;
            delay(5);
        }
        return "";
    }

private:
    WiFiUDP mdns_;
    WiFiUDP dnsUdp_;
    WiFiUDP nbns_;
    IPAddress dns_;
    bool ok_ = false;

    String poll(WiFiUDP &udp, bool nbns) {
        int size = udp.parsePacket();
        if (size <= 0) return "";
        uint8_t buf[PKT_MAX];
        int n = udp.read(buf, sizeof(buf));
        if (n <= 0) return "";
        return nbns ? parseNbnsResponse(buf, (size_t)n) : parsePtrResponse(buf, (size_t)n);
    }

    void drain() {
        uint8_t buf[PKT_MAX];
        while (mdns_.parsePacket() > 0) mdns_.read(buf, sizeof(buf));
        while (dnsUdp_.parsePacket() > 0) dnsUdp_.read(buf, sizeof(buf));
        while (nbns_.parsePacket() > 0) nbns_.read(buf, sizeof(buf));
    }
};

}

void resolveHostNames(std::vector<Host> &hosts, const IPAddress &dnsServer) {
    Resolver resolver;
    if (!resolver.begin(dnsServer)) return;

    uint32_t lastUpdate = 0;
    for (size_t i = 0; i < hosts.size(); i++) {
        if (check(EscPress)) break;
        if (millis() - lastUpdate > 400) {
            displayRedStripe(
                "Names " + String(i + 1) + "/" + String(hosts.size()) + "  ESC skip",
                getComplementaryColor2(bruceConfig.priColor),
                bruceConfig.priColor
            );
            lastUpdate = millis();
        }
        hosts[i].hostname = resolver.resolve(hosts[i].ip);
    }

    resolver.end();
}

#endif
