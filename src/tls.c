#include "tls.h"
#include "ca_roots.h"

#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <mbedtls/version.h>
#if MBEDTLS_VERSION_MAJOR >= 3
#include <psa/crypto.h>
#endif

static bool g_tls_inited = false;

void tls_global_init(void) {
    if (g_tls_inited) return;
#if MBEDTLS_VERSION_MAJOR >= 3
    (void)psa_crypto_init();
#endif
    g_tls_inited = true;
}

static int set_nonblock(int fd, bool nb) {
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0) return -1;
    return fcntl(fd, F_SETFL, nb ? (flags | O_NONBLOCK) : (flags & ~O_NONBLOCK));
}

static int tcp_connect_timeout(const char *host, int port, int timeout_ms) {
    struct addrinfo hints = {0};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    char port_str[16];
    snprintf(port_str, sizeof(port_str), "%d", port);

    struct addrinfo *res = NULL;
    if (getaddrinfo(host, port_str, &hints, &res) != 0 || !res) return -1;

    int fd = -1;
    for (struct addrinfo *ai = res; ai; ai = ai->ai_next) {
        fd = socket(ai->ai_family, ai->ai_socktype | SOCK_CLOEXEC, ai->ai_protocol);
        if (fd < 0) continue;
        int one = 1;
        (void)setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
        set_nonblock(fd, true);
        int rc = connect(fd, ai->ai_addr, ai->ai_addrlen);
        if (rc == 0) {
            set_nonblock(fd, false);
            break;
        }
        if (errno == EINPROGRESS) {
            struct pollfd pfd = {.fd = fd, .events = POLLOUT};
            int pr = poll(&pfd, 1, timeout_ms);
            int so_err = 0;
            socklen_t sl = sizeof(so_err);
            if (pr > 0 && getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_err, &sl) == 0 && so_err == 0) {
                set_nonblock(fd, false);
                break;
            }
        }
        close(fd);
        fd = -1;
    }
    freeaddrinfo(res);
    return fd;
}

static int bio_send(void *ctx, const unsigned char *buf, size_t len) {
    struct tls_conn *c = ctx;
    for (;;) {
        ssize_t n = send(c->fd, buf, len, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) return MBEDTLS_ERR_SSL_WANT_WRITE;
            return MBEDTLS_ERR_NET_SEND_FAILED;
        }
        return (int)n;
    }
}

static int bio_recv_timeout(void *ctx, unsigned char *buf, size_t len, uint32_t timeout_ms) {
    struct tls_conn *c = ctx;
    if (timeout_ms > 0) {
        struct pollfd pfd = {.fd = c->fd, .events = POLLIN};
        int pr;
        do { pr = poll(&pfd, 1, (int)timeout_ms); } while (pr < 0 && errno == EINTR);
        if (pr == 0) return MBEDTLS_ERR_SSL_TIMEOUT;
        if (pr < 0) return MBEDTLS_ERR_NET_RECV_FAILED;
    }
    for (;;) {
        ssize_t n = recv(c->fd, buf, len, 0);
        if (n < 0) {
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) return MBEDTLS_ERR_SSL_WANT_READ;
            return MBEDTLS_ERR_NET_RECV_FAILED;
        }
        if (n == 0) return 0;
        return (int)n;
    }
}

static int bio_recv(void *ctx, unsigned char *buf, size_t len) {
    return bio_recv_timeout(ctx, buf, len, 0);
}

