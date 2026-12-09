/* Derived from reference/course-material/example/socks5nio.c by Juan F. Codagnone;
 * rewritten and extended by the ProxySOCKS5 team. */

#include "session.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "auth.h"
#include "common/log.h"
#include "common/netutil.h"
#include "connector.h"
#include "core/stm.h"
#include "hello.h"
#include "relay.h"
#include "server/access/access.h"
#include "server/access/metrics.h"
#include "server/access/settings.h"
#include "server/access/users.h"

enum session_state {
    HELLO_READ,
    HELLO_WRITE,
    AUTH_READ,
    AUTH_WRITE,
    REQUEST_READ,
    CONNECTING,
    REPLY_WRITE,
    RELAY,
    FAIL_WRITE,
    LINGER,
    DONE,
    STATE_COUNT
};

struct socks5_session {
    struct state_machine stm;
    struct socks5_server *server;
    struct socks5_server_deps deps;
    struct socks5_session_link link;
    int client_fd, attempt_fd, dest_fd;
    unsigned references;
    bool ending, client_eof, owns_client;
    int64_t deadline, last_activity;
    uint32_t handshake_ms;
    size_t buffer_size;
    buffer input, output;
    union {
        struct hello_parser hello;
        struct auth_parser auth;
        struct request_parser request;
    } parser;
    uint8_t method;
    struct connector connector;
    struct relay relay;
    uint8_t storage[];
};

static const fd_handler session_handler;

static int64_t now_ms(void) {
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now) < 0) {
        return -1;
    }
    return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

static bool expired(const struct socks5_session *s) {
    int64_t now = now_ms();
    return now < 0 || now >= s->deadline;
}

static bool arm_deadline(struct socks5_session *s) {
    int64_t now = now_ms();
    if (now < 0) {
        return false;
    }
    int64_t remaining = s->deadline - now;
    uint32_t delay = remaining <= 0 ? 1 : (uint32_t)remaining;
    return selector_set_timeout(s->deps.selector, s->client_fd, delay) == SELECTOR_SUCCESS;
}

static bool transient_error(int error) {
    return error == EINTR || error == EAGAIN || error == EWOULDBLOCK;
}

static unsigned fail_after_write(struct socks5_session *s, bool queued) {
    int64_t now = now_ms();
    if (!queued || now < 0) {
        return DONE;
    }
    s->deadline = now + 10000;
    return FAIL_WRITE;
}

static unsigned fail_request(struct socks5_session *s, enum socks5_reply reply) {
    return fail_after_write(s, request_marshal_reply(&s->output, reply, NULL));
}

static unsigned connect_result(struct socks5_session *s, enum connector_status status) {
    if (s->connector.registered && s->attempt_fd != s->connector.fd) {
        s->attempt_fd = s->connector.fd;
        ++s->references;
    }
    if (status == CONNECTOR_PENDING) {
        return CONNECTING;
    }
    if (status == CONNECTOR_FAILED) {
        return fail_request(s, connector_failure_reply(&s->connector.tally));
    }

    s->dest_fd = connector_take_fd(&s->connector);
    s->attempt_fd = -1;
    struct sockaddr_storage address;
    socklen_t len = sizeof(address);
    if (getsockname(s->dest_fd, (struct sockaddr *)&address, &len) < 0) {
        return fail_request(s, SOCKS5_REPLY_GENERAL_FAILURE);
    }
    if (!request_marshal_reply(&s->output, SOCKS5_REPLY_SUCCEEDED,
                               (const struct sockaddr *)&address)) {
        return DONE;
    }
    int64_t now = now_ms();
    if (now < 0) {
        return DONE;
    }
    s->deadline = now + s->handshake_ms;
    return REPLY_WRITE;
}

static unsigned process_request(struct socks5_session *s) {
    struct request_parser *p = &s->parser.request;
    enum request_state state = request_consume(p, &s->input);
    if (!request_is_done(state) && !s->client_eof) {
        return REQUEST_READ;
    }
    if (state != REQUEST_DONE) {
        return fail_request(s, request_error_reply(state));
    }
    if (p->cmd != REQUEST_CMD_CONNECT) {
        return fail_request(s, SOCKS5_REPLY_COMMAND_NOT_SUPPORTED);
    }
    struct dest_target target;
    if (dest_from_request(&p->dest, &target) != DEST_OK) {
        return fail_request(s, SOCKS5_REPLY_GENERAL_FAILURE);
    }
    if (target.is_name) {
        return fail_request(s, SOCKS5_REPLY_HOST_UNREACHABLE);
    }

    const struct connector_env env = {
        .selector = s->deps.selector,
        .handler = &session_handler,
        .data = s,
        .listeners = s->deps.listeners,
        .settings = s->deps.access->settings,
        .metrics = s->deps.access->metrics,
    };
    connector_init_address(&s->connector, &env, (const struct sockaddr *)&target.addr,
                           target.addr_len);
    return connect_result(s, connector_start(&s->connector));
}

