/*
 * PrinterSpam - see printer_spam.h.
 *
 * Networking core (mDNS discovery, subnet scan, IPP/URF/raw printing) is
 * ported near-verbatim from the original Flipper-Zero-ESP32-Port FAP
 * "print_prank" (github.com/HDMI1online/print_prank) by HDMI1online: that
 * code was already plain POSIX sockets over lwIP with no Flipper/furi
 * dependency, so it carries over to Bruce's Arduino/lwIP stack with only
 * mechanical changes (no furi_mutex - this module runs single-threaded like
 * the rest of Bruce's WiFi tools; no designated initializers / goto-past-
 * init, since this is compiled as C++, not C). The GUI/menu layer is new,
 * written against Bruce's own display + Option/loopOptions APIs.
 */
#ifndef LITE_VERSION

#include "printer_spam.h"
#include "core/display.h"
#include "core/mykeyboard.h"
#include "core/wifi/wifi_common.h"

#include <WiFi.h>
#include <lwip/sockets.h>
#include <lwip/inet.h>
#include <errno.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#define PS_MAX_PRINTERS 16
#define PS_NAME_MAX     42
#define PS_RP_MAX       48
#define PS_RAW_PORT     9100
#define PS_SCAN_MS      3500

#define MDNS_PORT    5353
#define DNS_T_PTR    12
#define DNS_T_TXT    16
#define DNS_T_SRV    33
#define MDNS_RECV_SZ 1500

#define PS_SCAN_BATCH   10
#define PS_SCAN_TMO_MS  500

