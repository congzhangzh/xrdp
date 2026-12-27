/* SPDX-License-Identifier: Apache-2.0
 * Probe the session as its user without starting a screen cast.
 * sesexec sets the deadline and collects the result via SIGCHLD. */
#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/inotify.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <wayland-client.h>
#include <pipewire/pipewire.h>

/* If the watch is lost, stop rather than following a replacement
 * directory or relying on incomplete events. */
static int
wait_for_socket(int fd, int timeout)
{
    struct pollfd watch = {fd, POLLIN, 0};
    char events[4096];
    ssize_t len;
    int rc;

    do
    {
        rc = poll(&watch, 1, timeout);
    }
    while (rc < 0 && errno == EINTR);
    if (rc <= 0)
    {
        return rc;
    }
    if (watch.revents != POLLIN)
    {
        return -1;
    }
    do
    {
        len = read(fd, events, sizeof(events));
    }
    while (len < 0 && errno == EINTR);
    if (len <= 0)
    {
        return -1;
    }
    for (size_t pos = 0; pos < (size_t)len; )
    {
        struct inotify_event event;
        if ((size_t)len - pos < sizeof(event))
        {
            return -1;
        }
        memcpy(&event, events + pos, sizeof(event));
        if (event.mask & (IN_IGNORED | IN_DELETE_SELF | IN_MOVE_SELF |
                          IN_UNMOUNT | IN_Q_OVERFLOW))
        {
            return -1;
        }
        pos += sizeof(event) + event.len;
    }
    return 0;
}

/* Only connect to a socket directly inside the runtime directory.
 * A running service needs no inotify watch. */
static int
connect_local(const char *dir, const char *path)
{
    struct sockaddr_un addr = {0};
    size_t n = strlen(dir);
    int watch = -1;
    int fd;

    if (dir[0] != '/' || strncmp(path, dir, n) != 0 || path[n] != '/' ||
            path[n + 1] == '\0' || strchr(path + n + 1, '/') != NULL ||
            strlen(path) >= sizeof(addr.sun_path))
    {
        return -1;
    }
    addr.sun_family = AF_UNIX;
    strcpy(addr.sun_path, path);
    for (;;)
    {
        int retry;
        fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (fd < 0 || connect(fd, (struct sockaddr *)&addr, sizeof(addr)) == 0)
        {
            break;
        }
        retry = errno;
        close(fd);
        fd = -1;
        if (retry == EINTR)
        {
            continue;
        }
        if (retry != ENOENT && retry != ECONNREFUSED)
        {
            break;
        }
        if (watch < 0)
        {
            watch = inotify_init1(IN_CLOEXEC);
            if (watch < 0 ||
                    inotify_add_watch(watch, dir, IN_CREATE | IN_MOVED_TO |
                                      IN_DELETE_SELF | IN_MOVE_SELF) < 0)
            {
                break;
            }
            /* The socket may have appeared while adding the watch. */
            continue;
        }
        /* There is no filesystem event between bind and listen. */
        if (wait_for_socket(watch, retry == ENOENT ? -1 : 25) < 0)
        {
            break;
        }
    }
    if (watch >= 0)
    {
        close(watch);
    }
    return fd;
}

/* global_remove only gives us a name. Keep the remaining outputs
 * when an output or an unrelated global goes away. */
struct output
{
    uint32_t name;
    struct output *next;
};

struct outputs
{
    struct output *first;
    int error;
};

static void
announced(void *data, struct wl_registry *registry, uint32_t name,
          const char *interface, uint32_t version)
{
    struct outputs *outputs = data;
    struct output *item;

    if (strcmp(interface, "wl_output") != 0 || outputs->error)
    {
        return;
    }
    for (item = outputs->first; item != NULL; item = item->next)
    {
        if (item->name == name)
        {
            return;
        }
    }
    item = malloc(sizeof(*item));
    if (item == NULL)
    {
        outputs->error = 1;
        return;
    }
    item->name = name;
    item->next = outputs->first;
    outputs->first = item;
}

