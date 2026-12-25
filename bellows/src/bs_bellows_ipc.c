/*
 * Blacksmith/bellows/src/bs_bellows_ipc.c
 * Bellows pure-C23 Darwin local IPC owner: AF_UNIX sockets, SCM_RIGHTS fd
 * passing, kqueue + wakeup-pipe event multiplexer, and fd-backed shared memory.
 *
 * ZERO Metal, ZERO Objective-C, ZERO Core/Nibbler upward deps,
 * ZERO mutable globals (Gate A6a), ZERO raw libc memory primitives (Gate A21).
 */
#include "bs_bellows_ipc.h"
#include "bs_bellows_mem_ops.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/event.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

struct bs_ipc_listener {
    int fd;
};

struct bs_ipc_conn {
    int fd;
};

struct bs_ipc_fd {
    int fd;
};

struct bs_ipc_poller {
    int kq_fd;
    int wake_pipe[2];
    int listen_fd;
};

struct bs_ipc_shm {
    bs_ipc_fd_t fd_box;
    void       *base;
    size_t      size;
};

static int ipc_set_nosigpipe(int fd) {
    int one = 1;
    return setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, (socklen_t)sizeof(one));
}

static void ipc_set_cloexec(int fd) {
    if (fd >= 0) (void)fcntl(fd, F_SETFD, FD_CLOEXEC);
}

static void ipc_set_nonblock(int fd) {
    if (fd < 0) return;
    int fl = fcntl(fd, F_GETFL, 0);
    if (fl >= 0) (void)fcntl(fd, F_SETFL, fl | O_NONBLOCK);
}

static void ipc_drain_wake_pipe(int rfd) {
    uint8_t drain[64];
    for (;;) {
        ssize_t r = read(rfd, drain, sizeof(drain));
        if (r > 0) continue;
        if (r < 0 && errno == EINTR) continue;
        break;
    }
}

static int ipc_write_raw_all(int fd, const void *buf, size_t len) {
    const uint8_t *p = (const uint8_t *)buf;
    size_t off = 0u;
    while (off < len) {
        ssize_t n = send(fd, p + off, len - off, 0);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (n == 0) return -1;
        off += (size_t)n;
    }
    return 0;
}

static int ipc_read_raw_all(int fd, void *buf, size_t len) {
    uint8_t *p = (uint8_t *)buf;
    size_t off = 0u;
    while (off < len) {
        ssize_t n = recv(fd, p + off, len - off, 0);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (n == 0) return -1;
        off += (size_t)n;
    }
    return 0;
}

bs_ipc_listener_t *bs_ipc_listen(const char *sock_path, uint32_t backlog, uint32_t mode) {
    if (!sock_path || sock_path[0] == '\0') return NULL;
    struct sockaddr_un addr;
    size_t plen = strlen(sock_path);
    if (plen >= sizeof(addr.sun_path)) return NULL;

    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return NULL;
    ipc_set_cloexec(fd);
    (void)bs_mem_zero(NULL, &addr, sizeof(addr));
    addr.sun_family = AF_UNIX;
    (void)bs_mem_copy(NULL, addr.sun_path, sizeof(addr.sun_path), sock_path, plen + 1u);
    (void)unlink(sock_path);
    int bl = (backlog > 0u) ? (int)backlog : 8;
    if (bind(fd, (struct sockaddr *)&addr, (socklen_t)sizeof(addr)) != 0 ||
        (mode != 0u && chmod(sock_path, (mode_t)(mode & 07777u)) != 0) ||
        listen(fd, bl) != 0) {
        (void)close(fd);
        (void)unlink(sock_path);
        return NULL;
    }
    bs_ipc_listener_t *l = (bs_ipc_listener_t *)bs_mem_host_calloc(NULL, 1u, sizeof(*l));
    if (!l) {
        (void)close(fd);
        (void)unlink(sock_path);
        return NULL;
    }
    l->fd = fd;
    return l;
}

void bs_ipc_listener_close(bs_ipc_listener_t *l) {
    if (!l) return;
    if (l->fd >= 0) {
        (void)close(l->fd);
        l->fd = -1;
    }
    bs_mem_host_free(NULL, l);
}

bs_ipc_conn_t *bs_ipc_accept(bs_ipc_listener_t *l) {
    if (!l || l->fd < 0) return NULL;
    int cfd = accept(l->fd, NULL, NULL);
    if (cfd < 0) return NULL;
    ipc_set_cloexec(cfd);
    (void)ipc_set_nosigpipe(cfd);
    bs_ipc_conn_t *c = (bs_ipc_conn_t *)bs_mem_host_calloc(NULL, 1u, sizeof(*c));
    if (!c) {
        (void)close(cfd);
        return NULL;
    }
    c->fd = cfd;
    return c;
}