namespace {

struct PsPrinter {
    char name[PS_NAME_MAX];
    uint32_t ip; // network byte order
    uint16_t ipp_port; // from SRV, default 631
    char rp[PS_RP_MAX]; // IPP resource path from TXT rp=, default "ipp/print"
};

struct PsCtx {
    PsPrinter printers[PS_MAX_PRINTERS];
    int printer_count = 0;
    uint8_t scan_pct = 0;
};

PsCtx psCtx;
bool psAbort = false; // set when the user backs out mid scan/print
String psResult;
uint16_t psSent = 0;
uint16_t psCopies = 1;
uint8_t psMode = 0; // 0=IPP 1=PS 2=PCL 3=Txt 4=Info 5=URF
String psText = "YOU GOT PRANKED";

#define PS_TEXT_MAX 40

// Copies text into out for use inside a PDF/PostScript string literal:
// escapes ( ) \ and replaces anything outside printable ASCII with '?'
// (the standard Type1 fonts used here have no reliable mapping for it).
void ps_escape_literal(const char *in, char *out, int cap) {
    int o = 0;
    for (const char *p = in; *p && o < cap - 2; p++) {
        char ch = *p;
        if ((uint8_t)ch < 0x20 || (uint8_t)ch > 0x7E) ch = '?';
        if (ch == '(' || ch == ')' || ch == '\\') out[o++] = '\\';
        out[o++] = ch;
    }
    out[o] = 0;
}

// Plain ASCII copy for PCL/Txt pages (non-ASCII -> '?').
void ps_ascii(const char *in, char *out, int cap) {
    int o = 0;
    for (const char *p = in; *p && o < cap - 1; p++) {
        char ch = *p;
        if ((uint8_t)ch < 0x20 || (uint8_t)ch > 0x7E) ch = '?';
        out[o++] = ch;
    }
    out[o] = 0;
}

// Font size (pt) so a single line of Helvetica-Bold fits ~455pt of A4 width.
int ps_font_size(const char *text) {
    int n = strlen(text);
    if (n < 1) n = 1;
    int sz = (int)(455.0f / (0.62f * n));
    if (sz > 34) sz = 34;
    if (sz < 8) sz = 8;
    return sz;
}

bool psShouldAbort() {
    if (check(EscPress)) psAbort = true;
    return psAbort;
}

/* ---- small helpers ---- */

void ps_fmt_ip(uint32_t ip, char *out, size_t len) {
    snprintf(
        out,
        len,
        "%lu.%lu.%lu.%lu",
        (unsigned long)(ip & 0xFF),
        (unsigned long)((ip >> 8) & 0xFF),
        (unsigned long)((ip >> 16) & 0xFF),
        (unsigned long)((ip >> 24) & 0xFF)
    );
}

const char *ps_mode_name(uint8_t mode) {
    switch (mode) {
        case 0: return "IPP";
        case 1: return "PS";
        case 2: return "PCL";
        case 3: return "Txt";
        case 4: return "Info";
        default: return "URF";
    }
}

/* ---- mDNS printer discovery ---- */

int dns_read_name(const uint8_t *pkt, int len, int pos, char *out, int outsz) {
    int outlen = 0, jumped = 0, next = -1, hops = 0;
    while (pos >= 0 && pos < len) {
        uint8_t l = pkt[pos];
        if ((l & 0xC0) == 0xC0) {
            if (pos + 1 >= len) return -1;
            int ptr = ((l & 0x3F) << 8) | pkt[pos + 1];
            if (!jumped) next = pos + 2;
            jumped = 1;
            pos = ptr;
            if (++hops > 32) return -1;
            continue;
        } else if (l == 0) {
            if (!jumped) next = pos + 1;
            break;
        } else {
            pos++;
            if (pos + l > len) return -1;
            if (outlen && outlen < outsz - 1) out[outlen++] = '.';
            for (int i = 0; i < l; i++)
                if (outlen < outsz - 1) out[outlen++] = (char)pkt[pos + i];
            pos += l;
        }
    }
    out[(outlen < outsz) ? outlen : (outsz - 1)] = '\0';
    return next;
}

void extract_name(const char *fqdn, char *out, int outsz) {
    char inst[128];
    strncpy(inst, fqdn, sizeof(inst) - 1);
    inst[sizeof(inst) - 1] = '\0';
    char *svc = strstr(inst, "._ipp");
    if (!svc) svc = strstr(inst, "._pdl");
    if (!svc) svc = strstr(inst, "._printer");
    if (svc) *svc = '\0';
    for (char *p = inst; *p; p++)
        if (*p < 0x20 || (uint8_t)*p >= 0x7f) *p = '?';
    strncpy(out, inst, outsz - 1);
    out[outsz - 1] = '\0';
}

int printer_find_or_add(PsCtx *ctx, uint32_t ip) {
    for (int i = 0; i < ctx->printer_count; i++)
        if (ctx->printers[i].ip == ip) return i;
    if (ctx->printer_count >= PS_MAX_PRINTERS) return -1;
    int idx = ctx->printer_count++;
    memset(&ctx->printers[idx], 0, sizeof(PsPrinter));
    ctx->printers[idx].ip = ip;
    ctx->printers[idx].ipp_port = 631;
    strcpy(ctx->printers[idx].rp, "ipp/print");
    return idx;
}

// TXT rdata is a series of length-prefixed strings; look for "rp=".
void txt_find_rp(const uint8_t *pkt, int rdata, int rdlen, char *out, int outsz) {
    int p = rdata;
    int end = rdata + rdlen;
    while (p < end) {
        int l = pkt[p++];
        if (l <= 0 || p + l > end) break;
        if (l > 3 && strncmp((const char *)&pkt[p], "rp=", 3) == 0) {
            int vlen = l - 3;
            if (vlen > outsz - 1) vlen = outsz - 1;
            memcpy(out, &pkt[p + 3], vlen);
            out[vlen] = 0;
            return;
        }
        p += l;
    }
}

void mdns_parse(PsCtx *ctx, const uint8_t *pkt, int len, uint32_t src_ip) {
    if (len < 12) return;
    int an = (pkt[6] << 8) | pkt[7];
    int ns = (pkt[8] << 8) | pkt[9];
    int ar = (pkt[10] << 8) | pkt[11];
    int total = an + ns + ar;
    int qd = (pkt[4] << 8) | pkt[5];
    int pos = 12;
    char name[128];

    for (int i = 0; i < qd; i++) {
        pos = dns_read_name(pkt, len, pos, name, sizeof(name));
        if (pos < 0 || pos + 4 > len) return;
        pos += 4;
    }
    for (int i = 0; i < total; i++) {
        pos = dns_read_name(pkt, len, pos, name, sizeof(name));
        if (pos < 0 || pos + 10 > len) return;
        int type = (pkt[pos] << 8) | pkt[pos + 1];
        int rdlen = (pkt[pos + 8] << 8) | pkt[pos + 9];
        int rdata = pos + 10;
        if (rdata + rdlen > len) return;

        if (type == DNS_T_SRV && rdlen >= 6) {
            int idx = printer_find_or_add(ctx, src_ip);
            if (idx >= 0) {
                ctx->printers[idx].ipp_port = (pkt[rdata + 4] << 8) | pkt[rdata + 5];
                if (ctx->printers[idx].name[0] == '\0')
                    extract_name(name, ctx->printers[idx].name, PS_NAME_MAX);
            }
        } else if (type == DNS_T_PTR) {
            char inst[128];
            if (dns_read_name(pkt, len, rdata, inst, sizeof(inst)) > 0) {
                int idx = printer_find_or_add(ctx, src_ip);
                if (idx >= 0 && ctx->printers[idx].name[0] == '\0')
                    extract_name(inst, ctx->printers[idx].name, PS_NAME_MAX);
            }
        } else if (type == DNS_T_TXT) {
            char rp[PS_RP_MAX];
            rp[0] = 0;
            txt_find_rp(pkt, rdata, rdlen, rp, sizeof(rp));
            if (rp[0]) {
                int idx = printer_find_or_add(ctx, src_ip);
                if (idx >= 0) {
                    strncpy(ctx->printers[idx].rp, rp, PS_RP_MAX - 1);
                    ctx->printers[idx].rp[PS_RP_MAX - 1] = 0;
                }
            }
        }
        pos = rdata + rdlen;
    }
}

int mdns_build_query(uint8_t *buf, const char *const *labels, int nlabels) {
    int p = 0;
    buf[p++] = 0;
    buf[p++] = 0;
    buf[p++] = 0;
    buf[p++] = 0;
    buf[p++] = 0;
    buf[p++] = 1;
    buf[p++] = 0;
    buf[p++] = 0;
    buf[p++] = 0;
    buf[p++] = 0;
    buf[p++] = 0;
    buf[p++] = 0;
    for (int i = 0; i < nlabels; i++) {
        int ll = strlen(labels[i]);
        buf[p++] = (uint8_t)ll;
        memcpy(&buf[p], labels[i], ll);
        p += ll;
    }
    buf[p++] = 0;
    buf[p++] = 0;
    buf[p++] = DNS_T_PTR;
    buf[p++] = 0x80;
    buf[p++] = 0x01;
    return p;
}

// Active /24 subnet scan: non-blocking connect to a port, in batches. More
// reliable than mDNS (doesn't depend on the printer answering QU-unicast).
// raw_only marks hits as plain port-9100 printers (for PS/PCL/Txt).
void ps_scan_subnet(PsCtx *ctx, uint32_t own_ip, uint16_t port, bool raw_only) {
    for (int start = 1; start <= 254 && !psAbort; start += PS_SCAN_BATCH) {
        int socks[PS_SCAN_BATCH];
        uint32_t ips[PS_SCAN_BATCH];
        bool done[PS_SCAN_BATCH];
        bool open_[PS_SCAN_BATCH];
        int n = 0;

        for (int k = 0; k < PS_SCAN_BATCH && start + k <= 254; k++) {
            uint32_t host = (own_ip & 0x00FFFFFFu) | ((uint32_t)(start + k) << 24);
            if (host == own_ip) continue;
            int s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
            if (s < 0) continue;
            int one = 1;
            lwip_ioctl(s, FIONBIO, &one);
            struct sockaddr_in d;
            memset(&d, 0, sizeof(d));
            d.sin_family = AF_INET;
            d.sin_port = htons(port);
            d.sin_addr.s_addr = host;
            connect(s, (struct sockaddr *)&d, sizeof(d)); // -> EINPROGRESS
            socks[n] = s;
            ips[n] = host;
            done[n] = false;
            open_[n] = false;
            n++;
        }

        int remaining = n;
        for (int waited = 0; waited < PS_SCAN_TMO_MS && remaining > 0 && !psAbort; waited += 25) {
            vTaskDelay(pdMS_TO_TICKS(25));
            if (psShouldAbort()) break;
            for (int j = 0; j < n; j++) {
                if (done[j]) continue;
                struct sockaddr_in d;
                memset(&d, 0, sizeof(d));
                d.sin_family = AF_INET;
                d.sin_port = htons(port);
                d.sin_addr.s_addr = ips[j];
                int r = connect(socks[j], (struct sockaddr *)&d, sizeof(d));
                if (r == 0 || errno == EISCONN) {
                    open_[j] = true;
                    done[j] = true;
                    remaining--;
                } else if (errno == EALREADY || errno == EINPROGRESS) {
                    // still pending
                } else {
                    done[j] = true; // refused/unreachable
                    remaining--;
                }
            }
        }

        for (int j = 0; j < n; j++) {
            if (open_[j]) {
                int idx = printer_find_or_add(ctx, ips[j]);
                if (idx >= 0 && ctx->printers[idx].name[0] == '\0') {
                    char ips_s[16];
                    ps_fmt_ip(ips[j], ips_s, sizeof(ips_s));
                    snprintf(
                        ctx->printers[idx].name,
                        PS_NAME_MAX,
                        "%s%s",
                        raw_only ? "RAW " : "",
                        ips_s
                    );
                }
            }
            close(socks[j]);
        }

        ctx->scan_pct = (uint8_t)((start * 100) / 254);
    }
    ctx->scan_pct = 100;
}

// mDNS pass: gets name/rp/port when the printer answers. Best effort - a
// socket error here is fine, the subnet scan carries the discovery.
void ps_mdns_pass(PsCtx *ctx, uint32_t own_ip) {
    int s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s < 0) return;

    // Bind to 5353 and join 224.0.0.251 so we see the (far more common)
    // multicast replies. If that fails, fall back to an ephemeral port
    // (unicast QU replies only).
    int yes = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
    setsockopt(s, SOL_SOCKET, SO_REUSEPORT, &yes, sizeof(yes));

    struct sockaddr_in local;
    memset(&local, 0, sizeof(local));
    local.sin_family = AF_INET;
    local.sin_port = htons(MDNS_PORT);
    local.sin_addr.s_addr = 0; // INADDR_ANY
    bool bound_mc = (bind(s, (struct sockaddr *)&local, sizeof(local)) == 0);

