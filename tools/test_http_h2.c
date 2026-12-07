/* Host tests for libweb's HTTP/2 multiplexing and HTTP/1.1 fallback.
 *
 * The transport factory is an in-memory wire fixture.  It is deliberately
 * frame-oriented rather than a fake socket server: the multiplexing test can
 * therefore prove that both request HEADERS were written before the first
 * response byte was read, and the retry test can inspect the exact protocol
 * spoken on the replacement connection.
 */

#include "http.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MC_MAX_CONN 4
#define MC_IN_CAP 16384
#define MC_OUT_CAP 65536

struct mock_conn {
    int used;
    unsigned long pos;
    unsigned long out_len;
    unsigned long first_read_outlen;
    int reads;
    int writes;
    unsigned char out[MC_OUT_CAP];
};

struct mock_script {
    int opens;
    int alpn_h2[MC_MAX_CONN];
    unsigned long read_cap[MC_MAX_CONN];
    unsigned long in_len[MC_MAX_CONN];
    unsigned char in[MC_MAX_CONN][MC_IN_CAP];
    struct mock_conn conn[MC_MAX_CONN];
};

static char g_alpn[32];
static char g_forced_alpn[32];
static int g_force_calls;

/* The no_std host staticlib uses the same tiny embedder abort hook as the
 * target build.  It is not expected to be reached by these tests. */
void kestrel_h2_abort(void)
{
    abort();
}

const char *tls_last_transport_alpn(void)
{
    return g_alpn;
}

void tls_transport_force_next_alpn(const char *alpn)
{
    snprintf(g_forced_alpn, sizeof(g_forced_alpn), "%s", alpn ? alpn : "");
    g_force_calls++;
}

static void die(const char *msg)
{
    fprintf(stderr, "FAIL: %s\n", msg);
    exit(1);
}

static void check(int cond, const char *msg)
{
    if (!cond)
        die(msg);
}

static void mc_put(struct mock_script *s, int idx, const void *data,
                   unsigned long len)
{
    if (s->in_len[idx] + len > MC_IN_CAP)
        die("mock input overflow");
    memcpy(s->in[idx] + s->in_len[idx], data, len);
    s->in_len[idx] += len;
}

static void mc_frame(struct mock_script *s, int idx, unsigned char type,
                     unsigned char flags, unsigned long sid,
                     const void *payload, unsigned long len)
{
    unsigned char h[9];

    h[0] = (unsigned char)(len >> 16);
    h[1] = (unsigned char)(len >> 8);
    h[2] = (unsigned char)len;
    h[3] = type;
    h[4] = flags;
    h[5] = (unsigned char)(sid >> 24);
    h[6] = (unsigned char)(sid >> 16);
    h[7] = (unsigned char)(sid >> 8);
    h[8] = (unsigned char)sid;
    mc_put(s, idx, h, sizeof(h));
    if (len)
        mc_put(s, idx, payload, len);
}

static void mc_settings(struct mock_script *s, int idx)
{
    mc_frame(s, idx, 4, 0, 0, 0, 0);
}

static void mc_headers_200(struct mock_script *s, int idx, unsigned long sid,
                           int end_stream)
{
    /* HPACK static-table index 8 is :status: 200. */
    static const unsigned char status200[] = { 0x88 };
    mc_frame(s, idx, 1, 0x04 | (end_stream ? 0x01 : 0), sid,
             status200, sizeof(status200));
}

static void mc_data(struct mock_script *s, int idx, unsigned long sid,
                    const char *body, int end_stream)
{
    mc_frame(s, idx, 0, end_stream ? 0x01 : 0, sid,
             body, (unsigned long)strlen(body));
}

static void mc_rst_cancel(struct mock_script *s, int idx, unsigned long sid)
{
    unsigned char code[4] = { 0, 0, 0, 8 };   /* CANCEL */
    mc_frame(s, idx, 3, 0, sid, code, sizeof(code));
}

