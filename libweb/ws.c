/* ws.c - RFC 6455 WebSocket client wire codec and bounded client state. */

#if (defined(JS_HOST) || defined(WS_HOST)) && defined(_WIN32)
#define _CRT_RAND_S
#endif

#include "ws.h"
#include "url.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(JS_HOST) || defined(WS_HOST)
#define WS_HOST_BUILD 1
#else
#define WS_HOST_BUILD 0
#include <kestrel.h>
#include "../libtls/tls.h"
#endif

#define WS_GUID "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"
#define WS_TLS_CIPHER_MAX (5UL + 16640UL)
#define WS_TLS_BUF_CAP     20480UL

static int ws_ci(int c)
{
    return c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c;
}

static int ws_ci_eq_n(const char *a, const char *b, unsigned long n)
{
    unsigned long i;

    for (i = 0; i < n; i++)
        if (ws_ci((unsigned char)a[i]) != ws_ci((unsigned char)b[i]))
            return 0;
    return 1;
}

static int ws_ci_eq(const char *a, const char *b)
{
    unsigned long n = strlen(b);

    return strlen(a) == n && ws_ci_eq_n(a, b, n);
}

static char *ws_dup(const char *s)
{
    unsigned long n = strlen(s) + 1;
    char *p = (char *)malloc(n);

    if (p)
        memcpy(p, s, n);
    return p;
}

static void ws_err(char *err, unsigned long errsz, const char *text)
{
    if (err && errsz)
        snprintf(err, errsz, "%s", text ? text : "WebSocket error");
}

/* ---- SHA-1 and base64 ---------------------------------------------------
 * libtls only exposes SHA-2 for TLS 1.3 and libjs keeps its SHA-1 private to
 * the WebCrypto implementation, so the small FIPS 180-4 SHA-1 needed by RFC
 * 6455 is kept here with the protocol that uses it. */

struct ws_sha1_ctx {
    uint32_t h[5];
    uint64_t bytes;
    uint8_t buf[64];
    unsigned int used;
};

static uint32_t ws_rotl32(uint32_t x, unsigned int n)
{
    return (x << n) | (x >> (32 - n));
}

static uint32_t ws_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static void ws_sha1_block(struct ws_sha1_ctx *c, const uint8_t block[64])
{
    uint32_t w[16];
    uint32_t a, b, d, e, f;
    unsigned int i;

    for (i = 0; i < 16; i++)
        w[i] = ws_be32(block + i * 4);
    a = c->h[0]; b = c->h[1]; d = c->h[2]; e = c->h[3]; f = c->h[4];
    for (i = 0; i < 80; i++) {
        uint32_t q, k, tmp;
        if (i >= 16)
            w[i & 15] = ws_rotl32(w[(i - 3) & 15] ^ w[(i - 8) & 15] ^
                                  w[(i - 14) & 15] ^ w[(i - 16) & 15], 1);
        if (i < 20) {
            q = (b & d) | ((~b) & e);
            k = 0x5a827999U;
        } else if (i < 40) {
            q = b ^ d ^ e;
            k = 0x6ed9eba1U;
        } else if (i < 60) {
            q = (b & d) | (b & e) | (d & e);
            k = 0x8f1bbcdcU;
        } else {
            q = b ^ d ^ e;
            k = 0xca62c1d6U;
        }
        tmp = ws_rotl32(a, 5) + q + f + k + w[i & 15];
        f = e; e = d; d = ws_rotl32(b, 30); b = a; a = tmp;
    }
    c->h[0] += a; c->h[1] += b; c->h[2] += d; c->h[3] += e; c->h[4] += f;
}

static void ws_sha1_init(struct ws_sha1_ctx *c)
{
    c->h[0] = 0x67452301U; c->h[1] = 0xefcdab89U;
    c->h[2] = 0x98badcfeU; c->h[3] = 0x10325476U;
    c->h[4] = 0xc3d2e1f0U;
    c->bytes = 0;
    c->used = 0;
}

static void ws_sha1_update(struct ws_sha1_ctx *c, const void *data,
                           unsigned long len)
{
    const uint8_t *p = (const uint8_t *)data;

    c->bytes += len;
    while (len) {
        unsigned int take = 64 - c->used;
        if (take > len)
            take = (unsigned int)len;
        memcpy(c->buf + c->used, p, take);
        c->used += take;
        p += take;
        len -= take;
        if (c->used == 64) {
            ws_sha1_block(c, c->buf);
            c->used = 0;
        }
    }
}

static void ws_sha1_final(struct ws_sha1_ctx *c, uint8_t out[20])
{
    uint64_t bits = c->bytes * 8;
    unsigned int i;

    c->buf[c->used++] = 0x80;
    if (c->used > 56) {
        while (c->used < 64)
            c->buf[c->used++] = 0;
        ws_sha1_block(c, c->buf);
        c->used = 0;
    }
    while (c->used < 56)
        c->buf[c->used++] = 0;
    for (i = 0; i < 8; i++)
        c->buf[56 + i] = (uint8_t)(bits >> (56 - i * 8));
    ws_sha1_block(c, c->buf);
    for (i = 0; i < 5; i++) {
        out[i * 4] = (uint8_t)(c->h[i] >> 24);
        out[i * 4 + 1] = (uint8_t)(c->h[i] >> 16);
        out[i * 4 + 2] = (uint8_t)(c->h[i] >> 8);
        out[i * 4 + 3] = (uint8_t)c->h[i];
    }
    memset(c, 0, sizeof(*c));
}