    if (!bound_mc) {
        close(s);
        s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (s < 0) return;
        struct sockaddr_in loc2;
        memset(&loc2, 0, sizeof(loc2));
        loc2.sin_family = AF_INET;
        loc2.sin_port = 0;
        loc2.sin_addr.s_addr = own_ip;
        if (bind(s, (struct sockaddr *)&loc2, sizeof(loc2)) < 0) {
            close(s);
            return;
        }
    } else {
        struct ip_mreq mreq;
        mreq.imr_multiaddr.s_addr = inet_addr("224.0.0.251");
        mreq.imr_interface.s_addr = own_ip;
        setsockopt(s, IPPROTO_IP, IP_ADD_MEMBERSHIP, &mreq, sizeof(mreq));
        struct in_addr mif;
        mif.s_addr = own_ip;
        setsockopt(s, IPPROTO_IP, IP_MULTICAST_IF, &mif, sizeof(mif));
    }
    struct timeval tv;
    tv.tv_sec = 0;
    tv.tv_usec = 200 * 1000;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    struct sockaddr_in dst;
    memset(&dst, 0, sizeof(dst));
    dst.sin_family = AF_INET;
    dst.sin_port = htons(MDNS_PORT);
    dst.sin_addr.s_addr = inet_addr("224.0.0.251");

    static const char *q_ipp[] = {"_ipp", "_tcp", "local"};
    static const char *q_pdl[] = {"_pdl-datastream", "_tcp", "local"};
    uint8_t q[80];
    int qn;

    qn = mdns_build_query(q, q_ipp, 3);
    sendto(s, q, qn, 0, (struct sockaddr *)&dst, sizeof(dst));
    qn = mdns_build_query(q, q_pdl, 3);
    sendto(s, q, qn, 0, (struct sockaddr *)&dst, sizeof(dst));

    uint8_t *buf = (uint8_t *)malloc(MDNS_RECV_SZ);
    if (!buf) {
        close(s);
        return;
    }
    uint32_t elapsed = 0;
    bool requeried = false;
    while (elapsed < PS_SCAN_MS && !psAbort) {
        struct sockaddr_in src;
        socklen_t sl = sizeof(src);
        int n = recvfrom(s, buf, MDNS_RECV_SZ, 0, (struct sockaddr *)&src, &sl);
        if (n > 0) mdns_parse(ctx, buf, n, src.sin_addr.s_addr);
        elapsed += 200;
        if (psShouldAbort()) break;
        if (!requeried && elapsed >= PS_SCAN_MS / 2) {
            qn = mdns_build_query(q, q_ipp, 3);
            sendto(s, q, qn, 0, (struct sockaddr *)&dst, sizeof(dst));
            qn = mdns_build_query(q, q_pdl, 3);
            sendto(s, q, qn, 0, (struct sockaddr *)&dst, sizeof(dst));
            requeried = true;
        }
    }
    free(buf);
    close(s);
}

/* ---- socket I/O ---- */

bool ps_send_all(int sock, const char *b, size_t len) {
    size_t off = 0;
    while (off < len) {
        int n = send(sock, b + off, len - off, 0);
        if (n <= 0) return false;
        off += n;
    }
    return true;
}

int ps_tcp_connect(uint32_t ip, uint16_t port) {
    struct sockaddr_in dst;
    memset(&dst, 0, sizeof(dst));
    dst.sin_family = AF_INET;
    dst.sin_port = htons(port);
    dst.sin_addr.s_addr = ip;
    int sock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (sock < 0) return -1;
    struct timeval tv;
    tv.tv_sec = 10;
    tv.tv_usec = 0;
    setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    if (connect(sock, (struct sockaddr *)&dst, sizeof(dst)) != 0) {
        close(sock);
        return -1;
    }
    return sock;
}

// Sends an HTTP POST (Content-Type application/ipp) and reads the whole
// reply. Writes the body (after headers, de-chunked if needed) to
// resp_body and returns its length, or -1 on a connection error.
// *http_status gets the HTTP status code.
int ps_http_post(
    uint32_t ip,
    uint16_t port,
    const char *path,
    const uint8_t *body,
    int body_len,
    uint8_t *resp_body,
    int resp_cap,
    int *http_status
) {
    *http_status = 0;
    unsigned a = ip & 0xFF, b = (ip >> 8) & 0xFF, c = (ip >> 16) & 0xFF, d = (ip >> 24) & 0xFF;

    char hdr[256];
    int hl = snprintf(
        hdr,
        sizeof(hdr),
        "POST /%s HTTP/1.1\r\nHost: %u.%u.%u.%u:%u\r\n"
        "Content-Type: application/ipp\r\nAccept: application/ipp\r\n"
        "Content-Length: %d\r\nConnection: close\r\n\r\n",
        path,
        a,
        b,
        c,
        d,
        port,
        body_len
    );

    int sock = ps_tcp_connect(ip, port);
    if (sock < 0) return -1;
    struct timeval rtv;
    rtv.tv_sec = 4;
    rtv.tv_usec = 0;
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &rtv, sizeof(rtv));
    if (!ps_send_all(sock, hdr, hl) || !ps_send_all(sock, (const char *)body, body_len)) {
        close(sock);
        return -1;
    }

    int cap = 8192;
    uint8_t *raw = (uint8_t *)malloc(cap);
    if (!raw) {
        close(sock);
        return -1;
    }
    int rn = 0, n;
    while (rn < cap - 1 && (n = recv(sock, raw + rn, cap - 1 - rn, 0)) > 0) rn += n;
    close(sock);
    raw[rn] = 0;

    if (rn > 12 && memcmp(raw, "HTTP/1.", 7) == 0) *http_status = atoi((char *)raw + 9);

    int hdr_end = -1;
    for (int i = 0; i + 3 < rn; i++)
        if (raw[i] == '\r' && raw[i + 1] == '\n' && raw[i + 2] == '\r' && raw[i + 3] == '\n') {
            hdr_end = i + 4;
            break;
        }
    if (hdr_end < 0) {
        free(raw);
        return 0;
    }

    bool chunked = false;
    for (int i = 0; i + 6 < hdr_end; i++)
        if ((raw[i] | 0x20) == 'c' && (raw[i + 1] | 0x20) == 'h' && (raw[i + 2] | 0x20) == 'u' &&
            (raw[i + 3] | 0x20) == 'n' && (raw[i + 4] | 0x20) == 'k' && (raw[i + 5] | 0x20) == 'e' &&
            (raw[i + 6] | 0x20) == 'd') {
            chunked = true;
            break;
        }

    int out = 0;
    if (chunked) {
        int p = hdr_end;
        while (p < rn && out < resp_cap) {
            int sz = 0, got = 0;
            while (p < rn && raw[p] != '\r') {
                char ch = raw[p++];
                int v = (ch >= '0' && ch <= '9') ? ch - '0'
                    : (ch >= 'a' && ch <= 'f')    ? ch - 'a' + 10
                    : (ch >= 'A' && ch <= 'F')    ? ch - 'A' + 10
                                                  : -1;
                if (v < 0) break;
                sz = sz * 16 + v;
                got = 1;
            }
            while (p < rn && raw[p] != '\n') p++;
            if (p < rn) p++;
            if (!got || sz == 0) break;
            for (int i = 0; i < sz && p < rn && out < resp_cap; i++) resp_body[out++] = raw[p++];
            if (p + 1 < rn && raw[p] == '\r' && raw[p + 1] == '\n') p += 2;
        }
    } else {
        for (int i = hdr_end; i < rn && out < resp_cap; i++) resp_body[out++] = raw[i];
    }
    free(raw);
    return out;
}

