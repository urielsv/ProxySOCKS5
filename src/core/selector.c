/* Derived from
 * reference/course-material/parches/0007-selector.c-un-muliplexor-de-entrada-salida.patch by Juan
 * F. Codagnone; rewritten and extended by the ProxySOCKS5 team. */

#include "core/selector.h"

#include "common/log.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>

struct slot {
    const fd_handler *handler;
    void *data;
    uint32_t gen;
    fd_interest interest;
    size_t index;
};

struct fdselector {
    struct slot *slots;
    size_t slots_cap;
    struct pollfd *pfds;
    selector_id *ids;
    size_t length, capacity, count;
    unsigned depth; /* dispatch passes and handle_close calls in progress */
    bool dispatching, destroying, destroy_requested, dirty;
};

static size_t next_capacity(size_t current, size_t needed, size_t limit) {
    if (needed > limit) {
        return 0;
    }
    size_t capacity = current == 0 ? 1 : current;
    while (capacity < needed) {
        capacity = capacity > limit / 2 ? limit : capacity * 2;
    }
    return capacity;
}

static bool reserve_slots(fd_selector s, size_t needed) {
    if (needed <= s->slots_cap) {
        return true;
    }
    const size_t capacity = next_capacity(s->slots_cap, needed, SIZE_MAX / sizeof *s->slots);
    if (capacity == 0) {
        return false;
    }
    struct slot *slots = realloc(s->slots, capacity * sizeof *slots);
    if (slots == NULL) {
        return false;
    }
    memset(slots + s->slots_cap, 0, (capacity - s->slots_cap) * sizeof *slots);
    s->slots = slots;
    s->slots_cap = capacity;
    return true;
}

static bool reserve_poll(fd_selector s) {
    if (s->length < s->capacity) {
        return true;
    }
    const size_t limit =
        SIZE_MAX / (sizeof *s->pfds > sizeof *s->ids ? sizeof *s->pfds : sizeof *s->ids);
    const size_t capacity = next_capacity(s->capacity, s->length + 1, limit);
    if (capacity == 0 || (size_t)(nfds_t)capacity != capacity) {
        return false;
    }
    struct pollfd *pfds = malloc(capacity * sizeof *pfds);
    selector_id *ids = malloc(capacity * sizeof *ids);
    if (pfds == NULL || ids == NULL) {
        free(pfds);
        free(ids);
        return false;
    }
    if (s->length != 0) {
        memcpy(pfds, s->pfds, s->length * sizeof *pfds);
        memcpy(ids, s->ids, s->length * sizeof *ids);
    }
    free(s->pfds);
    free(s->ids);
    s->pfds = pfds;
    s->ids = ids;
    s->capacity = capacity;
    return true;
}

static struct slot *find_slot(fd_selector s, int fd) {
    return fd >= 0 && (size_t)fd < s->slots_cap && s->slots[fd].handler != NULL ? &s->slots[fd]
                                                                                : NULL;
}

static struct slot *find_id(fd_selector s, selector_id id) {
    struct slot *slot = find_slot(s, id.fd);
    return slot != NULL && slot->gen == id.gen ? slot : NULL;
}

static bool valid_interest(const fd_handler *handler, fd_interest interest) {
    return (interest & ~(OP_READ | OP_WRITE)) == 0 &&
           (!(interest & OP_READ) || handler->handle_read != NULL) &&
           (!(interest & OP_WRITE) || handler->handle_write != NULL);
}

static void update_interest(fd_selector s, int fd, struct slot *slot, fd_interest interest) {
    slot->interest = interest;
    s->pfds[slot->index].fd = interest == OP_NOOP ? -1 : fd;
    s->pfds[slot->index].events =
        (interest & OP_READ ? POLLIN : 0) | (interest & OP_WRITE ? POLLOUT : 0);
}

static void compact(fd_selector s) {
    size_t next = 0;
    for (size_t i = 0; i < s->length; i++) {
        const selector_id id = s->ids[i];
        if (id.fd >= 0) {
            s->pfds[next] = s->pfds[i];
            s->ids[next] = id;
            s->slots[id.fd].index = next++;
        }
    }
    s->length = next;
    s->dirty = false;
}

const char *selector_error(selector_status st) {
    static const char *const errors[] = {"success",
                                         "out of memory",
                                         "descriptor limit",
                                         "invalid arguments",
                                         "descriptor already registered",
                                         "I/O error",
                                         "descriptor not registered",
                                         "stale registration"};
    return (unsigned)st < sizeof errors / sizeof errors[0] ? errors[st] : "unknown selector status";
}

fd_selector selector_new(size_t initial_capacity) {
    fd_selector s = calloc(1, sizeof *s);
    if (s != NULL && !reserve_slots(s, initial_capacity)) {
        free(s);
        return NULL;
    }
    return s;
}

static void release(fd_selector s) {
    s->destroying = true;
    for (size_t fd = 0; fd < s->slots_cap; fd++) {
        if (s->slots[fd].handler != NULL) {
            (void)selector_unregister_fd(s, (int)fd);
        }
    }
    free(s->ids);
    free(s->pfds);
    free(s->slots);
    free(s);
}

/* Ends a callback scope; true when it ran a deferred destroy and s is gone. */
static bool leave(fd_selector s) {
    if (--s->depth == 0 && s->destroy_requested && !s->destroying) {
        release(s);
        return true;
    }
    return false;
}

void selector_destroy(fd_selector s) {
    if (s == NULL || s->destroying) {
        return;
    }
    if (s->depth > 0) {
        s->destroy_requested = true;
        return;
    }
    release(s);
}

