#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define BSTR_DEFAULT_BASE_URL "https://cloud.boosteroid.com"
#define BSTR_DEFAULT_STATE_DIR "/usrdata/opt/var/boosteroid"

struct bstr_session_store {
    char access_token[1024];
    char refresh_token[1024];
    char user_data[1024];
    char device_id[64];
    char user_id[64];
    char email[128];
    int last_app_id;
};

struct bstr_stream_info {
    char session_id[128];
    char gateway_host[256];
    int gateway_port;
    char signed_query[1024];
};

struct bstr_api {
    char base_url[256];
    char state_dir[256];
    bool insecure;
    struct bstr_session_store store;
};

void api_init(struct bstr_api *api, const char *base_url, const char *state_dir, bool insecure);
bool api_load_session(struct bstr_api *api);
bool api_save_session(const struct bstr_api *api);

/* Interactive QR / browser login: prints URL and polls until approved or stopping. */
int api_login_qr(struct bstr_api *api, volatile int *stopping);
int api_login_password(struct bstr_api *api, const char *email, const char *password);
bool api_fetch_profile(struct bstr_api *api);
int api_list_games(struct bstr_api *api, const char *search_query);

/* Allocates VM (enqueue -> queue WS + REST fallback -> start -> details). Returns 0 on success. */
int api_start_session(struct bstr_api *api, int app_id, volatile int *stopping,
                      struct bstr_stream_info *out);
void api_stop_session(struct bstr_api *api, const char *session_id);
