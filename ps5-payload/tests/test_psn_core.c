#include "psn_api.h"
#include "psn_config.h"
#include "psn_http.h"

#include <arpa/inet.h>
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int psn_webrtc_start(const char *o, char *a, size_t c) { (void)o; (void)a; (void)c; return -1; }
int psn_webrtc_renegotiate(const char *o, char *a, size_t c) { (void)o; (void)a; (void)c; return -1; }
void psn_webrtc_stop(void) {}
void ps5_audio_set_mode(int m) { (void)m; }
int psn_share_start(const void *i, const char *t) { (void)i; (void)t; return -1; }
void psn_share_stop(void) {}

int main(void) {
    /* 1. Generacion de DUID estilo Sony Android (122 hex chars) */
    char d1[160], d2[160];
    psn_config_generate_duid(d1);
    psn_config_generate_duid(d2);
    assert(strlen(d1) == 122u);
    assert(strlen(d2) == 122u);
    assert(strncmp(d1, "00000007000801a800000000000000", 30) == 0);
    assert(strncmp(d1 + 46, "3a2020202020486f6e6f723a20204f58462d414e3030", 44) == 0);
    assert(strcmp(d1, d2) != 0);

    /* 2. DNS RFC 1035 query + parse respuesta A con puntero de compresion */
    uint8_t q[128];
    size_t qlen = psn_dns_build_query("ca.account.sony.com", 0x1234u, q, sizeof(q));
    assert(qlen > 12u);
    assert(q[0] == 0x12u && q[1] == 0x34u);

    uint8_t resp[256];
    memcpy(resp, q, qlen);
    resp[2] = 0x81u; resp[3] = 0x80u; /* QR=1, RCODE=0 */
    resp[6] = 0x00u; resp[7] = 0x01u; /* ANCOUNT=1 */
    size_t off = qlen;
    resp[off++] = 0xc0u; resp[off++] = 0x0cu; /* ptr al qname */
    resp[off++] = 0x00u; resp[off++] = 0x01u; /* TYPE A */
    resp[off++] = 0x00u; resp[off++] = 0x01u; /* CLASS IN */
    resp[off++] = 0x00u; resp[off++] = 0x00u; resp[off++] = 0x00u; resp[off++] = 0x3cu; /* TTL */
    resp[off++] = 0x00u; resp[off++] = 0x04u; /* RDLENGTH=4 */
    resp[off++] = 23u; resp[off++] = 45u; resp[off++] = 67u; resp[off++] = 89u;

    uint32_t ip_be = 0;
    assert(psn_dns_parse_a_response(resp, off, 0x1234u, &ip_be) == 0);
    struct in_addr ia;
    ia.s_addr = ip_be;
    assert(strcmp(inet_ntoa(ia), "23.45.67.89") == 0);

    /* 3. HTTP Transfer-Encoding: chunked */
    const char *chunked = "5\r\nhello\r\n6;ext=1\r\n world\r\n0\r\n\r\n";
    char *decoded = NULL;
    size_t dec_len = 0;
    assert(psn_http_decode_chunked(chunked, strlen(chunked), &decoded, &dec_len) == 0);
    assert(dec_len == 11u);
    assert(strcmp(decoded, "hello world") == 0);
    free(decoded);

    /* 4. Extractor JWT account_id base64url */
    /* header: {"alg":"none"}, payload: {"account_id":"1234567890123456789"} */
    const char *jwt = "eyJhbGciOiJub25lIn0.eyJhY2NvdW50X2lkIjoiMTIzNDU2Nzg5MDEyMzQ1Njc4OSJ9.";
    char acc[32] = {0};
    assert(psn_jwt_extract_account_id(jwt, acc, sizeof(acc)) == 0);
    assert(strcmp(acc, "1234567890123456789") == 0);

    /* 5. URL encode */
    char enc[64] = {0};
    assert(psn_url_encode("psn:mobile.v2.core psn:clientapp", enc, sizeof(enc)) == 0);
    assert(strcmp(enc, "psn%3Amobile.v2.core%20psn%3Aclientapp") == 0);

    printf("ALL_PSN_TESTS_PASSED\n");
    return 0;
}
