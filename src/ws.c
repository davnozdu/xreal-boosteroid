#include "ws.h"

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <mbedtls/base64.h>
#include <mbedtls/sha1.h>
#include <mbedtls/version.h>

static uint64_t monotonic_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)ts.tv_nsec / 1000000ULL;
}

static void fill_random(uint8_t *dst, size_t len) {
    int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (fd >= 0) {
        size_t got = 0;
        while (got < len) {
            ssize_t n = read(fd, dst + got, len - got);
            if (n <= 0) break;
            got += (size_t)n;
        }
        close(fd);
        if (got == len) return;
    }
    for (size_t i = 0; i < len; i++) dst[i] = (uint8_t)(rand() & 0xff);
}

static int ws_read_bytes(struct ws_client *ws, uint8_t *dst, size_t len, int timeout_ms, bool allow_timeout_first) {
    size_t got = 0;
    while (got < len) {
        if (ws->rx_pos < ws->rx_len) {
            size_t avail = ws->rx_len - ws->rx_pos;
            size_t take = avail < (len - got) ? avail : (len - got);
            memcpy(dst + got, ws->rx_buf + ws->rx_pos, take);
            ws->rx_pos += take;
            got += take;
            continue;
        }
        int n = tls_read(&ws->conn, ws->rx_buf, sizeof(ws->rx_buf), timeout_ms);
        if (n < 0) return -1;
        if (n == 0) {
            if (got == 0 && allow_timeout_first) return 0;
            return -1;
        }
        ws->rx_pos = 0;
        ws->rx_len = (size_t)n;
    }
    return (int)got;
}

static int ws_send_frame(struct ws_client *ws, uint8_t opcode, const uint8_t *payload, size_t len) {
    if (!ws || !ws->connected) return -1;
    uint8_t mask[4];
    fill_random(mask, 4);

    uint8_t hdr[14];
    size_t hlen = 0;
    hdr[hlen++] = (uint8_t)(0x80 | (opcode & 0x0f));
    if (len <= 125) {
        hdr[hlen++] = (uint8_t)(0x80 | len);
    } else if (len <= 65535) {
        hdr[hlen++] = 0x80 | 126;
        hdr[hlen++] = (uint8_t)(len >> 8);
        hdr[hlen++] = (uint8_t)(len & 0xff);
    } else {
        hdr[hlen++] = 0x80 | 127;
        uint64_t l = (uint64_t)len;
        for (int s = 56; s >= 0; s -= 8) hdr[hlen++] = (uint8_t)((l >> s) & 0xff);
    }
    memcpy(hdr + hlen, mask, 4);
    hlen += 4;

    uint8_t *masked = len > 0 ? malloc(len) : NULL;
    if (len > 0 && !masked) return -1;
    for (size_t i = 0; i < len; i++) masked[i] = payload[i] ^ mask[i & 3];

    pthread_mutex_lock(&ws->write_lock);
    int rc = tls_write_all(&ws->conn, hdr, hlen);
    if (rc == 0 && len > 0) rc = tls_write_all(&ws->conn, masked, len);
    pthread_mutex_unlock(&ws->write_lock);
    free(masked);
    if (rc != 0) ws->connected = false;
    return rc;
}

int ws_connect(struct ws_client *ws, const char *host, int port, const char *path,
               bool use_tls, bool insecure, int timeout_ms) {
    memset(ws, 0, sizeof(*ws));
    ws->conn.fd = -1;
    ws->last_ping_ms = -1;
    pthread_mutex_init(&ws->write_lock, NULL);
    ws->lock_init = true;

    if (tls_connect(&ws->conn, host, port, use_tls, insecure, timeout_ms) != 0) {
        ws_close(ws);
        return -1;
    }

    uint8_t key_raw[16];
    fill_random(key_raw, sizeof(key_raw));
    unsigned char key_b64[64];
    size_t key_b64_len = 0;
    mbedtls_base64_encode(key_b64, sizeof(key_b64), &key_b64_len, key_raw, sizeof(key_raw));
    key_b64[key_b64_len] = '\0';

    char req[2048];
    int rlen;
    if ((use_tls && port == 443) || (!use_tls && port == 80)) {
        rlen = snprintf(req, sizeof(req),
                        "GET %s HTTP/1.1\r\n"
                        "Host: %s\r\n"
                        "Upgrade: websocket\r\n"
                        "Connection: Upgrade\r\n"
                        "Sec-WebSocket-Key: %s\r\n"
                        "Sec-WebSocket-Version: 13\r\n\r\n",
                        path, host, (char *)key_b64);
    } else {
        rlen = snprintf(req, sizeof(req),
                        "GET %s HTTP/1.1\r\n"
                        "Host: %s:%d\r\n"
                        "Upgrade: websocket\r\n"
                        "Connection: Upgrade\r\n"
                        "Sec-WebSocket-Key: %s\r\n"
                        "Sec-WebSocket-Version: 13\r\n\r\n",
                        path, host, port, (char *)key_b64);
    }
    if (rlen <= 0 || (size_t)rlen >= sizeof(req) || tls_write_all(&ws->conn, req, (size_t)rlen) != 0) {
        ws_close(ws);
        return -1;
    }

    /* Read HTTP 101 response headers into rx_buf */
    size_t total = 0;
    char *end = NULL;
    while (total < sizeof(ws->rx_buf) - 1) {
        int n = tls_read(&ws->conn, ws->rx_buf + total, sizeof(ws->rx_buf) - 1 - total,
                         timeout_ms > 0 ? timeout_ms : 10000);
        if (n <= 0) {
            ws_close(ws);
            return -1;
        }
        total += (size_t)n;
        ws->rx_buf[total] = '\0';
        end = strstr((char *)ws->rx_buf, "\r\n\r\n");
        if (end) break;
    }
    if (!end || strstr((char *)ws->rx_buf, " 101 ") == NULL) {
        ws_close(ws);
        return -1;
    }

    /* Verify Sec-WebSocket-Accept */
    char concat[128];
    snprintf(concat, sizeof(concat), "%s258EAFA5-E914-47DA-95CA-C5AB0DC85B11", (char *)key_b64);
    unsigned char sha[20];
#if MBEDTLS_VERSION_MAJOR >= 3
    mbedtls_sha1((const unsigned char *)concat, strlen(concat), sha);
#else
    mbedtls_sha1_ret((const unsigned char *)concat, strlen(concat), sha);
#endif
    unsigned char expect_b64[64];
    size_t expect_len = 0;
    mbedtls_base64_encode(expect_b64, sizeof(expect_b64), &expect_len, sha, sizeof(sha));
    expect_b64[expect_len] = '\0';

    *end = '\0';
    if (strstr((char *)ws->rx_buf, (char *)expect_b64) == NULL) {
        ws_close(ws);
        return -1;
    }

    ws->rx_pos = (size_t)((end + 4) - (char *)ws->rx_buf);
    ws->rx_len = total;
    ws->connected = true;
    return 0;
}

