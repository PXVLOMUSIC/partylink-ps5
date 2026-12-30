#ifndef PSN_HTTP_H
#define PSN_HTTP_H

#include <stddef.h>
#include <stdint.h>

#define PSN_HTTP_MAX_BODY (32u * 1024u * 1024u)

typedef struct {
    int status_code;
    char location[1536];
    char *body;
    size_t body_len;
    char error[192];
} psn_http_response_t;

int psn_dns_resolve_ipv4(const char *host, uint32_t *out_ip_be, char *source_buf, size_t source_cap);
size_t psn_dns_build_query(const char *host, uint16_t tx_id, uint8_t *out, size_t cap);
int psn_dns_parse_a_response(const uint8_t *pkt, size_t len, uint16_t expected_tx_id, uint32_t *out_ip_be);
int psn_http_decode_chunked(const char *in, size_t in_len, char **out_buf, size_t *out_len);

int psn_http_request(const char *method,
                     const char *url,
                     const char *extra_headers,
                     const char *body,
                     size_t body_len,
                     psn_http_response_t *resp);

/* Descarga y concatena múltiples URLs HTTPS del mismo host usando una sola conexión TLS Keep-Alive. */
int psn_http_get_concat(const char *const *urls,
                        int url_count,
                        size_t max_bytes,
                        uint8_t **out_buf,
                        size_t *out_len,
                        int *out_http);

/* Descarga múltiples URLs HTTPS por Keep-Alive y entrega cada segmento vía callback (para streaming en vivo). */
typedef int (*psn_http_chunk_cb_t)(const uint8_t *data, size_t len, void *ctx);
int psn_http_stream_urls(const char *const *urls,
                         int url_count,
                         psn_http_chunk_cb_t cb,
                         void *cb_ctx,
                         volatile int *cancel_flag);

void psn_http_free_response(psn_http_response_t *resp);

#endif /* PSN_HTTP_H */