static int mc_read(void *ctx, void *buf, int len)
{
    struct mock_conn *m = ctx;
    struct mock_script *s;
    int idx = -1;
    unsigned long n;
    int i;

    /* Recover the owning script by scanning the small fixture table.  The
     * pointer itself is stored just after the connection in the fixture's
     * owner list, so this scan is simple and deterministic. */
    extern struct mock_script *g_active_script;
    s = g_active_script;
    for (i = 0; i < MC_MAX_CONN; i++)
        if (&s->conn[i] == m)
            idx = i;
    if (idx < 0)
        return HTTP_E_PROTO;
    m->reads++;
    if (m->first_read_outlen == 0)
        m->first_read_outlen = m->out_len;
    if (m->pos >= s->in_len[idx])
        return 0;
    n = s->in_len[idx] - m->pos;
    if (n > (unsigned long)len)
        n = (unsigned long)len;
    if (s->read_cap[idx] && n > s->read_cap[idx])
        n = s->read_cap[idx];
    memcpy(buf, s->in[idx] + m->pos, n);
    m->pos += n;
    return (int)n;
}

struct mock_script *g_active_script;

static int mc_write(void *ctx, const void *buf, int len)
{
    struct mock_conn *m = ctx;

    if (m->out_len + (unsigned long)len > MC_OUT_CAP)
        return HTTP_E_TOOBIG;
    memcpy(m->out + m->out_len, buf, len);
    m->out_len += (unsigned long)len;
    m->writes++;
    return len;
}

static void mc_close(void *ctx)
{
    (void)ctx;
}

static int mc_set_timeout(void *ctx, int ms)
{
    (void)ctx;
    (void)ms;
    return 0;
}

static int mc_factory(const char *host, int port, int timeout_ms,
                      void *user, struct http_transport *out)
{
    struct mock_script *s = user;
    int idx;
    struct mock_conn *m;

    (void)host;
    (void)port;
    (void)timeout_ms;
    if (!s || s->opens >= MC_MAX_CONN)
        return HTTP_E_CONNECT;
    idx = s->opens++;
    m = &s->conn[idx];
    memset(m, 0, sizeof(*m));
    m->used = 1;
    if (g_forced_alpn[0]) {
        snprintf(g_alpn, sizeof(g_alpn), "%s", g_forced_alpn);
        g_forced_alpn[0] = '\0';
    } else {
        snprintf(g_alpn, sizeof(g_alpn), "%s",
                 s->alpn_h2[idx] ? "h2" : "http/1.1");
    }
    memset(out, 0, sizeof(*out));
    out->ctx = m;
    out->read = mc_read;
    out->write = mc_write;
    out->close = mc_close;
    out->set_timeout = mc_set_timeout;
    return HTTP_OK;
}

static int header_stream_mask(const struct mock_conn *m, unsigned long upto)
{
    static const unsigned char preface[24] = {
        'P','R','I',' ','*',' ','H','T','T','P','/','2','.','0',
        '\r','\n','\r','\n','S','M','\r','\n','\r','\n'
    };
    unsigned long pos = 24;
    int mask = 0;

    if (upto > m->out_len)
        upto = m->out_len;
    if (upto < 24 || memcmp(m->out, preface, 24) != 0)
        return -1;
    while (pos + 9 <= upto) {
        unsigned long len = ((unsigned long)m->out[pos] << 16) |
                            ((unsigned long)m->out[pos + 1] << 8) |
                            m->out[pos + 2];
        unsigned char type = m->out[pos + 3];
        unsigned long sid = ((unsigned long)m->out[pos + 5] << 24) |
                            ((unsigned long)m->out[pos + 6] << 16) |
                            ((unsigned long)m->out[pos + 7] << 8) |
                            m->out[pos + 8];
        if (pos + 9 + len > upto)
            break;
        if (type == 1 && sid < 31)
            mask |= 1 << sid;
        pos += 9 + len;
    }
    return mask;
}

static int frame_type_stream_mask(const struct mock_conn *m,
                                  unsigned char wanted_type)
{
    unsigned long pos = 24;
    int mask = 0;

    while (pos + 9 <= m->out_len) {
        unsigned long len = ((unsigned long)m->out[pos] << 16) |
                            ((unsigned long)m->out[pos + 1] << 8) |
                            m->out[pos + 2];
        unsigned char type = m->out[pos + 3];
        unsigned long sid = ((unsigned long)m->out[pos + 5] << 24) |
                            ((unsigned long)m->out[pos + 6] << 16) |
                            ((unsigned long)m->out[pos + 7] << 8) |
                            m->out[pos + 8];
        if (pos + 9 + len > m->out_len)
            break;
        if (type == wanted_type && sid < 31)
            mask |= 1 << sid;
        pos += 9 + len;
    }
    return mask;
}

