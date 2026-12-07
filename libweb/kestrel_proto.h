#ifndef LIBWEB_KESTREL_PROTO_H_
#define LIBWEB_KESTREL_PROTO_H_

// Returns 1 if url starts with "kestrel://" (case-insensitive).
int kestrel_proto_is_url(const char* url);

// Generates a heap-allocated HTML5 document (NUL-terminated) for a
// kestrel:// URL. Caller frees *out_html. Returns 0 on success, -1 on error
// (filling err_buf).
int kestrel_proto_render(const char* url, char** out_html,
                         unsigned long* out_len, char* err_buf,
                         unsigned long err_cap);

#endif  // LIBWEB_KESTREL_PROTO_H_