// Tries the IPP request against several endpoints (the printer's reported
// rp first, then common paths). First HTTP 2xx wins; otherwise the first
// real HTTP error is reported. port_out/path_out = endpoint actually used.
int ps_ipp_transact(
    const PsPrinter *pr,
    const uint8_t *body,
    int body_len,
    uint8_t *resp,
    int resp_cap,
    int *status_out,
    uint16_t *port_out,
    char *path_out
) {
    struct {
        uint16_t port;
        char path[PS_RP_MAX];
    } cand[5];
    int nc = 0;
    uint16_t pp = pr->ipp_port ? pr->ipp_port : 631;
    cand[nc].port = pp;
    strncpy(cand[nc].path, pr->rp[0] ? pr->rp : "ipp/print", PS_RP_MAX - 1);
    cand[nc].path[PS_RP_MAX - 1] = 0;
    nc++;

    static const char *fallback[] = {"ipp/print", "ipp/printer", "ipp/lp", "ipp"};
    for (int i = 0; i < 4 && nc < 5; i++) {
        bool dup = false;
        for (int j = 0; j < nc; j++)
            if (cand[j].port == 631 && strcmp(cand[j].path, fallback[i]) == 0) dup = true;
        if (dup) continue;
        cand[nc].port = 631;
        strncpy(cand[nc].path, fallback[i], PS_RP_MAX - 1);
        cand[nc].path[PS_RP_MAX - 1] = 0;
        nc++;
    }

    *status_out = 0;
    *port_out = pp;
    if (path_out) {
        strncpy(path_out, cand[0].path, PS_RP_MAX - 1);
        path_out[PS_RP_MAX - 1] = 0;
    }

    bool remembered = false;
    for (int i = 0; i < nc; i++) {
        int st = 0;
        int rl =
            ps_http_post(pr->ip, cand[i].port, cand[i].path, body, body_len, resp, resp_cap, &st);
        if (rl >= 0 && st >= 200 && st < 300) {
            *status_out = st;
            *port_out = cand[i].port;
            if (path_out) {
                strncpy(path_out, cand[i].path, PS_RP_MAX - 1);
                path_out[PS_RP_MAX - 1] = 0;
            }
            return rl;
        }
        if (rl >= 0 && st != 0 && !remembered) {
            *status_out = st;
            *port_out = cand[i].port;
            if (path_out) {
                strncpy(path_out, cand[i].path, PS_RP_MAX - 1);
                path_out[PS_RP_MAX - 1] = 0;
            }
            remembered = true;
        }
    }
    return -1;
}

/* ---- IPP print (tiny generated PDF) ---- */

// Minimal one-page PDF with the text in big letters. xref offsets are
// computed at runtime (strict readers reject the file otherwise).
int build_pdf(char *o, int cap, const char *text) {
    int off[6];
    int p = 0;
    p += snprintf(o + p, cap - p, "%%PDF-1.4\n");
    off[1] = p;
    p += snprintf(o + p, cap - p, "1 0 obj\n<< /Type /Catalog /Pages 2 0 R >>\nendobj\n");
    off[2] = p;
    p += snprintf(o + p, cap - p, "2 0 obj\n<< /Type /Pages /Kids [3 0 R] /Count 1 >>\nendobj\n");
    off[3] = p;
    p += snprintf(
        o + p,
        cap - p,
        "3 0 obj\n<< /Type /Page /Parent 2 0 R /MediaBox [0 0 595 842] "
        "/Resources << /Font << /F1 4 0 R >> >> /Contents 5 0 R >>\nendobj\n"
    );
    off[4] = p;
    p += snprintf(
        o + p, cap - p, "4 0 obj\n<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica-Bold >>\nendobj\n"
    );

    char esc[PS_TEXT_MAX * 2 + 2];
    ps_escape_literal(text, esc, sizeof(esc));
    char stream[320];
    int slen = snprintf(
        stream,
        sizeof(stream),
        "BT /F1 %d Tf 70 560 Td (%s) Tj ET\n"
        "BT /F1 12 Tf 70 525 Td (============================) Tj ET\n",
        ps_font_size(text),
        esc
    );
    off[5] = p;
    p += snprintf(o + p, cap - p, "5 0 obj\n<< /Length %d >>\nstream\n", slen);
    memcpy(o + p, stream, slen);
    p += slen;
    p += snprintf(o + p, cap - p, "endstream\nendobj\n");

    int xref = p;
    p += snprintf(o + p, cap - p, "xref\n0 6\n0000000000 65535 f \n");
    for (int i = 1; i <= 5; i++) p += snprintf(o + p, cap - p, "%010d 00000 n \n", off[i]);
    p += snprintf(o + p, cap - p, "trailer\n<< /Size 6 /Root 1 0 R >>\nstartxref\n%d\n%%%%EOF\n", xref);
    return p;
}

int ipp_attr(uint8_t *b, int p, uint8_t tag, const char *name, const char *val) {
    int nl = strlen(name), vl = strlen(val);
    b[p++] = tag;
    b[p++] = (nl >> 8) & 0xFF;
    b[p++] = nl & 0xFF;
    memcpy(&b[p], name, nl);
    p += nl;
    b[p++] = (vl >> 8) & 0xFF;
    b[p++] = vl & 0xFF;
    memcpy(&b[p], val, vl);
    p += vl;
    return p;
}

// Builds the IPP Print-Job message (incl. PDF) into msg, returns its length.
int build_ipp(uint8_t *msg, const char *uri, uint16_t copies, const char *pdf, int pdf_len) {
    int p = 0;
    msg[p++] = 1;
    msg[p++] = 1; // version 1.1
    msg[p++] = 0;
    msg[p++] = 2; // operation-id: Print-Job
    msg[p++] = 0;
    msg[p++] = 0;
    msg[p++] = 0;
    msg[p++] = 1; // request-id
    msg[p++] = 0x01; // operation-attributes-tag
    p = ipp_attr(msg, p, 0x47, "attributes-charset", "utf-8");
    p = ipp_attr(msg, p, 0x48, "attributes-natural-language", "en");
    p = ipp_attr(msg, p, 0x45, "printer-uri", uri);
    p = ipp_attr(msg, p, 0x42, "requesting-user-name", "prank");
    p = ipp_attr(msg, p, 0x42, "job-name", "YOU GOT PRANKED");
    p = ipp_attr(msg, p, 0x49, "document-format", "application/pdf");
    msg[p++] = 0x02; // job-attributes-tag
    const char *cn = "copies";
    int cnl = strlen(cn);
    msg[p++] = 0x21; // integer
    msg[p++] = 0;
    msg[p++] = cnl;
    memcpy(&msg[p], cn, cnl);
    p += cnl;
    msg[p++] = 0;
    msg[p++] = 4;
    msg[p++] = (copies >> 24) & 0xFF;
    msg[p++] = (copies >> 16) & 0xFF;
    msg[p++] = (copies >> 8) & 0xFF;
    msg[p++] = copies & 0xFF;
    msg[p++] = 0x03; // end-of-attributes-tag
    memcpy(&msg[p], pdf, pdf_len);
    p += pdf_len;
    return p;
}

void ps_print_urf(PsCtx *ctx, const PsPrinter *pr, uint16_t copies, const char *text);

// IPP status 0x040A = client-error-document-format-not-supported.
#define IPP_ERR_FORMAT_NOT_SUPPORTED 0x040A

