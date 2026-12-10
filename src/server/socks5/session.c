/* Derived from reference/course-material/example/socks5nio.c by Juan F. Codagnone;
 * rewritten and extended by the ProxySOCKS5 team. */

#include "session.h"

#include <errno.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "auth.h"
#include "common/log.h"
#include "common/netutil.h"
#include "connector.h"
#include "core/resolver.h"
#include "core/stm.h"
#include "hello.h"
#include "relay.h"
#include "server/access/access.h"
#include "server/access/accesslog.h"
#include "server/access/metrics.h"
#include "server/access/settings.h"
#include "server/access/users.h"

enum session_state {
    HELLO_READ,
    HELLO_WRITE,
    AUTH_READ,
    AUTH_WRITE,
    REQUEST_READ,
    RESOLVING,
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
    selector_id client_id;
    unsigned references;
    bool ending, client_eof, owns_client;
    bool reached_request, authenticated, connected, job_pending;
    int reply;
    int64_t deadline, last_activity, started_ms, resolve_started;
    uint32_t handshake_ms;
    size_t buffer_size;
    buffer input, output;
    union {
        struct hello_parser hello;
        struct auth_parser auth;
        struct request_parser request;
    } parser;
    uint8_t method;
    struct request_dest requested;
    struct sockaddr_storage client_addr;
    socklen_t client_len;
    time_t started;
    resolver_job_id job;
    uint8_t username[USERS_NAME_MAX];
    uint8_t username_len;
    struct access_session access;
    struct connector connector;
    struct relay relay;
    uint8_t storage[];
};

static const fd_handler session_handler;

static unsigned connect_result(struct socks5_session *s, enum connector_status status);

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

static void count_reply(struct socks5_session *s, enum socks5_reply reply) {
    s->reply = (int)reply;
    metrics_reply(s->deps.access->metrics, (uint8_t)reply);
}

static unsigned fail_request(struct socks5_session *s, enum socks5_reply reply) {
    bool queued = request_marshal_reply(&s->output, reply, NULL);
    if (queued) {
        count_reply(s, reply);
    }
    return fail_after_write(s, queued);
}

static struct connector_env connector_env(struct socks5_session *s) {
    return (struct connector_env){
        .selector = s->deps.selector,
        .handler = &session_handler,
        .data = s,
        .listeners = s->deps.listeners,
        .settings = s->deps.access->settings,
        .metrics = s->deps.access->metrics,
    };
}

static unsigned start_address(struct socks5_session *s, const struct sockaddr *address,
                              socklen_t len) {
    struct connector_env env = connector_env(s);
    connector_init_address(&s->connector, &env, address, len);
    return connect_result(s, connector_start(&s->connector));
}

static void cancel_resolve(struct socks5_session *s) {
    if (!s->job_pending || s->deps.resolver == NULL) {
        s->job_pending = false;
        return;
    }
    resolver_cancel(s->deps.resolver, s->job);
    s->job_pending = false;
}

static unsigned resolve_failure(struct socks5_session *s, uint64_t latency) {
    metrics_resolve(s->deps.access->metrics, false, latency);
    return fail_request(s, SOCKS5_REPLY_HOST_UNREACHABLE);
}

static unsigned submit_name(struct socks5_session *s, const char *name, uint16_t port) {
    int64_t now = now_ms();
    if (s->deps.resolver == NULL || now < 0) {
        return fail_request(s, SOCKS5_REPLY_GENERAL_FAILURE);
    }
    enum resolver_status status =
        resolver_submit(s->deps.resolver, name, port, s->client_id, &s->job);
    if (status != RESOLVER_OK) {
        return fail_request(s, SOCKS5_REPLY_GENERAL_FAILURE);
    }
    s->job_pending = true;
    s->resolve_started = now;
    s->deadline =
        now + (int64_t)settings_uint(s->deps.access->settings, SETTING_RESOLVE_TIMEOUT) * 1000;
    return RESOLVING;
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
    s->connected = true;
    count_reply(s, SOCKS5_REPLY_SUCCEEDED);
    int64_t now = now_ms();
    if (now < 0) {
        return DONE;
    }
    s->deadline = now + s->handshake_ms;
    return REPLY_WRITE;
}

