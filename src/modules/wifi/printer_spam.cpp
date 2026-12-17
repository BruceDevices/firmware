/*
 * PrinterSpam - see printer_spam.h.
 *
 * Finds network printers (mDNS + active subnet scan on IPP port 631) and
 * prints your text as a URF raster page. URF (image/urf, "AirPrint raster")
 * is rendered by the printer itself from a bitmap we generate, so it works
 * on basically every modern network printer - no PDF/PostScript/PCL support
 * needed. That raster path is why we keep only URF: it is the one mode that
 * is near-universal.
 *
 * Networking/protocol core is ported near-verbatim from the original
 * Flipper-Zero-ESP32-Port FAP "print_prank" by HDMI1online
 * (github.com/HDMI1online/print_prank): it was already plain POSIX sockets
 * over lwIP with no Flipper/furi dependency, so it carries over to Bruce's
 * Arduino/lwIP stack with only mechanical changes. The menu/UI layer is new,
 * written against Bruce's own display + Option/loopOptions APIs.
 *
 * Use only on your own or explicitly authorized network.
 */
#ifndef LITE_VERSION

#include "printer_spam.h"
#include "core/display.h"
#include "core/mykeyboard.h"
#include "core/sd_functions.h"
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
#define PS_SCAN_MS      3500

#define MDNS_PORT    5353
#define DNS_T_PTR    12
#define DNS_T_TXT    16
#define DNS_T_SRV    33
#define MDNS_RECV_SZ 1500

#define PS_SCAN_BATCH  10
#define PS_SCAN_TMO_MS 500

#define PS_TEXT_MAX  600 // max characters of print text we keep
#define PS_MAX_COLS  48  // wrap buffer: chars per line
#define PS_MAX_LINES 40  // wrap buffer: lines (1 A4 page)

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
uint16_t psCopies = 1; // 1..100
String psText = "YOU GOT PRANKED";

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

