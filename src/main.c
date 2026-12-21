#include "annexb.h"
#include "api.h"
#include "audio.h"
#include "fec.h"
#include "input.h"
#include "json.h"
#include "player.h"
#include "tls.h"
#include "ws.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <netdb.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#define PHONE_CONTROL_PORT 27196
#define PHONE_PAD_PORT 27195

static volatile int g_stopping = 0;

static void on_signal(int sig) {
    (void)sig;
    g_stopping = 1;
}

/* Non-blocking ALT button (code 431) check on the glasses before MiniPlay starts,
 * so pressing ALT while waiting for the phone/queue immediately returns to the launcher menu. */
static bool glasses_alt_pressed(int evfd) {
    if (evfd < 0) return false;
    struct input_event ev;
    while (read(evfd, &ev, sizeof(ev)) == (ssize_t)sizeof(ev)) {
        if (ev.type == EV_KEY && ev.code == 431 && ev.value == 1) return true;
    }
    return false;
}

static uint64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)ts.tv_nsec / 1000000ULL;
}

/* Reads phone IP from /tmp/xbulk.lan (e.g. "172.16.1.247/24") or falls back to USB direct IP. */
static void detect_phone_ip(const char *explicit_ip, char *out, size_t cap) {
    if (explicit_ip && *explicit_ip) {
        strncpy(out, explicit_ip, cap - 1);
        out[cap - 1] = '\0';
        return;
    }
    const char *env = getenv("XREAL_PHONE_IP");
    if (env && *env) {
        strncpy(out, env, cap - 1);
        out[cap - 1] = '\0';
        return;
    }
    FILE *f = fopen("/tmp/xbulk.lan", "r");
    if (f) {
        char buf[64] = {0};
        if (fgets(buf, sizeof(buf), f)) {
            char *cut = strpbrk(buf, "/ \r\n");
            if (cut) *cut = '\0';
            if (buf[0]) {
                strncpy(out, buf, cap - 1);
                out[cap - 1] = '\0';
                fclose(f);
                return;
            }
        }
        fclose(f);
    }
    strncpy(out, "169.254.1.10", cap - 1);
    out[cap - 1] = '\0';
}

struct launch_cfg {
    int app_id;
    int width;
    int height;
    int fps;
    int bitrate_kbps;
    bool audio_on;
};

/* Fetches tokens and optional game launch config from the phone companion app on :27196. */
static int sync_from_phone(struct bstr_api *api, const char *phone_ip, bool wait_for_game,
                           struct launch_cfg *cfg) {
    char base[128];
    snprintf(base, sizeof(base), "http://%s:%d", phone_ip, PHONE_CONTROL_PORT);
    fprintf(stderr, "[phone] Connecting to XREAL Boosteroid app at %s...\n", base);

    int evfd = wait_for_game ? open("/dev/input/event0", O_RDONLY | O_NONBLOCK | O_CLOEXEC) : -1;
    /* Drain any button events left over from selecting Boosteroid in the launcher. */
    if (evfd >= 0) {
        struct input_event drain;
        while (read(evfd, &drain, sizeof(drain)) == (ssize_t)sizeof(drain)) {}
    }

    uint64_t deadline = now_ms() + (wait_for_game ? 180000ULL : 10000ULL);
    while (!g_stopping && now_ms() < deadline) {
        if (glasses_alt_pressed(evfd)) {
            g_stopping = 1;
            break;
        }
        struct http_response r;
        if (http_request("GET", base, wait_for_game ? "/launch" : "/sync",
                         NULL, NULL, true, 1500, &r) == 0) {
            if (r.status == 200 && r.body) {
                char acc[1024] = {0};
                if (json_get_string(r.body, "access_token", acc, sizeof(acc))) {
                    strncpy(api->store.access_token, acc, sizeof(api->store.access_token) - 1);
                    (void)json_get_string(r.body, "refresh_token", api->store.refresh_token, sizeof(api->store.refresh_token));
                    (void)json_get_string(r.body, "user_data", api->store.user_data, sizeof(api->store.user_data));
                    (void)json_get_string(r.body, "device_id", api->store.device_id, sizeof(api->store.device_id));
                    (void)json_get_string(r.body, "user_id", api->store.user_id, sizeof(api->store.user_id));
                    (void)json_get_string(r.body, "email", api->store.email, sizeof(api->store.email));
                    (void)api_save_session(api);
                    fprintf(stderr, "[phone] Auth synced (%s)\n",
                            api->store.email[0] ? api->store.email : "token ok");
                }
                if (cfg) {
                    int64_t v = 0;
                    if (json_get_int(r.body, "app_id", &v) && v > 0) cfg->app_id = (int)v;
                    if (json_get_int(r.body, "width", &v) && v > 0) cfg->width = (int)v;
                    if (json_get_int(r.body, "height", &v) && v > 0) cfg->height = (int)v;
                    if (json_get_int(r.body, "fps", &v) && v > 0) cfg->fps = (int)v;
                    if (json_get_int(r.body, "bitrate", &v) && v >= 0) cfg->bitrate_kbps = (int)v;
                    if (json_get_int(r.body, "audio", &v)) cfg->audio_on = (v != 0);
                }
                http_response_free(&r);
                if (!wait_for_game || (cfg && cfg->app_id > 0 && api->store.access_token[0])) {
                    if (evfd >= 0) close(evfd);
                    return 0;
                }
            } else {
                http_response_free(&r);
            }
        }
        for (int i = 0; i < 10 && !g_stopping; i++) {
            if (glasses_alt_pressed(evfd)) {
                g_stopping = 1;
                break;
            }
            usleep(50000);
        }
    }
    if (evfd >= 0) close(evfd);
    return -1;
}