static unsigned process_auth(struct socks5_session *s) {
    struct auth_parser *p = &s->parser.auth;
    enum auth_state state = auth_consume(p, &s->input);
    if (state == AUTH_ERROR || (s->client_eof && state != AUTH_DONE)) {
        return DONE;
    }
    if (state != AUTH_DONE) {
        return AUTH_READ;
    }
    bool accepted =
        users_authenticate(s->deps.access->users, p->uname, p->ulen, p->passwd, p->plen) != NULL;
    auth_parser_wipe(p);
    bool queued = auth_marshal(&s->output, accepted ? AUTH_STATUS_OK : AUTH_STATUS_FAIL);
    return accepted ? (queued ? AUTH_WRITE : DONE) : fail_after_write(s, queued);
}

static unsigned process_hello(struct socks5_session *s) {
    struct hello_parser *p = &s->parser.hello;
    enum hello_state state = hello_consume(p, &s->input);
    if (!hello_is_done(state) && !s->client_eof) {
        return HELLO_READ;
    }
    if (s->client_eof && !p->started) {
        return DONE;
    }
    s->method = hello_select(p, settings_bool(s->deps.access->settings, SETTING_NO_AUTH));
    bool queued = hello_marshal(&s->output, s->method);
    return s->method == HELLO_METHOD_NONE ? fail_after_write(s, queued)
                                          : (queued ? HELLO_WRITE : DONE);
}

static unsigned read_handshake(struct selector_key *key) {
    struct socks5_session *s = key->data;
    unsigned state = stm_state(&s->stm);
    if (expired(s)) {
        return DONE;
    }
    buffer_compact(&s->input);
    size_t available;
    uint8_t *out = buffer_write_ptr(&s->input, &available);
    if (available == 0) {
        return DONE;
    }
    ssize_t n = recv(key->fd, out, available, 0);
    if (n < 0) {
        return transient_error(errno) ? state : DONE;
    }
    s->client_eof = n == 0;
    if (!buffer_write_adv(&s->input, (size_t)n)) {
        return DONE;
    }
    switch (state) {
    case HELLO_READ:
        return process_hello(s);
    case AUTH_READ:
        return process_auth(s);
    default:
        return process_request(s);
    }
}

static unsigned write_handshake(struct selector_key *key) {
    struct socks5_session *s = key->data;
    unsigned state = stm_state(&s->stm);
    if (expired(s)) {
        return DONE;
    }
    size_t available;
    const uint8_t *data = buffer_read_ptr(&s->output, &available);
    if (available != 0) {
        ssize_t n = send(key->fd, data, available, NETUTIL_SEND_FLAGS);
        if (n < 0) {
            return transient_error(errno) ? state : DONE;
        }
        if (!buffer_read_adv(&s->output, (size_t)n)) {
            return DONE;
        }
        if (buffer_can_read(&s->output)) {
            return state;
        }
    }

    switch (state) {
    case HELLO_WRITE:
        if (s->method == HELLO_METHOD_USERPASS) {
            auth_parser_init(&s->parser.auth);
            return process_auth(s);
        }
        /* No-auth and successful authentication enter the same request phase. */
        request_parser_init(&s->parser.request);
        return process_request(s);
    case AUTH_WRITE:
        request_parser_init(&s->parser.request);
        return process_request(s);
    case REPLY_WRITE:
        return RELAY;
    default:
        if (s->client_eof) {
            return DONE;
        }
        if (shutdown(s->client_fd, SHUT_WR) < 0) {
            return errno == EINTR ? state : DONE;
        }
        return LINGER;
    }
}

static unsigned linger_read(struct selector_key *key) {
    struct socks5_session *s = key->data;
    if (expired(s)) {
        return DONE;
    }
    ssize_t n = recv(key->fd, s->storage, s->buffer_size, 0);
    return n > 0 || (n < 0 && transient_error(errno)) ? LINGER : DONE;
}

static unsigned connect_ready(struct selector_key *key) {
    struct socks5_session *s = key->data;
    return connect_result(s, connector_on_writable(&s->connector));
}

static unsigned connect_timeout(struct selector_key *key) {
    struct socks5_session *s = key->data;
    return connect_result(s, connector_on_timeout(&s->connector));
}

static bool relay_interests(struct socks5_session *s) {
    fd_interest client, dest;
    relay_interest(&s->relay, &client, &dest);
    return selector_set_interest(s->deps.selector, s->client_fd, client) == SELECTOR_SUCCESS &&
           selector_set_interest(s->deps.selector, s->dest_fd, dest) == SELECTOR_SUCCESS;
}