bs_ipc_conn_t *bs_ipc_connect(const char *sock_path) {
    if (!sock_path || sock_path[0] == '\0') return NULL;
    struct sockaddr_un addr;
    size_t plen = strlen(sock_path);
    if (plen >= sizeof(addr.sun_path)) return NULL;

    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return NULL;
    ipc_set_cloexec(fd);
    (void)ipc_set_nosigpipe(fd);
    (void)bs_mem_zero(NULL, &addr, sizeof(addr));
    addr.sun_family = AF_UNIX;
    (void)bs_mem_copy(NULL, addr.sun_path, sizeof(addr.sun_path), sock_path, plen + 1u);
    if (connect(fd, (struct sockaddr *)&addr, (socklen_t)sizeof(addr)) != 0) {
        (void)close(fd);
        return NULL;
    }
    bs_ipc_conn_t *c = (bs_ipc_conn_t *)bs_mem_host_calloc(NULL, 1u, sizeof(*c));
    if (!c) {
        (void)close(fd);
        return NULL;
    }
    c->fd = fd;
    return c;
}

void bs_ipc_conn_close(bs_ipc_conn_t *c) {
    if (!c) return;
    if (c->fd >= 0) {
        (void)close(c->fd);
        c->fd = -1;
    }
    bs_mem_host_free(NULL, c);
}

int bs_ipc_send_all(bs_ipc_conn_t *c, const void *buf, size_t len, const bs_ipc_fd_t *attach_fd) {
    if (!c || c->fd < 0 || len == 0u || !buf) return -1;
    if (!attach_fd || attach_fd->fd < 0) {
        return ipc_write_raw_all(c->fd, buf, len);
    }
    struct msghdr msg;
    (void)bs_mem_zero(NULL, &msg, sizeof(msg));
    struct iovec iov;
    iov.iov_base = (void *)(uintptr_t)buf;
    iov.iov_len  = len;
    union {
        char           buf[CMSG_SPACE(sizeof(int))];
        struct cmsghdr align;
    } cmsg_u;
    (void)bs_mem_zero(NULL, &cmsg_u, sizeof(cmsg_u));
    msg.msg_iov        = &iov;
    msg.msg_iovlen     = 1;
    msg.msg_control    = cmsg_u.buf;
    msg.msg_controllen = sizeof(cmsg_u.buf);

    struct cmsghdr *cm = CMSG_FIRSTHDR(&msg);
    cm->cmsg_level = SOL_SOCKET;
    cm->cmsg_type  = SCM_RIGHTS;
    cm->cmsg_len   = CMSG_LEN(sizeof(int));
    int raw_fd     = attach_fd->fd;
    (void)bs_mem_copy(NULL, CMSG_DATA(cm), sizeof(int), &raw_fd, sizeof(int));

    ssize_t n = -1;
    do {
        n = sendmsg(c->fd, &msg, 0);
    } while (n < 0 && errno == EINTR);
    if (n <= 0) return -1;
    if ((size_t)n < len) {
        return ipc_write_raw_all(c->fd, ((const uint8_t *)buf) + (size_t)n, len - (size_t)n);
    }
    return 0;
}

int bs_ipc_send_nonblock(bs_ipc_conn_t *c, const void *buf, size_t len) {
    if (!c || c->fd < 0 || !buf || len == 0u) return -1;
    ssize_t n = send(c->fd, buf, len, MSG_DONTWAIT);
    return (n == (ssize_t)len) ? 0 : -1;
}

int bs_ipc_recv_all(bs_ipc_conn_t *c, void *buf, size_t len, bs_ipc_fd_t **out_fd) {
    if (out_fd) *out_fd = NULL;
    if (!c || c->fd < 0 || !buf || len == 0u) return -1;

    struct msghdr msg;
    (void)bs_mem_zero(NULL, &msg, sizeof(msg));
    struct iovec iov;
    iov.iov_base = buf;
    iov.iov_len  = len;
    union {
        char           buf[CMSG_SPACE(sizeof(int))];
        struct cmsghdr align;
    } cmsg_u;
    (void)bs_mem_zero(NULL, &cmsg_u, sizeof(cmsg_u));
    msg.msg_iov        = &iov;
    msg.msg_iovlen     = 1;
    msg.msg_control    = cmsg_u.buf;
    msg.msg_controllen = sizeof(cmsg_u.buf);

    ssize_t first = -1;
    do {
        first = recvmsg(c->fd, &msg, 0);
    } while (first < 0 && errno == EINTR);
    if (first <= 0) return -1;

    int rx_fd = -1;
    for (struct cmsghdr *cm = CMSG_FIRSTHDR(&msg); cm != NULL; cm = CMSG_NXTHDR(&msg, cm)) {
        if (cm->cmsg_level == SOL_SOCKET && cm->cmsg_type == SCM_RIGHTS &&
            cm->cmsg_len >= CMSG_LEN(sizeof(int))) {
            (void)bs_mem_copy(NULL, &rx_fd, sizeof(rx_fd), CMSG_DATA(cm), sizeof(int));
            break;
        }
    }
    if ((size_t)first < len) {
        if (ipc_read_raw_all(c->fd, ((uint8_t *)buf) + (size_t)first, len - (size_t)first) != 0) {
            if (rx_fd >= 0) (void)close(rx_fd);
            return -1;
        }
    }
    if (rx_fd >= 0) {
        ipc_set_cloexec(rx_fd);
        if (out_fd) {
            bs_ipc_fd_t *box = (bs_ipc_fd_t *)bs_mem_host_calloc(NULL, 1u, sizeof(*box));
            if (!box) {
                (void)close(rx_fd);
                return -1;
            }
            box->fd = rx_fd;
            *out_fd = box;
        } else {
            (void)close(rx_fd);
        }
    }
    return 0;
}