static void test_multiplex(void)
{
    static const char *paths[4] = { "alpha", "beta", "gamma", "delta" };
    struct mock_script s;
    struct http_client *c;
    struct http_request req[4];
    struct http_response res[4];
    int err[4];
    struct http_stats st;
    int rc, mask, i;

    memset(&s, 0, sizeof(s));
    memset(&req, 0, sizeof(req));
    memset(res, 0, sizeof(res));
    memset(err, 0, sizeof(err));
    g_active_script = &s;
    g_alpn[0] = g_forced_alpn[0] = '\0';
    g_force_calls = 0;
    s.alpn_h2[0] = 1;

    mc_settings(&s, 0);
    mc_headers_200(&s, 0, 1, 0);
    mc_headers_200(&s, 0, 3, 0);
    mc_headers_200(&s, 0, 5, 0);
    mc_headers_200(&s, 0, 7, 0);
    mc_data(&s, 0, 1, "alp", 0);
    mc_data(&s, 0, 3, "bet", 0);
    mc_data(&s, 0, 5, "gam", 0);
    mc_data(&s, 0, 7, "del", 0);
    mc_data(&s, 0, 1, "ha", 1);
    mc_data(&s, 0, 3, "a", 1);
    mc_data(&s, 0, 5, "ma", 1);
    mc_data(&s, 0, 7, "ta", 1);

    check(http_register_scheme("https", mc_factory, &s) == HTTP_OK,
          "register multiplex factory");
    c = http_client_new();
    check(c != 0, "client allocation");

    for (i = 0; i < 4; i++) {
        static char urls[4][64];
        snprintf(urls[i], sizeof(urls[i]), "https://fixture.test/%s", paths[i]);
        req[i].method = "GET";
        req[i].url = urls[i];
        req[i].flags = HTTP_F_NO_CACHE | HTTP_F_NO_REDIRECT;
    }

    rc = http_fetch_many(c, req, res, err, 4);
    if (rc != HTTP_OK)
        fprintf(stderr, "debug: rc=%d err=%d,%d,%d,%d status=%d,%d,%d,%d\n",
                rc, err[0], err[1], err[2], err[3],
                res[0].status, res[1].status, res[2].status, res[3].status);
    check(rc == HTTP_OK, "multiplexed batch return");
    for (i = 0; i < 4; i++) {
        check(err[i] == HTTP_OK, "per-entry success");
        check(res[i].status == 200, "h2 statuses");
        check(res[i].body && strcmp(res[i].body, paths[i]) == 0,
              "per-stream body reassembly");
    }
    check(s.opens == 1, "multiplexing used one connection");
    mask = header_stream_mask(&s.conn[0], s.conn[0].first_read_outlen);
    check((mask & (1 << 1)) && (mask & (1 << 3)) &&
          (mask & (1 << 5)) && (mask & (1 << 7)),
          "four request HEADERS preceded first response read");
    mask = frame_type_stream_mask(&s.conn[0], 8);   /* WINDOW_UPDATE */
    check(mask & 1, "consumed DATA returned connection flow-control credit");
    http_client_stats(c, &st);
    check(st.requests == 4 && st.connections == 1, "h2 batch statistics");

    for (i = 0; i < 4; i++)
        http_response_free(&res[i]);
    http_client_free(c);
    printf("ok: four h2 streams interleaved on one connection\n");
}
static void test_batch_h1_fallback(void)
{
    static const char h1a[] =
        "HTTP/1.1 200 OK\r\n"
        "Content-Length: 2\r\n"
        "Connection: keep-alive\r\n"
        "\r\n"
        "AA";
    static const char h1b[] =
        "HTTP/1.1 200 OK\r\n"
        "Content-Length: 2\r\n"
        "Connection: close\r\n"
        "\r\n"
        "BB";
    struct mock_script s;
    struct http_client *c;
    struct http_request req[2];
    struct http_response res[2];
    int err[2];
    struct http_stats st;
    int rc;

    memset(&s, 0, sizeof(s));
    memset(&req, 0, sizeof(req));
    memset(res, 0, sizeof(res));
    memset(err, 0, sizeof(err));
    g_active_script = &s;
    g_alpn[0] = g_forced_alpn[0] = '\0';
    g_force_calls = 0;
    s.alpn_h2[0] = 0;
    mc_put(&s, 0, h1a, (unsigned long)strlen(h1a));
    s.read_cap[0] = s.in_len[0];
    mc_put(&s, 0, h1b, (unsigned long)strlen(h1b));

    check(http_register_scheme("https", mc_factory, &s) == HTTP_OK,
          "register h1 fallback factory");
    c = http_client_new();
    check(c != 0, "h1 fallback client allocation");
    req[0].method = "GET";
    req[0].url = "https://fixture.test/a";
    req[0].flags = HTTP_F_NO_CACHE | HTTP_F_NO_REDIRECT;
    req[1].method = "GET";
    req[1].url = "https://fixture.test/b";
    req[1].flags = HTTP_F_NO_CACHE | HTTP_F_NO_REDIRECT;
    rc = http_fetch_many(c, req, res, err, 2);
    check(rc == HTTP_OK && err[0] == HTTP_OK && err[1] == HTTP_OK,
          "batch fell back to HTTP/1.1 successfully");
    check(res[0].body && strcmp(res[0].body, "AA") == 0 &&
          res[1].body && strcmp(res[1].body, "BB") == 0,
          "HTTP/1.1 fallback bodies");
    check(s.opens == 1, "HTTP/1.1 fallback reused its pooled connection");
    http_client_stats(c, &st);
    check(st.requests == 2 && st.connections == 1,
          "HTTP/1.1 fallback statistics");
    http_response_free(&res[0]);
    http_response_free(&res[1]);
    http_client_free(c);
    printf("ok: batch fallback preserved HTTP/1.1 keep-alive\n");
}

