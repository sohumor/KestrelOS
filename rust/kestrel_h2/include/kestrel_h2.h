#ifndef RUST_KESTREL_H2_INCLUDE_KESTREL_H2_H_
#define RUST_KESTREL_H2_INCLUDE_KESTREL_H2_H_

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define KH2_OK 0
#define KH2_E_INVAL       -1
#define KH2_E_NOMEM       -2
#define KH2_E_PROTOCOL    -3
#define KH2_E_COMPRESSION -4
#define KH2_E_FLOW        -5
#define KH2_E_FRAME_SIZE  -6
#define KH2_E_CAPACITY    -7
#define KH2_E_GOAWAY      -8
#define KH2_E_CLOSED      -9

#define KH2_STREAM_F_HEADERS  0x01U
#define KH2_STREAM_F_COMPLETE 0x02U
#define KH2_STREAM_F_FAILED   0x04U
#define KH2_STREAM_F_RESET    0x08U

struct Kh2Conn;

struct Kh2Header {
  const uint8_t* name;
  size_t name_len;
  const uint8_t* value;
  size_t value_len;
};

/* Create/destroy a client connection.  A new connection already has the
 * HTTP/2 client preface and initial SETTINGS queued in its output buffer. */
struct Kh2Conn* kh2_conn_new(void);
void kh2_conn_free(struct Kh2Conn* conn);

/* Queue one request.  method/scheme/authority/path are NUL-terminated ASCII
 * strings.  `headers` may be NULL when header_count is zero; every slice is
 * copied or encoded before return.  body may be NULL when body_len is zero.
 * On success returns KH2_OK and stores the odd stream id in *stream_out. */
int32_t kh2_conn_start_request(struct Kh2Conn* conn,
                               const char* method,
                               const char* scheme,
                               const char* authority,
                               const char* path,
                               const struct Kh2Header* headers,
                               size_t header_count,
                               const uint8_t* body,
                               size_t body_len,
                               uint32_t* stream_out,
                               char* err_buf,
                               size_t err_cap);

/* Feed bytes read from the transport.  Returns KH2_OK or a negative KH2_E_*;
 * incomplete frames stay in the connection's bounded reassembly buffer. */
int32_t kh2_conn_input(struct Kh2Conn* conn, const uint8_t* data, size_t len,
                       char* err_buf, size_t err_cap);

/* Drain bytes that must be written to the transport.  Returns the byte count
 * (possibly zero) or a negative KH2_E_*. */
int32_t kh2_conn_output(struct Kh2Conn* conn, uint8_t* out, size_t cap);
int32_t kh2_conn_output_pending(struct Kh2Conn* conn);

/* Connection state.  can_reuse is false after GOAWAY or a connection error. */
int32_t kh2_conn_can_reuse(const struct Kh2Conn* conn);
int32_t kh2_conn_fatal(const struct Kh2Conn* conn);
void kh2_conn_error(const struct Kh2Conn* conn, char* err_buf, size_t err_cap);

/* Per-stream state.  flags are KH2_STREAM_F_* bits. */
uint32_t kh2_conn_stream_flags(const struct Kh2Conn* conn, uint32_t stream_id);
int32_t kh2_conn_stream_status(const struct Kh2Conn* conn, uint32_t stream_id);
uint32_t kh2_conn_stream_error_code(const struct Kh2Conn* conn,
                                    uint32_t stream_id);
void kh2_conn_stream_error(const struct Kh2Conn* conn, uint32_t stream_id,
                           char* err_buf, size_t err_cap);

/* Response headers are serialized as unfolded "Name: value\n" lines, with
 * pseudo-headers removed.  The length is bounded by the crate (16 KiB). */
int32_t kh2_conn_stream_headers_len(const struct Kh2Conn* conn,
                                    uint32_t stream_id);
int32_t kh2_conn_stream_headers_copy(const struct Kh2Conn* conn,
                                     uint32_t stream_id, uint8_t* out,
                                     size_t cap);

/* Consume response body bytes.  Consumption is what generates the matching
 * connection and stream WINDOW_UPDATE frames. */
int32_t kh2_conn_stream_body_read(struct Kh2Conn* conn, uint32_t stream_id,
                                  uint8_t* out, size_t cap);

/* Release state after the response or terminal error has been consumed. */
void kh2_conn_stream_release(struct Kh2Conn* conn, uint32_t stream_id);

#ifdef __cplusplus
}
#endif

#endif  /* RUST_KESTREL_H2_INCLUDE_KESTREL_H2_H_ */