void bs_ipc_fd_close(bs_ipc_fd_t *fd) {
    if (!fd) return;
    if (fd->fd >= 0) {
        (void)close(fd->fd);
        fd->fd = -1;
    }
    bs_mem_host_free(NULL, fd);
}

bs_ipc_poller_t *bs_ipc_poller_create(void) {
    bs_ipc_poller_t *p = (bs_ipc_poller_t *)bs_mem_host_calloc(NULL, 1u, sizeof(*p));
    if (!p) return NULL;
    p->kq_fd        = -1;
    p->wake_pipe[0] = -1;
    p->wake_pipe[1] = -1;
    p->listen_fd    = -1;

    if (pipe(p->wake_pipe) != 0) {
        bs_ipc_poller_destroy(p);
        return NULL;
    }
    ipc_set_cloexec(p->wake_pipe[0]);
    ipc_set_cloexec(p->wake_pipe[1]);
    ipc_set_nonblock(p->wake_pipe[0]);
    ipc_set_nonblock(p->wake_pipe[1]);
    p->kq_fd = kqueue();
    if (p->kq_fd < 0) {
        bs_ipc_poller_destroy(p);
        return NULL;
    }
    ipc_set_cloexec(p->kq_fd);
    struct kevent ev;
    EV_SET(&ev, (uintptr_t)p->wake_pipe[0], EVFILT_READ, EV_ADD | EV_ENABLE, 0, 0, NULL);
    if (kevent(p->kq_fd, &ev, 1, NULL, 0, NULL) != 0) {
        bs_ipc_poller_destroy(p);
        return NULL;
    }
    return p;
}

void bs_ipc_poller_destroy(bs_ipc_poller_t *p) {
    if (!p) return;
    if (p->kq_fd >= 0)        (void)close(p->kq_fd);
    if (p->wake_pipe[0] >= 0) (void)close(p->wake_pipe[0]);
    if (p->wake_pipe[1] >= 0) (void)close(p->wake_pipe[1]);
    bs_mem_host_free(NULL, p);
}

int bs_ipc_poller_add_listener(bs_ipc_poller_t *p, bs_ipc_listener_t *l, void *udata) {
    if (!p || p->kq_fd < 0 || !l || l->fd < 0) return -1;
    struct kevent ev;
    EV_SET(&ev, (uintptr_t)l->fd, EVFILT_READ, EV_ADD | EV_ENABLE, 0, 0, udata);
    if (kevent(p->kq_fd, &ev, 1, NULL, 0, NULL) != 0) return -1;
    p->listen_fd = l->fd;
    return 0;
}

int bs_ipc_poller_add_conn(bs_ipc_poller_t *p, bs_ipc_conn_t *c, void *udata) {
    if (!p || p->kq_fd < 0 || !c || c->fd < 0) return -1;
    struct kevent ev;
    EV_SET(&ev, (uintptr_t)c->fd, EVFILT_READ, EV_ADD | EV_ENABLE, 0, 0, udata);
    return (kevent(p->kq_fd, &ev, 1, NULL, 0, NULL) == 0) ? 0 : -1;
}

void bs_ipc_poller_wake(bs_ipc_poller_t *p) {
    if (!p || p->wake_pipe[1] < 0) return;
    uint8_t b = 1u;
    (void)write(p->wake_pipe[1], &b, 1u);
}

