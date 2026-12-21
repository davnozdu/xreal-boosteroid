#pragma once

#include "ws.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Boosteroid controller indices */
enum {
    PAD_BTN_A = 0, PAD_BTN_B = 1, PAD_BTN_X = 2, PAD_BTN_Y = 3,
    PAD_BTN_L1 = 4, PAD_BTN_R1 = 5, PAD_BTN_SELECT = 6, PAD_BTN_START = 7,
    PAD_BTN_L3 = 8, PAD_BTN_R3 = 9, PAD_BTN_L2 = 10, PAD_BTN_R2 = 11,
    PAD_BTN_GUIDE = 16
};

struct pad_state {
    uint32_t buttons; /* bit N = PAD_BTN_N */
    int16_t lx, ly, rx, ry;
    int16_t l2, r2;   /* -32767 (released) .. +32767 (pressed) */
    uint8_t hat;      /* 1=up, 2=right, 4=down, 8=left */
};

struct input_ctx {
    int js_fd;
    int udp_fd;
    int phone_udp_fd; /* outbound connected UDP to phone:27195 (works through xbulk tunnel!) */
    uint64_t last_hello_ms;
    struct pad_state cur;
    struct pad_state prev;
    bool initialized;
    bool dirty;
};

/* Opens local /dev/input/js0, inbound UDP listener on udp_port, and optional outbound
 * UDP punch to phone_host:udp_port so phone Bluetooth gamepad works through xbulk tunnel. */
void input_init(struct input_ctx *in, int udp_port, const char *phone_host);
void input_close(struct input_ctx *in);

/* Polls local joystick, inbound UDP, and phone XPAD UDP stream. Returns true if state updated. */
bool input_poll(struct input_ctx *in);

/* Parses 21-byte XPAD binary UDP packet into out. Returns true if valid. */
bool input_parse_xpad(const uint8_t *pkt, size_t len, struct pad_state *out);

/* Emits changed Boosteroid JSON controller messages via callback (or ws_send_text). */
typedef void (*input_emit_cb)(const char *json, void *user);
int input_diff_emit(struct input_ctx *in, int controller_id, input_emit_cb cb, void *user);
void input_send_ws(struct input_ctx *in, struct ws_client *ws, int controller_id);
