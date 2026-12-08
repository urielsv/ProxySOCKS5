/* Derived from
 * reference/course-material/parches/0007-selector.c-un-muliplexor-de-entrada-salida.patch by Juan
 * F. Codagnone; rewritten and extended by the ProxySOCKS5 team. */

#ifndef PROXYSOCKS5_CORE_SELECTOR_H
#define PROXYSOCKS5_CORE_SELECTOR_H

#include <stddef.h>
#include <stdint.h>

typedef struct fdselector *fd_selector;

typedef enum {
    SELECTOR_SUCCESS,
    SELECTOR_ENOMEM,
    SELECTOR_MAXFD,
    SELECTOR_IARGS,
    SELECTOR_FDINUSE,
    SELECTOR_IO,
    SELECTOR_NOTREG,
    SELECTOR_STALE,
} selector_status;

typedef enum { OP_NOOP = 0, OP_READ = 1 << 0, OP_WRITE = 1 << 1 } fd_interest;

typedef struct {
    int fd;
    uint32_t gen;
} selector_id;

struct selector_key {
    fd_selector s;
    int fd;
    void *data;
    selector_id id;
};

typedef struct fd_handler {
    void (*handle_read)(struct selector_key *key);
    void (*handle_write)(struct selector_key *key);
    void (*handle_block)(struct selector_key *key);
    void (*handle_close)(struct selector_key *key);
    void (*handle_timeout)(struct selector_key *key);
} fd_handler;

const char *selector_error(selector_status st);
fd_selector selector_new(size_t initial_capacity);
/* From a callback, destruction is deferred until the outermost selector call returns; do not use s
 * after that. Caller descriptors belong to their handlers. */
void selector_destroy(fd_selector s);
selector_status selector_register(fd_selector s, int fd, const fd_handler *h, fd_interest interest,
                                  void *data, selector_id *id_out);
selector_status selector_unregister_fd(fd_selector s, int fd);
selector_status selector_set_interest(fd_selector s, int fd, fd_interest interest);
selector_status selector_set_interest_key(struct selector_key *key, fd_interest interest);
/* A delay of zero clears the deadline. */
selector_status selector_set_timeout(fd_selector s, int fd, uint32_t ms);
selector_status selector_select(fd_selector s);
/* Only wake is safe across threads and from a signal handler.
 * A wake from a handler that interrupts poll is processed in the same call.
 * Every producer (thread or signal handler) must stop before selector_destroy closes the pipe. */
void selector_wake(fd_selector s);
/* SELECTOR_IARGS when a handler is already set; pass NULL first to replace it. */
selector_status selector_set_wake_handler(fd_selector s, void (*fn)(void *ctx), void *ctx);
/* SELECTOR_STALE for an old generation, SELECTOR_IARGS when handle_block is NULL. */
selector_status selector_notify_block(fd_selector s, selector_id id);
size_t selector_count(const fd_selector s);
int selector_fd_set_nio(int fd);

#endif
