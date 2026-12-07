#pragma once

/* KestrelOS libweb: RFC 6455 WebSocket client.
 *
 * The file is split into a pure, allocation-free wire codec (frame header
 * parsing/building, masking, the opening-handshake accept proof) and a
 * bounded client state machine.  The state machine owns no sockets itself:
 * byte I/O goes through struct ws_transport, so host tests can feed it a
 * mock stream while the browser uses the Kestrel TCP/TLS implementation in
 * ws.c.  Text payload bytes are passed through as UTF-8 without validation;
 * binary payloads are surfaced byte-for-byte.
 *
 * Bounds: one reassembled message is capped at 1 MiB by default, opening
 * response headers at 8 KiB, close reasons at 123 bytes, and the streaming
 * receive window at 8 KiB.  Large frames do not need to fit in that window;
 * payload bytes are streamed directly into the bounded reassembly buffer.
 */

#include <stdint.h>

struct tls_options;

#define WS_OK            0
#define WS_E_INVAL      -1
#define WS_E_NOMEM      -2
#define WS_E_DNS        -3
#define WS_E_CONNECT    -4
#define WS_E_SEND       -5
#define WS_E_RECV       -6
#define WS_E_PROTO      -7
#define WS_E_TOOBIG     -8
#define WS_E_TIMEOUT    -9
#define WS_E_WOULDBLOCK -10
#define WS_E_CLOSED     -11
#define WS_E_TLS        -12
#define WS_E_UNSUPPORTED -13

#define WS_OP_CONTINUATION 0x0
#define WS_OP_TEXT         0x1
#define WS_OP_BINARY       0x2
#define WS_OP_CLOSE        0x8
#define WS_OP_PING         0x9
#define WS_OP_PONG         0xa

#define WS_STATE_OPEN     1
#define WS_STATE_CLOSING  2
#define WS_STATE_CLOSED   3

#define WS_MESSAGE_MAX_DEFAULT (1024UL * 1024UL)
#define WS_HANDSHAKE_MAX       8192UL
#define WS_CLOSE_REASON_MAX    123UL
#define WS_RX_WINDOW           8192UL

/* ---- pure frame codec ------------------------------------------------- */

struct ws_frame_info {
    int fin;
    int opcode;
    int masked;
    uint8_t mask[4];
    uint64_t payload_len;
    unsigned int header_len;
};

/* Parse and validate a frame header. Returns WS_E_WOULDBLOCK when len is
 * too short, WS_E_PROTO for RSV bits, unknown opcodes, fragmented control
 * frames, over-long control payloads, non-minimal lengths, or lengths that
 * cannot be represented on this host. Masking policy is deliberately not
 * decided here; the client state machine requires server frames to be
 * unmasked. */
int ws_frame_parse_header(const uint8_t *buf, unsigned long len,
                          struct ws_frame_info *out);

/* XOR a payload with a four-byte masking key. Safe in place. */
void ws_frame_apply_mask(uint8_t *data, unsigned long len,
                         const uint8_t key[4]);

/* Build one frame. When mask_key is non-NULL the client masking bit is set
 * and payload bytes are masked. Returns WS_OK and *out_len, WS_E_INVAL for
 * an invalid opcode/control shape, or WS_E_TOOBIG when cap is insufficient. */
int ws_frame_build(uint8_t *out, unsigned long cap, int opcode, int fin,
                   const void *payload, uint64_t payload_len,
                   const uint8_t mask_key[4], unsigned long *out_len);

/* ---- opening handshake helpers ---------------------------------------- */

/* out must hold at least 29 bytes including the NUL. */
void ws_handshake_accept(const char *key, char out[29]);

/* Build the client's Upgrade request. `target` and `host_header` must
 * already be correctly serialized (including any non-default port). */
int ws_handshake_build(char *out, unsigned long cap, const char *target,
                       const char *host_header, const char *key,
                       const char *protocols, const char *origin);

/* Validate a complete response header block ending in CRLFCRLF. `offered`
 * is the comma-separated Sec-WebSocket-Protocol value that was offered, or
 * NULL. A selected protocol is copied to selected/selected_cap when those
 * are non-NULL. Returns WS_OK or a negative WS_E* and fills err when given. */