int tls_connect(struct tls_conn *c, const char *host, int port,
                bool use_tls, bool insecure, int timeout_ms) {
    memset(c, 0, sizeof(*c));
    c->fd = -1;
    c->use_tls = use_tls;
    tls_global_init();

    int fd = tcp_connect_timeout(host, port, timeout_ms > 0 ? timeout_ms : 10000);
    if (fd < 0) return -1;
    c->fd = fd;

    if (!use_tls) {
        c->connected = true;
        return 0;
    }

    mbedtls_ssl_init(&c->ssl);
    mbedtls_ssl_config_init(&c->conf);
    mbedtls_x509_crt_init(&c->ca);
    mbedtls_ctr_drbg_init(&c->drbg);
    mbedtls_entropy_init(&c->entropy);

    const char *pers = "xreal-boosteroid";
    if (mbedtls_ctr_drbg_seed(&c->drbg, mbedtls_entropy_func, &c->entropy,
                              (const unsigned char *)pers, strlen(pers)) != 0) {
        tls_close(c);
        return -1;
    }

    /* Load embedded public roots + optional system/custom CA bundle */
    (void)mbedtls_x509_crt_parse(&c->ca, (const unsigned char *)XREAL_CA_ROOTS_PEM,
                                 sizeof(XREAL_CA_ROOTS_PEM));
    const char *env_ca = getenv("XREAL_CA_BUNDLE");
    if (env_ca && *env_ca) (void)mbedtls_x509_crt_parse_file(&c->ca, env_ca);
    (void)mbedtls_x509_crt_parse_file(&c->ca, "/usrdata/opt/var/boosteroid/cacert.pem");
    (void)mbedtls_x509_crt_parse_file(&c->ca, "/etc/ssl/certs/ca-certificates.crt");

    if (mbedtls_ssl_config_defaults(&c->conf, MBEDTLS_SSL_IS_CLIENT,
                                    MBEDTLS_SSL_TRANSPORT_STREAM,
                                    MBEDTLS_SSL_PRESET_DEFAULT) != 0) {
        tls_close(c);
        return -1;
    }
    mbedtls_ssl_conf_authmode(&c->conf, insecure ? MBEDTLS_SSL_VERIFY_NONE : MBEDTLS_SSL_VERIFY_REQUIRED);
    mbedtls_ssl_conf_ca_chain(&c->conf, &c->ca, NULL);
    mbedtls_ssl_conf_rng(&c->conf, mbedtls_ctr_drbg_random, &c->drbg);
    mbedtls_ssl_conf_read_timeout(&c->conf, (uint32_t)(timeout_ms > 0 ? timeout_ms : 10000));

    if (mbedtls_ssl_setup(&c->ssl, &c->conf) != 0 ||
        mbedtls_ssl_set_hostname(&c->ssl, host) != 0) {
        tls_close(c);
        return -1;
    }
    mbedtls_ssl_set_bio(&c->ssl, c, bio_send, bio_recv, bio_recv_timeout);

    int rc;
    while ((rc = mbedtls_ssl_handshake(&c->ssl)) != 0) {
        if (rc != MBEDTLS_ERR_SSL_WANT_READ && rc != MBEDTLS_ERR_SSL_WANT_WRITE) {
            fprintf(stderr, "[tls] handshake failed for %s: -0x%04x\n", host, (unsigned)(-rc));
            tls_close(c);
            return -1;
        }
    }
    c->connected = true;
    return 0;
}

int tls_write_all(struct tls_conn *c, const void *buf, size_t len) {
    if (!c || !c->connected) return -1;
    const unsigned char *p = buf;
    size_t sent = 0;
    while (sent < len) {
        int n;
        if (c->use_tls) {
            n = mbedtls_ssl_write(&c->ssl, p + sent, len - sent);
            if (n == MBEDTLS_ERR_SSL_WANT_READ || n == MBEDTLS_ERR_SSL_WANT_WRITE) continue;
        } else {
            ssize_t r = send(c->fd, p + sent, len - sent, MSG_NOSIGNAL);
            if (r < 0 && errno == EINTR) continue;
            n = (int)r;
        }
        if (n <= 0) return -1;
        sent += (size_t)n;
    }
    return 0;
}

