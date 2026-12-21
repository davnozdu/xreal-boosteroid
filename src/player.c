#include "player.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <unistd.h>

static bool change_dp_mode(const char *before, const char *after) {
    int fd = open("/tmp/dp.mode", O_RDWR | O_CLOEXEC);
    if (fd < 0) return false;
    char buf[8];
    size_t len = strlen(after);
    bool changed = read(fd, buf, sizeof(buf)) == (ssize_t)strlen(before) &&
                   memcmp(buf, before, strlen(before)) == 0 &&
                   pwrite(fd, after, len, 0) == (ssize_t)len;
    if (changed && len < strlen(before)) (void)ftruncate(fd, (off_t)len);
    close(fd);
    return changed;
}

void player_pause_dp(struct player *p) {
    if (p && !p->owns_dp_pause) {
        p->owns_dp_pause = change_dp_mode("on\n", "off\n");
    }
}

void player_restore_dp(struct player *p) {
    if (p && p->owns_dp_pause) {
        (void)change_dp_mode("off\n", "on\n");
        p->owns_dp_pause = false;
    }
}

void player_configure_env(void) {
    bool fast = access(GAME_PLAYER_PATH, X_OK) == 0;
    if (fast) {
        setenv("XREAL_PLAYER", GAME_PLAYER_PATH, 0);
        setenv("XREAL_STEAM_AU", "1", 1);
    }
    setenv("XREAL_LIVE_ZERO", fast ? "1" : "0", 0);
    setenv("XREAL_VDEC_PENDING", fast ? "1" : "6", 0);
    setenv("XREAL_LIVE_AUD", "0", 0);
}

static void release_keys(struct player *p) {
    if (p->keys > STDERR_FILENO) close(p->keys);
    p->keys = 0;
}

static int start_decoder(struct player *p) {
    int link[2];
    struct timeval deadline = {.tv_sec = 2};
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, link) < 0) return -1;
    if (setsockopt(link[0], SOL_SOCKET, SO_SNDTIMEO, &deadline, sizeof(deadline)) < 0) {
        close(link[0]);
        close(link[1]);
        return -1;
    }
    const char *path = getenv("XREAL_PLAYER");
    if (!path || !*path) {
        path = access(GAME_PLAYER_PATH, X_OK) == 0 ? GAME_PLAYER_PATH : DEFAULT_PLAYER_PATH;
    }
    int retained = p->keys > STDERR_FILENO;
    if (!retained && getenv("XREAL_STEAM_AU")) {
        int fd = open("/dev/input/event0", O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd > STDERR_FILENO) p->keys = fd;
        else if (fd >= 0) close(fd);
    }

    pid_t pid = fork();
    if (pid == 0) {
        close(link[0]);
        if (dup2(link[1], STDIN_FILENO) < 0) _exit(126);
        if (link[1] != STDIN_FILENO) close(link[1]);
        if (fcntl(STDIN_FILENO, F_SETFD, 0) < 0 || setenv("XREAL_LIVE", "1", 1) < 0) _exit(126);
        setenv("LD_LIBRARY_PATH", "/lib:/usr/lib:/usrdata/pilot/bin", 1);
        if (p->keys > STDERR_FILENO) {
            char key_fd[32];
            snprintf(key_fd, sizeof(key_fd), "%s%d", retained ? "held:" : "open:", p->keys);
            if (fcntl(p->keys, F_SETFD, 0) < 0 || setenv("XREAL_STEAM_BUTTONS", key_fd, 1) < 0) _exit(126);
        } else {
            unsetenv("XREAL_STEAM_BUTTONS");
        }
        execl(path, path, "--game", "--stretch", "--no-audio", "pipe:0", (char *)NULL);
        perror(path);
        _exit(127);
    }
    close(link[1]);
    if (pid < 0) {
        close(link[0]);
        return -1;
    }
    p->video = link[0];
    p->pid = pid;
    return 0;
}

int player_start(struct player *p) {
    int rc = start_decoder(p);
    if (rc) release_keys(p);
    return rc;
}

int player_write(struct player *p, const void *data, size_t size) {
    const unsigned char *cur = data;
    while (size) {
        ssize_t n = send(p->video, cur, size, MSG_NOSIGNAL);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return -1;
        cur += n;
        size -= (size_t)n;
    }
    return 0;
}

static int finish_decoder(struct player *p, int abort_playback) {
    if (p->pid <= 0) return 0;
    if (abort_playback) kill(p->pid, SIGTERM);
    close(p->video);
    int status = 0;
    pid_t res;
    if (abort_playback) {
        for (int i = 0; i < 300; i++) {
            res = waitpid(p->pid, &status, WNOHANG);
            if (res > 0 || (res < 0 && errno != EINTR)) goto done;
            usleep(10000);
        }
        kill(p->pid, SIGKILL);
    }
    do {
        res = waitpid(p->pid, &status, 0);
    } while (res < 0 && errno == EINTR);
done:
    p->pid = 0;
    p->video = -1;
    return res > 0 && WIFEXITED(status) ? WEXITSTATUS(status) : 1;
}

bool player_exited(struct player *p) {
    if (!p || p->pid <= 0) return false;
    int status = 0;
    pid_t res = waitpid(p->pid, &status, WNOHANG);
    if (res == p->pid || (res < 0 && errno == ECHILD)) {
        p->pid = 0;
        if (p->video >= 0) {
            close(p->video);
            p->video = -1;
        }
        release_keys(p);
        return true;
    }
    return false;
}

int player_finish(struct player *p, int abort_playback) {
    int rc = finish_decoder(p, abort_playback);
    release_keys(p);
    return rc;
}

int player_restart(struct player *p) {
    char ack;
    int keep = p->keys > STDERR_FILENO &&
               recv(p->video, &ack, 1, MSG_DONTWAIT) == 1 && ack == 'K';
    finish_decoder(p, 1);
    if (!keep) release_keys(p);
    return player_start(p);
}

int player_replay(void) {
    player_configure_env();
    struct player p = {.video = -1};
    player_pause_dp(&p);
    if (player_start(&p) < 0) {
        perror("MiniPlay start");
        player_restore_dp(&p);
        return 1;
    }
    unsigned char buf[8192];
    ssize_t n;
    while ((n = read(STDIN_FILENO, buf, sizeof(buf))) > 0) {
        if (player_write(&p, buf, (size_t)n) != 0) {
            perror("MiniPlay write");
            player_finish(&p, 1);
            player_restore_dp(&p);
            return 1;
        }
    }
    int rc = player_finish(&p, n < 0) || n < 0;
    player_restore_dp(&p);
    return rc;
}