static uint32_t idle_ms(const struct socks5_session *s) {
    return settings_uint(s->deps.access->settings, SETTING_IDLE_TIMEOUT) * 1000u;
}

static unsigned relay_result(struct socks5_session *s, enum relay_status status, size_t moved) {
    if (status != RELAY_OK || !relay_interests(s)) {
        return DONE;
    }
    if (moved != 0) {
        s->last_activity = now_ms();
        if (s->last_activity < 0) {
            return DONE;
        }
    }
    return RELAY;
}

static unsigned relay_read(struct selector_key *key) {
    struct socks5_session *s = key->data;
    size_t moved = 0;
    enum relay_status status = relay_on_readable(&s->relay, key->fd, &moved);
    return relay_result(s, status, moved);
}

static unsigned relay_write(struct selector_key *key) {
    struct socks5_session *s = key->data;
    size_t moved = 0;
    enum relay_status status = relay_on_writable(&s->relay, key->fd, &moved);
    return relay_result(s, status, moved);
}

static unsigned relay_timeout(struct selector_key *key) {
    struct socks5_session *s = key->data;
    s->deadline = s->last_activity + idle_ms(s);
    return !expired(s) && arm_deadline(s) ? RELAY : DONE;
}

static unsigned phase_timeout(struct selector_key *key) {
    struct socks5_session *s = key->data;
    return !expired(s) && arm_deadline(s) ? stm_state(&s->stm) : DONE;
}

static void arrive(unsigned state, struct selector_key *key) {
    struct socks5_session *s = key->data;
    bool ok;
    switch (state) {
    case DONE:
        socks5_session_end(s);
        return;
    case CONNECTING:
        ok = selector_set_interest(key->s, s->client_fd, OP_NOOP) == SELECTOR_SUCCESS &&
             selector_set_timeout(key->s, s->client_fd, 0) == SELECTOR_SUCCESS;
        break;
    case RELAY: {
        const struct dissector *dissector = NULL;
        void *dissector_state = NULL;
        if (settings_bool(s->deps.access->settings, SETTING_DISSECTORS)) {
            dissector = dissect_find((const struct sockaddr *)&s->connector.peer);
            if (dissector != NULL && dissector->init != NULL) {
                dissector_state = dissector->init();
                if (dissector_state == NULL) {
                    dissector = NULL;
                }
            }
        }
        relay_init(&s->relay, s->client_fd, s->dest_fd, &s->input, &s->output, dissector,
                   dissector_state, NULL);
        s->last_activity = now_ms();
        s->deadline = s->last_activity + idle_ms(s);
        ok = s->last_activity >= 0 && relay_interests(s) && arm_deadline(s);
        break;
    }
    default: {
        if (state == FAIL_WRITE) {
            secret_wipe(s->storage, s->buffer_size);
            buffer_reset(&s->input);
            connector_release(&s->connector);
        }
        fd_interest interest =
            state == HELLO_READ || state == AUTH_READ || state == REQUEST_READ || state == LINGER
                ? OP_READ
                : OP_WRITE;
        ok = selector_set_interest(key->s, s->client_fd, interest) == SELECTOR_SUCCESS &&
             (state == HELLO_READ || arm_deadline(s));
        break;
    }
    }
    if (!ok) {
        socks5_session_end(s);
    }
}

static const struct state_definition states[STATE_COUNT] = {
    [HELLO_READ] = {HELLO_READ, arrive, NULL, read_handshake, NULL, NULL, phase_timeout},
    [HELLO_WRITE] = {HELLO_WRITE, arrive, NULL, NULL, write_handshake, NULL, phase_timeout},
    [AUTH_READ] = {AUTH_READ, arrive, NULL, read_handshake, NULL, NULL, phase_timeout},
    [AUTH_WRITE] = {AUTH_WRITE, arrive, NULL, NULL, write_handshake, NULL, phase_timeout},
    [REQUEST_READ] = {REQUEST_READ, arrive, NULL, read_handshake, NULL, NULL, phase_timeout},
    [CONNECTING] = {CONNECTING, arrive, NULL, NULL, connect_ready, NULL, connect_timeout},
    [REPLY_WRITE] = {REPLY_WRITE, arrive, NULL, NULL, write_handshake, NULL, phase_timeout},
    [RELAY] = {RELAY, arrive, NULL, relay_read, relay_write, NULL, relay_timeout},
    [FAIL_WRITE] = {FAIL_WRITE, arrive, NULL, NULL, write_handshake, NULL, phase_timeout},
    [LINGER] = {LINGER, arrive, NULL, linger_read, NULL, NULL, phase_timeout},
    [DONE] = {DONE, arrive, NULL, NULL, NULL, NULL, NULL},
};

