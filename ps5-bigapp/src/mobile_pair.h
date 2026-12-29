#pragma once
#include <mbedtls/ssl.h>
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/entropy.h>
#include <mbedtls/pk.h>
#include <mbedtls/x509_crt.h>

typedef struct {
    mbedtls_ssl_config config;
    mbedtls_ctr_drbg_context random;
    mbedtls_entropy_context entropy;
    mbedtls_pk_context key;
    mbedtls_x509_crt cert;
} plnk_pair_tls;

int plnk_pair_setup(plnk_pair_tls *tls,const unsigned char ip[4]);
void plnk_pair_free(plnk_pair_tls *tls);
void plnk_pair_serve(plnk_pair_tls *tls, void *io,
                    mbedtls_ssl_send_t *send_bytes, mbedtls_ssl_recv_t *recv_bytes,
                    const char *origin, int linked);
void plnk_pair_rotate(void);
void plnk_pair_reset(void);
void plnk_pair_address(char *out, size_t cap, const char *origin);
unsigned plnk_pair_revision(void);