int tls_read(struct tls_conn *c, void *buf, size_t len, int timeout_ms) {
    if (!c || !c->connected) return -1;
    if (c->use_tls) {
        mbedtls_ssl_conf_read_timeout(&c->conf, (uint32_t)(timeout_ms > 0 ? timeout_ms : 1));
        for (;;) {
            int n = mbedtls_ssl_read(&c->ssl, buf, len);
            if (n == MBEDTLS_ERR_SSL_WANT_READ || n == MBEDTLS_ERR_SSL_WANT_WRITE) continue;
            if (n == MBEDTLS_ERR_SSL_TIMEOUT) return 0;
            if (n == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY || n == 0) return -1;
            return n > 0 ? n : -1;
        }
    } else {
        struct pollfd pfd = {.fd = c->fd, .events = POLLIN};
        int pr;
        do { pr = poll(&pfd, 1, timeout_ms); } while (pr < 0 && errno == EINTR);
        if (pr == 0) return 0;
        if (pr < 0) return -1;
        for (;;) {
            ssize_t n = recv(c->fd, buf, len, 0);
            if (n < 0 && errno == EINTR) continue;
            return n > 0 ? (int)n : -1;
        }
    }
}

void tls_close(struct tls_conn *c) {
    if (!c) return;
    if (c->use_tls) {
        if (c->connected) (void)mbedtls_ssl_close_notify(&c->ssl);
        mbedtls_ssl_free(&c->ssl);
        mbedtls_ssl_config_free(&c->conf);
        mbedtls_x509_crt_free(&c->ca);
        mbedtls_ctr_drbg_free(&c->drbg);
        mbedtls_entropy_free(&c->entropy);
    }
    if (c->fd >= 0) close(c->fd);
    c->fd = -1;
    c->connected = false;
    c->use_tls = false;
}

int parse_base_url(const char *base_url, char *host, size_t host_cap, int *port, bool *use_tls) {
    if (!base_url || !host || host_cap < 2 || !port || !use_tls) return -1;
    const char *p = base_url;
    if (strncmp(p, "https://", 8) == 0) {
        *use_tls = true;
        *port = 443;
        p += 8;
    } else if (strncmp(p, "http://", 7) == 0) {
        *use_tls = false;
        *port = 80;
        p += 7;
    } else {
        *use_tls = true;
        *port = 443;
    }
    const char *slash = strchr(p, '/');
    size_t len = slash ? (size_t)(slash - p) : strlen(p);
    const char *colon = memchr(p, ':', len);
    if (colon) {
        size_t hlen = (size_t)(colon - p);
        if (hlen == 0 || hlen >= host_cap) return -1;
        memcpy(host, p, hlen);
        host[hlen] = '\0';
        *port = atoi(colon + 1);
    } else {
        if (len == 0 || len >= host_cap) return -1;
        memcpy(host, p, len);
        host[len] = '\0';
    }
    return *port > 0 ? 0 : -1;
}

static bool buf_append(char **buf, size_t *len, size_t *cap, const char *data, size_t n) {
    if (*len + n + 1 > *cap) {
        size_t ncap = *cap ? *cap * 2 : 4096;
        while (ncap < *len + n + 1) ncap *= 2;
        if (ncap > 8 * 1024 * 1024) return false;
        char *nb = realloc(*buf, ncap);
        if (!nb) return false;
        *buf = nb;
        *cap = ncap;
    }
    memcpy(*buf + *len, data, n);
    *len += n;
    (*buf)[*len] = '\0';
    return true;
}

static char *decode_chunked(const char *raw, size_t raw_len, size_t *out_len) {
    char *out = NULL;
    size_t len = 0, cap = 0;
    size_t pos = 0;
    while (pos < raw_len) {
        const char *crlf = memmem(raw + pos, raw_len - pos, "\r\n", 2);
        if (!crlf) break;
        size_t chunk_sz = (size_t)strtoull(raw + pos, NULL, 16);
        pos = (size_t)(crlf - raw) + 2;
        if (chunk_sz == 0) break;
        if (pos + chunk_sz > raw_len) chunk_sz = raw_len - pos;
        if (!buf_append(&out, &len, &cap, raw + pos, chunk_sz)) {
            free(out);
            return NULL;
        }
        pos += chunk_sz;
        if (pos + 2 <= raw_len && raw[pos] == '\r' && raw[pos + 1] == '\n') pos += 2;
    }
    if (!out) {
        out = calloc(1, 1);
        len = 0;
    }
    *out_len = len;
    return out;
}