void ps_print_ipp(PsCtx *ctx, const PsPrinter *pr, uint16_t copies, const char *text) {
    char result[48];
    result[0] = 0;
    bool fallback_urf = false;

    char *pdf = (char *)malloc(1024);
    uint8_t *msg = (uint8_t *)malloc(4096);
    uint8_t *resp = (uint8_t *)malloc(512);
    if (!pdf || !msg || !resp) {
        snprintf(result, sizeof(result), "Out of memory");
    } else {
        int pdf_len = build_pdf(pdf, 1024, text);
        const char *rp = pr->rp[0] ? pr->rp : "ipp/print";
        unsigned a = pr->ip & 0xFF, b = (pr->ip >> 8) & 0xFF, c = (pr->ip >> 16) & 0xFF,
                 d = (pr->ip >> 24) & 0xFF;
        char uri[96];
        snprintf(uri, sizeof(uri), "ipp://%u.%u.%u.%u:%u/%s", a, b, c, d, pr->ipp_port, rp);

        int ipp_len = build_ipp(msg, uri, copies, pdf, pdf_len);
        int status = 0;
        uint16_t uport = 0;
        char upath[PS_RP_MAX];
        int rl = ps_ipp_transact(pr, msg, ipp_len, resp, 512, &status, &uport, upath);

        if (rl < 0 && status == 0) {
            snprintf(result, sizeof(result), "IPP: no reply (TLS/port?)");
        } else if (status < 200 || status >= 300) {
            snprintf(result, sizeof(result), "IPP HTTP %d @%u/%s", status, uport, upath);
        } else {
            int ic = (rl >= 4) ? ((resp[2] << 8) | resp[3]) : -1;
            if (ic >= 0 && ic <= 0x00FF)
                snprintf(result, sizeof(result), "IPP ok (0x%04X) %ux", ic, (unsigned)copies);
            else if (ic == IPP_ERR_FORMAT_NOT_SUPPORTED)
                fallback_urf = true; // printer takes no PDF (e.g. many Brother lasers)
            else
                snprintf(result, sizeof(result), "IPP error 0x%04X", ic);
        }
    }

    if (pdf) free(pdf);
    if (msg) free(msg);
    if (resp) free(resp);

    if (fallback_urf) {
        // Free the PDF buffers first: the URF path needs its own ~22 KB.
        ps_print_urf(ctx, pr, copies, text);
        psResult = "No PDF -> " + psResult;
        return;
    }
    psResult = result;
}

/* ---- IPP Get-Printer-Attributes: model + supported formats ---- */

int build_ipp_getattr(uint8_t *msg, const char *uri) {
    int p = 0;
    msg[p++] = 1;
    msg[p++] = 1;
    msg[p++] = 0;
    msg[p++] = 0x0B; // Get-Printer-Attributes
    msg[p++] = 0;
    msg[p++] = 0;
    msg[p++] = 0;
    msg[p++] = 1;
    msg[p++] = 0x01; // operation-attributes-tag
    p = ipp_attr(msg, p, 0x47, "attributes-charset", "utf-8");
    p = ipp_attr(msg, p, 0x48, "attributes-natural-language", "en");
    p = ipp_attr(msg, p, 0x45, "printer-uri", uri);
    p = ipp_attr(msg, p, 0x44, "requested-attributes", "printer-make-and-model");
    static const char *more[] = {"document-format-supported", "urf-supported"};
    for (unsigned k = 0; k < 2; k++) {
        int vl = strlen(more[k]);
        msg[p++] = 0x44;
        msg[p++] = 0;
        msg[p++] = 0; // name length 0 => 1setOf continuation
        msg[p++] = (vl >> 8) & 0xFF;
        msg[p++] = vl & 0xFF;
        memcpy(&msg[p], more[k], vl);
        p += vl;
    }
    msg[p++] = 0x03; // end-of-attributes-tag
    return p;
}

void ps_query_ipp(PsCtx *ctx, const PsPrinter *pr) {
    (void)ctx;
    char mm[40] = "?";
    char fmt[48] = "";
    char ep[28] = "-";
    char result[48];
    result[0] = 0;

    uint8_t *msg = (uint8_t *)malloc(1024);
    uint8_t *resp = (uint8_t *)malloc(8192);
    if (!msg || !resp) {
        snprintf(result, sizeof(result), "Out of memory");
    } else {
        const char *rp = pr->rp[0] ? pr->rp : "ipp/print";
        unsigned a = pr->ip & 0xFF, b = (pr->ip >> 8) & 0xFF, c = (pr->ip >> 16) & 0xFF,
                 d = (pr->ip >> 24) & 0xFF;
        char uri[96];
        snprintf(uri, sizeof(uri), "ipp://%u.%u.%u.%u:%u/%s", a, b, c, d, pr->ipp_port, rp);

        int len = build_ipp_getattr(msg, uri);
        int status = 0;
        uint16_t uport = 0;
        char upath[PS_RP_MAX];
        int rl = ps_ipp_transact(pr, msg, len, resp, 8192, &status, &uport, upath);
        snprintf(ep, sizeof(ep), "%u/%s", uport, upath);

        if (rl < 0 && status == 0) {
            snprintf(result, sizeof(result), "Info: no reply (TLS/port?)");
        } else if (status < 200 || status >= 300) {
            snprintf(result, sizeof(result), "Info HTTP %d", status);
        } else {
            bool pdf = false, urf = false, pwg = false, jpg = false, ps = false, pcl = false;
            char lastname[48] = "";
            int p = 8;
            while (p < rl) {
                uint8_t tag = resp[p++];
                if (tag <= 0x05) {
                    if (tag == 0x03) break; // end-of-attributes
                    continue; // group delimiter
                }
                if (p + 2 > rl) break;
                int nl = (resp[p] << 8) | resp[p + 1];
                p += 2;
                if (p + nl > rl) break;
                char nm[48];
                int cn = nl < 47 ? nl : 47;
                memcpy(nm, &resp[p], cn);
                nm[cn] = 0;
                p += nl;
                if (p + 2 > rl) break;
                int vl = (resp[p] << 8) | resp[p + 1];
                p += 2;
                if (p + vl > rl) break;

                const char *name = nl ? nm : lastname;
                if (nl) {
                    strncpy(lastname, nm, sizeof(lastname) - 1);
                    lastname[sizeof(lastname) - 1] = 0;
                }

                if (!strcmp(name, "printer-make-and-model")) {
                    int cv = vl < 39 ? vl : 39;
                    memcpy(mm, &resp[p], cv);
                    mm[cv] = 0;
                } else if (!strcmp(name, "document-format-supported") || !strcmp(name, "urf-supported")) {
                    char v[80];
                    int cv = vl < 79 ? vl : 79;
                    memcpy(v, &resp[p], cv);
                    v[cv] = 0;
                    if (strstr(v, "application/pdf")) pdf = true;
                    if (strstr(v, "image/urf") || !strcmp(name, "urf-supported")) urf = true;
                    if (strstr(v, "image/pwg-raster")) pwg = true;
                    if (strstr(v, "image/jpeg")) jpg = true;
                    if (strstr(v, "postscript")) ps = true;
                    if (strstr(v, "pcl") || strstr(v, "PCL")) pcl = true;
                }
                p += vl;
            }
            snprintf(
                fmt,
                sizeof(fmt),
                "%s%s%s%s%s%s",
                pdf ? "PDF " : "",
                urf ? "URF " : "",
                pwg ? "PWG " : "",
                jpg ? "JPG " : "",
                ps ? "PS " : "",
                pcl ? "PCL " : ""
            );
            if (!fmt[0]) strcpy(fmt, "(none detected)");
            snprintf(result, sizeof(result), "Info (IPP 0x%04X)", (resp[2] << 8) | resp[3]);
        }
    }

    if (msg) free(msg);
    if (resp) free(resp);
    char combined[160];
    snprintf(combined, sizeof(combined), "%s | Model: %s | Fmt: %s | EP: %s", result, mm, fmt, ep);
    psResult = combined;
}

/* ---- URF raster (image/urf): a real bitmap the printer renders ---- */