int ws_send_text(struct ws_client *ws, const char *text) {
    if (!ws || !text) return -1;
    return ws_send_frame(ws, 0x1, (const uint8_t *)text, strlen(text));
}

int ws_send_ping(struct ws_client *ws) {
    if (!ws) return -1;
    ws->ping_sent_ms = monotonic_ms();
    return ws_send_frame(ws, 0x9, NULL, 0);
}

int ws_read_text(struct ws_client *ws, char *out, size_t cap, int timeout_ms) {
    if (!ws || !ws->connected || !out || cap < 2) return -1;
    size_t acc = 0;
    bool in_frag = false;

    for (;;) {
        uint8_t hdr[2];
        int r = ws_read_bytes(ws, hdr, 2, timeout_ms, !in_frag);
        if (r == 0) return 0; /* timeout */
        if (r < 0) {
            ws->connected = false;
            return -1;
        }
        bool fin = (hdr[0] & 0x80) != 0;
        uint8_t opcode = hdr[0] & 0x0f;
        bool masked = (hdr[1] & 0x80) != 0;
        uint64_t plen = hdr[1] & 0x7f;

        if (plen == 126) {
            uint8_t ext[2];
            if (ws_read_bytes(ws, ext, 2, 5000, false) < 0) { ws->connected = false; return -1; }
            plen = ((uint64_t)ext[0] << 8) | ext[1];
        } else if (plen == 127) {
            uint8_t ext[8];
            if (ws_read_bytes(ws, ext, 8, 5000, false) < 0) { ws->connected = false; return -1; }
            plen = 0;
            for (int i = 0; i < 8; i++) plen = (plen << 8) | ext[i];
        }
        if (plen > 2 * 1024 * 1024) { ws->connected = false; return -1; }

        uint8_t mask[4] = {0};
        if (masked && ws_read_bytes(ws, mask, 4, 5000, false) < 0) {
            ws->connected = false;
            return -1;
        }

        uint8_t *payload = plen > 0 ? malloc((size_t)plen) : NULL;
        if (plen > 0 && !payload) { ws->connected = false; return -1; }
        if (plen > 0 && ws_read_bytes(ws, payload, (size_t)plen, 5000, false) < 0) {
            free(payload);
            ws->connected = false;
            return -1;
        }
        if (masked && payload) {
            for (size_t i = 0; i < (size_t)plen; i++) payload[i] ^= mask[i & 3];
        }

        if (opcode == 0x8) { /* close */
            free(payload);
            (void)ws_send_frame(ws, 0x8, NULL, 0);
            ws->connected = false;
            return -1;
        } else if (opcode == 0x9) { /* ping */
            (void)ws_send_frame(ws, 0xA, payload, (size_t)plen);
            free(payload);
            continue;
        } else if (opcode == 0xA) { /* pong */
            if (ws->ping_sent_ms > 0) {
                uint64_t rtt = monotonic_ms() - ws->ping_sent_ms;
                if (rtt < 10000) ws->last_ping_ms = (int)rtt;
            }
            free(payload);
            continue;
        } else if (opcode == 0x1 || (opcode == 0x0 && in_frag)) {
            if (opcode == 0x1) { acc = 0; in_frag = true; }
            if (payload && plen > 0) {
                size_t space = cap - 1 - acc;
                size_t copy = (size_t)plen < space ? (size_t)plen : space;
                if (copy > 0) {
                    memcpy(out + acc, payload, copy);
                    acc += copy;
                }
            }
            free(payload);
            if (fin) {
                out[acc] = '\0';
                return (int)acc;
            }
        } else {
            free(payload);
        }
    }
}

void ws_close(struct ws_client *ws) {
    if (!ws) return;
    ws->connected = false;
    tls_close(&ws->conn);
    if (ws->lock_init) {
        pthread_mutex_destroy(&ws->write_lock);
        ws->lock_init = false;
    }
}