struct stream_ctx {
    struct ws_client ws;
    struct fec_ctx fec;
    struct annexb_state annexb;
    struct player player;
    struct audio_out audio;
    struct input_ctx input;

    int width, height, fps, bitrate_kbps;
    bool audio_enabled;

    int video_sock;
    int audio_sock;
    pthread_t video_thread;
    pthread_t audio_thread;
    bool udp_started;
    atomic_bool quit;
    atomic_int controller_id;

    bool player_started;
    bool restart_video;
    unsigned queued;
    uint64_t draining_since;
    uint64_t last_kf_req;

    uint64_t stat_start_ms;
    uint64_t stat_frames;
    uint64_t stat_bytes;
};

static int open_udp_socket(const char *host, int port) {
    struct addrinfo hints = {.ai_family = AF_UNSPEC, .ai_socktype = SOCK_DGRAM};
    char pstr[16];
    snprintf(pstr, sizeof(pstr), "%d", port);
    struct addrinfo *res = NULL;
    if (getaddrinfo(host, pstr, &hints, &res) != 0 || !res) return -1;

    int fd = -1;
    for (struct addrinfo *ai = res; ai; ai = ai->ai_next) {
        fd = socket(ai->ai_family, ai->ai_socktype | SOCK_CLOEXEC, ai->ai_protocol);
        if (fd < 0) continue;
        if (connect(fd, ai->ai_addr, ai->ai_addrlen) == 0) break;
        close(fd);
        fd = -1;
    }
    freeaddrinfo(res);
    if (fd < 0) return -1;

    struct timeval tv = {.tv_usec = 100000};
    (void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    int rcvbuf = 512 * 1024;
    (void)setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &rcvbuf, sizeof(rcvbuf));

    const char ping[] = "ping";
    for (int i = 0; i < 10; i++) (void)send(fd, ping, sizeof(ping) - 1, 0);
    return fd;
}

static void request_keyframe(struct stream_ctx *s) {
    uint64_t now = now_ms();
    if (now - s->last_kf_req < 400) return;
    s->last_kf_req = now;
    (void)ws_send_text(&s->ws, "{\"type\":\"stream\",\"action\":\"lostkeyframe\"}");
}

