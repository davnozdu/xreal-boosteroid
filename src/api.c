#include "api.h"
#include "json.h"
#include "tls.h"
#include "ws.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define BSTR_USER_AGENT "BoosteroidAndroidTVClient v.2.5.10.tv; Android 14; XREAL One Pro"
#define BSTR_CLIENT_ID 6

static uint64_t api_now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)ts.tv_nsec / 1000000ULL;
}

static void make_uuid_v4(char out[37]) {
    uint8_t b[16] = {0};
    int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (fd >= 0) {
        (void)read(fd, b, sizeof(b));
        close(fd);
    } else {
        for (int i = 0; i < 16; i++) b[i] = (uint8_t)(rand() & 0xff);
    }
    b[6] = (uint8_t)((b[6] & 0x0fU) | 0x40U);
    b[8] = (uint8_t)((b[8] & 0x3fU) | 0x80U);
    snprintf(out, 37,
             "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
             b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7],
             b[8], b[9], b[10], b[11], b[12], b[13], b[14], b[15]);
}

static void url_encode(const char *src, char *dst, size_t cap) {
    static const char hex[] = "0123456789ABCDEF";
    size_t w = 0;
    for (const unsigned char *s = (const unsigned char *)src; *s && w + 1 < cap; s++) {
        if (isalnum(*s) || *s == '-' || *s == '_' || *s == '.' || *s == '~') {
            dst[w++] = (char)*s;
        } else if (w + 3 < cap) {
            dst[w++] = '%';
            dst[w++] = hex[*s >> 4];
            dst[w++] = hex[*s & 0x0f];
        } else {
            break;
        }
    }
    dst[w] = '\0';
}

void api_init(struct bstr_api *api, const char *base_url, const char *state_dir, bool insecure) {
    memset(api, 0, sizeof(*api));
    strncpy(api->base_url, (base_url && *base_url) ? base_url : BSTR_DEFAULT_BASE_URL,
            sizeof(api->base_url) - 1);
    size_t blen = strlen(api->base_url);
    while (blen > 0 && api->base_url[blen - 1] == '/') api->base_url[--blen] = '\0';
    strncpy(api->state_dir, (state_dir && *state_dir) ? state_dir : BSTR_DEFAULT_STATE_DIR,
            sizeof(api->state_dir) - 1);
    api->insecure = insecure;
    make_uuid_v4(api->store.device_id);
}

static void session_path(const struct bstr_api *api, char *out, size_t cap) {
    snprintf(out, cap, "%s/session.json", api->state_dir);
}

bool api_load_session(struct bstr_api *api) {
    char path[320];
    session_path(api, path, sizeof(path));
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    char buf[8192];
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = '\0';

    (void)json_get_string(buf, "access_token", api->store.access_token, sizeof(api->store.access_token));
    (void)json_get_string(buf, "refresh_token", api->store.refresh_token, sizeof(api->store.refresh_token));
    (void)json_get_string(buf, "user_data", api->store.user_data, sizeof(api->store.user_data));
    char dev[64];
    if (json_get_string(buf, "device_id", dev, sizeof(dev))) {
        strncpy(api->store.device_id, dev, sizeof(api->store.device_id) - 1);
    }
    (void)json_get_string(buf, "user_id", api->store.user_id, sizeof(api->store.user_id));
    (void)json_get_string(buf, "email", api->store.email, sizeof(api->store.email));
    int64_t last_id = 0;
    if (json_get_int(buf, "last_app_id", &last_id)) api->store.last_app_id = (int)last_id;
    return api->store.access_token[0] != '\0';
}