static unsigned long ws_b64_encode(const void *data, unsigned long len,
                                   char *out, unsigned long cap)
{
    static const char table[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    const uint8_t *p = (const uint8_t *)data;
    unsigned long i, used = 0, need = ((len + 2) / 3) * 4;

    if (cap < need + 1)
        return 0;
    for (i = 0; i < len; i += 3) {
        unsigned int a = p[i];
        unsigned int b = i + 1 < len ? p[i + 1] : 0;
        unsigned int c = i + 2 < len ? p[i + 2] : 0;
        out[used++] = table[a >> 2];
        out[used++] = table[((a & 3) << 4) | (b >> 4)];
        out[used++] = i + 1 < len ? table[((b & 15) << 2) | (c >> 6)] : '=';
        out[used++] = i + 2 < len ? table[c & 63] : '=';
    }
    out[used] = 0;
    return used;
}

void ws_handshake_accept(const char *key, char out[29])
{
    struct ws_sha1_ctx sha;
    uint8_t digest[20];

    ws_sha1_init(&sha);
    ws_sha1_update(&sha, key, strlen(key));
    ws_sha1_update(&sha, WS_GUID, sizeof(WS_GUID) - 1);
    ws_sha1_final(&sha, digest);
    (void)ws_b64_encode(digest, sizeof(digest), out, 29);
}

/* ---- frame codec -------------------------------------------------------- */

int ws_frame_parse_header(const uint8_t *buf, unsigned long len,
                          struct ws_frame_info *out)
{
    uint64_t n;
    unsigned int need;

    if (!buf || !out)
        return WS_E_INVAL;
    memset(out, 0, sizeof(*out));
    if (len < 2)
        return WS_E_WOULDBLOCK;
    out->fin = !!(buf[0] & 0x80);
    if (buf[0] & 0x70)
        return WS_E_PROTO;
    out->opcode = buf[0] & 15;
    if (!(out->opcode == WS_OP_CONTINUATION || out->opcode == WS_OP_TEXT ||
          out->opcode == WS_OP_BINARY || out->opcode == WS_OP_CLOSE ||
          out->opcode == WS_OP_PING || out->opcode == WS_OP_PONG))
        return WS_E_PROTO;
    out->masked = !!(buf[1] & 0x80);
    n = buf[1] & 0x7f;
    need = 2 + (out->masked ? 4 : 0);
    if (n == 126) {
        need += 2;
        if (len < need)
            return WS_E_WOULDBLOCK;
        n = ((uint64_t)buf[2] << 8) | buf[3];
        if (n < 126)
            return WS_E_PROTO;
    } else if (n == 127) {
        int i;
        need += 8;
        if (len < need)
            return WS_E_WOULDBLOCK;
        n = 0;
        for (i = 0; i < 8; i++)
            n = (n << 8) | buf[2 + i];
        if (n < 65536 || (n >> 63))
            return WS_E_PROTO;
    }
    if (len < need)
        return WS_E_WOULDBLOCK;
    if (out->masked)
        memcpy(out->mask, buf + need - 4, 4);
    out->payload_len = n;
    out->header_len = need;
    if (out->opcode >= 8 && (!out->fin || n > 125))
        return WS_E_PROTO;
    return WS_OK;
}

void ws_frame_apply_mask(uint8_t *data, unsigned long len,
                         const uint8_t key[4])
{
    unsigned long i;

    for (i = 0; i < len; i++)
        data[i] ^= key[i & 3];
}

int ws_frame_build(uint8_t *out, unsigned long cap, int opcode, int fin,
                   const void *payload, uint64_t payload_len,
                   const uint8_t mask_key[4], unsigned long *out_len)
{
    unsigned long h = 2, n;
    uint8_t *p;

    if (!out || !out_len || (payload_len && !payload))
        return WS_E_INVAL;
    if (!(opcode == WS_OP_CONTINUATION || opcode == WS_OP_TEXT ||
          opcode == WS_OP_BINARY || opcode == WS_OP_CLOSE ||
          opcode == WS_OP_PING || opcode == WS_OP_PONG))
        return WS_E_INVAL;
    if (opcode >= 8 && (!fin || payload_len > 125))
        return WS_E_INVAL;
    if (payload_len >= 65536)
        h += 8;
    else if (payload_len >= 126)
        h += 2;
    if (mask_key)
        h += 4;
    if (payload_len > ~0UL - h)
        return WS_E_TOOBIG;
    n = h + (unsigned long)payload_len;
    if (cap < n)
        return WS_E_TOOBIG;
    p = out;
    *p++ = (uint8_t)((fin ? 0x80 : 0) | opcode);
    if (payload_len >= 65536) {
        int i;
        *p++ = (uint8_t)(127 | (mask_key ? 0x80 : 0));
        for (i = 7; i >= 0; i--)
            *p++ = (uint8_t)(payload_len >> (i * 8));
    } else if (payload_len >= 126) {
        *p++ = (uint8_t)(126 | (mask_key ? 0x80 : 0));
        *p++ = (uint8_t)(payload_len >> 8);
        *p++ = (uint8_t)payload_len;
    } else {
        *p++ = (uint8_t)((unsigned int)payload_len |
                         (mask_key ? 0x80 : 0));
    }
    if (mask_key) {
        memcpy(p, mask_key, 4);
        p += 4;
    }
    if (payload_len) {
        memcpy(p, payload, (unsigned long)payload_len);
        if (mask_key)
            ws_frame_apply_mask(p, (unsigned long)payload_len, mask_key);
    }
    *out_len = n;
    return WS_OK;
}

/* ---- opening handshake -------------------------------------------------- */

int ws_handshake_build(char *out, unsigned long cap, const char *target,
                       const char *host_header, const char *key,
                       const char *protocols, const char *origin)
{
    int n;

    if (!out || !target || !host_header || !key)
        return WS_E_INVAL;
    n = snprintf(out, cap,
                 "GET %s HTTP/1.1\r\n"
                 "Host: %s\r\n"
                 "Upgrade: websocket\r\n"
                 "Connection: Upgrade\r\n"
                 "Sec-WebSocket-Key: %s\r\n"
                 "Sec-WebSocket-Version: 13\r\n",
                 target, host_header, key);
    if (n < 0 || (unsigned long)n >= cap)
        return WS_E_TOOBIG;
    if (origin && *origin) {
        int m = snprintf(out + n, cap - (unsigned long)n,
                         "Origin: %s\r\n", origin);
        if (m < 0 || (unsigned long)m >= cap - (unsigned long)n)
            return WS_E_TOOBIG;
        n += m;
    }
    if (protocols && *protocols) {
        int m = snprintf(out + n, cap - (unsigned long)n,
                         "Sec-WebSocket-Protocol: %s\r\n", protocols);
        if (m < 0 || (unsigned long)m >= cap - (unsigned long)n)
            return WS_E_TOOBIG;
        n += m;
    }
    if ((unsigned long)n + 2 >= cap)
        return WS_E_TOOBIG;
    out[n++] = '\r';
    out[n++] = '\n';
    out[n] = 0;
    return n;
}

static char *ws_trim(char *s)
{
    char *end;

    while (*s == ' ' || *s == '\t')
        s++;
    end = s + strlen(s);
    while (end > s && (end[-1] == ' ' || end[-1] == '\t' ||
                       end[-1] == '\r' || end[-1] == '\n'))
        *--end = 0;
    return s;
}

static int ws_token_list_has(const char *list, const char *want)
{
    const char *p = list;

    while (p && *p) {
        const char *end = strchr(p, ',');
        const char *a = p, *b;
        unsigned long n;
        if (!end)
            end = p + strlen(p);
        while (a < end && (*a == ' ' || *a == '\t'))
            a++;
        b = end;
        while (b > a && (b[-1] == ' ' || b[-1] == '\t'))
            b--;
        n = (unsigned long)(b - a);
        if (strlen(want) == n && ws_ci_eq_n(a, want, n))
            return 1;
        p = *end ? end + 1 : end;
    }
    return 0;
}

static int ws_protocol_offered(const char *offered, const char *selected)
{
    const char *p = offered;

    if (!offered || !selected || !*selected)
        return 0;
    while (*p) {
        const char *end = strchr(p, ',');
        const char *a = p, *b;
        unsigned long n;
        if (!end)
            end = p + strlen(p);
        while (a < end && (*a == ' ' || *a == '\t'))
            a++;
        b = end;
        while (b > a && (b[-1] == ' ' || b[-1] == '\t'))
            b--;
        n = (unsigned long)(b - a);
        if (strlen(selected) == n && !memcmp(a, selected, n))
            return 1;
        p = *end ? end + 1 : end;
    }
    return 0;
}

int ws_handshake_validate(const char *block, unsigned long len,
                          const char *key, const char *offered,
                          char *selected, unsigned long selected_cap,
                          char *err, unsigned long errsz)
{
    char *copy, *line, *save, *end;
    char expect[29];
    const char *upgrade = 0, *connection = 0, *accept = 0;
    const char *protocol = 0, *extensions = 0;

    if (!block || !key || len < 4 || memcmp(block + len - 4, "\r\n\r\n", 4)) {
        ws_err(err, errsz, "incomplete WebSocket response headers");
        return WS_E_PROTO;
    }
    copy = (char *)malloc(len + 1);
    if (!copy) {
        ws_err(err, errsz, "out of memory validating WebSocket handshake");
        return WS_E_NOMEM;
    }
    memcpy(copy, block, len);
    copy[len] = 0;
    end = strstr(copy, "\r\n\r\n");
    if (end)
        end[2] = 0;
    line = copy;
    save = strstr(line, "\r\n");
    if (!save ||
        (strncmp(line, "HTTP/1.1 101", 12) &&
         strncmp(line, "HTTP/1.0 101", 12))) {
        free(copy);
        ws_err(err, errsz, "WebSocket server did not return 101 Switching Protocols");
        return WS_E_PROTO;
    }
    line = save + 2;
    while (*line && !(line[0] == '\r' && line[1] == '\n')) {
        char *next = strstr(line, "\r\n");
        char *colon, *value;
        if (next)
            *next = 0;
        colon = strchr(line, ':');
        if (colon) {
            *colon = 0;
            value = ws_trim(colon + 1);
            if (ws_ci_eq(ws_trim(line), "Upgrade"))
                upgrade = value;
            else if (ws_ci_eq(ws_trim(line), "Connection"))
                connection = value;
            else if (ws_ci_eq(ws_trim(line), "Sec-WebSocket-Accept"))
                accept = value;
            else if (ws_ci_eq(ws_trim(line), "Sec-WebSocket-Protocol"))
                protocol = value;
            else if (ws_ci_eq(ws_trim(line), "Sec-WebSocket-Extensions"))
                extensions = value;
        }
        if (!next)
            break;
        line = next + 2;
    }
    ws_handshake_accept(key, expect);
    if (!upgrade || !ws_ci_eq(upgrade, "websocket") ||
        !connection || !ws_token_list_has(connection, "upgrade") ||
        !accept || strcmp(accept, expect) ||
        (extensions && *extensions)) {
        free(copy);
        ws_err(err, errsz, "WebSocket server handshake validation failed");
        return WS_E_PROTO;
    }
    if (protocol && *protocol && !ws_protocol_offered(offered, protocol)) {
        free(copy);
        ws_err(err, errsz, "WebSocket server selected an unoffered subprotocol");
        return WS_E_PROTO;
    }
    if (selected && selected_cap) {
        snprintf(selected, selected_cap, "%s",
                 protocol && *protocol ? protocol : "");
    }
    free(copy);
    return WS_OK;
}

/* ---- randomness --------------------------------------------------------- */

static int ws_random_default(void *user, uint8_t *out, unsigned long len)
{
    (void)user;
#if WS_HOST_BUILD && defined(_WIN32)
    {
        unsigned long at = 0;
        while (at < len) {
            unsigned int v = 0;
            unsigned long take = len - at;
            if (rand_s(&v) != 0)
                return -1;
            if (take > sizeof(v))
                take = sizeof(v);
            memcpy(out + at, &v, take);
            at += take;
        }
        return 0;
    }
#elif WS_HOST_BUILD
    {
        FILE *f = fopen("/dev/urandom", "rb");
        int ok = 0;
        if (f) {
            ok = fread(out, 1, len, f) == len;
            fclose(f);
        }
        return ok ? 0 : -1;
    }
#else
    {
        unsigned long at = 0;
        while (at < len) {
            long n = getrandom(out + at, len - at, 0);
            if (n <= 0 || (unsigned long)n > len - at)
                return -1;
            at += (unsigned long)n;
        }
        return 0;
    }
#endif
}

void ws_open_config_default(struct ws_open_config *cfg)
{
    if (!cfg)
        return;
    memset(cfg, 0, sizeof(*cfg));
    cfg->max_message = WS_MESSAGE_MAX_DEFAULT;
    cfg->timeout_ms = 10000;
}

/* ---- OS transports ------------------------------------------------------ */

#if !WS_HOST_BUILD

struct ws_tcp_io {
    int handle;
    int timeout_ms;
};

static int ws_tcp_read(void *ctx, void *buf, int len)
{
    struct ws_tcp_io *io = (struct ws_tcp_io *)ctx;
    long n = syscall(SYS_TCP_RECV, io->handle, (long)buf, (long)len,
                     io->timeout_ms);

    if (n == -2)
        return io->timeout_ms == 0 ? WS_E_WOULDBLOCK : WS_E_TIMEOUT;
    if (n < 0)
        return WS_E_RECV;
    return (int)n;
}

static int ws_tcp_write(void *ctx, const void *buf, int len)
{
    struct ws_tcp_io *io = (struct ws_tcp_io *)ctx;
    long n;

    if (len > 1400)
        len = 1400;
    n = syscall(SYS_TCP_SEND, io->handle, (long)buf, (long)len, 0);
    if (n <= 0)
        return WS_E_SEND;
    return (int)n;
}

static int ws_tcp_set_timeout(void *ctx, int ms)
{
    struct ws_tcp_io *io = (struct ws_tcp_io *)ctx;

    io->timeout_ms = ms > 0 ? ms : 0;
    return 0;
}

static void ws_tcp_close(void *ctx)
{
    struct ws_tcp_io *io = (struct ws_tcp_io *)ctx;

    if (io) {
        if (io->handle >= 0)
            syscall(SYS_TCP_CLOSE, io->handle, 0, 0, 0);
        free(io);
    }
}

struct ws_tls_lower {
    int handle;
    int timeout_ms;
    int nonblock;
    uint8_t rx[WS_TLS_BUF_CAP];
    unsigned long rx_len;
    unsigned long rx_pos;
};

static int ws_tls_low_read(void *ctx, void *buf, int len)
{
    struct ws_tls_lower *lo = (struct ws_tls_lower *)ctx;
    long n;

    if (lo->rx_pos < lo->rx_len) {
        int take = (int)(lo->rx_len - lo->rx_pos);
        if (take > len)
            take = len;
        memcpy(buf, lo->rx + lo->rx_pos, (unsigned long)take);
        lo->rx_pos += (unsigned long)take;
        if (lo->rx_pos == lo->rx_len)
            lo->rx_pos = lo->rx_len = 0;
        return take;
    }
    n = syscall(SYS_TCP_RECV, lo->handle, (long)buf, (long)len,
                lo->nonblock ? 0 : lo->timeout_ms);
    if (n < 0)
        return TLS_E_TIMEOUT;
    return (int)n;
}

static int ws_tls_low_write(void *ctx, const void *buf, int len)
{
    struct ws_tls_lower *lo = (struct ws_tls_lower *)ctx;
    long n;

    if (len > 1400)
        len = 1400;
    n = syscall(SYS_TCP_SEND, lo->handle, (long)buf, (long)len, 0);
    return n <= 0 ? TLS_E_IO : (int)n;
}

static void ws_tls_low_close(void *ctx)
{
    struct ws_tls_lower *lo = (struct ws_tls_lower *)ctx;

    if (lo) {
        if (lo->handle >= 0)
            syscall(SYS_TCP_CLOSE, lo->handle, 0, 0, 0);
        free(lo);
    }
}

static int ws_tls_low_timeout(void *ctx, int ms)
{
    struct ws_tls_lower *lo = (struct ws_tls_lower *)ctx;

    lo->timeout_ms = ms > 0 ? ms : 1;
    return 0;
}

struct ws_tls_io {
    struct tls_conn *tls;
    struct ws_tls_lower *lower;
    int timeout_ms;
};

static int ws_tls_record_ready(struct ws_tls_lower *lo, int *fatal)
{
    const uint8_t *p = lo->rx + lo->rx_pos;
    unsigned long avail = lo->rx_len - lo->rx_pos;
    unsigned long need;

    *fatal = 0;
    if (avail < 5)
        return 0;
    need = 5UL + (((unsigned long)p[3] << 8) | p[4]);
    if (need > WS_TLS_CIPHER_MAX) {
        *fatal = 1;
        return 0;
    }
    return avail >= need;
}

static int ws_tls_drain(struct ws_tls_io *io)
{
    struct ws_tls_lower *lo = io->lower;
    int rounds, fatal = 0;

    for (rounds = 0; rounds < 8; rounds++) {
        long n;

        if (ws_tls_record_ready(lo, &fatal))
            return 1;
        if (fatal)
            return WS_E_TOOBIG;
        if (lo->rx_pos == lo->rx_len)
            lo->rx_pos = lo->rx_len = 0;
        else if (lo->rx_pos && lo->rx_len == sizeof(lo->rx)) {
            memmove(lo->rx, lo->rx + lo->rx_pos, lo->rx_len - lo->rx_pos);
            lo->rx_len -= lo->rx_pos;
            lo->rx_pos = 0;
        }
        if (lo->rx_len == sizeof(lo->rx))
            return WS_E_TOOBIG;
        n = syscall(SYS_TCP_RECV, lo->handle,
                    (long)(lo->rx + lo->rx_len),
                    (long)(sizeof(lo->rx) - lo->rx_len),
                    io->timeout_ms ? io->timeout_ms : 0);
        if (n == -2)
            return io->timeout_ms ? WS_E_TIMEOUT : WS_E_WOULDBLOCK;
        if (n < 0)
            return WS_E_RECV;
        if (n == 0)
            return lo->rx_len != lo->rx_pos ? WS_E_RECV : 0;
        lo->rx_len += (unsigned long)n;
        if (io->timeout_ms == 0)
            break;
    }
    return ws_tls_record_ready(lo, &fatal) ? 1 :
           fatal ? WS_E_TOOBIG :
           io->timeout_ms ? WS_E_TIMEOUT : WS_E_WOULDBLOCK;
}

static int ws_tls_read(void *ctx, void *buf, int len)
{
    struct ws_tls_io *io = (struct ws_tls_io *)ctx;
    int ready, fatal, drained, n;

    ready = ws_tls_record_ready(io->lower, &fatal);
    if (fatal)
        return WS_E_PROTO;
    if (!ready) {
        drained = ws_tls_drain(io);
        if (drained <= 0)
            return drained == 0 ? 0 : drained;
        ready = ws_tls_record_ready(io->lower, &fatal);
        if (fatal)
            return WS_E_PROTO;
        if (!ready)
            return io->timeout_ms ? WS_E_TIMEOUT : WS_E_WOULDBLOCK;
    }
    n = tls_read(io->tls, buf, len);
    if (n >= 0)
        return n;
    if (n == TLS_E_TIMEOUT)
        return io->timeout_ms ? WS_E_TIMEOUT : WS_E_WOULDBLOCK;
    return WS_E_TLS;
}

static int ws_tls_write(void *ctx, const void *buf, int len)
{
    struct ws_tls_io *io = (struct ws_tls_io *)ctx;
    int n = tls_write(io->tls, buf, len);

    return n < 0 ? WS_E_SEND : n;
}

static int ws_tls_set_timeout(void *ctx, int ms)
{
    struct ws_tls_io *io = (struct ws_tls_io *)ctx;

    io->timeout_ms = ms > 0 ? ms : 0;
    io->lower->timeout_ms = io->timeout_ms > 0 ? io->timeout_ms : 1;
    io->lower->nonblock = !io->timeout_ms;
    return 0;
}

static void ws_tls_close_io(void *ctx)
{
    struct ws_tls_io *io = (struct ws_tls_io *)ctx;

    if (io) {
        tls_close(io->tls);
        free(io);
    }
}

static int ws_default_open(void *user, const char *host, int port, int secure,
                           struct ws_transport *out, char *err,
                           unsigned long errsz)
{
    const struct ws_open_config *cfg = (const struct ws_open_config *)user;
    struct net_addr addr;
    int handle;

    if (!host || !out)
        return WS_E_INVAL;
    if (net_resolve(host, NET_AF_ANY, &addr) < 0) {
        ws_err(err, errsz, "WebSocket host did not resolve");
        return WS_E_DNS;
    }
    handle = net_tcp_connect(&addr, port,
                             cfg && cfg->timeout_ms > 0 ? cfg->timeout_ms : 10000);
    if (handle < 0) {
        ws_err(err, errsz, "WebSocket TCP connect failed");
        return WS_E_CONNECT;
    }
    if (!secure) {
        struct ws_tcp_io *io = (struct ws_tcp_io *)calloc(1, sizeof(*io));
        if (!io) {
            syscall(SYS_TCP_CLOSE, handle, 0, 0, 0);
            ws_err(err, errsz, "out of memory opening WebSocket");
            return WS_E_NOMEM;
        }
        io->handle = handle;
        io->timeout_ms = cfg && cfg->timeout_ms > 0 ? cfg->timeout_ms : 10000;
        out->ctx = io;
        out->read = ws_tcp_read;
        out->write = ws_tcp_write;
        out->set_timeout = ws_tcp_set_timeout;
        out->close = ws_tcp_close;
        return WS_OK;
    } else {
        struct ws_tls_lower *lo = (struct ws_tls_lower *)calloc(1, sizeof(*lo));
        struct ws_tls_io *io = (struct ws_tls_io *)calloc(1, sizeof(*io));
        struct tls_transport lower;
        struct tls_options opt;
        struct tls_error terr;

        if (!lo || !io) {
            free(lo);
            free(io);
            syscall(SYS_TCP_CLOSE, handle, 0, 0, 0);
            ws_err(err, errsz, "out of memory opening secure WebSocket");
            return WS_E_NOMEM;
        }
        lo->handle = handle;
        lo->timeout_ms = cfg && cfg->timeout_ms > 0 ? cfg->timeout_ms : 10000;
        memset(&lower, 0, sizeof(lower));
        lower.ctx = lo;
        lower.read = ws_tls_low_read;
        lower.write = ws_tls_low_write;
        lower.close = ws_tls_low_close;
        lower.set_timeout = ws_tls_low_timeout;
        if (cfg && cfg->tls)
            opt = *cfg->tls;
        else
            tls_options_default(&opt);
        opt.alpn = 0;              /* WebSocket has no TLS ALPN token. */
        memset(&terr, 0, sizeof(terr));
        io->tls = tls_client(&lower, host, &opt, &terr);
        if (!io->tls) {
            ws_tls_low_close(lo);
            free(io);
            ws_err(err, errsz, terr.msg[0] ? terr.msg : "secure WebSocket TLS handshake failed");
            return WS_E_TLS;
        }
        io->lower = lo;
        io->timeout_ms = opt.timeout_ms > 0 ? opt.timeout_ms : 10000;
        (void)tls_set_timeout_nonfatal(io->tls, 1);
        out->ctx = io;
        out->read = ws_tls_read;
        out->write = ws_tls_write;
        out->set_timeout = ws_tls_set_timeout;
        out->close = ws_tls_close_io;
        return WS_OK;
    }
}

#else

static int ws_default_open(void *user, const char *host, int port, int secure,
                           struct ws_transport *out, char *err,
                           unsigned long errsz)
{
    (void)user; (void)host; (void)port; (void)secure; (void)out;
    ws_err(err, errsz, "host build has no default WebSocket transport");
    return WS_E_UNSUPPORTED;
}

#endif

/* ---- client state machine ---------------------------------------------- */

struct ws_client {
    struct ws_transport t;
    ws_random_fn random;
    void *random_user;
    char *url;
    char protocol[128];
    unsigned long max_message;
    int state;
    int failed;

    uint8_t rx[WS_RX_WINDOW];
    unsigned long rx_len;
    uint8_t hdr[14];
    unsigned int hdr_have;
    struct ws_frame_info cur;
    int cur_active;
    uint64_t cur_pos;
    uint8_t ctrl[125];
    unsigned int ctrl_len;

    uint8_t *msg;
    unsigned long msg_len;
    unsigned long msg_cap;
    int msg_opcode;
    int msg_open;
    uint8_t utf8_need;
    uint8_t utf8_low;
    uint8_t utf8_high;
    uint8_t utf8_invalid;

    uint8_t *out;
    unsigned long out_len;
    unsigned long out_pos;
    unsigned long out_cap;

    int close_sent;
    int close_received;
};

int ws_state(const struct ws_client *ws)
{
    return ws ? ws->state : WS_STATE_CLOSED;
}

const char *ws_client_url(const struct ws_client *ws)
{
    return ws ? ws->url : "";
}

const char *ws_selected_protocol(const struct ws_client *ws)
{
    return ws ? ws->protocol : "";
}

unsigned long ws_buffered_amount(const struct ws_client *ws)
{
    return ws ? ws->out_len - ws->out_pos : 0;
}

void ws_event_clear(struct ws_event *ev)
{
    if (!ev)
        return;
    free(ev->data);
    ev->data = 0;
    ev->len = 0;
}

static int ws_out_reserve(struct ws_client *ws, unsigned long extra)
{
    unsigned long need = ws->out_len + extra;
    unsigned long cap;
    uint8_t *p;

    if (need < ws->out_len || need > WS_MESSAGE_MAX_DEFAULT + 16384UL)
        return WS_E_TOOBIG;
    if (need <= ws->out_cap)
        return WS_OK;
    cap = ws->out_cap ? ws->out_cap : 1024;
    while (cap < need)
        cap *= 2;
    p = (uint8_t *)malloc(cap);
    if (!p)
        return WS_E_NOMEM;
    if (ws->out_len)
        memcpy(p, ws->out + ws->out_pos, ws->out_len - ws->out_pos);
    ws->out_len -= ws->out_pos;
    ws->out_pos = 0;
    free(ws->out);
    ws->out = p;
    ws->out_cap = cap;
    return WS_OK;
}

static int ws_flush(struct ws_client *ws)
{
    while (ws->out_pos < ws->out_len) {
        int n = ws->t.write(ws->t.ctx, ws->out + ws->out_pos,
                            (int)(ws->out_len - ws->out_pos > 1400
                                  ? 1400 : ws->out_len - ws->out_pos));
        if (n == WS_E_WOULDBLOCK)
            return WS_E_WOULDBLOCK;
        if (n <= 0)
            return WS_E_SEND;
        ws->out_pos += (unsigned long)n;
    }
    ws->out_pos = ws->out_len = 0;
    return WS_OK;
}

static int ws_queue_frame(struct ws_client *ws, int opcode, int fin,
                          const void *payload, uint64_t len)
{
    uint8_t key[4];
    unsigned long frame_len = 0, extra;
    int rc;

    if (len > ~0UL - 14UL)
        return WS_E_TOOBIG;
    extra = (unsigned long)len + 14;
    rc = ws_out_reserve(ws, extra);
    if (rc != WS_OK)
        return rc;
    if (!ws->random)
        ws->random = ws_random_default;
    if (ws->random(ws->random_user, key, sizeof(key)) != 0)
        return WS_E_RECV;
    rc = ws_frame_build(ws->out + ws->out_len, ws->out_cap - ws->out_len,
                        opcode, fin, payload, len, key, &frame_len);
    if (rc != WS_OK)
        return rc;
    ws->out_len += frame_len;
    return WS_OK;
}

int ws_send(struct ws_client *ws, int opcode, const void *data,
            unsigned long len)
{
    if (!ws || (opcode != WS_OP_TEXT && opcode != WS_OP_BINARY) ||
        (len && !data))
        return WS_E_INVAL;
    if (ws->state != WS_STATE_OPEN)
        return WS_E_CLOSED;
    if (len > ws->max_message)
        return WS_E_TOOBIG;
    return ws_queue_frame(ws, opcode, 1, data, len);
}

static int ws_queue_close_payload(struct ws_client *ws, const void *payload,
                                  unsigned long len)
{
    int rc = ws_queue_frame(ws, WS_OP_CLOSE, 1, payload, len);

    if (rc == WS_OK) {
        ws->close_sent = 1;
        if (ws->state == WS_STATE_OPEN)
            ws->state = WS_STATE_CLOSING;
    }
    return rc;
}

int ws_close(struct ws_client *ws, unsigned short code, const char *reason)
{
    uint8_t payload[125];
    unsigned long rlen = 0;

    if (!ws)
        return WS_E_INVAL;
    if (ws->state == WS_STATE_CLOSED)
        return WS_OK;
    if (ws->close_sent)
        return WS_OK;
    if (!reason)
        reason = "";
    rlen = strlen(reason);
    if (rlen > WS_CLOSE_REASON_MAX ||
        (code && !(code == 1000 || (code >= 3000 && code <= 4999))))
        return WS_E_INVAL;
    if (!code) {
        if (rlen)
            return WS_E_INVAL;
        return ws_queue_close_payload(ws, payload, 0);
    }
    payload[0] = (uint8_t)(code >> 8);
    payload[1] = (uint8_t)code;
    if (rlen)
        memcpy(payload + 2, reason, rlen);
    return ws_queue_close_payload(ws, payload, rlen + 2);
}

/* Incremental RFC 3629 validation.  The state deliberately survives frame
 * boundaries because a multibyte scalar may be split across continuation
 * fragments; it is reset only when a new text message begins. */
static int ws_utf8_accept(struct ws_client *ws, const uint8_t *data,
                          unsigned long len)
{
    unsigned long i;

    for (i = 0; i < len; i++) {
        uint8_t b = data[i];
        if (!ws->utf8_need) {
            if (b < 0x80)
                continue;
            if (b >= 0xc2 && b <= 0xdf) {
                ws->utf8_need = 1;
                ws->utf8_low = 0x80;
                ws->utf8_high = 0xbf;
            } else if (b == 0xe0) {
                ws->utf8_need = 2;
                ws->utf8_low = 0xa0;
                ws->utf8_high = 0xbf;
            } else if ((b >= 0xe1 && b <= 0xec) ||
                       (b >= 0xee && b <= 0xef)) {
                ws->utf8_need = 2;
                ws->utf8_low = 0x80;
                ws->utf8_high = 0xbf;
            } else if (b == 0xed) {
                ws->utf8_need = 2;
                ws->utf8_low = 0x80;
                ws->utf8_high = 0x9f;
            } else if (b == 0xf0) {
                ws->utf8_need = 3;
                ws->utf8_low = 0x90;
                ws->utf8_high = 0xbf;
            } else if (b >= 0xf1 && b <= 0xf3) {
                ws->utf8_need = 3;
                ws->utf8_low = 0x80;
                ws->utf8_high = 0xbf;
            } else if (b == 0xf4) {
                ws->utf8_need = 3;
                ws->utf8_low = 0x80;
                ws->utf8_high = 0x8f;
            } else {
                return 0;
            }
        } else {
            if (b < ws->utf8_low || b > ws->utf8_high)
                return 0;
            ws->utf8_need--;
            ws->utf8_low = 0x80;
            ws->utf8_high = 0xbf;
        }
    }
    return 1;
}

static int ws_msg_append(struct ws_client *ws, const uint8_t *data,
                         unsigned long len)
{
    uint8_t *p;
    unsigned long need, cap;

    if (!len)
        return WS_OK;
    if (len > ws->max_message - ws->msg_len)
        return WS_E_TOOBIG;
    need = ws->msg_len + len;
    if (need > ws->msg_cap) {
        cap = ws->msg_cap ? ws->msg_cap : 1024;
        while (cap < need)
            cap *= 2;
        p = (uint8_t *)malloc(cap);
        if (!p)
            return WS_E_NOMEM;
        if (ws->msg_len)
            memcpy(p, ws->msg, ws->msg_len);
        free(ws->msg);
        ws->msg = p;
        ws->msg_cap = cap;
    }
    memcpy(ws->msg + ws->msg_len, data, len);
    ws->msg_len += len;
    return WS_OK;
}

static void ws_close_transport(struct ws_client *ws)
{
    if (ws->t.close && ws->t.ctx) {
        ws->t.close(ws->t.ctx);
        ws->t.ctx = 0;
    }
    ws->state = WS_STATE_CLOSED;
}

static int ws_fail(struct ws_client *ws, int err)
{
    if (ws->state != WS_STATE_CLOSED && !ws->close_sent) {
        unsigned short code = ws->utf8_invalid ? 1007 : 1002;
        uint8_t payload[2] = { (uint8_t)(code >> 8), (uint8_t)code };
        (void)ws_queue_close_payload(ws, payload, sizeof(payload));
        (void)ws_flush(ws);
    }
    ws->failed = err;
    ws_close_transport(ws);
    return err;
}

static int ws_finish_close(struct ws_client *ws, struct ws_event *ev,
                           unsigned short code, const char *reason,
                           unsigned long reason_len, int clean)
{
    memset(ev, 0, sizeof(*ev));
    ev->type = WS_EVENT_CLOSE;
    ev->code = code;
    ev->was_clean = clean;
    if (reason_len > WS_CLOSE_REASON_MAX)
        reason_len = WS_CLOSE_REASON_MAX;
    if (reason_len)
        memcpy(ev->reason, reason, reason_len);
    ev->reason[reason_len] = 0;
    (void)ws_flush(ws);
    ws_close_transport(ws);
    return 1;
}

static int ws_frame_begin(struct ws_client *ws)
{
    const struct ws_frame_info *f = &ws->cur;

    if (f->masked)
        return WS_E_PROTO;
    if (f->opcode >= 8)
        return WS_OK;
    if (f->opcode == WS_OP_CONTINUATION) {
        if (!ws->msg_open)
            return WS_E_PROTO;
    } else {
        if (ws->msg_open)
            return WS_E_PROTO;
        ws->msg_open = 1;
        ws->msg_opcode = f->opcode;
        ws->msg_len = 0;
        ws->utf8_need = 0;
        ws->utf8_low = 0x80;
        ws->utf8_high = 0xbf;
    }
    if (f->payload_len > (uint64_t)ws->max_message - ws->msg_len)
        return WS_E_TOOBIG;
    return WS_OK;
}

static int ws_finish_frame(struct ws_client *ws, struct ws_event *ev,
                           int *has_event)
{
    struct ws_frame_info *f = &ws->cur;
    int rc = WS_OK;

    if (f->opcode == WS_OP_PING) {
        rc = ws_queue_frame(ws, WS_OP_PONG, 1, ws->ctrl, ws->ctrl_len);
        if (rc == WS_OK)
            (void)ws_flush(ws);
    } else if (f->opcode == WS_OP_PONG) {
        /* liveness is implicit in any correctly framed traffic */
    } else if (f->opcode == WS_OP_CLOSE) {
        unsigned short code = 1005;
        const char *reason = "";
        unsigned long rlen = 0;
        int valid = 1;

        if (ws->ctrl_len == 1)
            valid = 0;
        else if (ws->ctrl_len >= 2) {
            code = (unsigned short)((ws->ctrl[0] << 8) | ws->ctrl[1]);
            reason = (const char *)ws->ctrl + 2;
            rlen = ws->ctrl_len - 2;
            if (code < 1000 || code == 1004 || code == 1005 ||
                code == 1006 || code == 1015 || code >= 5000)
                valid = 0;
        }
        if (!valid)
            return WS_E_PROTO;
        ws->close_received = 1;
        if (!ws->close_sent)
            (void)ws_queue_close_payload(ws, ws->ctrl, ws->ctrl_len);
        *has_event = ws_finish_close(ws, ev, code, reason, rlen, 1);
        return WS_OK;
    } else if (f->fin) {
        if (ws->msg_opcode == WS_OP_TEXT && ws->utf8_need) {
            ws->utf8_invalid = 1;
            return WS_E_PROTO;
        }
        memset(ev, 0, sizeof(*ev));
        ev->type = WS_EVENT_MESSAGE;
        ev->opcode = ws->msg_opcode;
        ev->data = ws->msg;
        ev->len = ws->msg_len;
        ws->msg = 0;
        ws->msg_len = ws->msg_cap = 0;
        ws->msg_open = 0;
        *has_event = 1;
    }
    return rc;
}

static int ws_consume(struct ws_client *ws, const uint8_t *data,
                      unsigned long len, unsigned long *used,
                      struct ws_event *ev, int *has_event)
{
    unsigned long pos = 0;

    *has_event = 0;
    while (pos < len && !*has_event) {
        if (!ws->cur_active) {
            unsigned int want = sizeof(ws->hdr);
            unsigned int take;
            int rc;

            if (ws->hdr_have < 2)
                want = 2 - ws->hdr_have;
            else {
                unsigned int need = 2;
                unsigned int len7 = ws->hdr[1] & 0x7f;
                if (len7 == 126)
                    need += 2;
                else if (len7 == 127)
                    need += 8;
                if (ws->hdr[1] & 0x80)
                    need += 4;
                want = need - ws->hdr_have;
            }
            take = (unsigned int)(len - pos);
            if (take > want)
                take = want;
            memcpy(ws->hdr + ws->hdr_have, data + pos, take);
            ws->hdr_have += take;
            pos += take;
            rc = ws_frame_parse_header(ws->hdr, ws->hdr_have, &ws->cur);
            if (rc == WS_E_WOULDBLOCK)
                continue;
            if (rc != WS_OK)
                return WS_E_PROTO;
            if (ws->hdr_have < ws->cur.header_len)
                continue;
            ws->cur_active = 1;
            ws->cur_pos = 0;
            ws->ctrl_len = 0;
            ws->hdr_have = 0;
            rc = ws_frame_begin(ws);
            if (rc != WS_OK)
                return rc;
        }
        if (ws->cur_active) {
            uint64_t left64 = ws->cur.payload_len - ws->cur_pos;
            unsigned long left = left64 > ~0UL ? ~0UL : (unsigned long)left64;
            unsigned long take = len - pos;
            int rc;

            if (take > left)
                take = left;
            if (ws->cur.opcode >= 8) {
                if (take) {
                    if (ws->ctrl_len + take > sizeof(ws->ctrl))
                        return WS_E_PROTO;
                    memcpy(ws->ctrl + ws->ctrl_len, data + pos, take);
                    ws->ctrl_len += (unsigned int)take;
                }
            } else if (take) {
                if (ws->msg_opcode == WS_OP_TEXT &&
                    !ws_utf8_accept(ws, data + pos, take)) {
                    ws->utf8_invalid = 1;
                    return WS_E_PROTO;
                }
                rc = ws_msg_append(ws, data + pos, take);
                if (rc != WS_OK)
                    return rc;
            }
            pos += take;
            ws->cur_pos += take;
            if (ws->cur_pos == ws->cur.payload_len) {
                rc = ws_finish_frame(ws, ev, has_event);
                ws->cur_active = 0;
                if (rc != WS_OK)
                    return rc;
            }
        }
    }
    *used = pos;
    return WS_OK;
}

int ws_poll(struct ws_client *ws, struct ws_event *ev)
{
    int rounds, rc;

    if (!ws || !ev)
        return WS_E_INVAL;
    memset(ev, 0, sizeof(*ev));
    if (ws->state == WS_STATE_CLOSED)
        return WS_E_CLOSED;
    rc = ws_flush(ws);
    if (rc != WS_OK && rc != WS_E_WOULDBLOCK)
        return ws_fail(ws, rc);
    for (rounds = 0; rounds < 8; rounds++) {
        unsigned long used = 0;
        int has_event = 0;
        int n;

        if (!ws->rx_len) {
            n = ws->t.read(ws->t.ctx, ws->rx, (int)sizeof(ws->rx));
            if (n == WS_E_WOULDBLOCK || n == WS_E_TIMEOUT)
                return 0;
            if (n == 0) {
                /* EOF without a peer Close frame is abnormal even if we
                 * already sent ours: the RFC 6455 closing handshake did not
                 * complete. */
                ws->state = WS_STATE_CLOSED;
                return ws_finish_close(ws, ev, 1006, "", 0, 0);
            }
            if (n < 0)
                return ws_fail(ws, WS_E_RECV);
            ws->rx_len = (unsigned long)n;
        }
        rc = ws_consume(ws, ws->rx, ws->rx_len, &used, ev, &has_event);
        if (used < ws->rx_len)
            memmove(ws->rx, ws->rx + used, ws->rx_len - used);
        ws->rx_len -= used;
        if (rc != WS_OK)
            return ws_fail(ws, rc);
        if (has_event)
            return 1;
        if (!used)
            return 0;
    }
    return 0;
}

int ws_poll_wait(struct ws_client *ws, struct ws_event *ev, int timeout_ms)
{
    int rc = ws_poll(ws, ev);

    if (rc == 0 && timeout_ms > 0 && ws && ws->state != WS_STATE_CLOSED &&
        ws->t.set_timeout && ws->t.ctx) {
        ws->t.set_timeout(ws->t.ctx, timeout_ms);
        rc = ws_poll(ws, ev);
        if (ws->t.set_timeout && ws->t.ctx)
            ws->t.set_timeout(ws->t.ctx, 0);
    }
    return rc;
}

void ws_client_free(struct ws_client *ws)
{
    if (!ws)
        return;
    ws_close_transport(ws);
    free(ws->msg);
    free(ws->out);
    free(ws->url);
    free(ws);
}

static int ws_write_all(struct ws_transport *t, const void *data,
                        unsigned long len)
{
    const uint8_t *p = (const uint8_t *)data;
    unsigned long done = 0;
    int stalls = 0;

    while (done < len) {
        int n = t->write(t->ctx, p + done,
                         (int)(len - done > 1400 ? 1400 : len - done));
        if (n == WS_E_WOULDBLOCK) {
            if (++stalls > 10000)
                return WS_E_TIMEOUT;
            continue;
        }
        if (n <= 0)
            return WS_E_SEND;
        done += (unsigned long)n;
    }
    return WS_OK;
}

struct ws_client *ws_connect(const char *url, const char *protocols,
                             const struct ws_open_config *cfg,
                             char *err, unsigned long errsz)
{
    struct ws_open_config local;
    struct ws_client *ws = 0;
    struct url u;
    char target[URL_PATH_MAX + URL_QUERY_MAX + 2];
    char hosthdr[URL_HOST_MAX + 40];
    char key[25];
    uint8_t key_raw[16];
    char *request = 0;
    char *response = 0;
    int rc, reqlen;
    unsigned long response_len = 0, header_end = 0;
    int secure;

    if (err && errsz)
        err[0] = 0;
    if (!url || url_parse(url, &u) != URL_OK || !u.has_scheme ||
        !u.has_authority || !u.host[0] ||
        !(ws_ci_eq(u.scheme, "ws") || ws_ci_eq(u.scheme, "wss")) ||
        u.has_fragment) {
        ws_err(err, errsz, "invalid WebSocket URL");
        return 0;
    }
    secure = ws_ci_eq(u.scheme, "wss");
    if (cfg)
        local = *cfg;
    else
        ws_open_config_default(&local);
    if (!local.max_message)
        local.max_message = WS_MESSAGE_MAX_DEFAULT;
    if (!local.timeout_ms)
        local.timeout_ms = 10000;
    if (!local.open)
        local.open = ws_default_open;
    if (!local.random)
        local.random = ws_random_default;
    if (!local.user)
        local.user = &local;

    ws = (struct ws_client *)calloc(1, sizeof(*ws));
    request = (char *)malloc(4096);
    response = (char *)malloc(WS_HANDSHAKE_MAX + 1);
    if (!ws || !request || !response)
        goto nomem;
    ws->url = ws_dup(url);
    if (!ws->url)
        goto nomem;
    ws->max_message = local.max_message;
    ws->random = local.random;
    ws->random_user = local.random_user;
    ws->state = WS_STATE_OPEN;
    if (url_request_target(&u, target, sizeof(target)) != URL_OK ||
        url_host_header(&u, hosthdr, sizeof(hosthdr)) != URL_OK) {
        ws_err(err, errsz, "invalid WebSocket URL");
        goto fail;
    }
    if (local.random(local.random_user, key_raw, sizeof(key_raw)) != 0 ||
        !ws_b64_encode(key_raw, sizeof(key_raw), key, sizeof(key))) {
        ws_err(err, errsz, "WebSocket randomness is unavailable");
        goto fail;
    }
    reqlen = ws_handshake_build(request, 4096, target, hosthdr, key,
                                protocols, local.origin);
    if (reqlen < 0) {
        ws_err(err, errsz, "WebSocket handshake request is too large");
        goto fail;
    }
    rc = local.open(local.user, u.host, url_effective_port(&u), secure,
                    &ws->t, err, errsz);
    if (rc != WS_OK)
        goto fail;
    if (ws->t.set_timeout)
        ws->t.set_timeout(ws->t.ctx, local.timeout_ms);
    if (ws_write_all(&ws->t, request, (unsigned long)reqlen) != WS_OK) {
        ws_err(err, errsz, "could not send WebSocket handshake");
        goto fail;
    }
    for (;;) {
        int n;
        unsigned long i;
        if (response_len == WS_HANDSHAKE_MAX) {
            ws_err(err, errsz, "WebSocket handshake response is too large");
            goto fail;
        }
        n = ws->t.read(ws->t.ctx, response + response_len,
                       (int)(WS_HANDSHAKE_MAX - response_len));
        if (n == WS_E_WOULDBLOCK || n == WS_E_TIMEOUT) {
            ws_err(err, errsz, "WebSocket handshake timed out");
            goto fail;
        }
        if (n <= 0) {
            ws_err(err, errsz, "WebSocket connection closed during handshake");
            goto fail;
        }
        response_len += (unsigned long)n;
        response[response_len] = 0;
        for (i = 0; i + 3 < response_len; i++)
            if (!memcmp(response + i, "\r\n\r\n", 4)) {
                header_end = i + 4;
                break;
            }
        if (header_end)
            break;
    }
    rc = ws_handshake_validate(response, header_end, key, protocols,
                               ws->protocol, sizeof(ws->protocol),
                               err, errsz);
    if (rc != WS_OK)
        goto fail;
    if (response_len - header_end > sizeof(ws->rx)) {
        ws_err(err, errsz, "WebSocket server sent too much data after handshake");
        goto fail;
    }
    if (response_len > header_end) {
        memcpy(ws->rx, response + header_end, response_len - header_end);
        ws->rx_len = response_len - header_end;
    }
    if (ws->t.set_timeout)
        ws->t.set_timeout(ws->t.ctx, 0);
    free(request);
    free(response);
    return ws;

nomem:
    ws_err(err, errsz, "out of memory opening WebSocket");
fail:
    if (ws && ws->t.close && ws->t.ctx)
        ws->t.close(ws->t.ctx);
    if (ws) {
        ws->t.ctx = 0;
        ws_client_free(ws);
    }
    free(request);
    free(response);
    return 0;
}

const char *ws_error_text(int err)
{
    switch (err) {
    case WS_OK: return "ok";
    case WS_E_INVAL: return "invalid argument";
    case WS_E_NOMEM: return "out of memory";
    case WS_E_DNS: return "host did not resolve";
    case WS_E_CONNECT: return "connect failed";
    case WS_E_SEND: return "send failed";
    case WS_E_RECV: return "receive failed";
    case WS_E_PROTO: return "WebSocket protocol error";
    case WS_E_TOOBIG: return "WebSocket input is too large";
    case WS_E_TIMEOUT: return "operation timed out";
    case WS_E_WOULDBLOCK: return "operation would block";
    case WS_E_CLOSED: return "WebSocket is closed";
    case WS_E_TLS: return "TLS error";
    case WS_E_UNSUPPORTED: return "operation unsupported";
    default: return "unknown WebSocket error";
    }
}