static void handle_video_au(struct stream_ctx *s, const uint8_t *au, size_t len) {
    struct annexb_frame f;
    if (!annexb_process_h264(&s->annexb, au, len, &f)) return;

    if (!s->player_started) {
        if (!f.keyframe) {
            free(f.data);
            request_keyframe(s);
            return;
        }
        player_pause_dp(&s->player);
        if (player_start(&s->player) != 0) {
            free(f.data);
            atomic_store(&s->quit, true);
            return;
        }
        s->player_started = true;
        s->stat_start_ms = now_ms();
        fprintf(stderr, "[stream] First H.264 IDR (%zu B) -> MiniPlay --game\n", f.len);
    }

    if (f.sps_changed) {
        fprintf(stderr, "[stream] H.264 SPS changed; restarting MiniPlay\n");
        s->restart_video = true;
    }

    if (s->restart_video) {
        if (!f.keyframe) {
            free(f.data);
            request_keyframe(s);
            return;
        }
        s->restart_video = false;
        s->queued = 0;
        s->draining_since = 0;
        if (player_restart(&s->player) != 0) {
            free(f.data);
            atomic_store(&s->quit, true);
            return;
        }
    }

    int pending = 0;
    if (ioctl(s->player.video, TIOCOUTQ, &pending) == 0 && pending > 0) s->queued++;
    else s->queued = 0;

    if (!s->draining_since && s->queued >= 3 && !f.keyframe) {
        s->draining_since = now_ms();
    }
    if (s->draining_since) {
        if (pending && now_ms() - s->draining_since < 250) {
            free(f.data);
            return;
        }
        s->draining_since = 0;
        s->queued = 0;
        if (!f.keyframe) {
            free(f.data);
            request_keyframe(s);
            return;
        }
    }

    if (player_write(&s->player, f.data, f.len) != 0) {
        /* If MiniPlay closed (user exited on the glasses), stop the stream and return to menu. */
        usleep(20000);
        if (player_exited(&s->player)) {
            fprintf(stderr, "[stream] MiniPlay exited by user; returning to launcher menu\n");
            atomic_store(&s->quit, true);
        } else {
            s->restart_video = true;
            request_keyframe(s);
        }
    } else {
        s->stat_frames++;
        s->stat_bytes += f.len;
        uint64_t now = now_ms();
        if (now - s->stat_start_ms >= 5000) {
            double secs = (double)(now - s->stat_start_ms) / 1000.0;
            fprintf(stderr, "[stream] %.1f fps | %.1f Mbps | ping %d ms | FEC=%llu drop=%llu\n",
                    (double)s->stat_frames / secs,
                    ((double)s->stat_bytes * 8.0) / (secs * 1000000.0),
                    s->ws.last_ping_ms,
                    (unsigned long long)s->fec.fec_recovered,
                    (unsigned long long)s->fec.groups_dropped);
            s->stat_start_ms = now;
            s->stat_frames = 0;
            s->stat_bytes = 0;
        }
    }
    free(f.data);
}

static void *video_loop(void *arg) {
    struct stream_ctx *s = arg;
    uint8_t pkt[2048];
    const char keepalive[] = "{\"type\":\"keepalive\"}";
    uint64_t last_ka = now_ms();

    while (!g_stopping && !atomic_load(&s->quit)) {
        if (s->player_started && player_exited(&s->player)) {
            fprintf(stderr, "[stream] MiniPlay exited; returning to launcher menu\n");
            atomic_store(&s->quit, true);
            break;
        }
        ssize_t n = recv(s->video_sock, pkt, sizeof(pkt), 0);
        if (n > 0) {
            uint8_t *au = NULL;
            size_t au_len = fec_feed_video(&s->fec, pkt, (size_t)n, &au);
            if (au_len > 0 && au) {
                handle_video_au(s, au, au_len);
                free(au);
            }
        } else if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
            break;
        }
        uint64_t now = now_ms();
        if (now - last_ka >= 10000) {
            last_ka = now;
            (void)send(s->video_sock, keepalive, sizeof(keepalive) - 1, 0);
        }
    }
    return NULL;
}

static void *audio_loop(void *arg) {
    struct stream_ctx *s = arg;
    uint8_t pkt[2048];
    const char keepalive[] = "{\"type\":\"keepalive\"}";
    uint64_t last_ka = now_ms();

    while (!g_stopping && !atomic_load(&s->quit)) {
        ssize_t n = recv(s->audio_sock, pkt, sizeof(pkt), 0);
        if (n > 0) {
            size_t olen = 0;
            uint16_t seq = 0;
            const uint8_t *opus = rtp_parse_audio_opus(pkt, (size_t)n, &olen, &seq);
            if (opus && olen > 0) audio_submit_opus(&s->audio, opus, olen);
        } else if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
            break;
        }
        uint64_t now = now_ms();
        if (now - last_ka >= 10000) {
            last_ka = now;
            (void)send(s->audio_sock, keepalive, sizeof(keepalive) - 1, 0);
        }
    }
    return NULL;
}