bool api_save_session(const struct bstr_api *api) {
    if (mkdir(api->state_dir, 0700) != 0 && errno != EEXIST) return false;
    char path[320], tmp[352];
    session_path(api, path, sizeof(path));
    snprintf(tmp, sizeof(tmp), "%s.XXXXXX", path);
    int fd = mkstemp(tmp);
    if (fd < 0) return false;
    (void)fchmod(fd, 0600);

    char e_acc[2048], e_ref[2048], e_ud[2048], e_dev[128], e_uid[128], e_mail[256];
    json_escape(api->store.access_token, e_acc, sizeof(e_acc));
    json_escape(api->store.refresh_token, e_ref, sizeof(e_ref));
    json_escape(api->store.user_data, e_ud, sizeof(e_ud));
    json_escape(api->store.device_id, e_dev, sizeof(e_dev));
    json_escape(api->store.user_id, e_uid, sizeof(e_uid));
    json_escape(api->store.email, e_mail, sizeof(e_mail));

    char out[8192];
    int len = snprintf(out, sizeof(out),
                       "{\"access_token\":\"%s\",\"refresh_token\":\"%s\","
                       "\"user_data\":\"%s\",\"device_id\":\"%s\","
                       "\"user_id\":\"%s\",\"email\":\"%s\",\"last_app_id\":%d}\n",
                       e_acc, e_ref, e_ud, e_dev, e_uid, e_mail, api->store.last_app_id);
    bool ok = len > 0 && (size_t)len < sizeof(out) &&
              write(fd, out, (size_t)len) == (ssize_t)len && fsync(fd) == 0;
    if (close(fd) != 0) ok = false;
    if (ok) ok = (rename(tmp, path) == 0);
    if (!ok) unlink(tmp);
    return ok;
}

static void build_headers(const struct bstr_api *api, bool with_auth, bool json_body,
                          char *out, size_t cap) {
    int n = snprintf(out, cap,
                     "Accept: application/json\r\n"
                     "User-Agent: %s\r\n"
                     "Device-Name: XREAL One Pro\r\n"
                     "Device-Uniq-Id: %s\r\n"
                     "Nonce: 0\r\n"
                     "Cookie: boosteroid_entrypoint_source=1;boosteroid_entrypoint_page=1\r\n",
                     BSTR_USER_AGENT, api->store.device_id);
    if (n < 0 || (size_t)n >= cap) return;
    size_t pos = (size_t)n;
    if (json_body) {
        pos += (size_t)snprintf(out + pos, cap - pos, "Content-Type: application/json\r\n");
    }
    if (with_auth && api->store.access_token[0]) {
        const char *tok = api->store.access_token;
        if (strncasecmp(tok, "bearer ", 7) == 0) tok += 7;
        pos += (size_t)snprintf(out + pos, cap - pos, "Authorization: Bearer %s\r\n", tok);
    }
    if (with_auth && api->store.user_data[0]) {
        pos += (size_t)snprintf(out + pos, cap - pos, "Authorization-Data: %s\r\n", api->store.user_data);
    }
}

static bool api_refresh_token(struct bstr_api *api) {
    if (!api->store.refresh_token[0]) return false;
    char hdr[1024], e_ref[2048], body[2100];
    build_headers(api, false, true, hdr, sizeof(hdr));
    json_escape(api->store.refresh_token, e_ref, sizeof(e_ref));
    snprintf(body, sizeof(body), "{\"refresh_token\":\"%s\"}", e_ref);

    struct http_response r;
    if (http_request("POST", api->base_url, "/api/v1/auth/refresh-token", hdr, body,
                     api->insecure, 12000, &r) != 0) return false;
    bool ok = false;
    if (r.status >= 200 && r.status < 300 && r.body) {
        char acc[1024];
        if (json_find_string(r.body, "access_token", acc, sizeof(acc))) {
            strncpy(api->store.access_token, acc, sizeof(api->store.access_token) - 1);
            (void)json_find_string(r.body, "refresh_token", api->store.refresh_token, sizeof(api->store.refresh_token));
            (void)api_save_session(api);
            ok = true;
        }
    }
    http_response_free(&r);
    return ok;
}

static int api_http_authed(struct bstr_api *api, const char *method, const char *path,
                           const char *body, struct http_response *resp) {
    char hdr[3584];
    build_headers(api, true, body && *body, hdr, sizeof(hdr));
    int rc = http_request(method, api->base_url, path, hdr, body, api->insecure, 15000, resp);
    if (rc == 0 && resp->status == 401 && api_refresh_token(api)) {
        http_response_free(resp);
        build_headers(api, true, body && *body, hdr, sizeof(hdr));
        rc = http_request(method, api->base_url, path, hdr, body, api->insecure, 15000, resp);
    }
    return rc;
}

