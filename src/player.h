#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <sys/types.h>

#define GAME_PLAYER_PATH "/usrdata/opt/packages/steamlink/xreal_miniplay"
#define DEFAULT_PLAYER_PATH "/usrdata/opt/packages/player/xreal_miniplay"

struct player {
    pid_t pid;
    int video;
    int keys;
    bool owns_dp_pause;
};

void player_configure_env(void);
int player_start(struct player *p);
int player_write(struct player *p, const void *data, size_t size);
int player_restart(struct player *p);
bool player_exited(struct player *p);
int player_finish(struct player *p, int abort_playback);
int player_replay(void);
void player_pause_dp(struct player *p);
void player_restore_dp(struct player *p);
