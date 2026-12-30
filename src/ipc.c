/*
 * ipc.c - Unix domain socket IPC
 */
#define _POSIX_C_SOURCE 200809L
#ifdef __APPLE__
#define _DARWIN_C_SOURCE /* confstr(_CS_DARWIN_USER_TEMP_DIR) */
#endif
#include "ipc.h"
#include "log.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>

static char s_path[sizeof ((struct sockaddr_un){0}).sun_path];
static int  s_server_fd = -1;

static bool
fd_set_flags(int fd, bool cloexec, bool nonblock)
{
    int flags = fcntl(fd, F_GETFD);
    if (flags < 0)
        return false;
    if (cloexec && fcntl(fd, F_SETFD, flags | FD_CLOEXEC) < 0)
        return false;

    flags = fcntl(fd, F_GETFL);
    if (flags < 0)
        return false;
    if (nonblock && fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0)
        return false;

    return true;
}

static bool
write_all(int fd, const char *buf, size_t len)
{
    size_t off = 0;
    while (off < len) {
        ssize_t n = write(fd, buf + off, len - off);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return false;
        }
        if (n == 0)
            return false;
        off += (size_t)n;
    }
    return true;
}

/* ── socket path ──────────────────────────────────────────────────────────── */

const char *
ipc_endpoint(void)
{
    if (s_path[0])
        return s_path;

    const char *runtime = getenv("XDG_RUNTIME_DIR");
    int n = -1;
    if (runtime && runtime[0] == '/') {
        n = snprintf(s_path, sizeof s_path, "%s/curuk.sock", runtime);
    }
#ifdef __APPLE__
    /* No XDG_RUNTIME_DIR on macOS: use the per-user 0700 temp dir, since
       another user can squat a predictable name in the shared /tmp. */
    if (n < 0 || (size_t)n >= sizeof s_path) {
        char dir[sizeof s_path];
        size_t len = confstr(_CS_DARWIN_USER_TEMP_DIR, dir, sizeof dir);
        n = len > 1 && len <= sizeof dir && dir[0] == '/'
            ? snprintf(s_path, sizeof s_path, "%s%scuruk.sock", dir,
                       dir[len - 2] == '/' ? "" : "/")
            : -1;
    }
#endif
    if (n < 0 || (size_t)n >= sizeof s_path) {
        /* Anyone can create a name in /tmp first and take the socket or hold the
           lock, so use a directory that only this user can write. */
        char dir[32];
        struct stat st;
        snprintf(dir, sizeof dir, "/tmp/curuk-%u", (unsigned)getuid());
        if ((mkdir(dir, 0700) == 0 || errno == EEXIST) && lstat(dir, &st) == 0 &&
            S_ISDIR(st.st_mode) && st.st_uid == getuid() && (st.st_mode & 077) == 0)
            n = snprintf(s_path, sizeof s_path, "%s/curuk.sock", dir);
        else
            LOG_ERR("%s must be a directory only you can access", dir);
    }
    if (n < 0 || (size_t)n >= sizeof s_path) {
        s_path[0] = '\0';
    }
    return s_path;
}

static int
connect_endpoint(void)
{
    const char *path = ipc_endpoint();
    if (!path || !path[0])
        return -1;
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0)
        return -1;
    if (!fd_set_flags(fd, true, false)) {
        close(fd);
        return -1;
    }
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof addr);
    addr.sun_family = AF_UNIX;
    size_t path_size = strlen(path) + 1;
    memcpy(addr.sun_path, path, path_size);
    socklen_t addr_len = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + path_size);
    if (connect(fd, (struct sockaddr *)&addr, addr_len) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

bool
ipc_peer_alive(void)
{
    int fd = connect_endpoint();
    if (fd < 0)
        return false;
    close(fd);
    return true;
}

/* ── server ───────────────────────────────────────────────────────────────── */

static bool
server_start_locked(const char *path)
{
    /* Only a socket nobody answers on is stale; never steal a live one. */
    if (s_server_fd >= 0 || ipc_peer_alive()) {
        LOG_DEBUG("another curuk daemon is listening on %s", path);
        return false;
    }

    s_server_fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (s_server_fd < 0) {
        LOG_ERR("socket: %s", strerror(errno));
        return false;
    }
    if (!fd_set_flags(s_server_fd, true, true)) {
        LOG_ERR("fcntl(server): %s", strerror(errno));
        close(s_server_fd);
        s_server_fd = -1;
        return false;
    }

    /* Remove stale socket, but never unlink arbitrary non-socket files. */
    struct stat st;
    if (lstat(path, &st) == 0) {
        if (!S_ISSOCK(st.st_mode)) {
            LOG_ERR("refusing to unlink non-socket path: %s", path);
            close(s_server_fd);
            s_server_fd = -1;
            return false;
        }
        if (unlink(path) < 0) {
            LOG_ERR("unlink %s: %s", path, strerror(errno));
            close(s_server_fd);
            s_server_fd = -1;
            return false;
        }
    } else if (errno != ENOENT) {
        LOG_ERR("lstat %s: %s", path, strerror(errno));
        close(s_server_fd);
        s_server_fd = -1;
        return false;
    }

    struct sockaddr_un addr;
    memset(&addr, 0, sizeof addr);
    addr.sun_family = AF_UNIX;
    size_t path_size = strlen(path) + 1;
    memcpy(addr.sun_path, path, path_size);
    socklen_t addr_len = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + path_size);

    /* Owner-only from creation: a chmod after bind left the socket open to
       the group or others under a lax umask until it ran. */
    mode_t old_mask = umask(0177);
    int bound = bind(s_server_fd, (struct sockaddr *)&addr, addr_len);
    umask(old_mask);
    if (bound < 0) {
        LOG_ERR("bind %s: %s", path, strerror(errno));
        close(s_server_fd);
        s_server_fd = -1;
        return false;
    }

    if (listen(s_server_fd, SOMAXCONN) < 0) {
        LOG_ERR("listen: %s", strerror(errno));
        close(s_server_fd);
        s_server_fd = -1;
        return false;
    }

    LOG_INFO("IPC server listening on %s", path);
    return true;
}

