/* Derived from reference/course-material/example/socks5nio.c by Juan F. Codagnone;
 * rewritten and extended by the ProxySOCKS5 team. */
#include "server.h"

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <unistd.h>

#include "common/log.h"
#include "common/netutil.h"
#include "server/access/access.h"
#include "server/access/metrics.h"
#include "server/access/settings.h"
#include "session.h"

#define SOCKS5_LISTENER_MAX    2
#define SOCKS5_ACCEPT_BATCH    64
#define SOCKS5_ACCEPT_RETRY_MS 1000

struct socks5_server {
    struct socks5_server_deps deps;
    size_t count, listener_count;
    struct socks5_session_link *sessions;
    int listeners[SOCKS5_LISTENER_MAX];
    bool paused, closing;
};

static void close_fd(int fd) {
    if (close(fd) < 0) {
        log_emit(LOG_LEVEL_WARN, "could not close SOCKS server descriptor");
    }
}

static void set_accepting(struct socks5_server *srv, bool accepting) {
    for (size_t i = 0; i < srv->listener_count; ++i) {
        int fd = srv->listeners[i];
        if (selector_set_interest(srv->deps.selector, fd, accepting ? OP_READ : OP_NOOP) !=
                SELECTOR_SUCCESS ||
            selector_set_timeout(srv->deps.selector, fd, accepting ? 0 : SOCKS5_ACCEPT_RETRY_MS) !=
                SELECTOR_SUCCESS) {
            log_emit(LOG_LEVEL_ERROR, "could not update SOCKS listener readiness");
        }
    }
    srv->paused = !accepting;
}

static void listener_timeout(struct selector_key *key) {
    struct socks5_server *srv = key->data;
    if (srv->paused && !srv->closing) {
        set_accepting(srv, true);
    }
}

static void listener_read(struct selector_key *key) {
    struct socks5_server *srv = key->data;
    if (srv->closing || srv->paused) {
        return;
    }
    for (size_t i = 0; i < SOCKS5_ACCEPT_BATCH; ++i) {
        struct sockaddr_storage address;
        socklen_t len = sizeof(address);
        int fd = accept(key->fd, (struct sockaddr *)&address, &len);
        if (fd < 0) {
            int error = errno;
            if (error == ECONNABORTED) {
                continue;
            }
            if (error == EINTR || error == EAGAIN || error == EWOULDBLOCK) {
                return;
            }
            log_emit(LOG_LEVEL_WARN, "SOCKS listener paused after accept error %d", error);
            set_accepting(srv, false);
            return;
        }
        if (srv->count >= settings_uint(srv->deps.access->settings, SETTING_MAX_CLIENTS)) {
            metrics_rejected_max_clients(srv->deps.access->metrics);
            close_fd(fd);
            continue;
        }
        if (selector_fd_set_nio(fd) < 0 || fcntl(fd, F_SETFD, FD_CLOEXEC) < 0 ||
            netutil_set_nosigpipe(fd) < 0 ||
            socks5_session_new(srv, &srv->deps, fd, (const struct sockaddr *)&address, len) ==
                NULL) {
            close_fd(fd);
        }
    }
}

static void listener_close(struct selector_key *key) {
    close_fd(key->fd);
}

static const fd_handler listener_handler = {
    .handle_read = listener_read,
    .handle_timeout = listener_timeout,
    .handle_close = listener_close,
};

struct socks5_server *socks5_server_new(const struct socks5_server_deps *deps) {
    struct socks5_server *srv = calloc(1, sizeof(*srv));
    if (srv != NULL) {
        srv->deps = *deps;
    }
    return srv;
}

int socks5_server_listen(struct socks5_server *srv, int fd) {
    if (srv->closing || srv->listener_count == SOCKS5_LISTENER_MAX) {
        errno = EINVAL;
        return -1;
    }
    selector_status status =
        selector_register(srv->deps.selector, fd, &listener_handler, OP_READ, srv, NULL);
    if (status != SELECTOR_SUCCESS) {
        log_emit(LOG_LEVEL_ERROR, "could not register SOCKS listener: %s", selector_error(status));
        errno = EIO;
        return -1;
    }
    srv->listeners[srv->listener_count++] = fd;
    return 0;
}

void socks5_server_session_started(struct socks5_server *srv, struct socks5_session_link *link) {
    link->next = srv->sessions;
    if (link->next != NULL) {
        link->next->prev = link;
    }
    srv->sessions = link;
    ++srv->count;
}

void socks5_server_session_ended(struct socks5_server *srv, struct socks5_session_link *link) {
    if (link->prev != NULL) {
        link->prev->next = link->next;
    } else {
        srv->sessions = link->next;
    }
    if (link->next != NULL) {
        link->next->prev = link->prev;
    }
    --srv->count;
    if (srv->paused && !srv->closing) {
        set_accepting(srv, true);
    }
}

size_t socks5_server_sessions(const struct socks5_server *srv) {
    return srv->count;
}

void socks5_server_close(struct socks5_server *srv) {
    if (srv == NULL || srv->closing) {
        return;
    }
    srv->closing = true;
    while (srv->listener_count != 0) {
        int fd = srv->listeners[--srv->listener_count];
        selector_status status = selector_unregister_fd(srv->deps.selector, fd);
        if (status != SELECTOR_SUCCESS) {
            log_emit(LOG_LEVEL_ERROR, "could not unregister SOCKS listener: %s",
                     selector_error(status));
        }
    }
    while (srv->sessions != NULL) {
        socks5_session_end(srv->sessions->session);
    }
}

void socks5_server_free(struct socks5_server *srv) {
    socks5_server_close(srv);
    free(srv);
}