int bs_ipc_poller_wait(bs_ipc_poller_t *p, bs_ipc_event_t *out_evs,
                       uint32_t max_evs, int32_t timeout_ms) {
    if (!p || p->kq_fd < 0 || !out_evs || max_evs == 0u) return -1;
    if (max_evs > 32u) max_evs = 32u;

    struct timespec ts;
    const struct timespec *tsp = NULL;
    if (timeout_ms >= 0) {
        ts.tv_sec  = (time_t)(timeout_ms / 1000);
        ts.tv_nsec = (long)(timeout_ms % 1000) * 1000000L;
        tsp = &ts;
    }

    struct kevent kevs[32];
    int n = -1;
    do {
        n = kevent(p->kq_fd, NULL, 0, kevs, (int)max_evs, tsp);
    } while (n < 0 && errno == EINTR);
    if (n <= 0) return n;

    for (int i = 0; i < n; i++) {
        int ident = (int)kevs[i].ident;
        out_evs[i].udata = kevs[i].udata;
        if (ident == p->wake_pipe[0]) {
            ipc_drain_wake_pipe(p->wake_pipe[0]);
            out_evs[i].kind = BS_IPC_EV_WAKE;
        } else if (ident == p->listen_fd) {
            out_evs[i].kind = BS_IPC_EV_ACCEPT;
        } else if ((kevs[i].flags & EV_EOF) != 0 && kevs[i].data == 0) {
            out_evs[i].kind = BS_IPC_EV_EOF;
        } else {
            out_evs[i].kind = BS_IPC_EV_READ;
        }
    }
    return n;
}

bs_ipc_shm_t *bs_ipc_shm_create(const char *dir_path, size_t byte_len) {
    if (!dir_path || dir_path[0] == '\0' || byte_len == 0u) return NULL;
    (void)mkdir(dir_path, 0700);
    char tmpl[PATH_MAX];
    int n = snprintf(tmpl, sizeof(tmpl), "%s/bs-shm-XXXXXX", dir_path);
    if (n <= 0 || (size_t)n >= sizeof(tmpl)) return NULL;
    int fd = mkstemp(tmpl);
    if (fd < 0) return NULL;
    ipc_set_cloexec(fd);
    (void)unlink(tmpl);
    if (ftruncate(fd, (off_t)byte_len) != 0) {
        (void)close(fd);
        return NULL;
    }
    void *base = mmap(NULL, byte_len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (base == MAP_FAILED) {
        (void)close(fd);
        return NULL;
    }
    bs_ipc_shm_t *shm = (bs_ipc_shm_t *)bs_mem_host_calloc(NULL, 1u, sizeof(*shm));
    if (!shm) {
        (void)munmap(base, byte_len);
        (void)close(fd);
        return NULL;
    }
    shm->fd_box.fd = fd;
    shm->base      = base;
    shm->size      = byte_len;
    return shm;
}

bs_ipc_shm_t *bs_ipc_shm_map_fd(bs_ipc_fd_t *fd, size_t byte_len, int writable) {
    if (!fd) return NULL;
    int raw_fd = fd->fd;
    fd->fd = -1;
    bs_mem_host_free(NULL, fd);
    if (raw_fd < 0 || byte_len == 0u) {
        if (raw_fd >= 0) (void)close(raw_fd);
        return NULL;
    }
    int prot = PROT_READ | (writable ? PROT_WRITE : 0);
    void *base = mmap(NULL, byte_len, prot, MAP_SHARED, raw_fd, 0);
    (void)close(raw_fd);
    if (base == MAP_FAILED) return NULL;
    bs_ipc_shm_t *shm = (bs_ipc_shm_t *)bs_mem_host_calloc(NULL, 1u, sizeof(*shm));
    if (!shm) {
        (void)munmap(base, byte_len);
        return NULL;
    }
    shm->fd_box.fd = -1;
    shm->base      = base;
    shm->size      = byte_len;
    return shm;
}

const bs_ipc_fd_t *bs_ipc_shm_fd(const bs_ipc_shm_t *shm) {
    return (shm && shm->fd_box.fd >= 0) ? &shm->fd_box : NULL;
}

void bs_ipc_shm_release_fd(bs_ipc_shm_t *shm) {
    if (!shm || shm->fd_box.fd < 0) return;
    (void)close(shm->fd_box.fd);
    shm->fd_box.fd = -1;
}

void *bs_ipc_shm_data(const bs_ipc_shm_t *shm) {
    return shm ? shm->base : NULL;
}

size_t bs_ipc_shm_size(const bs_ipc_shm_t *shm) {
    return shm ? shm->size : 0u;
}

void bs_ipc_shm_destroy(bs_ipc_shm_t *shm) {
    if (!shm) return;
    if (shm->base && shm->size > 0u) {
        (void)munmap(shm->base, shm->size);
        shm->base = NULL;
        shm->size = 0u;
    }
    bs_ipc_shm_release_fd(shm);
    bs_mem_host_free(NULL, shm);
}