static void handle_ws_msg(struct stream_ctx *s, const char *msg) {
    char type[32] = {0}, action[32] = {0};
    (void)json_get_string(msg, "type", type, sizeof(type));
    (void)json_get_string(msg, "action", action, sizeof(action));

    if (strcmp(type, "stream") == 0 && strcmp(action, "getstatus") == 0) {
        char reply[384];
        snprintf(reply, sizeof(reply),
                 "{\"type\":\"stream\",\"action\":\"status\",\"value\":\"ok\","
                 "\"params\":{\"type\":\"androidTV\",\"ver\":\"v.2.5.10.tv\","
                 "\"gpu\":\"Artosyn AR9411\",\"proto\":2,\"codec\":\"h264\","
                 "\"framerate_max\":%d,\"bitrate_max\":%d,\"hdr\":false}}",
                 s->fps, s->bitrate_kbps);
        (void)ws_send_text(&s->ws, reply);
        return;
    }

    if (strcmp(type, "stream") == 0 && strcmp(action, "key") == 0) {
        char hex[128] = {0};
        if (json_get_string(msg, "value", hex, sizeof(hex)) && fec_set_hex_key(&s->fec, hex)) {
            fprintf(stderr, "[stream] AES key installed (%zu bytes)\n", strlen(hex) / 2);
            (void)ws_send_text(&s->ws, "{\"type\":\"stream\",\"action\":\"key\",\"value\":\"ok\"}");
        }
        return;
    }

    if (strcmp(type, "settings") == 0 && strcmp(action, "udpforward") == 0 && !s->udp_started) {
        char ip[128] = {0};
        int64_t vport = 0, aport = 0;
        (void)json_get_string(msg, "ip", ip, sizeof(ip));
        (void)json_get_int(msg, "videoport", &vport);
        (void)json_get_int(msg, "audioport", &aport);
        if (ip[0] && vport > 0 && aport > 0) {
            s->video_sock = open_udp_socket(ip, (int)vport);
            s->audio_sock = open_udp_socket(ip, (int)aport);
            if (s->video_sock >= 0 && s->audio_sock >= 0) {
                s->udp_started = true;
                fprintf(stderr, "[stream] Native UDP connected %s v=%lld a=%lld\n",
                        ip, (long long)vport, (long long)aport);
                pthread_create(&s->video_thread, NULL, video_loop, s);
                pthread_create(&s->audio_thread, NULL, audio_loop, s);
            } else {
                fputs("[stream] Failed to open native UDP sockets.\n", stderr);
                atomic_store(&s->quit, true);
            }
        }
        return;
    }

    if (strcmp(type, "controller") == 0 && strcmp(action, "connected") == 0) {
        int64_t id = 0;
        if (json_get_int(msg, "id", &id) && id > 0) {
            atomic_store(&s->controller_id, (int)id);
            fprintf(stderr, "[input] Boosteroid controller registered id=%d\n", (int)id);
        }
    }
}

struct alt_watch {
    atomic_bool stop;
    pthread_t th;
    bool started;
};