selector_status selector_register(fd_selector s, int fd, const fd_handler *h, fd_interest interest,
                                  void *data, selector_id *id_out) {
    if (s == NULL || s->destroying || s->destroy_requested || fd < 0 || h == NULL) {
        return SELECTOR_IARGS;
    }
    if (find_slot(s, fd) != NULL) {
        return SELECTOR_FDINUSE;
    }
    if (!valid_interest(h, interest)) {
        return SELECTOR_IARGS;
    }
    if ((size_t)fd >= s->slots_cap) {
        struct rlimit limit;
        if (getrlimit(RLIMIT_NOFILE, &limit) < 0) {
            return SELECTOR_IO;
        }
        if ((rlim_t)fd >= limit.rlim_cur) {
            return SELECTOR_MAXFD;
        }
        if (!reserve_slots(s, (size_t)fd + 1)) {
            return SELECTOR_ENOMEM;
        }
    }
    if (!reserve_poll(s)) {
        return SELECTOR_ENOMEM;
    }

    struct slot *slot = &s->slots[fd];
    slot->handler = h;
    slot->data = data;
    slot->index = s->length++;
    const selector_id id = {.fd = fd, .gen = slot->gen};
    s->ids[slot->index] = id;
    s->pfds[slot->index] = (struct pollfd){0};
    update_interest(s, fd, slot, interest);
    s->count++;
    if (id_out != NULL) {
        *id_out = id;
    }
    return SELECTOR_SUCCESS;
}

selector_status selector_unregister_fd(fd_selector s, int fd) {
    if (s == NULL || fd < 0) {
        return SELECTOR_IARGS;
    }
    struct slot *slot = find_slot(s, fd);
    if (slot == NULL) {
        return SELECTOR_NOTREG;
    }

    void (*close_handler)(struct selector_key *) = slot->handler->handle_close;
    struct selector_key key = {.s = s, .fd = fd, .data = slot->data, .id = s->ids[slot->index]};
    s->pfds[slot->index].fd = -1;
    s->ids[slot->index].fd = -1;
    *slot = (struct slot){.gen = slot->gen + 1};
    s->count--;
    s->dirty = true;
    s->depth++;
    if (close_handler != NULL) {
        close_handler(&key);
    }
    if (leave(s)) {
        return SELECTOR_SUCCESS;
    }
    if (!s->dispatching && !s->destroying && s->dirty) {
        compact(s);
    }
    return SELECTOR_SUCCESS;
}

selector_status selector_set_interest(fd_selector s, int fd, fd_interest interest) {
    if (s == NULL || fd < 0) {
        return SELECTOR_IARGS;
    }
    struct slot *slot = find_slot(s, fd);
    if (slot == NULL) {
        return SELECTOR_NOTREG;
    }
    if (!valid_interest(slot->handler, interest)) {
        return SELECTOR_IARGS;
    }
    update_interest(s, fd, slot, interest);
    return SELECTOR_SUCCESS;
}

selector_status selector_set_interest_key(struct selector_key *key, fd_interest interest) {
    if (key == NULL || key->s == NULL) {
        return SELECTOR_IARGS;
    }
    if (find_id(key->s, key->id) == NULL) {
        return SELECTOR_STALE;
    }
    return selector_set_interest(key->s, key->id.fd, interest);
}

static void dispatch(fd_selector s, selector_id id, short events) {
    struct slot *slot = find_id(s, id);
    if (slot == NULL || events == 0) {
        return;
    }
    if (events & POLLNVAL) {
        /* The caller closed this fd without unregistering; the number may already be reused. */
        log_emit(LOG_LEVEL_ERROR, "poll reported an invalid descriptor %d", id.fd);
        (void)selector_unregister_fd(s, id.fd);
        return;
    }

    if (slot->interest == OP_NOOP) {
        return;
    }

    const bool error_or_hangup = (events & (POLLERR | POLLHUP)) != 0;
    struct selector_key key = {.s = s, .fd = id.fd, .data = slot->data, .id = id};
    if ((slot->interest & OP_READ) && ((events & POLLIN) || error_or_hangup)) {
        slot->handler->handle_read(&key);
        if (error_or_hangup || s->destroy_requested) {
            return;
        }
    }
    slot = find_id(s, id);
    if (slot != NULL && (slot->interest & OP_WRITE) && ((events & POLLOUT) || error_or_hangup)) {
        key = (struct selector_key){.s = s, .fd = id.fd, .data = slot->data, .id = id};
        slot->handler->handle_write(&key);
    }
}

selector_status selector_select(fd_selector s) {
    if (s == NULL || s->dispatching || s->destroying || s->destroy_requested) {
        return SELECTOR_IARGS;
    }
    const size_t length = s->length;
    if (poll(s->pfds, (nfds_t)length, -1) < 0) {
        return errno == EINTR ? SELECTOR_SUCCESS : SELECTOR_IO;
    }
    s->dispatching = true;
    s->depth++;
    for (size_t i = 0; i < length && !s->destroy_requested; i++) {
        dispatch(s, s->ids[i], s->pfds[i].revents);
    }
    s->dispatching = false;
    if (leave(s)) {
        return SELECTOR_SUCCESS;
    }
    if (s->dirty) {
        compact(s);
    }
    return SELECTOR_SUCCESS;
}

size_t selector_count(const fd_selector s) {
    return s == NULL ? 0 : s->count;
}

int selector_fd_set_nio(int fd) {
    const int flags = fcntl(fd, F_GETFL);
    return flags < 0 ? -1 : fcntl(fd, F_SETFL, flags | O_NONBLOCK);
}
