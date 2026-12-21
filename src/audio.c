#include "audio.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#ifdef HAVE_OPUS
#include <opus.h>
#endif

#define AUDIOD_SOCK "/tmp/xreal-audiod.sock"
#define AUDIO_RATE 48000
#define AUDIO_CH 2
#define MAX_OPUS_SAMPLES 2880 /* 60 ms @ 48 kHz */

static int connect_audiod(void) {
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    /* Keep socket buffer small (~40 ms of s32le stereo = 15 KB) so audio stays lip-synced. */
    int sndbuf = 16384;
    (void)setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &sndbuf, sizeof(sndbuf));
    struct sockaddr_un addr = {0};
    addr.sun_family = AF_UNIX;
    strncpy(addr.sun_path, AUDIOD_SOCK, sizeof(addr.sun_path) - 1);
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

int audio_init(struct audio_out *a, bool enable) {
    memset(a, 0, sizeof(*a));
    a->sock = -1;
    if (!enable) return 0;
#ifdef HAVE_OPUS
    int err = 0;
    OpusDecoder *dec = opus_decoder_create(AUDIO_RATE, AUDIO_CH, &err);
    if (!dec || err != OPUS_OK) {
        fprintf(stderr, "[audio] opus_decoder_create failed (%d)\n", err);
        return -1;
    }
    a->opus_dec = dec;
    a->enabled = true;
    a->sock = connect_audiod();
    if (a->sock >= 0) {
        fprintf(stderr, "[audio] Opus 48kHz stereo -> %s ready\n", AUDIOD_SOCK);
    } else {
        fprintf(stderr, "[audio] Opus ready (waiting for %s)\n", AUDIOD_SOCK);
    }
#else
    (void)connect_audiod;
    fprintf(stderr, "[audio] Built without libopus; audio disabled\n");
#endif
    return 0;
}

void audio_submit_opus(struct audio_out *a, const uint8_t *opus, size_t len) {
#ifdef HAVE_OPUS
    if (!a || !a->enabled || !a->opus_dec || !opus || len == 0) return;
    int16_t pcm16[MAX_OPUS_SAMPLES * AUDIO_CH];
    int samples = opus_decode((OpusDecoder *)a->opus_dec, opus, (opus_int32)len,
                              pcm16, MAX_OPUS_SAMPLES, 0);
    if (samples <= 0) return;

    if (a->sock < 0) {
        a->sock = connect_audiod();
        if (a->sock < 0) return;
    }

    int32_t pcm32[MAX_OPUS_SAMPLES * AUDIO_CH];
    size_t total_vals = (size_t)samples * AUDIO_CH;
    for (size_t i = 0; i < total_vals; i++) {
        pcm32[i] = (int32_t)pcm16[i] << 16;
    }
    size_t bytes = total_vals * sizeof(int32_t);
    ssize_t n = send(a->sock, pcm32, bytes, MSG_NOSIGNAL | MSG_DONTWAIT);
    if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
        close(a->sock);
        a->sock = -1;
    } else if (n > 0) {
        a->frames_played++;
    }
#else
    (void)a; (void)opus; (void)len;
#endif
}

void audio_close(struct audio_out *a) {
    if (!a) return;
    if (a->sock >= 0) {
        close(a->sock);
        a->sock = -1;
    }
#ifdef HAVE_OPUS
    if (a->opus_dec) {
        opus_decoder_destroy((OpusDecoder *)a->opus_dec);
        a->opus_dec = NULL;
    }
#endif
    a->enabled = false;
}
