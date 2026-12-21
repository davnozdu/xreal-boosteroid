#include "input.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

/* Linux joystick API struct (matches <linux/joystick.h> without requiring kernel headers on macOS). */
struct js_event_raw {
    uint32_t time;
    int16_t value;
    uint8_t type;
    uint8_t number;
};

enum { JS_EVENT_BUTTON_ = 0x01, JS_EVENT_AXIS_ = 0x02 };
enum { AXIS_DELTA = 1100, STICK_DEADZONE = 2600 };

static uint64_t input_now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)ts.tv_nsec / 1000000ULL;
}

static int16_t clamp_stick(int32_t v) {
    if (v < -32767) v = -32767;
    if (v > 32767) v = 32767;
    if (v > -STICK_DEADZONE && v < STICK_DEADZONE) return 0;
    return (int16_t)v;
}

static int16_t read_le16s(const uint8_t *p) {
    return (int16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t read_le32u(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int open_phone_udp(const char *host, int port) {
    if (!host || !*host || port <= 0) return -1;
    struct addrinfo hints = {.ai_family = AF_INET, .ai_socktype = SOCK_DGRAM};
    char pstr[16];
    snprintf(pstr, sizeof(pstr), "%d", port);
    struct addrinfo *res = NULL;
    if (getaddrinfo(host, pstr, &hints, &res) != 0 || !res) return -1;
    int fd = socket(res->ai_family, res->ai_socktype | SOCK_NONBLOCK | SOCK_CLOEXEC, res->ai_protocol);
    if (fd >= 0) {
        if (connect(fd, res->ai_addr, res->ai_addrlen) != 0) {
            close(fd);
            fd = -1;
        }
    }
    freeaddrinfo(res);
    return fd;
}

void input_init(struct input_ctx *in, int udp_port, const char *phone_host) {
    memset(in, 0, sizeof(*in));
    in->js_fd = -1;
    in->udp_fd = -1;
    in->phone_udp_fd = -1;
    in->cur.l2 = in->cur.r2 = -32767;
    in->prev.l2 = in->prev.r2 = -32767;

    in->js_fd = open("/dev/input/js0", O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (in->js_fd >= 0) {
        fprintf(stderr, "[input] Local joystick /dev/input/js0 opened\n");
    }

    if (udp_port > 0) {
        int fd = socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
        if (fd >= 0) {
            int one = 1;
            (void)setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
            struct sockaddr_in addr = {
                .sin_family = AF_INET,
                .sin_port = htons((uint16_t)udp_port),
                .sin_addr.s_addr = htonl(INADDR_ANY),
            };
            if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) == 0) {
                in->udp_fd = fd;
                fprintf(stderr, "[input] UDP gamepad listener on :%d\n", udp_port);
            } else {
                close(fd);
            }
        }
        if (phone_host && *phone_host) {
            in->phone_udp_fd = open_phone_udp(phone_host, udp_port);
            if (in->phone_udp_fd >= 0) {
                const char hello[] = "XPADHELLO";
                (void)send(in->phone_udp_fd, hello, sizeof(hello) - 1, 0);
                in->last_hello_ms = input_now_ms();
                fprintf(stderr, "[input] Phone XPAD bridge -> %s:%d\n", phone_host, udp_port);
            }
        }
    }
}

void input_close(struct input_ctx *in) {
    if (!in) return;
    if (in->js_fd >= 0) { close(in->js_fd); in->js_fd = -1; }
    if (in->udp_fd >= 0) { close(in->udp_fd); in->udp_fd = -1; }
    if (in->phone_udp_fd >= 0) { close(in->phone_udp_fd); in->phone_udp_fd = -1; }
}

bool input_parse_xpad(const uint8_t *pkt, size_t len, struct pad_state *out) {
    /* 21-byte XPAD packet: "XPAD"(4) + buttons(u32 LE) + lx,ly,rx,ry,l2,r2(6*i16 LE) + hat(u8) */
    if (!pkt || len < 20 || memcmp(pkt, "XPAD", 4) != 0) return false;
    out->buttons = read_le32u(pkt + 4);
    out->lx = clamp_stick(read_le16s(pkt + 8));
    out->ly = clamp_stick(read_le16s(pkt + 10));
    out->rx = clamp_stick(read_le16s(pkt + 12));
    out->ry = clamp_stick(read_le16s(pkt + 14));
    int16_t l2 = read_le16s(pkt + 16);
    int16_t r2 = read_le16s(pkt + 18);
    out->l2 = l2 < -32767 ? -32767 : l2;
    out->r2 = r2 < -32767 ? -32767 : r2;
    out->hat = len >= 21 ? (pkt[20] & 0x0fU) : 0;
    return true;
}

static void handle_js_event(struct input_ctx *in, const struct js_event_raw *ev) {
    uint8_t type = ev->type & 0x7fU;
    if (type == JS_EVENT_BUTTON_) {
        static const int btn_map[11] = {
            PAD_BTN_A, PAD_BTN_B, PAD_BTN_X, PAD_BTN_Y,
            PAD_BTN_L1, PAD_BTN_R1, PAD_BTN_SELECT, PAD_BTN_START,
            PAD_BTN_GUIDE, PAD_BTN_L3, PAD_BTN_R3
        };
        if (ev->number < 11) {
            uint32_t bit = 1U << btn_map[ev->number];
            if (ev->value) in->cur.buttons |= bit;
            else in->cur.buttons &= ~bit;
            in->dirty = true;
        }
    } else if (type == JS_EVENT_AXIS_) {
        switch (ev->number) {
            case 0: in->cur.lx = clamp_stick(ev->value); in->dirty = true; break;
            case 1: in->cur.ly = clamp_stick(ev->value); in->dirty = true; break;
            case 2:
                in->cur.l2 = ev->value < -32767 ? -32767 : ev->value;
                if (ev->value > 0) in->cur.buttons |= (1U << PAD_BTN_L2);
                else in->cur.buttons &= ~(1U << PAD_BTN_L2);
                in->dirty = true;
                break;
            case 3: in->cur.rx = clamp_stick(ev->value); in->dirty = true; break;
            case 4: in->cur.ry = clamp_stick(ev->value); in->dirty = true; break;
            case 5:
                in->cur.r2 = ev->value < -32767 ? -32767 : ev->value;
                if (ev->value > 0) in->cur.buttons |= (1U << PAD_BTN_R2);
                else in->cur.buttons &= ~(1U << PAD_BTN_R2);
                in->dirty = true;
                break;
            case 6:
                in->cur.hat &= ~(uint8_t)(2 | 8);
                if (ev->value < -16000) in->cur.hat |= 8;
                else if (ev->value > 16000) in->cur.hat |= 2;
                in->dirty = true;
                break;
            case 7:
                in->cur.hat &= ~(uint8_t)(1 | 4);
                if (ev->value < -16000) in->cur.hat |= 1;
                else if (ev->value > 16000) in->cur.hat |= 4;
                in->dirty = true;
                break;
            default: break;
        }
    }
}

static bool drain_udp(int fd, struct input_ctx *in) {
    if (fd < 0) return false;
    bool changed = false;
    uint8_t pkt[64];
    for (;;) {
        ssize_t n = recv(fd, pkt, sizeof(pkt), 0);
        if (n <= 0) break;
        struct pad_state st = {0};
        if (input_parse_xpad(pkt, (size_t)n, &st)) {
            in->cur = st;
            in->dirty = true;
            changed = true;
        }
    }
    return changed;
}

bool input_poll(struct input_ctx *in) {
    if (!in) return false;
    bool changed = false;

    if (in->js_fd >= 0) {
        struct js_event_raw ev;
        while (read(in->js_fd, &ev, sizeof(ev)) == (ssize_t)sizeof(ev)) {
            handle_js_event(in, &ev);
            changed = true;
        }
    }
    if (drain_udp(in->udp_fd, in)) changed = true;
    if (drain_udp(in->phone_udp_fd, in)) changed = true;

    if (in->phone_udp_fd >= 0) {
        uint64_t now = input_now_ms();
        if (now - in->last_hello_ms >= 2000) {
            const char hello[] = "XPADHELLO";
            (void)send(in->phone_udp_fd, hello, sizeof(hello) - 1, 0);
            in->last_hello_ms = now;
        }
    }
    return changed || in->dirty || !in->initialized;
}

static int emit_axis(int id, int axis, int16_t before, int16_t after, bool init,
                     input_emit_cb cb, void *user) {
    int diff = (int)after - (int)before;
    if (diff < 0) diff = -diff;
    if (!init || diff > AXIS_DELTA || (after == 0 && before != 0)) {
        char buf[128];
        snprintf(buf, sizeof(buf),
                 "{\"type\":\"controller\",\"action\":\"axes\",\"id\":%d,\"axes\":%d,\"value\":%d}",
                 id, axis, (int)after);
        cb(buf, user);
        return 1;
    }
    return 0;
}

int input_diff_emit(struct input_ctx *in, int controller_id, input_emit_cb cb, void *user) {
    if (!in || controller_id <= 0 || !cb) return 0;
    int sent = 0;
    static const int btns[] = {
        PAD_BTN_A, PAD_BTN_B, PAD_BTN_X, PAD_BTN_Y, PAD_BTN_L1, PAD_BTN_R1,
        PAD_BTN_SELECT, PAD_BTN_START, PAD_BTN_L3, PAD_BTN_R3, PAD_BTN_L2, PAD_BTN_R2,
        PAD_BTN_GUIDE
    };
    for (size_t i = 0; i < sizeof(btns) / sizeof(btns[0]); i++) {
        uint32_t bit = 1U << btns[i];
        bool before = (in->prev.buttons & bit) != 0;
        bool after = (in->cur.buttons & bit) != 0;
        if (!in->initialized || before != after) {
            char buf[128];
            snprintf(buf, sizeof(buf),
                     "{\"type\":\"controller\",\"action\":\"button\",\"id\":%d,\"button\":%d,\"value\":%d}",
                     controller_id, btns[i], after ? 1 : 0);
            cb(buf, user);
            sent++;
        }
    }

    sent += emit_axis(controller_id, 0, in->prev.lx, in->cur.lx, in->initialized, cb, user);
    sent += emit_axis(controller_id, 1, in->prev.ly, in->cur.ly, in->initialized, cb, user);
    sent += emit_axis(controller_id, 2, in->prev.l2, in->cur.l2, in->initialized, cb, user);
    sent += emit_axis(controller_id, 3, in->prev.rx, in->cur.rx, in->initialized, cb, user);
    sent += emit_axis(controller_id, 4, in->prev.ry, in->cur.ry, in->initialized, cb, user);
    sent += emit_axis(controller_id, 5, in->prev.r2, in->cur.r2, in->initialized, cb, user);

    if (!in->initialized || in->prev.hat != in->cur.hat) {
        char buf[128];
        snprintf(buf, sizeof(buf),
                 "{\"type\":\"controller\",\"action\":\"pad\",\"id\":%d,\"hat\":%u}",
                 controller_id, (unsigned)in->cur.hat);
        cb(buf, user);
        sent++;
    }

    in->prev = in->cur;
    in->initialized = true;
    in->dirty = false;
    return sent;
}

static void ws_emit_cb(const char *json, void *user) {
    (void)ws_send_text((struct ws_client *)user, json);
}

void input_send_ws(struct input_ctx *in, struct ws_client *ws, int controller_id) {
    if (!in || !ws || !ws->connected || controller_id <= 0) return;
    (void)input_diff_emit(in, controller_id, ws_emit_cb, ws);
}