int http_request(const char *method, const char *base_url, const char *path,
                 const char *extra_headers, const char *body,
                 bool insecure, int timeout_ms, struct http_response *resp) {
    memset(resp, 0, sizeof(*resp));
    char host[256];
    int port = 443;
    bool use_tls = true;
    if (parse_base_url(base_url, host, sizeof(host), &port, &use_tls) != 0) return -1;

    struct tls_conn c;
    if (tls_connect(&c, host, port, use_tls, insecure, timeout_ms) != 0) return -1;

    size_t body_len = body ? strlen(body) : 0;
    char hdr[4096];
    int hlen;
    if ((use_tls && port == 443) || (!use_tls && port == 80)) {
        hlen = snprintf(hdr, sizeof(hdr),
                        "%s %s HTTP/1.1\r\n"
                        "Host: %s\r\n"
                        "Connection: close\r\n"
                        "%s"
                        "Content-Length: %zu\r\n\r\n",
                        method, path, host,
                        extra_headers ? extra_headers : "",
                        body_len);
    } else {
        hlen = snprintf(hdr, sizeof(hdr),
                        "%s %s HTTP/1.1\r\n"
                        "Host: %s:%d\r\n"
                        "Connection: close\r\n"
                        "%s"
                        "Content-Length: %zu\r\n\r\n",
                        method, path, host, port,
                        extra_headers ? extra_headers : "",
                        body_len);
    }
    if (hlen <= 0 || (size_t)hlen >= sizeof(hdr) ||
        tls_write_all(&c, hdr, (size_t)hlen) != 0 ||
        (body_len > 0 && tls_write_all(&c, body, body_len) != 0)) {
        tls_close(&c);
        return -1;
    }

    char *raw = NULL;
    size_t raw_len = 0, raw_cap = 0;
    char tmp[8192];
    for (;;) {
        int n = tls_read(&c, tmp, sizeof(tmp), timeout_ms > 0 ? timeout_ms : 15000);
        if (n < 0) break;
        if (n == 0) break;
        if (!buf_append(&raw, &raw_len, &raw_cap, tmp, (size_t)n)) {
            free(raw);
            tls_close(&c);
            return -1;
        }
    }
    tls_close(&c);
    if (!raw || raw_len < 12) {
        free(raw);
        return -1;
    }

    char *sep = memmem(raw, raw_len, "\r\n\r\n", 4);
    if (!sep) {
        free(raw);
        return -1;
    }
    *sep = '\0';
    int status = 0;
    if (sscanf(raw, "HTTP/%*s %d", &status) != 1) {
        free(raw);
        return -1;
    }
    resp->status = status;
    bool chunked = strcasestr(raw, "transfer-encoding: chunked") != NULL;
    const char *body_start = sep + 4;
    size_t raw_body_len = raw_len - (size_t)(body_start - raw);

    if (chunked) {
        resp->body = decode_chunked(body_start, raw_body_len, &resp->body_len);
    } else {
        resp->body = malloc(raw_body_len + 1);
        if (resp->body) {
            memcpy(resp->body, body_start, raw_body_len);
            resp->body[raw_body_len] = '\0';
            resp->body_len = raw_body_len;
        }
    }
    free(raw);
    return resp->body ? 0 : -1;
}

void http_response_free(struct http_response *resp) {
    if (!resp) return;
    free(resp->body);
    resp->body = NULL;
    resp->body_len = 0;
    resp->status = 0;
}
