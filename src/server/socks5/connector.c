#include "connector.h"

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <unistd.h>

#include "common/log.h"
#include "common/netutil.h"
#include "server/access/metrics.h"
#include "server/access/settings.h"

enum socks5_reply connector_reply_from_errno(int err) {
    switch (err) {
    case ENETUNREACH:
        return SOCKS5_REPLY_NETWORK_UNREACHABLE;
    case EHOSTUNREACH:
        return SOCKS5_REPLY_HOST_UNREACHABLE;
    case ECONNREFUSED:
        return SOCKS5_REPLY_CONNECTION_REFUSED;
    case ETIMEDOUT:
        return SOCKS5_REPLY_TTL_EXPIRED;
    default:
        return SOCKS5_REPLY_GENERAL_FAILURE;
    }
}

enum socks5_reply connector_failure_reply(const struct connector_tally *t) {
    if (t->any_refused) {
        return SOCKS5_REPLY_CONNECTION_REFUSED;
    }
    if (t->last_error == 0 && t->denied != 0) {
        return SOCKS5_REPLY_NOT_ALLOWED;
    }
    return connector_reply_from_errno(t->last_error);
}

static void init(struct connector *c, const struct connector_env *env) {
    *c = (struct connector){.env = *env, .fd = -1, .status = CONNECTOR_FAILED};
}

static bool copy_candidate(struct sockaddr_storage *out, const struct sockaddr *addr,
                           socklen_t len) {
    if (addr == NULL || len < offsetof(struct sockaddr, sa_data) || len > sizeof(*out)) {
        return false;
    }
    if ((addr->sa_family == AF_INET && len < sizeof(struct sockaddr_in)) ||
        (addr->sa_family == AF_INET6 && len < sizeof(struct sockaddr_in6))) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    memcpy(out, addr, len);
    return true;
}

void connector_init_address(struct connector *c, const struct connector_env *env,
                            const struct sockaddr *a, socklen_t len) {
    init(c, env);
    if (copy_candidate(&c->single, a, len)) {
        c->single_len = len;
        c->single_pending = true;
    } else {
        c->tally.invalid++;
    }
}

void connector_init_list(struct connector *c, const struct connector_env *env,
                         struct addrinfo *list) {
    init(c, env);
    c->list = list;
    c->next = list;
}

static bool next_candidate(struct connector *c) {
    if (c->single_pending) {
        c->single_pending = false;
        c->peer = c->single;
        c->peer_len = c->single_len;
        return true;
    }
    while (c->next != NULL) {
        const struct addrinfo *entry = c->next;
        c->next = entry->ai_next;
        if (copy_candidate(&c->peer, entry->ai_addr, entry->ai_addrlen)) {
            c->peer_len = entry->ai_addrlen;
            return true;
        }
        c->tally.invalid++;
    }
    return false;
}

static void record_attempt(struct connector *c) {
    if (!c->attempt_started) {
        return;
    }
    c->attempt_started = false;
    metrics_connect_attempt(c->env.metrics);
    if (++c->tally.attempts == 2) {
        metrics_connect_fallback(c->env.metrics);
    }
}

static void drop_attempt(struct connector *c) {
    if (c->env.selector == NULL || c->fd < 0) {
        return;
    }
    record_attempt(c);
    if (c->registered) {
        /* The session's close callback owns the descriptor and its gauge. */
        selector_status status = selector_unregister_fd(c->env.selector, c->fd);
        if (status != SELECTOR_SUCCESS) {
            log_emit(LOG_LEVEL_WARN, "could not unregister connector descriptor: %s",
                     selector_error(status));
        }
    } else {
        if (close(c->fd) < 0) {
            log_emit(LOG_LEVEL_WARN, "could not close connector descriptor");
        }
        metrics_fd_closed(c->env.metrics);
    }
    c->fd = -1;
    c->registered = false;
    c->status = CONNECTOR_FAILED;
}

static void fail_attempt(struct connector *c, int error) {
    c->tally.last_error = error;
    c->tally.any_refused |= error == ECONNREFUSED;
    drop_attempt(c);
}

static bool register_attempt(struct connector *c, fd_interest interest) {
    c->registered = selector_register(c->env.selector, c->fd, c->env.handler, interest, c->env.data,
                                      NULL) == SELECTOR_SUCCESS;
    return c->registered;
}

