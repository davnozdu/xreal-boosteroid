#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <mbedtls/ctr_drbg.h>
#include <mbedtls/entropy.h>
#include <mbedtls/net_sockets.h>
#include <mbedtls/ssl.h>
#include <mbedtls/x509_crt.h>

struct tls_conn {
    int fd;
    bool use_tls;
    bool connected;
    mbedtls_ssl_context ssl;
    mbedtls_ssl_config conf;
    mbedtls_x509_crt ca;
    mbedtls_ctr_drbg_context drbg;
    mbedtls_entropy_context entropy;
};

struct http_response {
    int status;
    char *body;
    size_t body_len;
};

/* Global crypto init (idempotent, required for mbedTLS 3.x PSA). */
void tls_global_init(void);

/* Connects TCP (and optionally TLS with SNI & root CA verification). Returns 0 on success. */
int tls_connect(struct tls_conn *c, const char *host, int port,
                bool use_tls, bool insecure, int timeout_ms);

/* Writes all len bytes; returns 0 on success, -1 on error. */
int tls_write_all(struct tls_conn *c, const void *buf, size_t len);

/* Reads up to len bytes with timeout_ms. Returns >0 bytes, 0 on timeout, -1 on EOF/error. */
int tls_read(struct tls_conn *c, void *buf, size_t len, int timeout_ms);

void tls_close(struct tls_conn *c);

/* Parses "https://host:port" or "http://host:port" into host, port, and use_tls. */
int parse_base_url(const char *base_url, char *host, size_t host_cap, int *port, bool *use_tls);

/* Performs an HTTP/1.1 request over TLS or plain TCP.
 * extra_headers is a NUL-terminated string of "Key: Value\r\n" lines (may be NULL).
 * Caller must free resp->body with http_response_free(). Returns 0 on transport success. */
int http_request(const char *method, const char *base_url, const char *path,
                 const char *extra_headers, const char *body,
                 bool insecure, int timeout_ms, struct http_response *resp);

void http_response_free(struct http_response *resp);