static bool accept_auth_json(struct bstr_api *api, const char *body) {
    if (!body) return false;
    char acc[1024] = {0};
    if (!json_find_string(body, "access_token", acc, sizeof(acc))) return false;
    strncpy(api->store.access_token, acc, sizeof(api->store.access_token) - 1);
    (void)json_find_string(body, "refresh_token", api->store.refresh_token, sizeof(api->store.refresh_token));
    if (!json_find_string(body, "authorization_data", api->store.user_data, sizeof(api->store.user_data))) {
        (void)json_find_string(body, "user_data", api->store.user_data, sizeof(api->store.user_data));
    }
    return true;
}

int api_login_qr(struct bstr_api *api, volatile int *stopping) {
    char code[37];
    make_uuid_v4(code);
    fprintf(stderr, "\n=== Boosteroid QR / Browser Login ===\n");
    fprintf(stderr, "Open this URL on your phone or PC and approve login:\n");
    fprintf(stderr, "  %s/api/v1/auth/login/qr-code/validate?auth-code=%s\n\n", api->base_url, code);
    fprintf(stderr, "Waiting for approval...\n");

    char hdr[1024], body[256];
    build_headers(api, false, true, hdr, sizeof(hdr));
    snprintf(body, sizeof(body), "{\"auth-code\":\"%s\",\"clientId\":%d}", code, BSTR_CLIENT_ID);

    uint64_t deadline = api_now_ms() + 300000ULL;
    while ((!stopping || !*stopping) && api_now_ms() < deadline) {
        struct http_response r;
        if (http_request("POST", api->base_url, "/api/v1/auth/login/qr-code/sync", hdr, body,
                         api->insecure, 12000, &r) == 0) {
            if (r.status == 200 && accept_auth_json(api, r.body)) {
                http_response_free(&r);
                (void)api_fetch_profile(api);
                (void)api_save_session(api);
                fprintf(stderr, "Login succeeded! Account: %s\n",
                        api->store.email[0] ? api->store.email : api->store.user_id);
                return 0;
            }
            if (r.status == 422) {
                http_response_free(&r);
                fputs("Login code expired.\n", stderr);
                return 1;
            }
            if (r.status != 401 && r.status != 202 && r.status != 204) {
                fprintf(stderr, "Login HTTP %d\n", r.status);
                http_response_free(&r);
                return 1;
            }
            http_response_free(&r);
        }
        for (int i = 0; i < 25 && (!stopping || !*stopping); i++) usleep(100000);
    }
    return 1;
}

int api_login_password(struct bstr_api *api, const char *email, const char *password) {
    char hdr[1024], e_mail[256], e_pass[256], body[640];
    build_headers(api, false, true, hdr, sizeof(hdr));
    json_escape(email, e_mail, sizeof(e_mail));
    json_escape(password, e_pass, sizeof(e_pass));
    snprintf(body, sizeof(body), "{\"email\":\"%s\",\"password\":\"%s\",\"clientId\":%d}",
             e_mail, e_pass, BSTR_CLIENT_ID);

    struct http_response r;
    if (http_request("POST", api->base_url, "/api/v1/auth/login", hdr, body,
                     api->insecure, 15000, &r) != 0) {
        fputs("Network error during login.\n", stderr);
        return 1;
    }
    bool ok = (r.status >= 200 && r.status < 300) && accept_auth_json(api, r.body);
    if (!ok) fprintf(stderr, "Login failed (HTTP %d)\n", r.status);
    http_response_free(&r);
    if (!ok) return 1;
    (void)api_fetch_profile(api);
    (void)api_save_session(api);
    fprintf(stderr, "Login succeeded! Account: %s\n",
            api->store.email[0] ? api->store.email : api->store.user_id);
    return 0;
}

bool api_fetch_profile(struct bstr_api *api) {
    struct http_response r;
    if (api_http_authed(api, "GET", "/api/v1/user", NULL, &r) != 0) return false;
    bool ok = false;
    if (r.status == 200 && r.body) {
        (void)json_find_string(r.body, "id", api->store.user_id, sizeof(api->store.user_id));
        (void)json_find_string(r.body, "email", api->store.email, sizeof(api->store.email));
        ok = api->store.user_id[0] != '\0';
    }
    http_response_free(&r);
    return ok;
}