static void *alt_watch_fn(void *arg) {
    struct alt_watch *w = arg;
    int fd = open("/dev/input/event0", O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return NULL;
    struct input_event ev;
    while (read(fd, &ev, sizeof(ev)) == (ssize_t)sizeof(ev)) {}
    while (!atomic_load(&w->stop) && !g_stopping) {
        if (glasses_alt_pressed(fd)) {
            g_stopping = 1;
            break;
        }
        usleep(40000);
    }
    close(fd);
    return NULL;
}

static void alt_watch_start(struct alt_watch *w) {
    memset(w, 0, sizeof(*w));
    if (pthread_create(&w->th, NULL, alt_watch_fn, w) == 0) w->started = true;
}

static void alt_watch_stop(struct alt_watch *w) {
    if (!w || !w->started) return;
    atomic_store(&w->stop, true);
    pthread_join(w->th, NULL);
    w->started = false;
}

static int run_play(struct bstr_api *api, int app_id, int width, int height, int fps,
                    int bitrate_kbps, bool audio_on, int pad_port, const char *phone_ip) {
    struct alt_watch aw;
    alt_watch_start(&aw);
    struct bstr_stream_info info;
    if (api_start_session(api, app_id, &g_stopping, &info) != 0) {
        alt_watch_stop(&aw);
        return g_stopping ? 0 : 1;
    }

    struct stream_ctx s = {0};
    s.player.video = -1;
    s.video_sock = -1;
    s.audio_sock = -1;
    s.width = width;
    s.height = height;
    s.fps = fps;
    s.bitrate_kbps = bitrate_kbps;
    s.audio_enabled = audio_on;
    atomic_store(&s.controller_id, -1);

    player_configure_env();
    fec_init(&s.fec);
    annexb_init(&s.annexb);
    audio_init(&s.audio, audio_on);
    input_init(&s.input, pad_port, phone_ip);

    char path[1536];
    snprintf(path, sizeof(path),
             "/native?%s&x=%d&y=%d&lang=en&tv=1&clientType=native&devType=tv&os=atv",
             info.signed_query, width, height);
    fprintf(stderr, "[stream] Connecting gateway %s:%d (%dx%d@%d H.264)...\n",
            info.gateway_host, info.gateway_port, width, height, fps);

    if (ws_connect(&s.ws, info.gateway_host, info.gateway_port, path, true, api->insecure, 12000) != 0) {
        alt_watch_stop(&aw);
        fputs("[stream] Gateway WebSocket connect failed.\n", stderr);
        api_stop_session(api, info.session_id);
        input_close(&s.input);
        audio_close(&s.audio);
        annexb_free(&s.annexb);
        fec_free(&s.fec);
        return g_stopping ? 0 : 1;
    }
    /* Release /dev/input/event0 before MiniPlay grabs it for live playback. */
    alt_watch_stop(&aw);

    uint64_t last_ping = 0, last_reg = 0;
    char ws_msg[4096];
    while (!g_stopping && !atomic_load(&s.quit) && s.ws.connected) {
        int n = ws_read_text(&s.ws, ws_msg, sizeof(ws_msg), 4);
        if (n > 0) handle_ws_msg(&s, ws_msg);
        else if (n < 0) break;

        uint64_t now = now_ms();
        if (now - last_ping >= 2000) {
            last_ping = now;
            (void)ws_send_ping(&s.ws);
        }
        int cid = atomic_load(&s.controller_id);
        if (cid <= 0 && now - last_reg >= 2000) {
            last_reg = now;
            (void)ws_send_text(&s.ws, "{\"type\":\"controller\",\"action\":\"connected\",\"name\":\"1\"}");
        } else if (cid > 0 && input_poll(&s.input)) {
            input_send_ws(&s.input, &s.ws, cid);
        }
    }

    atomic_store(&s.quit, true);
    int cid = atomic_load(&s.controller_id);
    if (s.ws.connected) {
        if (cid > 0) {
            char disc[96];
            snprintf(disc, sizeof(disc), "{\"type\":\"controller\",\"action\":\"disconnected\",\"id\":%d}", cid);
            (void)ws_send_text(&s.ws, disc);
        }
        (void)ws_send_text(&s.ws, "{\"type\":\"settings\",\"action\":\"terminating\"}");
    }
    ws_close(&s.ws);
    if (s.udp_started) {
        shutdown(s.video_sock, SHUT_RDWR);
        shutdown(s.audio_sock, SHUT_RDWR);
        pthread_join(s.video_thread, NULL);
        pthread_join(s.audio_thread, NULL);
    }
    if (s.video_sock >= 0) close(s.video_sock);
    if (s.audio_sock >= 0) close(s.audio_sock);
    if (s.player_started) (void)player_finish(&s.player, 1);
    player_restore_dp(&s.player);
    input_close(&s.input);
    audio_close(&s.audio);
    annexb_free(&s.annexb);
    fec_free(&s.fec);
    api_stop_session(api, info.session_id);
    return 0;
}

static void usage(FILE *out) {
    fputs("xreal-boosteroid - Native ultra-light Boosteroid client for XREAL One Pro\n"
          "Usage:\n"
          "  xreal-boosteroid companion [PHONE_IP]          Sync login+game from phone app & play\n"
          "  xreal-boosteroid sync [PHONE_IP]               Sync Boosteroid tokens from phone app\n"
          "  xreal-boosteroid login                         QR / browser login from CLI\n"
          "  xreal-boosteroid login-pass EMAIL PASSWORD     Email/password login\n"
          "  xreal-boosteroid token ACCESS [REFRESH]        Save token directly\n"
          "  xreal-boosteroid games                         List installed games\n"
          "  xreal-boosteroid search QUERY                  Search Boostore catalog\n"
          "  xreal-boosteroid play APP_ID [1080p|720p] [60|30] [--no-audio] [--bitrate KBPS]\n"
          "  xreal-boosteroid last [1080p|720p]             Launch last played game\n"
          "  xreal-boosteroid replay < video.h264           Test H.264 MiniPlay path\n",
          out);
}

int main(int argc, char **argv) {
    umask(077);
    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    signal(SIGPIPE, SIG_IGN);

    if (argc < 2 || strcmp(argv[1], "--help") == 0 || strcmp(argv[1], "-h") == 0) {
        usage(stdout);
        return 0;
    }
    if (strcmp(argv[1], "replay") == 0) return player_replay();

    const char *state_dir = getenv("XREAL_BOOSTEROID_STATE");
    const char *base_url = getenv("XREAL_BOOSTEROID_URL");
    bool insecure = getenv("XREAL_TLS_INSECURE") && getenv("XREAL_TLS_INSECURE")[0] == '1';
    int pad_port = PHONE_PAD_PORT;
    const char *env_pad = getenv("XREAL_PAD_PORT");
    if (env_pad && *env_pad) pad_port = atoi(env_pad);

    char phone_ip[64];
    detect_phone_ip(NULL, phone_ip, sizeof(phone_ip));

    struct bstr_api api;
    api_init(&api, base_url, state_dir, insecure);
    (void)api_load_session(&api);

    if (strcmp(argv[1], "sync") == 0) {
        if (argc >= 3) detect_phone_ip(argv[2], phone_ip, sizeof(phone_ip));
        return sync_from_phone(&api, phone_ip, false, NULL) == 0 ? 0 : 1;
    }
    if (strcmp(argv[1], "companion") == 0) {
        if (argc >= 3) detect_phone_ip(argv[2], phone_ip, sizeof(phone_ip));
        struct launch_cfg cfg = {.app_id = api.store.last_app_id, .width = 1920, .height = 1080,
                                 .fps = 60, .bitrate_kbps = 0, .audio_on = true};
        if (sync_from_phone(&api, phone_ip, true, &cfg) != 0) {
            if (g_stopping) return 0;
            if (api.store.access_token[0] && api.store.last_app_id > 0) {
                fprintf(stderr, "[phone] Phone app not responding; launching last game %d\n",
                        api.store.last_app_id);
                cfg.app_id = api.store.last_app_id;
            } else {
                fputs("[phone] Open XREAL Boosteroid on your phone, log in and pick a game.\n", stderr);
                return 1;
            }
        }
        return run_play(&api, cfg.app_id, cfg.width, cfg.height, cfg.fps,
                        cfg.bitrate_kbps, cfg.audio_on, pad_port, phone_ip);
    }
    if (strcmp(argv[1], "login") == 0) {
        return api_login_qr(&api, &g_stopping);
    }
    if (strcmp(argv[1], "login-pass") == 0 && argc >= 4) {
        return api_login_password(&api, argv[2], argv[3]);
    }
    if (strcmp(argv[1], "token") == 0 && argc >= 3) {
        strncpy(api.store.access_token, argv[2], sizeof(api.store.access_token) - 1);
        if (argc >= 4) strncpy(api.store.refresh_token, argv[3], sizeof(api.store.refresh_token) - 1);
        (void)api_fetch_profile(&api);
        return api_save_session(&api) ? 0 : 1;
    }
    if (strcmp(argv[1], "games") == 0) {
        return api_list_games(&api, NULL);
    }
    if (strcmp(argv[1], "search") == 0 && argc >= 3) {
        return api_list_games(&api, argv[2]);
    }
    if (strcmp(argv[1], "play") == 0 || strcmp(argv[1], "last") == 0) {
        int app_id = 0;
        int arg_i = 2;
        if (strcmp(argv[1], "last") == 0) {
            app_id = api.store.last_app_id;
            if (app_id <= 0) {
                fputs("No last game saved. Run: xreal-boosteroid play APP_ID\n", stderr);
                return 1;
            }
        } else {
            if (argc < 3) { usage(stderr); return 2; }
            app_id = atoi(argv[2]);
            arg_i = 3;
        }
        int width = 1920, height = 1080, fps = 60, bitrate = 0;
        bool audio_on = true;
        for (int i = arg_i; i < argc; i++) {
            if (strcmp(argv[i], "720p") == 0) { width = 1280; height = 720; }
            else if (strcmp(argv[i], "1080p") == 0) { width = 1920; height = 1080; }
            else if (strcmp(argv[i], "30") == 0) { fps = 30; }
            else if (strcmp(argv[i], "60") == 0) { fps = 60; }
            else if (strcmp(argv[i], "--no-audio") == 0) { audio_on = false; }
            else if (strcmp(argv[i], "--bitrate") == 0 && i + 1 < argc) { bitrate = atoi(argv[++i]); }
        }
        return run_play(&api, app_id, width, height, fps, bitrate, audio_on, pad_port, phone_ip);
    }

    usage(stderr);
    return 2;
}