// Active /24 subnet scan: non-blocking connect to the IPP port, in batches.
// More reliable than mDNS (doesn't depend on the printer answering QU).
void ps_scan_subnet(PsCtx *ctx, uint32_t own_ip, uint16_t port) {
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
                    snprintf(ctx->printers[idx].name, PS_NAME_MAX, "%s", ips_s);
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

/* ---- text wrapping ---- */

// Wraps text into lines[] (top to bottom): honours explicit '\n', otherwise
// word-wraps at maxCols; words longer than a line are hard-broken. Returns
// the line count. Non-printable bytes are dropped (URF font is ASCII only).
int ps_wrap(const char *text, int maxCols, char lines[][PS_MAX_COLS + 1], int maxLines) {
    if (maxCols < 1) maxCols = 1;
    if (maxCols > PS_MAX_COLS) maxCols = PS_MAX_COLS;
    int nl = 0, col = 0;
    lines[0][0] = 0;
    int i = 0;
    while (text[i] && nl < maxLines) {
        char ch = text[i];
        if (ch == '\n') {
            i++;
            lines[nl][col] = 0;
            nl++;
            col = 0;
            if (nl < maxLines) lines[nl][0] = 0;
            continue;
        }
        if (ch == '\r') {
            i++;
            continue;
        }
        if (ch == ' ' || ch == '\t') {
            i++;
            if (col > 0 && col < maxCols) {
                lines[nl][col++] = ' ';
                lines[nl][col] = 0;
            }
            continue;
        }
        // read one word
        char word[PS_MAX_COLS * 4 + 1];
        int wl = 0;
        while (text[i] && text[i] != ' ' && text[i] != '\t' && text[i] != '\n' && text[i] != '\r') {
            char c = text[i++];
            if (wl < (int)sizeof(word) - 1 && (uint8_t)c >= 0x20 && (uint8_t)c <= 0x7E) word[wl++] = c;
        }
        word[wl] = 0;
        if (wl == 0) continue;
        // wrap before the word if it no longer fits on the current line
        if (col > 0 && col + wl > maxCols) {
            if (col > 0 && lines[nl][col - 1] == ' ') col--;
            lines[nl][col] = 0;
            nl++;
            if (nl >= maxLines) break;
            col = 0;
            lines[nl][0] = 0;
        }
        bool overflow = false;
        for (int k = 0; k < wl; k++) {
            if (col >= maxCols) {
                lines[nl][col] = 0;
                nl++;
                if (nl >= maxLines) {
                    overflow = true;
                    break;
                }
                col = 0;
                lines[nl][0] = 0;
            }
            lines[nl][col++] = word[k];
        }
        if (overflow) break;
        lines[nl][col] = 0;
    }
    if (nl < maxLines) {
        lines[nl][col] = 0;
        nl++;
    }
    return nl;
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

void ps_print_urf(const PsPrinter *pr, uint16_t copies, const char *text) {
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
    int rep;

    // Layout: text flows from the TOP of the page, auto word-wrapped.
    const int DPI = 300, W = 2480, H = 3508, BPP = 3; // A4 @300dpi, sRGB
    const int BPL = W * BPP;
    const int MARGIN = 72; // ~6 mm left/right
    const int TOPMARGIN = 96; // start near the top
    const int S = 12; // glyph scale (cell = 6*S px, height 7*S px)
    const int CELL = 6 * S;
    const int GLYPH_H = 7 * S;
    const int PITCH = 10 * S; // line-to-line spacing
    const int MAXCOLS = (W - 2 * MARGIN) / CELL;

    char lines[PS_MAX_LINES][PS_MAX_COLS + 1];
    int numLines;

    result[0] = 0;
    if (!text || !text[0]) text = "YOU GOT PRANKED";
    numLines = ps_wrap(text, MAXCOLS, lines, PS_MAX_LINES);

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
        snprintf(result, sizeof(result), "No connection :%u", port);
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
        snprintf(result, sizeof(result), "Send failed");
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
    ip = ipp_attr(ia, ip, 0x42, "job-name", "PrinterSpam");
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

    rep = 0;
    for (int y = 0; y < H && w.ok && !psAbort; y++) {
        memset(row, 0xFF, BPL);
        if (y >= TOPMARGIN) {
            int rel = y - TOPMARGIN;
            int li = rel / PITCH;
            int within = rel % PITCH;
            if (li < numLines && within < GLYPH_H) {
                int frow = within / S;
                const char *ln = lines[li];
                for (int ci = 0; ln[ci]; ci++) {
                    const uint8_t *g = ps_glyph(ln[ci]);
                    uint8_t bits = g[frow];
                    for (int fc = 0; fc < 5; fc++) {
                        if (bits & (1 << (4 - fc))) {
                            int x0 = MARGIN + ci * CELL + fc * S;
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
        snprintf(result, sizeof(result), "Send aborted");
        goto done;
    }

    // Read the reply + figure out the IPP status.
    {
        uint8_t rbuf[512];
        int rn = recv(sock, rbuf, sizeof(rbuf) - 1, 0);
        if (rn <= 0) {
            snprintf(result, sizeof(result), "Sent (no reply)");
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
                snprintf(result, sizeof(result), "Printed! (0x%04X) %ux", ic, (unsigned)copies);
            else
                snprintf(result, sizeof(result), "IPP error 0x%04X", ic);
        } else if (http >= 200 && http < 300) {
            snprintf(result, sizeof(result), "Printed! (HTTP %d) %ux", http, (unsigned)copies);
        } else {
            snprintf(result, sizeof(result), "HTTP %d", http);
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

/* ---- Bruce UI ---- */

void psDrawCredit() {
    tft.setTextSize(FP);
    tft.setTextColor(bruceConfig.priColor, bruceConfig.bgColor);
    tft.drawRightString("by HDMI1online", tftWidth - 4, tftHeight - 10, 1);
}

// A short one-line preview of the current text for menu labels.
String psTextPreview() {
    String t = psText;
    t.replace("\n", " ");
    t.replace("\r", " ");
    t.trim();
    if (t.length() > 16) t = t.substring(0, 15) + "~";
    if (t.length() == 0) t = "(empty)";
    return t;
}

void psTextMenu() {
    std::vector<Option> options;

    options.push_back(Option("Type text", [=]() {
        String t = keyboard(psText, PS_TEXT_MAX, "Text to print:");
        if (t.length() && t != "\x1B") psText = t;
    }));

    options.push_back(Option("Load from file", [=]() {
        FS *fs = nullptr;
        if (!getFsStorage(fs) || fs == nullptr) {
            displayError("No SD / storage", true);
            return;
        }
        String path = loopSD(*fs, true, "txt|text|*", "/");
        if (path.length() == 0) return; // cancelled
        String content = readSmallFile(*fs, path);
        if (content.length() == 0) {
            displayError("Empty / too big", true);
            return;
        }
        if (content.length() > PS_TEXT_MAX) content = content.substring(0, PS_TEXT_MAX);
        psText = content;
        displaySuccess("Loaded " + String(content.length()) + " chars", true);
    }));

    options.push_back(Option("Reset default", [=]() { psText = "YOU GOT PRANKED"; }));
    options.push_back(Option("Back", [=]() {}));

    String ttl = "Text: " + psTextPreview();
    loopOptions(options, MENU_TYPE_SUBMENU, ttl.c_str());
}

void psPrinterListMenu();

void psPrinterScan() {
    psAbort = false;
    psCtx.printer_count = 0;
    memset(psCtx.printers, 0, sizeof(psCtx.printers));

    drawMainBorderWithTitle("PrinterSpam");
    padprintln("");
    padprintln("Searching printers...");
    padprintln("(a few seconds)");
    padprintln("");
    padprintln("Press Esc to cancel");
    psDrawCredit();

    uint32_t ownIp = (uint32_t)WiFi.localIP();
    ps_mdns_pass(&psCtx, ownIp);
    if (!psAbort) ps_scan_subnet(&psCtx, ownIp, 631);

    if (psAbort) return;

    if (psCtx.printer_count == 0) {
        displayError("No printers found", true);
        return;
    }
    psPrinterListMenu();
}

void psPrinterListMenu() {
    std::vector<Option> options;

    // Settings on top, then one entry per printer, clearly labelled.
    String copiesLabel = "Copies: " + String(psCopies);
    options.push_back(Option(copiesLabel.c_str(), [=]() {
        String s = num_keyboard(String(psCopies), 3, "How many copies? (1-100)");
        if (s.length() && s != "\x1B") {
            int v = s.toInt();
            if (v < 1) v = 1;
            if (v > 100) v = 100;
            psCopies = (uint16_t)v;
        }
        psPrinterListMenu();
    }));

    String textLabel = "Text: " + psTextPreview();
    options.push_back(Option(textLabel.c_str(), [=]() {
        psTextMenu();
        psPrinterListMenu();
    }));

    for (int i = 0; i < psCtx.printer_count; i++) {
        String label = psCtx.printers[i].name[0] ? String(psCtx.printers[i].name) : String("Printer");
        label = "Print -> " + label;
        options.push_back(Option(label.c_str(), [=]() {
            drawMainBorderWithTitle("PrinterSpam");
            padprintln("");
            padprintln("Printing...");
            padprintln("Press Esc to cancel");
            psDrawCredit();
            psAbort = false;
            ps_print_urf(&psCtx.printers[i], psCopies, psText.c_str());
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