static void
removed(void *data, struct wl_registry *registry, uint32_t name)
{
    struct outputs *outputs = data;
    struct output **link = &outputs->first;

    while (*link != NULL)
    {
        struct output *item = *link;
        if (item->name == name)
        {
            *link = item->next;
            free(item);
            return;
        }
        link = &item->next;
    }
}

struct probe
{
    struct pw_main_loop *loop;
    int seq;
    int ok;
    int error;
};

static void
synced(void *data, uint32_t id, int seq)
{
    struct probe *p = data;
    if (!p->error && id == PW_ID_CORE && seq == p->seq)
    {
        p->ok = 1;
        pw_main_loop_quit(p->loop);
    }
}

static void
failed(void *data, uint32_t id, int seq, int res, const char *message)
{
    struct probe *p = data;
    p->error = 1;
    pw_main_loop_quit(p->loop);
}

static int
pipewire_ready(int fd)
{
    static const struct pw_core_events listener =
    {
        .version = PW_VERSION_CORE_EVENTS,
        .done = synced,
        .error = failed
    };
    struct probe p = {0};
    struct spa_hook hook = {0};
    struct pw_context *ctx;
    struct pw_core *core;

    pw_init(NULL, NULL);
    p.loop = pw_main_loop_new(NULL);
    if (p.loop == NULL)
    {
        close(fd);
        return 0;
    }
    ctx = pw_context_new(pw_main_loop_get_loop(p.loop), NULL, 0);
    if (ctx == NULL)
    {
        close(fd);
        pw_main_loop_destroy(p.loop);
        return 0;
    }
    core = pw_context_connect_fd(ctx, fd, NULL, 0);
    if (core != NULL)
    {
        if (pw_core_add_listener(core, &hook, &listener, &p) >= 0)
        {
            p.seq = pw_core_sync(core, PW_ID_CORE, 0);
            if (p.seq < 0 || p.error || pw_main_loop_run(p.loop) < 0)
            {
                p.error = 1;
            }
            spa_hook_remove(&hook);
        }
        pw_core_disconnect(core);
    }
    pw_context_destroy(ctx);
    pw_main_loop_destroy(p.loop);
    pw_deinit();
    return p.ok && !p.error;
}

int
main(int argc, char **argv)
{
    static const struct wl_registry_listener listener = { announced, removed };
    struct outputs outputs = {0};
    struct wl_display *display;
    struct wl_registry *registry;
    char path[sizeof(((struct sockaddr_un *)0)->sun_path)];
    int status = 11;
    int fd;
    int len;

    if (argc != 3 || geteuid() == 0 || geteuid() != getuid() ||
            argv[1][0] != '/' || setenv("XDG_RUNTIME_DIR", argv[1], 1) != 0 ||
            signal(SIGPIPE, SIG_IGN) == SIG_ERR)
    {
        return 10;
    }
    len = snprintf(path, sizeof(path), "%s/pipewire-0", argv[1]);
    if (len <= 0 || (size_t)len >= sizeof(path))
    {
        return 12;
    }
    fd = connect_local(argv[1], argv[2]);
    if (fd < 0 || (display = wl_display_connect_to_fd(fd)) == NULL)
    {
        return 11;
    }
    registry = wl_display_get_registry(display);
    if (registry != NULL &&
            wl_registry_add_listener(registry, &listener, &outputs) == 0 &&
            wl_display_roundtrip(display) >= 0)
    {
        while (!outputs.error && outputs.first == NULL)
        {
            if (wl_display_dispatch(display) < 0)
            {
                goto done;
            }
        }
        if (!outputs.error)
        {
            fd = connect_local(argv[1], path);
            if (fd < 0 || !pipewire_ready(fd))
            {
                status = 13;
            }
            /* Check the same display again after the PipeWire sync.
             * The last output might have disappeared in the meantime. */
            else if (wl_display_roundtrip(display) >= 0 &&
                     !outputs.error && outputs.first != NULL)
            {
                status = 0;
            }
        }
    }

done:
    if (registry != NULL)
    {
        wl_registry_destroy(registry);
    }
    wl_display_disconnect(display);
    while (outputs.first != NULL)
    {
        removed(&outputs, NULL, outputs.first->name);
    }
    return status;
}