// 5x7 font. 7 rows per glyph, 5 bits each (bit4 = leftmost column).
const uint8_t PS_FONT_AZ[26][7] = {
    {0x0E, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11}, // A
    {0x1E, 0x11, 0x11, 0x1E, 0x11, 0x11, 0x1E}, // B
    {0x0E, 0x11, 0x10, 0x10, 0x10, 0x11, 0x0E}, // C
    {0x1E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x1E}, // D
    {0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x1F}, // E
    {0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x10}, // F
    {0x0E, 0x11, 0x10, 0x17, 0x11, 0x11, 0x0E}, // G
    {0x11, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11}, // H
    {0x0E, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0E}, // I
    {0x07, 0x02, 0x02, 0x02, 0x12, 0x12, 0x0C}, // J
    {0x11, 0x12, 0x14, 0x18, 0x14, 0x12, 0x11}, // K
    {0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1F}, // L
    {0x11, 0x1B, 0x15, 0x15, 0x11, 0x11, 0x11}, // M
    {0x11, 0x19, 0x15, 0x13, 0x11, 0x11, 0x11}, // N
    {0x0E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E}, // O
    {0x1E, 0x11, 0x11, 0x1E, 0x10, 0x10, 0x10}, // P
    {0x0E, 0x11, 0x11, 0x11, 0x15, 0x12, 0x0D}, // Q
    {0x1E, 0x11, 0x11, 0x1E, 0x14, 0x12, 0x11}, // R
    {0x0F, 0x10, 0x10, 0x0E, 0x01, 0x01, 0x1E}, // S
    {0x1F, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04}, // T
    {0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E}, // U
    {0x11, 0x11, 0x11, 0x11, 0x11, 0x0A, 0x04}, // V
    {0x11, 0x11, 0x11, 0x15, 0x15, 0x15, 0x0A}, // W
    {0x11, 0x11, 0x0A, 0x04, 0x0A, 0x11, 0x11}, // X
    {0x11, 0x11, 0x0A, 0x04, 0x04, 0x04, 0x04}, // Y
    {0x1F, 0x01, 0x02, 0x04, 0x08, 0x10, 0x1F}, // Z
};
const uint8_t PS_FONT_09[10][7] = {
    {0x0E, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0E}, // 0
    {0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E}, // 1
    {0x0E, 0x11, 0x01, 0x06, 0x08, 0x10, 0x1F}, // 2
    {0x1F, 0x02, 0x04, 0x02, 0x01, 0x11, 0x0E}, // 3
    {0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02}, // 4
    {0x1F, 0x10, 0x1E, 0x01, 0x01, 0x11, 0x0E}, // 5
    {0x06, 0x08, 0x10, 0x1E, 0x11, 0x11, 0x0E}, // 6
    {0x1F, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08}, // 7
    {0x0E, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x0E}, // 8
    {0x0E, 0x11, 0x11, 0x0F, 0x01, 0x02, 0x0C}, // 9
};

const uint8_t *ps_glyph(char ch) {
    static const uint8_t SP[7] = {0, 0, 0, 0, 0, 0, 0};
    static const uint8_t EXCL[7] = {0x04, 0x04, 0x04, 0x04, 0x04, 0x00, 0x04};
    static const uint8_t QUES[7] = {0x0E, 0x11, 0x01, 0x06, 0x04, 0x00, 0x04};
    static const uint8_t DOT[7] = {0x00, 0x00, 0x00, 0x00, 0x00, 0x06, 0x06};
    static const uint8_t COMMA[7] = {0x00, 0x00, 0x00, 0x00, 0x06, 0x04, 0x08};
    static const uint8_t DASH[7] = {0x00, 0x00, 0x00, 0x1F, 0x00, 0x00, 0x00};
    static const uint8_t COLON[7] = {0x00, 0x06, 0x06, 0x00, 0x06, 0x06, 0x00};
    if (ch >= 'A' && ch <= 'Z') return PS_FONT_AZ[ch - 'A'];
    if (ch >= 'a' && ch <= 'z') return PS_FONT_AZ[ch - 'a'];
    if (ch >= '0' && ch <= '9') return PS_FONT_09[ch - '0'];
    switch (ch) {
        case '!': return EXCL;
        case '?': return QUES;
        case '.': return DOT;
        case ',': return COMMA;
        case '-': return DASH;
        case ':': return COLON;
        default: return SP;
    }
}

// HTTP chunked writer: buffers and sends as chunks so the big raster
// doesn't have to fit in RAM all at once.
struct ChunkW {
    int sock;
    uint8_t *buf;
    int len;
    int cap;
    bool ok;
};

void cw_flush(ChunkW *w) {
    if (!w->ok || w->len == 0) return;
    char h[16];
    int hl = snprintf(h, sizeof(h), "%x\r\n", (unsigned)w->len);
    if (!ps_send_all(w->sock, h, hl) || !ps_send_all(w->sock, (char *)w->buf, w->len) ||
        !ps_send_all(w->sock, "\r\n", 2)) {
        w->ok = false;
        return;
    }
    w->len = 0;
}

void cw_push(ChunkW *w, const uint8_t *d, int n) {
    while (w->ok && n > 0) {
        int space = w->cap - w->len;
        int c = n < space ? n : space;
        memcpy(w->buf + w->len, d, c);
        w->len += c;
        d += c;
        n -= c;
        if (w->len == w->cap) cw_flush(w);
    }
}

void cw_end(ChunkW *w) {
    cw_flush(w);
    if (w->ok) ps_send_all(w->sock, "0\r\n\r\n", 5);
}

// Compress one raster line with CUPS PackBits (out must be >= bytesPerLine*2+2).
void ps_emit_line(ChunkW *w, const uint8_t *pixels, int bytesPerLine, int rep, int bpp, uint8_t *out) {
    int o = 0;
    out[o++] = (uint8_t)(rep - 1);
    const uint8_t *pend = pixels + bytesPerLine;
    const uint8_t *plast = pend - bpp;
    const uint8_t *ptr = pixels;
    while (ptr < pend) {
        const uint8_t *start = ptr;
        ptr += bpp;
        if (ptr == pend) {
            out[o++] = 0;
            for (int k = 0; k < bpp; k++) out[o++] = start[k];
        } else if (memcmp(start, ptr, bpp) == 0) {
            int count = 2;
            for (; count < 128 && ptr < plast; count++, ptr += bpp)
                if (memcmp(ptr, ptr + bpp, bpp)) break;
            out[o++] = (uint8_t)(count - 1);
            for (int k = 0; k < bpp; k++) out[o++] = ptr[k];
            ptr += bpp;
        } else {
            int count = 1;
            for (; count < 128 && ptr < plast; count++, ptr += bpp)
                if (memcmp(ptr, ptr + bpp, bpp) == 0) break;
            if (ptr >= plast && count < 128) {
                count++;
                ptr += bpp;
            }
            out[o++] = (uint8_t)(257 - count);
            int nb = count * bpp;
            memcpy(out + o, start, nb);
            o += nb;
        }
    }
    cw_push(w, out, o);
}

