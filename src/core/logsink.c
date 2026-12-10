#include "core/logsink.h"

#include "common/log.h"

#include <fcntl.h>
#include <stdlib.h>

/* Why the registration ends; only a normal detach may touch the descriptor again. */
enum sink_end { SINK_LOST, SINK_FAILED, SINK_DETACHED };

struct sink {
    struct selector_key key;
    int original_flags;
    enum sink_end end;
};

static void drop_registration(struct sink *sink, enum sink_end end) {
    sink->end = end;
    (void)selector_unregister_fd(sink->key.s, sink->key.fd);
}

static void notify_writable(void *context) {
    struct sink *sink = context;
    if (selector_set_interest_key(&sink->key, OP_WRITE) != SELECTOR_SUCCESS) {
        drop_registration(sink, SINK_LOST);
    }
}

static void handle_write(struct selector_key *key) {
    const enum log_drain_status result = log_drain();
    if (result == LOG_DRAIN_ERROR) {
        drop_registration(key->data, SINK_FAILED);
    } else if (result == LOG_DRAIN_EMPTY &&
               selector_set_interest_key(key, OP_NOOP) != SELECTOR_SUCCESS) {
        drop_registration(key->data, SINK_LOST);
    }
}

/* SINK_LOST covers POLLNVAL and selector_destroy, which reach here without drop_registration.
 * Those paths leave the descriptor alone: its number may already name another file, and it
 * stays non-blocking so later direct writes from inside the loop cannot block it. */
static void handle_close(struct selector_key *key) {
    struct sink *sink = key->data;
    if (sink->end != SINK_DETACHED) {
        log_detach(LOG_DETACH_DISCARD);
    }
    free(sink);
}

selector_status logsink_attach(fd_selector s, int fd) {
    static const fd_handler handler = {.handle_write = handle_write, .handle_close = handle_close};
    if (s == NULL || fd < 0 || fd != log_descriptor()) {
        return SELECTOR_IARGS;
    }
    if (log_attachment(notify_writable) != NULL) {
        return SELECTOR_FDINUSE;
    }
    const int original_flags = fcntl(fd, F_GETFL);
    if (original_flags < 0) {
        return SELECTOR_IO;
    }
    struct sink *sink = malloc(sizeof *sink);
    if (sink == NULL) {
        return SELECTOR_ENOMEM;
    }
    *sink = (struct sink){.key = {.s = s, .fd = fd, .data = sink},
                          .original_flags = original_flags,
                          .end = SINK_LOST};
    if (fcntl(fd, F_SETFL, original_flags | O_NONBLOCK) < 0) {
        free(sink);
        return SELECTOR_IO;
    }
    const selector_status status = selector_register(s, fd, &handler, OP_NOOP, sink, &sink->key.id);
    if (status != SELECTOR_SUCCESS) {
        (void)fcntl(fd, F_SETFL, original_flags);
        free(sink);
        return status;
    }
    log_attach(notify_writable, sink);
    return SELECTOR_SUCCESS;
}

static void detach(fd_selector s, bool wait) {
    struct sink *sink = log_attachment(notify_writable);
    if (sink == NULL || s != sink->key.s) {
        return;
    }
    if (!wait) {
        log_detach(LOG_DETACH_DISCARD);
    }
    if (!(sink->original_flags & O_NONBLOCK)) {
        (void)fcntl(sink->key.fd, F_SETFL, sink->original_flags);
    }
    if (wait) {
        log_detach(LOG_DETACH_FLUSH);
    }
    drop_registration(sink, SINK_DETACHED);
}

void logsink_detach(fd_selector s) {
    detach(s, true);
}

void logsink_detach_nowait(fd_selector s) {
    detach(s, false);
}