int ws_handshake_validate(const char *block, unsigned long len,
                          const char *key, const char *offered,
                          char *selected, unsigned long selected_cap,
                          char *err, unsigned long errsz);

/* ---- byte transport ----------------------------------------------------
 * read() returns >0 bytes, 0 on EOF, WS_E_WOULDBLOCK when no byte is
 * currently available, or another negative WS_E* error. write() may accept
 * a prefix. set_timeout() is optional and is used while connecting; a
 * timeout of zero means non-blocking operation after the opening handshake. */
struct ws_transport {
    void *ctx;
    int (*read)(void *ctx, void *buf, int len);
    int (*write)(void *ctx, const void *buf, int len);
    int (*set_timeout)(void *ctx, int ms);
    void (*close)(void *ctx);
};

typedef int (*ws_transport_open_fn)(void *user, const char *host, int port,
                                    int secure, struct ws_transport *out,
                                    char *err, unsigned long errsz);
typedef int (*ws_random_fn)(void *user, uint8_t *out, unsigned long len);

struct ws_open_config {
    /* NULL means the process defaults. tls is used only for wss://. */
    ws_transport_open_fn open;
    void *user;
    ws_random_fn random;
    void *random_user;
    const struct tls_options *tls;
    const char *origin;
    unsigned long max_message;  /* 0 = WS_MESSAGE_MAX_DEFAULT */
    int timeout_ms;             /* 0 = 10000 */
};

void ws_open_config_default(struct ws_open_config *cfg);

/* ---- client state machine --------------------------------------------- */

struct ws_client;

/* Connect, send the Upgrade request, and validate the 101 response. The
 * initial DNS/connect/TLS handshake can block up to timeout_ms because the
 * kernel exposes no asynchronous connect; after ws_connect() succeeds all
 * receive polling is non-blocking. Invalid URLs and handshake failures are
 * reported in err. */
struct ws_client *ws_connect(const char *url, const char *protocols,
                             const struct ws_open_config *cfg,
                             char *err, unsigned long errsz);

void ws_client_free(struct ws_client *ws);
int ws_state(const struct ws_client *ws);
const char *ws_client_url(const struct ws_client *ws);
const char *ws_selected_protocol(const struct ws_client *ws);
unsigned long ws_buffered_amount(const struct ws_client *ws);

enum ws_event_type {
    WS_EVENT_MESSAGE = 1,
    WS_EVENT_CLOSE = 2
};

struct ws_event {
    int type;
    int opcode;                 /* WS_OP_TEXT or WS_OP_BINARY for MESSAGE */
    uint8_t *data;              /* owned by caller; NULL for zero length */
    unsigned long len;
    unsigned short code;        /* CLOSE only; 1006 for abnormal EOF */
    char reason[WS_CLOSE_REASON_MAX + 1];
    int was_clean;
};

void ws_event_clear(struct ws_event *ev);

/* Flush pending output and consume currently available input. Returns 1
 * when ev was filled, 0 when no complete event is available, or a negative
 * fatal protocol/transport error. On a negative return the client is closed
 * and the embedder should surface error followed by an unclean close. */
int ws_poll(struct ws_client *ws, struct ws_event *ev);

/* Like ws_poll(), but when no complete event is immediately available and
 * timeout_ms > 0, waits up to timeout_ms for peer data before restoring
 * non-blocking mode. */
int ws_poll_wait(struct ws_client *ws, struct ws_event *ev, int timeout_ms);

/* Queue a text or binary message. Sending while CLOSING/CLOSED returns
 * WS_E_CLOSED. Messages larger than the peer-visible bound are rejected. */
int ws_send(struct ws_client *ws, int opcode, const void *data,
            unsigned long len);

/* Queue a close frame. Code 0 means the idiomatic close() with no status
 * code (the peer observes 1005); otherwise code must be 1000 or in
 * 3000..4999. Reason is limited to 123 bytes so the control frame never
 * exceeds the RFC 6455 limit. */
int ws_close(struct ws_client *ws, unsigned short code, const char *reason);

const char *ws_error_text(int err);
