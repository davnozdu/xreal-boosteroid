#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct annexb_state {
    uint8_t *sps;
    size_t sps_len;
    uint8_t *pps;
    size_t pps_len;
    uint64_t sps_sig;
};

struct annexb_frame {
    uint8_t *data;      /* caller frees */
    size_t len;
    bool keyframe;
    bool sps_changed;
};

void annexb_init(struct annexb_state *st);
void annexb_free(struct annexb_state *st);

/* Normalizes an H.264 Annex B AU for xreal_miniplay --game:
 * - caches SPS/PPS and tracks SPS signature changes
 * - prepends cached SPS/PPS before IDR if missing
 * - appends trailing AUD (00 00 00 01 09 10) for instant parser flush */
bool annexb_process_h264(struct annexb_state *st, const uint8_t *au, size_t len,
                         struct annexb_frame *out);