static void print_game_cb(const char *obj, size_t len, void *user) {
    int *count = user;
    char *copy = malloc(len + 1);
    if (!copy) return;
    memcpy(copy, obj, len);
    copy[len] = '\0';

    int64_t id = 0;
    if (!json_find_int(copy, "id", &id)) (void)json_find_int(copy, "appId", &id);
    char name[160] = {0};
    if (!json_find_string(copy, "name", name, sizeof(name))) {
        (void)json_find_string(copy, "title", name, sizeof(name));
    }
    if (id > 0 && name[0]) {
        printf("%6lld  %s\n", (long long)id, name);
        (*count)++;
    }
    free(copy);
}

int api_list_games(struct bstr_api *api, const char *search_query) {
    char path[384];
    if (search_query && *search_query) {
        char q[256];
        url_encode(search_query, q, sizeof(q));
        snprintf(path, sizeof(path), "/api/v1/boostore/applications/search?name=%s", q);
    } else {
        snprintf(path, sizeof(path), "/api/v1/boostore/applications/installed?page=1&paginate=100");
    }
    struct http_response r;
    if (api_http_authed(api, "GET", path, NULL, &r) != 0) {
        fputs("Failed to fetch games.\n", stderr);
        return 1;
    }
    if (r.status != 200 || !r.body) {
        fprintf(stderr, "Games request failed (HTTP %d)\n", r.status);
        http_response_free(&r);
        return 1;
    }
    static const char *const keys[] = {"data", "applications", "games", "installed", "items", NULL};
    int count = 0;
    json_foreach_array_object(r.body, keys, print_game_cb, &count);
    fprintf(stderr, "Total games: %d\n", count);
    http_response_free(&r);
    return 0;
}

static void clean_gateway_host_port(const char *raw, char *host, size_t cap, int *port) {
    const char *p = raw;
    if (strncmp(p, "wss://", 6) == 0) p += 6;
    else if (strncmp(p, "https://", 8) == 0) p += 8;
    else if (strncmp(p, "ws://", 5) == 0) p += 5;
    else if (strncmp(p, "http://", 7) == 0) p += 7;
    const char *slash = strchr(p, '/');
    size_t len = slash ? (size_t)(slash - p) : strlen(p);
    const char *colon = memchr(p, ':', len);
    *port = 443;
    if (colon) {
        size_t hlen = (size_t)(colon - p);
        if (hlen >= cap) hlen = cap - 1;
        memcpy(host, p, hlen);
        host[hlen] = '\0';
        *port = atoi(colon + 1);
    } else {
        if (len >= cap) len = cap - 1;
        memcpy(host, p, len);
        host[len] = '\0';
    }
}

