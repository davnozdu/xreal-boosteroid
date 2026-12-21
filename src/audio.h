#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct audio_out {
    int sock;
    bool enabled;
    void *opus_dec;
    uint64_t frames_played;
};

int audio_init(struct audio_out *a, bool enable);
void audio_submit_opus(struct audio_out *a, const uint8_t *opus, size_t len);
void audio_close(struct audio_out *a);
