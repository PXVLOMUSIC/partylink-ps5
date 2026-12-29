#ifndef PSN_WS_H
#define PSN_WS_H

#include <stddef.h>
#include <stdint.h>

typedef struct psn_ws_ctx psn_ws_ctx_t;

/* Funciones puras RFC 6455 testeables en host */
size_t psn_ws_build_frame(uint8_t opcode,
                          const uint8_t *payload,
                          size_t len,
                          const uint8_t mask_key[4],
                          uint8_t *out,
                          size_t cap);

int psn_ws_parse_frame_hdr(const uint8_t *buf,
                           size_t len,
                           uint8_t *out_opcode,
                           uint64_t *out_payload_len,
                           size_t *out_hdr_len);

psn_ws_ctx_t *psn_ws_connect(const char *host,
                             uint16_t port,
                             const char *path,
                             const char *subprotocol,
                             char *err_buf,
                             size_t err_cap);

psn_ws_ctx_t *psn_ws_connect_ex(const char *host,
                                uint16_t port,
                                const char *path,
                                const char *subprotocol,
                                const char *extra_headers,
                                char *err_buf,
                                size_t err_cap);

int psn_ws_send_text(psn_ws_ctx_t *ws, const char *text, size_t len);
int psn_ws_send_ping(psn_ws_ctx_t *ws);
uint64_t psn_ws_last_rx_age_ms(psn_ws_ctx_t *ws);
int psn_ws_recv_text(psn_ws_ctx_t *ws, char *out, size_t cap, int timeout_ms);
void psn_ws_close(psn_ws_ctx_t *ws);

#endif /* PSN_WS_H */