static int start_session_impl(struct bstr_api *api, int app_id, volatile int *stopping,
                              bool allow_requeue, struct bstr_stream_info *out) {
    memset(out, 0, sizeof(*out));
    if (!api->store.access_token[0]) {
        fputs("Not logged in. Run: xreal-boosteroid login\n", stderr);
        return -1;
    }
    if (!api->store.user_id[0]) (void)api_fetch_profile(api);

    /* Open realtime queue WebSocket */
    struct ws_client qws = {0};
    bool qws_open = false;
    if (api->store.user_id[0]) {
        char host[256];
        int port = 443;
        bool use_tls = true;
        if (parse_base_url(api->base_url, host, sizeof(host), &port, &use_tls) == 0) {
            const char *tok = api->store.access_token;
            if (strncasecmp(tok, "bearer ", 7) == 0) tok += 7;
            char e_uid[128], e_tok[1536], path[1800];
            url_encode(api->store.user_id, e_uid, sizeof(e_uid));
            url_encode(tok, e_tok, sizeof(e_tok));
            snprintf(path, sizeof(path), "/ws?uid=%s&token=%s", e_uid, e_tok);
            if (ws_connect(&qws, host, port, path, use_tls, api->insecure, 6000) == 0) {
                qws_open = true;
            }
        }
    }

    char app_body[64];
    snprintf(app_body, sizeof(app_body), "{\"appId\":%d}", app_id);
    fprintf(stderr, "[api] Enqueueing appId=%d...\n", app_id);
    struct http_response r;
    if (api_http_authed(api, "POST", "/api/v2/streaming/session/enqueue", app_body, &r) != 0 ||
        r.status < 200 || r.status >= 300) {
        fprintf(stderr, "[api] Enqueue failed (HTTP %d)\n", r.status);
        http_response_free(&r);
        if (qws_open) ws_close(&qws);
        return -1;
    }

    char session_token[256] = {0};
    char session_id[128] = {0};
    if (r.body) {
        if (!json_find_string(r.body, "sessionToken", session_token, sizeof(session_token))) {
            (void)json_find_string(r.body, "token", session_token, sizeof(session_token));
        }
        (void)json_find_string(r.body, "sessionId", session_id, sizeof(session_id));
    }
    http_response_free(&r);

    uint64_t deadline = api_now_ms() + 180000ULL;
    uint64_t next_poll = api_now_ms();
    uint64_t next_ping = api_now_ms() + 5000ULL;
    char ws_msg[4096];

    while ((!stopping || !*stopping) && !session_token[0] && !session_id[0] && api_now_ms() < deadline) {
        if (qws_open && qws.connected) {
            int n = ws_read_text(&qws, ws_msg, sizeof(ws_msg), 120);
            if (n > 0) {
                char type[32] = {0}, action[32] = {0};
                (void)json_find_string(ws_msg, "type", type, sizeof(type));
                (void)json_find_string(ws_msg, "action", action, sizeof(action));
                if (strcmp(type, "queues") == 0) {
                    if (strcmp(action, "state") == 0) {
                        int64_t pos = 0, eta = 0;
                        (void)json_find_int(ws_msg, "position", &pos);
                        (void)json_find_int(ws_msg, "eta", &eta);
                        fprintf(stderr, "[api] Queue position=%lld eta=%llds\n",
                                (long long)pos, (long long)eta);
                    } else if (strcmp(action, "start") == 0) {
                        if (!json_find_string(ws_msg, "sessionToken", session_token, sizeof(session_token))) {
                            (void)json_find_string(ws_msg, "token", session_token, sizeof(session_token));
                        }
                        (void)json_find_string(ws_msg, "sessionId", session_id, sizeof(session_id));
                    } else if (strcmp(action, "canceled") == 0 || strcmp(action, "unavailable") == 0) {
                        fputs("[api] Queue request canceled by Boosteroid.\n", stderr);
                        ws_close(&qws);
                        return -1;
                    }
                }
            } else if (n < 0) {
                ws_close(&qws);
                qws_open = false;
            }
            if (qws_open && api_now_ms() >= next_ping) {
                (void)ws_send_text(&qws, "{\"type\":\"ping\"}");
                next_ping = api_now_ms() + 5000ULL;
            }
        }
        if (api_now_ms() >= next_poll) {
            static const char *const eps[] = {
                "/api/v1/streaming/user/last-session/live",
                "/api/v1/streaming/user/active-sessions"
            };
            for (int i = 0; i < 2 && !session_token[0] && !session_id[0]; i++) {
                struct http_response pr;
                if (api_http_authed(api, "GET", eps[i], NULL, &pr) == 0 && pr.status == 200 && pr.body) {
                    if (!json_find_string(pr.body, "sessionToken", session_token, sizeof(session_token))) {
                        (void)json_find_string(pr.body, "token", session_token, sizeof(session_token));
                    }
                    (void)json_find_string(pr.body, "sessionId", session_id, sizeof(session_id));
                }
                http_response_free(&pr);
            }
            next_poll = api_now_ms() + 2000ULL;
        }
        if (!session_token[0] && !session_id[0]) usleep(50000);
    }
    if (qws_open) ws_close(&qws);
    if (stopping && *stopping) return -1;

    if (session_token[0]) {
        fprintf(stderr, "[api] Confirming VM session...\n");
        char e_tok[512], sbody[640];
        json_escape(session_token, e_tok, sizeof(e_tok));
        snprintf(sbody, sizeof(sbody), "{\"appId\":%d,\"sessionToken\":\"%s\"}", app_id, e_tok);
        struct http_response sr;
        if (api_http_authed(api, "POST", "/api/v2/streaming/session/start", sbody, &sr) != 0) {
            return -1;
        }
        int64_t err_code = 0;
        if (sr.body) (void)json_find_int(sr.body, "error_code", &err_code);
        if (sr.status >= 200 && sr.status < 300 && sr.body) {
            (void)json_find_string(sr.body, "sessionId", session_id, sizeof(session_id));
            http_response_free(&sr);
        } else if (err_code == 340005 && allow_requeue) {
            http_response_free(&sr);
            struct http_response dq;
            if (api_http_authed(api, "POST", "/api/v2/streaming/session/dequeue", "{}", &dq) == 0)
                http_response_free(&dq);
            return start_session_impl(api, app_id, stopping, false, out);
        } else if (err_code == 340006) {
            http_response_free(&sr);
            struct http_response v1;
            if (api_http_authed(api, "POST", "/api/v1/streaming/session/start", app_body, &v1) == 0 &&
                v1.status >= 200 && v1.status < 300 && v1.body) {
                (void)json_find_string(v1.body, "sessionId", session_id, sizeof(session_id));
            }
            http_response_free(&v1);
        } else {
            fprintf(stderr, "[api] Session start failed (HTTP %d, code=%lld)\n",
                    sr.status, (long long)err_code);
            http_response_free(&sr);
            return -1;
        }
    }

    if (!session_id[0]) {
        fputs("[api] Boosteroid did not return sessionId.\n", stderr);
        return -1;
    }
    strncpy(out->session_id, session_id, sizeof(out->session_id) - 1);

    fprintf(stderr, "[api] Session %s ready; fetching signed gateway...\n", session_id);
    char e_sid[256], det_path[320];
    url_encode(session_id, e_sid, sizeof(e_sid));
    snprintf(det_path, sizeof(det_path), "/api/v1/streaming/session/details?session=%s", e_sid);

    uint64_t det_deadline = api_now_ms() + 60000ULL;
    while ((!stopping || !*stopping) && api_now_ms() < det_deadline) {
        struct http_response dr;
        if (api_http_authed(api, "POST", det_path, "", &dr) == 0 &&
            dr.status >= 200 && dr.status < 300 && dr.body) {
            char gw[256] = {0}, qs[1024] = {0};
            if (!json_find_string(dr.body, "gw", gw, sizeof(gw))) {
                (void)json_find_string(dr.body, "gateway", gw, sizeof(gw));
            }
            if (!json_find_string(dr.body, "queryString", qs, sizeof(qs))) {
                (void)json_find_string(dr.body, "query_string", qs, sizeof(qs));
            }
            if (gw[0] && qs[0]) {
                clean_gateway_host_port(gw, out->gateway_host, sizeof(out->gateway_host), &out->gateway_port);
                const char *q = qs[0] == '?' ? qs + 1 : qs;
                strncpy(out->signed_query, q, sizeof(out->signed_query) - 1);
                http_response_free(&dr);
                api->store.last_app_id = app_id;
                (void)api_save_session(api);
                return 0;
            }
        }
        http_response_free(&dr);
        for (int i = 0; i < 15 && (!stopping || !*stopping); i++) usleep(100000);
    }
    fputs("[api] Timed out waiting for signed gateway.\n", stderr);
    return -1;
}

int api_start_session(struct bstr_api *api, int app_id, volatile int *stopping,
                      struct bstr_stream_info *out) {
    return start_session_impl(api, app_id, stopping, true, out);
}

void api_stop_session(struct bstr_api *api, const char *session_id) {
    if (!api || !api->store.access_token[0]) return;
    if (session_id && *session_id) {
        char e_sid[256], body[320];
        json_escape(session_id, e_sid, sizeof(e_sid));
        snprintf(body, sizeof(body), "{\"sessionId\":\"%s\"}", e_sid);
        struct http_response r;
        if (api_http_authed(api, "POST", "/api/v1/streaming/session/finish", body, &r) == 0)
            http_response_free(&r);
    }
    struct http_response dq;
    if (api_http_authed(api, "POST", "/api/v2/streaming/session/dequeue", "{}", &dq) == 0)
        http_response_free(&dq);
}