static void test_h1_retry(void)
{
    static const char h1[] =
        "HTTP/1.1 200 OK\r\n"
        "Content-Length: 8\r\n"
        "Connection: close\r\n"
        "\r\n"
        "fallback";
    struct mock_script s;
    struct http_client *c;
    struct http_request req;
    struct http_response res;
    struct http_stats st;
    int rc;

    memset(&s, 0, sizeof(s));
    memset(&req, 0, sizeof(req));
    memset(&res, 0, sizeof(res));
    g_active_script = &s;
    g_alpn[0] = g_forced_alpn[0] = '\0';
    g_force_calls = 0;
    s.alpn_h2[0] = 1;
    s.alpn_h2[1] = 0;

    mc_settings(&s, 0);
    mc_headers_200(&s, 0, 1, 0);
    mc_data(&s, 0, 1, "part", 0);
    s.read_cap[0] = s.in_len[0];   /* deliver the partial body before RST */
    mc_rst_cancel(&s, 0, 1);
    mc_put(&s, 1, h1, (unsigned long)strlen(h1));

    check(http_register_scheme("https", mc_factory, &s) == HTTP_OK,
          "register retry factory");
    c = http_client_new();
    check(c != 0, "retry client allocation");
    req.method = "GET";
    req.url = "https://fixture.test/retry";
    req.flags = HTTP_F_NO_CACHE | HTTP_F_NO_REDIRECT;

    rc = http_fetch(c, &req, &res);
    check(rc == HTTP_OK, "h2 RST recovered over HTTP/1.1");
    check(res.status == 200 && res.body &&
          strcmp(res.body, "fallback") == 0,
          "partial h2 body was discarded before fallback");
    check(s.opens == 2, "bounded fallback opened exactly one replacement");
    check(g_force_calls == 1, "fallback forced HTTP/1.1 ALPN once");
    check(s.conn[1].out_len >= 19 &&
          memcmp(s.conn[1].out, "GET /retry HTTP/1.1", 19) == 0,
          "replacement connection really spoke HTTP/1.1");
    http_client_stats(c, &st);
    check(st.connections == 2, "retry connection statistics");

    http_response_free(&res);
    http_client_free(c);
    printf("ok: h2 RST_STREAM retried once as HTTP/1.1\n");
}

int main(void)
{
    test_multiplex();
    test_batch_h1_fallback();
    test_h1_retry();
    printf("test_http_h2: all tests passed\n");
    return 0;
}
