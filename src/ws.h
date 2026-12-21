#pragma once

#include "tls.h"

#include <pthread.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct ws_client {
    struct tls_conn conn;
    pthread_mutex_t write_lock;
    bool lock_init;
    bool connected;
    uint64_t ping_sent_ms;
    int last_ping_ms;
    /* small read-ahead buffer for leftover bytes after HTTP 101 headers */
    uint8_t rx_buf[4096];
    size_t rx_pos;
    size_t rx_len;
};

int ws_connect(struct ws_client *ws, const char *host, int port, const char *path,
               bool use_tls, bool insecure, int timeout_ms);
int ws_send_text(struct ws_client *ws, const char *text);
int ws_send_ping(struct ws_client *ws);
/* Returns >0 text length on message, 0 on timeout, -1 on close/error. */
int ws_read_text(struct ws_client *ws, char *out, size_t cap, int timeout_ms);
void ws_close(struct ws_client *ws);