static bool complete_attempt(struct connector *c) {
    if (!settings_bool(c->env.settings, SETTING_ALLOW_LOOPBACK)) {
        struct sockaddr_storage local, remote;
        socklen_t local_len = sizeof(local), remote_len = sizeof(remote);
        if (getsockname(c->fd, (struct sockaddr *)&local, &local_len) < 0 ||
            getpeername(c->fd, (struct sockaddr *)&remote, &remote_len) < 0) {
            fail_attempt(c, errno);
            return false;
        }
        if (dest_is_self((const struct sockaddr *)&local, (const struct sockaddr *)&remote,
                         c->env.listeners)) {
            c->tally.denied++;
            c->attempt_started = false;
            drop_attempt(c);
            return false;
        }
    }

    if (c->registered) {
        if (selector_set_timeout(c->env.selector, c->fd, 0) != SELECTOR_SUCCESS ||
            selector_set_interest(c->env.selector, c->fd, OP_NOOP) != SELECTOR_SUCCESS) {
            fail_attempt(c, EIO);
            return false;
        }
    } else if (!register_attempt(c, OP_NOOP)) {
        fail_attempt(c, ENOMEM);
        return false;
    }
    record_attempt(c);
    c->status = CONNECTOR_CONNECTED;
    return true;
}

enum connector_status connector_start(struct connector *c) {
    if (c->env.selector == NULL || c->env.handler == NULL || c->env.handler->handle_close == NULL) {
        c->tally.last_error = EINVAL;
        return CONNECTOR_FAILED;
    }
    if (c->fd >= 0) {
        return c->status;
    }

    while (next_candidate(c)) {
        dest_normalize(&c->peer, &c->peer_len);
        const struct sockaddr *peer = (const struct sockaddr *)&c->peer;
        if (peer->sa_family != AF_INET && peer->sa_family != AF_INET6) {
            continue;
        }
        bool allow_loopback = settings_bool(c->env.settings, SETTING_ALLOW_LOOPBACK);
        enum dest_verdict verdict = dest_check_address(peer, c->env.listeners, allow_loopback);
        if (verdict == DEST_INVALID) {
            c->tally.invalid++;
            continue;
        }
        if (verdict == DEST_DENIED) {
            c->tally.denied++;
            continue;
        }

        c->fd = socket(peer->sa_family, SOCK_STREAM, 0);
        if (c->fd < 0) {
            if (errno == EAFNOSUPPORT) {
                continue;
            }
            c->tally.last_error = errno;
            return CONNECTOR_FAILED;
        }
        metrics_fd_opened(c->env.metrics);
        if (selector_fd_set_nio(c->fd) < 0 || fcntl(c->fd, F_SETFD, FD_CLOEXEC) < 0 ||
            netutil_set_nosigpipe(c->fd) < 0) {
            fail_attempt(c, errno);
            return CONNECTOR_FAILED;
        }

        c->attempt_started = true;
        if (connect(c->fd, peer, c->peer_len) == 0) {
            if (complete_attempt(c)) {
                return CONNECTOR_CONNECTED;
            }
            continue;
        }

        if (errno == EINPROGRESS || errno == EINTR) {
            uint32_t timeout_ms = settings_uint(c->env.settings, SETTING_CONNECT_TIMEOUT) * 1000u;
            if (!register_attempt(c, OP_WRITE)) {
                fail_attempt(c, ENOMEM);
                continue;
            }
            if (selector_set_timeout(c->env.selector, c->fd, timeout_ms) != SELECTOR_SUCCESS) {
                fail_attempt(c, EIO);
                continue;
            }
            c->status = CONNECTOR_PENDING;
            return CONNECTOR_PENDING;
        }
        fail_attempt(c, errno);
    }
    return CONNECTOR_FAILED;
}

enum connector_status connector_on_writable(struct connector *c) {
    if (!c->registered || c->status != CONNECTOR_PENDING) {
        return c->registered ? c->status : CONNECTOR_FAILED;
    }
    int error;
    socklen_t len = sizeof(error);
    if (getsockopt(c->fd, SOL_SOCKET, SO_ERROR, &error, &len) < 0) {
        if (errno == EINTR) {
            return CONNECTOR_PENDING;
        }
        error = errno;
    }
    if (error != 0) {
        fail_attempt(c, error);
    } else if (complete_attempt(c)) {
        return CONNECTOR_CONNECTED;
    }
    return connector_start(c);
}

enum connector_status connector_on_timeout(struct connector *c) {
    if (!c->registered || c->status != CONNECTOR_PENDING) {
        return c->registered ? c->status : CONNECTOR_FAILED;
    }
    fail_attempt(c, ETIMEDOUT);
    return connector_start(c);
}

int connector_take_fd(struct connector *c) {
    if (c->status != CONNECTOR_CONNECTED) {
        return -1;
    }
    int fd = c->fd;
    c->fd = -1;
    c->registered = false;
    c->status = CONNECTOR_FAILED;
    c->next = NULL;
    return fd;
}

void connector_release(struct connector *c) {
    drop_attempt(c);
    if (c->list != NULL) {
        freeaddrinfo(c->list);
        c->list = NULL;
    }
    c->next = NULL;
    c->single_pending = false;
}