void ps_print_urf(PsCtx *ctx, const PsPrinter *pr, uint16_t copies, const char *text) {
    (void)ctx;
    // All locals declared up front (no goto-past-initialization - this is
    // compiled as C++, unlike the C it was ported from).
    char result[48];
    uint8_t *row = nullptr;
    uint8_t *prev = nullptr;
    uint8_t *cbuf = nullptr;
    uint8_t *chunk = nullptr;
    int sock = -1;
    const char *rp;
    uint16_t port;
    unsigned a, b, c, d;
    char hdr[256];
    int hl;
    ChunkW w;
    char uri[96];
    uint8_t ia[384];
    int ip;
    const char *cn;
    int cnl;
    uint8_t fh[12] = {'U', 'N', 'I', 'R', 'A', 'S', 'T', 0, 0, 0, 0, 1};
    uint8_t ph[32];
    int n;
    int S, gw, tw, tleft, th, ttop;
    int rep;

    result[0] = 0;
    if (!text || !text[0]) text = "YOU GOT PRANKED";

    const int DPI = 300, W = 2480, H = 3508, BPP = 3; // A4 @300dpi, sRGB
    const int BPL = W * BPP;

    row = (uint8_t *)malloc(BPL);
    prev = (uint8_t *)malloc(BPL);
    cbuf = (uint8_t *)malloc(BPL * 2 + 8);
    chunk = (uint8_t *)malloc(4096);

    if (!row || !prev || !cbuf || !chunk) {
        snprintf(result, sizeof(result), "Out of memory (raster)");
        goto done;
    }

    rp = pr->rp[0] ? pr->rp : "ipp/print";
    port = pr->ipp_port ? pr->ipp_port : 631;
    a = pr->ip & 0xFF;
    b = (pr->ip >> 8) & 0xFF;
    c = (pr->ip >> 16) & 0xFF;
    d = (pr->ip >> 24) & 0xFF;

    sock = ps_tcp_connect(pr->ip, port);
    if (sock < 0) {
        snprintf(result, sizeof(result), "URF: no connection :%u", port);
        goto done;
    }
    {
        struct timeval rtv;
        rtv.tv_sec = 15;
        rtv.tv_usec = 0;
        setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &rtv, sizeof(rtv));
    }

    hl = snprintf(
        hdr,
        sizeof(hdr),
        "POST /%s HTTP/1.1\r\nHost: %u.%u.%u.%u:%u\r\n"
        "Content-Type: application/ipp\r\nTransfer-Encoding: chunked\r\n"
        "Connection: close\r\n\r\n",
        rp,
        a,
        b,
        c,
        d,
        port
    );
    if (!ps_send_all(sock, hdr, hl)) {
        snprintf(result, sizeof(result), "URF: send failed");
        goto done;
    }

    w.sock = sock;
    w.buf = chunk;
    w.len = 0;
    w.cap = 4096;
    w.ok = true;

    // IPP attributes (Print-Job, document-format image/urf, copies)
    snprintf(uri, sizeof(uri), "ipp://%u.%u.%u.%u:%u/%s", a, b, c, d, port, rp);
    ip = 0;
    ia[ip++] = 1;
    ia[ip++] = 1;
    ia[ip++] = 0;
    ia[ip++] = 2; // Print-Job
    ia[ip++] = 0;
    ia[ip++] = 0;
    ia[ip++] = 0;
    ia[ip++] = 1;
    ia[ip++] = 0x01;
    ip = ipp_attr(ia, ip, 0x47, "attributes-charset", "utf-8");
    ip = ipp_attr(ia, ip, 0x48, "attributes-natural-language", "en");
    ip = ipp_attr(ia, ip, 0x45, "printer-uri", uri);
    ip = ipp_attr(ia, ip, 0x42, "requesting-user-name", "prank");
    ip = ipp_attr(ia, ip, 0x42, "job-name", "YOU GOT PRANKED");
    ip = ipp_attr(ia, ip, 0x49, "document-format", "image/urf");
    ia[ip++] = 0x02; // job-attributes
    cn = "copies";
    cnl = strlen(cn);
    ia[ip++] = 0x21;
    ia[ip++] = 0;
    ia[ip++] = cnl;
    memcpy(&ia[ip], cn, cnl);
    ip += cnl;
    ia[ip++] = 0;
    ia[ip++] = 4;
    ia[ip++] = (copies >> 24) & 0xFF;
    ia[ip++] = (copies >> 16) & 0xFF;
    ia[ip++] = (copies >> 8) & 0xFF;
    ia[ip++] = copies & 0xFF;
    ia[ip++] = 0x03; // end-of-attributes
    cw_push(&w, ia, ip);

    // URF file header + page header
    cw_push(&w, fh, 12);
    memset(ph, 0, sizeof(ph));
    ph[0] = 24; // bpp (sRGB)
    ph[1] = 1; // colorspace sRGB
    ph[2] = 0; // duplex none
    ph[3] = 4; // quality normal
    ph[12] = (W >> 24) & 0xFF;
    ph[13] = (W >> 16) & 0xFF;
    ph[14] = (W >> 8) & 0xFF;
    ph[15] = W & 0xFF;
    ph[16] = (H >> 24) & 0xFF;
    ph[17] = (H >> 16) & 0xFF;
    ph[18] = (H >> 8) & 0xFF;
    ph[19] = H & 0xFF;
    ph[20] = (DPI >> 24) & 0xFF;
    ph[21] = (DPI >> 16) & 0xFF;
    ph[22] = (DPI >> 8) & 0xFF;
    ph[23] = DPI & 0xFF;
    cw_push(&w, ph, 32);

    // Text layout: scale so the text fits the page width.
    n = strlen(text);
    if (n < 1) n = 1;
    S = (W - 60) / (6 * n); // 6 font columns (5 + 1 spacing) per char
    if (S > 44) S = 44;
    if (S < 3) S = 3;
    gw = 6 * S;
    tw = n * gw;
    tleft = (W - tw) / 2;
    if (tleft < 0) tleft = 0;
    th = 7 * S;
    ttop = (H - th) / 2;

    rep = 0;
    for (int y = 0; y < H && w.ok && !psAbort; y++) {
        memset(row, 0xFF, BPL);
        if (y >= ttop && y < ttop + th) {
            int frow = (y - ttop) / S;
            for (int ci = 0; ci < n; ci++) {
                const uint8_t *g = ps_glyph(text[ci]);
                uint8_t bits = g[frow];
                for (int fc = 0; fc < 5; fc++) {
                    if (bits & (1 << (4 - fc))) {
                        int x0 = tleft + ci * gw + fc * S;
                        for (int xx = 0; xx < S; xx++) {
                            int x = x0 + xx;
                            if (x >= 0 && x < W) {
                                row[x * 3] = 0;
                                row[x * 3 + 1] = 0;
                                row[x * 3 + 2] = 0;
                            }
                        }
                    }
                }
            }
        }
        if (y > 0 && rep < 256 && memcmp(row, prev, BPL) == 0) {
            rep++;
            if ((y & 63) == 0) psShouldAbort();
            continue;
        }
        if (y > 0) ps_emit_line(&w, prev, BPL, rep, BPP, cbuf);
        memcpy(prev, row, BPL);
        rep = 1;
        if ((y & 63) == 0) psShouldAbort();
    }
    if (w.ok && !psAbort) ps_emit_line(&w, prev, BPL, rep, BPP, cbuf);
    cw_end(&w);

    if (!w.ok) {
        snprintf(result, sizeof(result), "URF: send aborted");
        goto done;
    }

    // Read the reply + figure out the IPP status.
    {
        uint8_t rbuf[512];
        int rn = recv(sock, rbuf, sizeof(rbuf) - 1, 0);
        if (rn <= 0) {
            snprintf(result, sizeof(result), "URF sent (no reply)");
            goto done;
        }
        rbuf[rn] = 0;
        int he = -1;
        for (int i = 0; i + 3 < rn; i++)
            if (rbuf[i] == '\r' && rbuf[i + 1] == '\n' && rbuf[i + 2] == '\r' && rbuf[i + 3] == '\n') {
                he = i + 4;
                break;
            }
        int http = (rn > 12 && memcmp(rbuf, "HTTP/1.", 7) == 0) ? atoi((char *)rbuf + 9) : 0;
        int body = he;
        if (he >= 0) {
            bool chunked = false;
            for (int i = 0; i + 6 < he; i++)
                if ((rbuf[i] | 0x20) == 'c' && (rbuf[i + 1] | 0x20) == 'h' && (rbuf[i + 2] | 0x20) == 'u' &&
                    (rbuf[i + 3] | 0x20) == 'n' && (rbuf[i + 4] | 0x20) == 'k' &&
                    (rbuf[i + 5] | 0x20) == 'e' && (rbuf[i + 6] | 0x20) == 'd') {
                    chunked = true;
                    break;
                }
            if (chunked) {
                while (body < rn && rbuf[body] != '\n') body++;
                body++;
            }
        }
        if (he >= 0 && body + 4 <= rn) {
            int ic = (rbuf[body + 2] << 8) | rbuf[body + 3];
            if (ic >= 0 && ic <= 0x00FF)
                snprintf(result, sizeof(result), "URF ok (0x%04X) %ux", ic, (unsigned)copies);
            else
                snprintf(result, sizeof(result), "URF IPP 0x%04X", ic);
        } else if (http >= 200 && http < 300) {
            snprintf(result, sizeof(result), "URF ok (HTTP %d) %ux", http, (unsigned)copies);
        } else {
            snprintf(result, sizeof(result), "URF HTTP %d", http);
        }
    }