/* The liveness check and the bind are separate steps; the lock keeps two
   daemons started together from both passing the check. The lock file stays:
   removing it would let a third daemon lock a different file. */
bool
ipc_server_start(void)
{
    const char *path = ipc_endpoint();
    if (!path || !path[0]) {
        LOG_ERR("invalid IPC socket path");
        return false;
    }
    char lock[sizeof s_path + 5];
    snprintf(lock, sizeof lock, "%s.lock", path);
    int fd = open(lock, O_RDWR | O_CREAT | O_NOFOLLOW, 0600);
    struct flock whole = { .l_type = F_WRLCK, .l_whence = SEEK_SET };
    bool ok = fd >= 0 && fcntl(fd, F_SETLKW, &whole) == 0;
    if (!ok)
        LOG_ERR("lock %s: %s", lock, strerror(errno));
    else
        ok = server_start_locked(path);
    if (fd >= 0)
        close(fd);
    return ok;
}

void
ipc_server_stop(void)
{
    /* Not started: whatever is at the path belongs to someone else. */
    if (s_server_fd < 0)
        return;
    unlink(ipc_endpoint());
    close(s_server_fd);
    s_server_fd = -1;
}

int
ipc_server_fd(void)
{
    return s_server_fd;
}

void
ipc_dispatch(void)
{
    int fd = accept(s_server_fd, NULL, NULL);
    if (fd < 0) {
        if (errno != EAGAIN && errno != EWOULDBLOCK)
            LOG_WARN("accept: %s", strerror(errno));
        return;
    }
    /* The command often arrives just after the connection, and event loops only
       watch the listening socket, so read it here and now. 20 waits of 10 ms
       bound the whole client, silent or slow, without a clock (macOS 10.6 has
       no monotonic one in POSIX form). */
    char buf[4098]; /* the client's limit: 4096 + newline, and a NUL */
    size_t len = 0;
    struct pollfd ready = { .fd = fd, .events = POLLIN };
    if (!fd_set_flags(fd, true, true))
        LOG_WARN("fcntl(client): %s", strerror(errno));
    else
        for (int i = 0; i < 20 && len < sizeof buf - 1; i++) {
            int r = poll(&ready, 1, 10);
            if (r < 0)
                break;
            if (r == 0)
                continue;
            ssize_t n = read(fd, buf + len, sizeof buf - 1 - len);
            if (n <= 0)
                break;
            len += (size_t)n;
        }
    close(fd);
    buf[len] = '\0';

    char *start = buf;
    for (char *nl; (nl = strchr(start, '\n')); start = nl + 1) {
        *nl = '\0';
        if (nl > start && nl[-1] == '\r')
            nl[-1] = '\0';
        ipc_dispatch_command(start);
    }
}

/* ── client ───────────────────────────────────────────────────────────────── */

bool
ipc_send_command(const char *cmd)
{
    if (!cmd)
        return false;
    const char *path = ipc_endpoint();
    if (!path || !path[0])
        return false;

    int fd = connect_endpoint();
    if (fd < 0)
        return false;

    /* Write command + newline */
    size_t len = strlen(cmd);
    if (len > 4096) {
        close(fd);
        return false;
    }
    char line[4098];
    memcpy(line, cmd, len);
    line[len] = '\n';

    bool ok = write_all(fd, line, len + 1);
    close(fd);
    return ok;
}