static unsigned process_request(struct socks5_session *s) {
    s->reached_request = true;
    struct request_parser *p = &s->parser.request;
    enum request_state state = request_consume(p, &s->input);
    if (!request_is_done(state) && !s->client_eof) {
        return REQUEST_READ;
    }
    if (state != REQUEST_DONE) {
        return fail_request(s, request_error_reply(state));
    }
    s->requested = p->dest;
    if (p->cmd != REQUEST_CMD_CONNECT) {
        return fail_request(s, SOCKS5_REPLY_COMMAND_NOT_SUPPORTED);
    }
    struct dest_target target;
    if (dest_from_request(&p->dest, &target) != DEST_OK) {
        return fail_request(s, SOCKS5_REPLY_GENERAL_FAILURE);
    }
    if (target.is_name) {
        return submit_name(s, target.name, target.port);
    }
    return start_address(s, (const struct sockaddr *)&target.addr, target.addr_len);
}

static struct socks5_session *session_from_access(struct access_session *access) {
    return (struct socks5_session *)((char *)access - offsetof(struct socks5_session, access));
}

static void session_revoke(struct access_session *access) {
    socks5_session_end(session_from_access(access));
}

static void record_auth_failure(struct socks5_session *s, const uint8_t *name, size_t len) {
    time_t started = time(NULL);
    struct access_record record = {
        .started = started < 0 ? 0 : started,
        .client = s->client_len != 0 ? (const struct sockaddr *)&s->client_addr : NULL,
        .outcome = ACCESS_OUTCOME_AUTH_FAIL,
        .requested.kind = ACCESS_DEST_NONE,
    };
    if (users_valid_name(name, len)) {
        record.username = name;
        record.username_len = len;
    }
    accesslog_append(s->deps.access->log, &record);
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
    struct users_entry *user =
        users_authenticate(s->deps.access->users, p->uname, p->ulen, p->passwd, p->plen);
    metrics_auth(s->deps.access->metrics, user != NULL);
    if (user != NULL) {
        s->username_len = p->ulen;
        memcpy(s->username, p->uname, p->ulen);
        s->authenticated = true;
        s->access.kind = ACCESS_SESSION_SOCKS;
        s->access.revoke = session_revoke;
        users_attach(s->deps.access->users, user, &s->access);
    } else {
        record_auth_failure(s, p->uname, p->ulen);
    }
    auth_parser_wipe(p);
    bool queued = auth_marshal(&s->output, user != NULL ? AUTH_STATUS_OK : AUTH_STATUS_FAIL);
    return user != NULL ? (queued ? AUTH_WRITE : DONE) : fail_after_write(s, queued);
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

static unsigned relay_result(struct socks5_session *s, enum relay_status status, size_t moved,
                             uint64_t up, uint64_t down) {
    if (up != 0 || down != 0) {
        metrics_bytes(s->deps.access->metrics, up, down);
        users_add_bytes(&s->access, up, down);
    }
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
    return relay_result(s, status, moved, 0, 0);
}

static unsigned relay_write(struct selector_key *key) {
    struct socks5_session *s = key->data;
    uint64_t up = s->relay.bytes_up;
    uint64_t down = s->relay.bytes_down;
    size_t moved = 0;
    enum relay_status status = relay_on_writable(&s->relay, key->fd, &moved);
    return relay_result(s, status, moved, s->relay.bytes_up - up, s->relay.bytes_down - down);
}

static unsigned resolve_ready(struct selector_key *key) {
    struct socks5_session *s = key->data;
    if (!s->job_pending || s->deps.resolver == NULL) {
        return RESOLVING;
    }
    struct resolver_result result;
    enum resolver_status status = resolver_take(s->deps.resolver, s->job, &result);
    s->job_pending = false;
    if (status != RESOLVER_OK) {
        log_emit(LOG_LEVEL_WARN, "resolver result discarded");
        return resolve_failure(s, 0);
    }
    if (result.gai_error != 0 || result.addrs == NULL) {
        if (result.addrs != NULL) {
            freeaddrinfo(result.addrs);
        }
        return resolve_failure(s, result.latency_ms);
    }
    metrics_resolve(s->deps.access->metrics, true, result.latency_ms);
    struct connector_env env = connector_env(s);
    connector_init_list(&s->connector, &env, result.addrs);
    return connect_result(s, connector_start(&s->connector));
}

static unsigned resolve_timeout(struct selector_key *key) {
    struct socks5_session *s = key->data;
    if (!expired(s)) {
        return arm_deadline(s) ? RESOLVING : DONE;
    }
    int64_t now = now_ms();
    uint64_t latency = now >= s->resolve_started ? (uint64_t)(now - s->resolve_started) : 0;
    cancel_resolve(s);
    return resolve_failure(s, latency);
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
    case RESOLVING:
        ok = selector_set_interest(key->s, s->client_fd, OP_NOOP) == SELECTOR_SUCCESS &&
             arm_deadline(s);
        break;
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
    [RESOLVING] = {RESOLVING, arrive, NULL, NULL, NULL, resolve_ready, resolve_timeout},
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

static void session_block(struct selector_key *key) {
    struct socks5_session *s = key->data;
    ++s->references;
    stm_handler_block(&s->stm, key);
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
    /* This descriptor's own reference keeps s alive through socks5_session_end. */
    release(s); // NOLINT(clang-analyzer-unix.Malloc)
}

static const fd_handler session_handler = {
    .handle_read = session_read,
    .handle_write = session_write,
    .handle_block = session_block,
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

static void fill_requested(const struct request_dest *dest, struct access_dest *out) {
    out->port = dest->port;
    switch (dest->atyp) {
    case REQUEST_ATYP_IPV4:
        out->kind = ACCESS_DEST_IPV4;
        memcpy(&out->addr.v4, dest->addr, sizeof(out->addr.v4));
        return;
    case REQUEST_ATYP_IPV6:
        out->kind = ACCESS_DEST_IPV6;
        memcpy(&out->addr.v6, dest->addr, sizeof(out->addr.v6));
        return;
    case REQUEST_ATYP_DOMAIN:
        out->kind = ACCESS_DEST_DOMAIN;
        out->addr.domain.name = dest->addr;
        out->addr.domain.len = dest->len;
        return;
    default:
        out->kind = ACCESS_DEST_NONE;
        return;
    }
}

static void record_session(struct socks5_session *s) {
    if (!s->reached_request) {
        return;
    }
    int64_t now = now_ms();
    struct access_record record = {
        .started = s->started,
        .duration_ms = now >= s->started_ms ? (uint64_t)(now - s->started_ms) : 0,
        .client = s->client_len != 0 ? (const struct sockaddr *)&s->client_addr : NULL,
        .outcome = s->reply < 0 ? ACCESS_OUTCOME_NO_REPLY : ACCESS_OUTCOME_REPLY,
        .reply = s->reply < 0 ? 0 : (uint8_t)s->reply,
        .bytes_up = s->relay.bytes_up,
        .bytes_down = s->relay.bytes_down,
    };
    if (s->authenticated) {
        record.username = s->username;
        record.username_len = s->username_len;
    }
    fill_requested(&s->requested, &record.requested);
    if (s->connected && s->connector.peer_len != 0) {
        record.connected = (const struct sockaddr *)&s->connector.peer;
    }
    accesslog_append(s->deps.access->log, &record);
}

void socks5_session_end(struct socks5_session *s) {
    if (s->ending) {
        return;
    }
    s->ending = true;
    ++s->references;
    record_session(s);
    users_detach(s->deps.access->users, &s->access);
    cancel_resolve(s);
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
    s->reply = -1;
    s->started_ms = now;
    s->started = time(NULL);
    if (s->started < 0) {
        s->started = 0;
    }
    if (client != NULL && len != 0 && len <= sizeof(s->client_addr)) {
        memcpy(&s->client_addr, client, len);
        s->client_len = len;
    }
    s->buffer_size = size;
    s->handshake_ms = settings_uint(deps->access->settings, SETTING_HANDSHAKE_TIMEOUT) * 1000u;
    s->deadline = now + s->handshake_ms;
    s->stm = (struct state_machine){
        .initial = HELLO_READ, .error_state = DONE, .states_count = STATE_COUNT, .states = states};
    hello_parser_init(&s->parser.hello);
    if (!stm_init(&s->stm) || !buffer_init(&s->input, size, s->storage) ||
        !buffer_init(&s->output, size, s->storage + size) ||
        selector_register(deps->selector, client_fd, &session_handler, OP_READ, s, &s->client_id) !=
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