done:
    if (sock >= 0) close(sock);
    if (row) free(row);
    if (prev) free(prev);
    if (cbuf) free(cbuf);
    if (chunk) free(chunk);
    psResult = result;
}

/* ---- raw port 9100 print (PS/PCL/Txt) ---- */

// Builds one raw page (1=PostScript, 2=PCL, else plain text) for the given
// text into out; returns its length.
int ps_build_raw_page(uint8_t mode, const char *text, char *out, int cap) {
    if (mode == 1) {
        char esc[PS_TEXT_MAX * 2 + 2];
        ps_escape_literal(text, esc, sizeof(esc));
        return snprintf(
            out,
            cap,
            "%%!PS-Adobe-3.0\n"
            "/Helvetica-Bold findfont %d scalefont setfont\n"
            "72 520 moveto (%s) show\n"
            "showpage\n"
            "\x04",
            ps_font_size(text),
            esc
        );
    }
    char plain[PS_TEXT_MAX + 1];
    ps_ascii(text, plain, sizeof(plain));
    if (mode == 2) {
        return snprintf(
            out,
            cap,
            "\x1B"
            "E"
            "\r\n\r\n\r\n       ============================\r\n\r\n"
            "       %s\r\n\r\n"
            "       ============================\r\n"
            "\x0C"
            "\x1B"
            "E",
            plain
        );
    }
    return snprintf(
        out,
        cap,
        "\r\n\r\n  ============================\r\n\r\n"
        "  %s\r\n\r\n"
        "  ============================\r\n\r\n\r\n"
        "\x0C",
        plain
    );
}

void ps_print_raw(PsCtx *ctx, uint32_t ip, uint16_t copies, uint8_t mode, const char *text) {
    (void)ctx;
    char page[512];
    int page_len = ps_build_raw_page(mode, text, page, sizeof(page));
    if (page_len < 0) page_len = 0;
    if (page_len >= (int)sizeof(page)) page_len = sizeof(page) - 1;

    char result[48];
    result[0] = 0;
    uint16_t sent = 0;

    int sock = ps_tcp_connect(ip, PS_RAW_PORT);
    if (sock < 0) {
        snprintf(result, sizeof(result), "No port 9100 (not RAW?)");
    } else {
        bool ok = true;
        for (uint16_t i = 0; i < copies && !psAbort; i++) {
            if (!ps_send_all(sock, page, page_len)) {
                ok = false;
                break;
            }
            sent = i + 1;
            psSent = sent;
            if ((i & 7) == 0) psShouldAbort();
        }
        close(sock);
        snprintf(result, sizeof(result), ok ? "Sent: %u page(s)" : "Aborted after %u", (unsigned)sent);
    }
    psResult = result;
}

void ps_print(PsCtx *ctx, const PsPrinter *pr, uint16_t copies, uint8_t mode, const char *text) {
    psSent = 0;
    psResult = "";

    if (mode == 0)
        ps_print_ipp(ctx, pr, copies, text);
    else if (mode == 4)
        ps_query_ipp(ctx, pr);
    else if (mode == 5)
        ps_print_urf(ctx, pr, copies, text);
    else
        ps_print_raw(ctx, pr->ip, copies, mode, text);
}

/* ---- Bruce UI ---- */

void psDrawCredit() {
    tft.setTextSize(FP);
    tft.setTextColor(bruceConfig.priColor, bruceConfig.bgColor);
    tft.drawRightString("by HDMI1online", tftWidth - 4, tftHeight - 10, 1);
}

void psPrinterListMenu();

void psPrinterScan() {
    psAbort = false;
    psCtx.printer_count = 0;
    memset(psCtx.printers, 0, sizeof(psCtx.printers));

    drawMainBorderWithTitle("PrinterSpam");
    padprintln("");
    padprintln("Scanning for printers...");
    padprintln("(mDNS + subnet, few sec)");
    padprintln("Back cancels");
    psDrawCredit();

    uint32_t ownIp = (uint32_t)WiFi.localIP();

    ps_mdns_pass(&psCtx, ownIp);
    if (!psAbort) ps_scan_subnet(&psCtx, ownIp, 631, false);
    if (psCtx.printer_count == 0 && !psAbort) ps_scan_subnet(&psCtx, ownIp, PS_RAW_PORT, true);

    if (psAbort) return;

    if (psCtx.printer_count == 0) {
        displayError("No printers found", true);
        return;
    }
    psPrinterListMenu();
}

void psPrinterListMenu() {
    std::vector<Option> options;

    String copiesLabel = "Copies: " + String(psCopies) + "x";
    options.push_back(Option(copiesLabel.c_str(), [=]() {
        psCopies = (psCopies == 1) ? 100 : 1;
        psPrinterListMenu();
    }));

    String modeLabel = "Mode: " + String(ps_mode_name(psMode));
    options.push_back(Option(modeLabel.c_str(), [=]() {
        psMode = (uint8_t)((psMode + 1) % 6);
        psPrinterListMenu();
    }));

    String shown = psText.length() > 14 ? psText.substring(0, 13) + "~" : psText;
    String textLabel = "Text: " + shown;
    options.push_back(Option(textLabel.c_str(), [=]() {
        String t = keyboard(psText, PS_TEXT_MAX, "Text to print:");
        t.trim();
        // keyboard() returns the escape marker when cancelled
        if (t.length() && t != "\x1B") psText = t;
        psPrinterListMenu();
    }));

    for (int i = 0; i < psCtx.printer_count; i++) {
        String label = psCtx.printers[i].name[0] ? String(psCtx.printers[i].name) : String("Printer");
        options.push_back(Option(label.c_str(), [=]() {
            drawMainBorderWithTitle("PrinterSpam");
            padprintln("");
            padprintln("Printing...");
            psDrawCredit();
            psAbort = false;
            ps_print(&psCtx, &psCtx.printers[i], psCopies, psMode, psText.c_str());
            displayInfo(psResult.length() ? psResult : String("Done"), true);
            psPrinterListMenu();
        }));
    }

    options.push_back(Option("Rescan", [=]() { psPrinterScan(); }));
    options.push_back(Option("Back", [=]() {}));

    loopOptions(options, MENU_TYPE_SUBMENU, "PrinterSpam - by HDMI1online");
}

} // namespace

void printerSpamMenu() {
    if (!WiFi.isConnected()) {
        if (!wifiConnectMenu() || !WiFi.isConnected()) {
            displayError("Not connected to WiFi", true);
            return;
        }
    }
    psPrinterScan();
}

#endif // LITE_VERSION