static void release(struct socks5_session *s) {
    if (--s->references == 0) {
        secret_wipe(&s->parser, sizeof(s->parser));
        secret_wipe(s->storage, s->buffer_size);
        free(s);
    }
}

static void session_read(struct selector_key *key) {
    struct socks5_session *s = key->data;
    ++s->references;
    stm_handler_read(&s->stm, key);
    release(s);
}

static void session_write(struct selector_key *key) {
    struct socks5_session *s = key->data;
    ++s->references;
    stm_handler_write(&s->stm, key);
    release(s);
}

static void session_timeout(struct selector_key *key) {
    struct socks5_session *s = key->data;
    ++s->references;
    stm_handler_timeout(&s->stm, key);
    release(s);
}

static void session_close_fd(struct selector_key *key) {
    struct socks5_session *s = key->data;
    if (key->fd == s->client_fd && !s->owns_client) {
        return;
    }
    if (close(key->fd) < 0) {
        log_emit(LOG_LEVEL_WARN, "could not close SOCKS session descriptor");
    }
    metrics_fd_closed(s->deps.access->metrics);
    if (key->fd == s->client_fd) {
        s->client_fd = -1;
        stm_handler_close(&s->stm, key);
        socks5_session_end(s);
    } else if (key->fd == s->dest_fd) {
        s->dest_fd = -1;
        socks5_session_end(s);
    } else if (key->fd == s->attempt_fd) {
        s->attempt_fd = -1;
    } else {
        /* The connector can close a registration before returning to us. */
        return;
    }
    release(s);
}

static const fd_handler session_handler = {
    .handle_read = session_read,
    .handle_write = session_write,
    .handle_timeout = session_timeout,
    .handle_close = session_close_fd,
};

static void unregister_fd(struct socks5_session *s, int fd) {
    if (fd >= 0) {
        selector_status status = selector_unregister_fd(s->deps.selector, fd);
        if (status != SELECTOR_SUCCESS) {
            log_emit(LOG_LEVEL_ERROR, "could not unregister SOCKS descriptor: %s",
                     selector_error(status));
        }
    }
}

void socks5_session_end(struct socks5_session *s) {
    if (s->ending) {
        return;
    }
    s->ending = true;
    ++s->references;
    connector_release(&s->connector);
    if (s->relay.dissector != NULL && s->relay.dissector->destroy != NULL) {
        s->relay.dissector->destroy(s->relay.dissector_state);
    }
    unregister_fd(s, s->dest_fd);
    unregister_fd(s, s->client_fd);
    metrics_session_closed(s->deps.access->metrics);
    socks5_server_session_ended(s->server, &s->link);
    release(s);
}

struct socks5_session *socks5_session_new(struct socks5_server *srv,
                                          const struct socks5_server_deps *deps, int client_fd,
                                          const struct sockaddr *client, socklen_t len) {
    (void)client;
    (void)len;
    size_t size = settings_uint(deps->access->settings, SETTING_IO_BUFFER_SIZE);
    int64_t now = now_ms();
    if (now < 0) {
        return NULL;
    }
    struct socks5_session *s = calloc(1, sizeof(*s) + 2 * size);
    if (s == NULL) {
        return NULL;
    }
    s->server = srv;
    s->deps = *deps;
    s->link.session = s;
    s->client_fd = client_fd;
    s->attempt_fd = s->dest_fd = -1;
    s->buffer_size = size;
    s->handshake_ms = settings_uint(deps->access->settings, SETTING_HANDSHAKE_TIMEOUT) * 1000u;
    s->deadline = now + s->handshake_ms;
    s->stm = (struct state_machine){
        .initial = HELLO_READ, .error_state = DONE, .states_count = STATE_COUNT, .states = states};
    hello_parser_init(&s->parser.hello);
    if (!stm_init(&s->stm) || !buffer_init(&s->input, size, s->storage) ||
        !buffer_init(&s->output, size, s->storage + size) ||
        selector_register(deps->selector, client_fd, &session_handler, OP_READ, s, NULL) !=
            SELECTOR_SUCCESS) {
        free(s);
        return NULL;
    }
    s->references = 1;
    if (!arm_deadline(s)) {
        /* Unregister without transferring fd ownership to the close callback. */
        unregister_fd(s, client_fd);
        free(s);
        return NULL;
    }
    s->owns_client = true;
    metrics_fd_opened(deps->access->metrics);
    metrics_session_opened(deps->access->metrics);
    socks5_server_session_started(srv, &s->link);
    return s;
}
