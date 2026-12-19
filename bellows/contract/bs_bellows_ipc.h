/*
 * Blacksmith/bellows/contract/bs_bellows_ipc.h
 * Sealed Pure-C23 Darwin Local IPC Primitives Owner API (Bellows).
 *
 * Sole owner of AF_UNIX stream sockets, SCM_RIGHTS descriptor passing,
 * kqueue + wakeup-pipe event multiplexing, and fd-backed shared memory.
 *
 * Pure C23 public contract: ZERO Metal, ZERO Objective-C, ZERO raw OS fds
 * or POSIX sys headers, ZERO static inline, ZERO mutable globals.
 */
#ifndef BS_BELLOWS_IPC_H
#define BS_BELLOWS_IPC_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct bs_ipc_listener bs_ipc_listener_t;
typedef struct bs_ipc_conn     bs_ipc_conn_t;
typedef struct bs_ipc_poller   bs_ipc_poller_t;
typedef struct bs_ipc_shm      bs_ipc_shm_t;
typedef struct bs_ipc_fd       bs_ipc_fd_t;

typedef enum bs_ipc_ev_kind {
    BS_IPC_EV_WAKE   = 0u,
    BS_IPC_EV_ACCEPT = 1u,
    BS_IPC_EV_READ   = 2u,
    BS_IPC_EV_EOF    = 3u
} bs_ipc_ev_kind_t;

typedef struct bs_ipc_event {
    uint32_t kind;  /* bs_ipc_ev_kind_t */
    void    *udata;
} bs_ipc_event_t;

/* ---- AF_UNIX Stream Sockets & SCM_RIGHTS Transfer ---- */
bs_ipc_listener_t *bs_ipc_listen(const char *sock_path, uint32_t backlog, uint32_t mode);
void               bs_ipc_listener_close(bs_ipc_listener_t *l);
bs_ipc_conn_t     *bs_ipc_accept(bs_ipc_listener_t *l);
bs_ipc_conn_t     *bs_ipc_connect(const char *sock_path);
void               bs_ipc_conn_close(bs_ipc_conn_t *c);

int  bs_ipc_send_all(bs_ipc_conn_t *c, const void *buf, size_t len, const bs_ipc_fd_t *attach_fd);
int  bs_ipc_send_nonblock(bs_ipc_conn_t *c, const void *buf, size_t len);
int  bs_ipc_recv_all(bs_ipc_conn_t *c, void *buf, size_t len, bs_ipc_fd_t **out_fd);
void bs_ipc_fd_close(bs_ipc_fd_t *fd);

/* ---- Event Multiplexer (kqueue + built-in wakeup channel) ---- */
bs_ipc_poller_t *bs_ipc_poller_create(void);
void             bs_ipc_poller_destroy(bs_ipc_poller_t *p);
int              bs_ipc_poller_add_listener(bs_ipc_poller_t *p, bs_ipc_listener_t *l, void *udata);
int              bs_ipc_poller_add_conn(bs_ipc_poller_t *p, bs_ipc_conn_t *c, void *udata);
void             bs_ipc_poller_wake(bs_ipc_poller_t *p);
int              bs_ipc_poller_wait(bs_ipc_poller_t *p, bs_ipc_event_t *out_evs,
                                    uint32_t max_evs, int32_t timeout_ms);

/* ---- Descriptor-Backed Shared Memory ---- */
bs_ipc_shm_t      *bs_ipc_shm_create(const char *dir_path, size_t byte_len);
bs_ipc_shm_t      *bs_ipc_shm_map_fd(bs_ipc_fd_t *fd, size_t byte_len, int writable);
const bs_ipc_fd_t *bs_ipc_shm_fd(const bs_ipc_shm_t *shm);
void               bs_ipc_shm_release_fd(bs_ipc_shm_t *shm);
void              *bs_ipc_shm_data(const bs_ipc_shm_t *shm);
size_t             bs_ipc_shm_size(const bs_ipc_shm_t *shm);
void               bs_ipc_shm_destroy(bs_ipc_shm_t *shm);

#ifdef __cplusplus
}
#endif

#endif /* BS_BELLOWS_IPC_H */
