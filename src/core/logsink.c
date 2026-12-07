#include "core/logsink.h"

#include "common/log.h"

#include <fcntl.h>
#include <stdlib.h>

struct sink {
    struct selector_key key;
    int original_flags;
};

static void drop_registration(struct sink *sink) {
    (void)selector_unregister_fd(sink->key.s, sink->key.fd);
}

static void notify_writable(void *context) {
    struct sink *sink = context;
    if (selector_set_interest_key(&sink->key, OP_WRITE) != SELECTOR_SUCCESS) {
        drop_registration(sink);
    }
}

static void handle_write(struct selector_key *key) {
    const enum log_drain_status result = log_drain();
    if (result == LOG_DRAIN_ERROR ||
        (result == LOG_DRAIN_EMPTY &&
         selector_set_interest_key(key, OP_NOOP) != SELECTOR_SUCCESS)) {
        drop_registration(key->data);
    }
}

static void handle_close(struct selector_key *key) {
    struct sink *sink = key->data;
    log_detach();
    if (!(sink->original_flags & O_NONBLOCK)) {
        /* The fd may already be invalid on the POLLNVAL path. */
        (void)fcntl(key->fd, F_SETFL, sink->original_flags);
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
    *sink =
        (struct sink){.key = {.s = s, .fd = fd, .data = sink}, .original_flags = original_flags};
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

void logsink_detach(fd_selector s) {
    struct sink *sink = log_attachment(notify_writable);
    if (sink != NULL && s == sink->key.s) {
        drop_registration(sink);
    }
}
