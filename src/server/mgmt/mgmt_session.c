#include "mgmt_session.h"

#include "common/log.h"
#include "common/netutil.h"
#include "server/access/metrics.h"
#include "server/access/secret.h"
#include "server/access/settings.h"
#include "server/access/users.h"
#include "server/mgmt/mgmt_authlimit.h"
#include "server/mgmt/mgmt_line.h"
#include "server/mgmt/mgmt_wire.h"

#include <errno.h>
#include <fcntl.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#define ACCEPT_BURST    16
#define LISTEN_PAUSE_MS 1000u
#define LINE_ROOM       (S5MP_REPLY_TEXT_MAX + 2)

enum mgmt_state { MGMT_OPEN, MGMT_DELAYING, MGMT_CLOSING, MGMT_LINGER, MGMT_DONE };

struct mgmt_server {
    fd_selector selector;
    int listen_fd;
    bool registered;
    bool owns_fd;
    bool paused;
    bool listen_counted;
    struct mgmt_config cfg;
    struct mgmt_deps deps;
    struct mgmt_authlimit limit;
    struct mgmt_session *slots;
    size_t slot_count;
};

struct mgmt_session {
    bool used;
    int fd;
    enum mgmt_state state;
    struct mgmt_peer peer;
    struct mgmt_line line;
    buffer in, out;
    uint8_t in_raw[1024];
    uint8_t out_raw[4096];
    struct mgmt_reply reply;
    bool greeting_pending;
    bool reply_active;
    bool executing;
    bool revoked;
    bool own_revoke; /* The command in progress is the one that revoked this session. */
    bool peer_eof;
    bool stop_commands;
    uint64_t close_deadline_ms;
    struct mgmt_server *srv;
};

static uint64_t mono_ms(void) {
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now) < 0) {
        return 0;
    }
    return (uint64_t)now.tv_sec * 1000u + (uint64_t)now.tv_nsec / 1000000u;
}

static unsigned idle_ms(const struct mgmt_session *ses) {
    if (ses->srv->cfg.idle_timeout_ms != 0) {
        return ses->srv->cfg.idle_timeout_ms;
    }
    if (ses->srv->deps.settings != NULL) {
        return settings_uint(ses->srv->deps.settings, SETTING_MGMT_IDLE_TIMEOUT) * 1000u;
    }
    return 300000u;
}

static unsigned close_ms(const struct mgmt_server *srv) {
    return srv->cfg.close_timeout_ms == 0 ? 5000u : srv->cfg.close_timeout_ms;
}

static size_t out_room(struct mgmt_session *ses) {
    buffer_compact(&ses->out);
    size_t room = 0;
    (void)buffer_write_ptr(&ses->out, &room);
    return room;
}

static void count_fd(struct mgmt_server *srv, bool opened) {
    if (srv->deps.metrics == NULL) {
        return;
    }
    if (opened) {
        metrics_fd_opened(srv->deps.metrics);
    } else {
        metrics_fd_closed(srv->deps.metrics);
    }
}

static void count_session(struct mgmt_server *srv, bool opened) {
    if (srv->deps.metrics == NULL) {
        return;
    }
    if (opened) {
        metrics_mgmt_session_opened(srv->deps.metrics);
    } else {
        metrics_mgmt_session_closed(srv->deps.metrics);
    }
}

static void resume_listen(struct mgmt_server *srv) {
    if (!srv->paused || !srv->registered) {
        return;
    }
    srv->paused = false;
    if (selector_set_timeout(srv->selector, srv->listen_fd, 0) != SELECTOR_SUCCESS ||
        selector_set_interest(srv->selector, srv->listen_fd, OP_READ) != SELECTOR_SUCCESS) {
        log_emit(LOG_LEVEL_ERROR, "could not resume management listener");
        (void)selector_unregister_fd(srv->selector, srv->listen_fd);
    }
}

static void session_close(struct selector_key *key) {
    struct mgmt_session *ses = key->data;
    if (ses->fd >= 0) {
        (void)close(ses->fd);
        ses->fd = -1;
        count_fd(ses->srv, false);
    }
    if (ses->srv->deps.users != NULL) {
        users_detach(ses->srv->deps.users, &ses->peer.access);
    }
    count_session(ses->srv, false);
    mgmt_line_wipe(&ses->line);
    secret_wipe(ses->in_raw, sizeof(ses->in_raw));
    ses->used = false;
    ses->state = MGMT_DONE;
    resume_listen(ses->srv);
}

static void finish(struct mgmt_session *ses) {
    if (!ses->used || ses->state == MGMT_DONE) {
        return;
    }
    ses->state = MGMT_DONE;
    (void)selector_unregister_fd(ses->srv->selector, ses->fd);
}

static void arm(struct mgmt_session *ses, bool refresh_idle) {
    if (!ses->used || ses->state == MGMT_DONE) {
        return;
    }
    fd_interest interest = OP_NOOP;
    if (ses->state == MGMT_OPEN) {
        buffer_compact(&ses->in);
        if (buffer_can_read(&ses->out)) {
            interest |= OP_WRITE;
        }
        /* A full reply line must fit before another command is read (criterion 42). */
        if (!ses->greeting_pending && !ses->peer_eof && !ses->revoked &&
            buffer_can_write(&ses->in) && out_room(ses) >= LINE_ROOM) {
            interest |= OP_READ;
        }
    } else if (ses->state == MGMT_CLOSING) {
        interest = OP_WRITE;
    } else if (ses->state == MGMT_LINGER) {
        interest = OP_READ;
    }
    if (selector_set_interest(ses->srv->selector, ses->fd, interest) != SELECTOR_SUCCESS) {
        finish(ses);
        return;
    }
    if (ses->state == MGMT_OPEN && refresh_idle) {
        if (selector_set_timeout(ses->srv->selector, ses->fd, idle_ms(ses)) != SELECTOR_SUCCESS) {
            finish(ses);
        }
    } else if (ses->state == MGMT_CLOSING || ses->state == MGMT_LINGER) {
        uint64_t now = mono_ms();
        uint32_t left =
            ses->close_deadline_ms > now ? (uint32_t)(ses->close_deadline_ms - now) : 1u;
        if (selector_set_timeout(ses->srv->selector, ses->fd, left) != SELECTOR_SUCCESS) {
            finish(ses);
        }
    }
}

static void enter_closing(struct mgmt_session *ses) {
    if (ses->state != MGMT_OPEN && ses->state != MGMT_DELAYING) {
        return;
    }
    ses->state = MGMT_CLOSING;
    ses->close_deadline_ms = mono_ms() + close_ms(ses->srv);
}

static bool carries_secret(enum mgmt_cmd_kind kind) {
    return kind == MGMT_CMD_LOGIN || kind == MGMT_CMD_USER_ADD || kind == MGMT_CMD_USER_PASSWD;
}

static struct mgmt_ctx make_ctx(struct mgmt_session *ses) {
    struct mgmt_ctx ctx = {
        .users = ses->srv->deps.users,
        .settings = ses->srv->deps.settings,
        .metrics = ses->srv->deps.metrics,
        .accesslog = ses->srv->deps.accesslog,
        .authlimit = &ses->srv->limit,
        .config = &ses->srv->cfg,
    };
    (void)clock_gettime(CLOCK_MONOTONIC, &ctx.now);
    return ctx;
}

static bool queue_status(struct mgmt_session *ses) {
    if (!mgmt_wire_status(&ses->out, &ses->reply)) {
        return false;
    }
    ses->reply_active = ses->reply.body != MGMT_BODY_NONE;
    if (ses->reply.close_after) {
        ses->stop_commands = true;
    }
    return true;
}

static void fill_body(struct mgmt_session *ses) {
    struct mgmt_ctx ctx = make_ctx(ses);
    while (ses->reply_active && out_room(ses) >= LINE_ROOM) {
        char line[S5MP_REPLY_TEXT_MAX + 1];
        size_t len = 0;
        if (mgmt_reply_next(&ses->reply, &ctx, line, sizeof line, &len)) {
            if (!mgmt_wire_body_line(&ses->out, line, len)) {
                return;
            }
        } else if (!mgmt_wire_body_end(&ses->out)) {
            return;
        } else {
            ses->reply_active = false;
        }
    }
}

static void take_line(struct mgmt_session *ses) {
    size_t len = 0;
    const char *text = mgmt_line_text(&ses->line, &len);
    struct mgmt_command cmd;
    enum mgmt_parse_result parsed = mgmt_parse(text, len, &cmd);
    if (parsed == MGMT_PARSE_UNKNOWN) {
        mgmt_reply_error(&ses->reply, MGMT_E_UNKNOWN, NULL);
    } else if (parsed != MGMT_PARSE_OK) {
        mgmt_reply_error(&ses->reply, MGMT_E_SYNTAX, NULL);
    } else {
        struct mgmt_ctx ctx = make_ctx(ses);
        ses->executing = true;
        mgmt_execute(&cmd, &ses->peer, &ctx, &ses->reply);
        ses->executing = false;
        if (carries_secret(cmd.kind)) {
            mgmt_line_wipe(&ses->line);
        }
    }
    if (ses->reply.delay_ms > 0) {
        ses->state = MGMT_DELAYING;
        (void)selector_set_interest(ses->srv->selector, ses->fd, OP_NOOP);
        (void)selector_set_timeout(ses->srv->selector, ses->fd, ses->reply.delay_ms);
        return;
    }
    (void)queue_status(ses);
    if (ses->revoked) {
        ses->stop_commands = true;
    }
}

static void pump(struct mgmt_session *ses, bool refresh_idle) {
    if (!ses->used || ses->state == MGMT_DONE || ses->state == MGMT_DELAYING) {
        if (ses->used && ses->state == MGMT_DELAYING) {
            arm(ses, false);
        }
        return;
    }
    if (ses->state == MGMT_OPEN) {
        fill_body(ses);
        if (ses->revoked && !ses->reply_active && !ses->executing && out_room(ses) >= LINE_ROOM) {
            if (!ses->own_revoke) {
                mgmt_reply_error(&ses->reply, MGMT_E_AUTH, "revoked");
                if (queue_status(ses)) {
                    ses->stop_commands = true;
                }
            } else {
                ses->stop_commands = true;
            }
        }
        while (ses->state == MGMT_OPEN && !ses->reply_active && !ses->stop_commands &&
               out_room(ses) >= LINE_ROOM) {
            enum mgmt_line_event event = mgmt_line_feed(&ses->line, &ses->in);
            if (event == MGMT_LINE_NEED_MORE) {
                break;
            }
            if (event == MGMT_LINE_TOO_LONG) {
                mgmt_reply_error(&ses->reply, MGMT_E_SYNTAX, "line too long");
                (void)queue_status(ses);
                continue;
            }
            take_line(ses);
            if (ses->state != MGMT_OPEN || ses->reply_active || ses->stop_commands) {
                break;
            }
        }
        if (ses->state == MGMT_OPEN && !ses->reply_active &&
            (ses->stop_commands || ses->peer_eof)) {
            enter_closing(ses);
        }
    }
    if (ses->used && ses->state == MGMT_CLOSING && !buffer_can_read(&ses->out)) {
        if (ses->peer_eof) {
            finish(ses);
            return;
        }
        if (shutdown(ses->fd, SHUT_WR) == 0) {
            ses->state = MGMT_LINGER;
        } else if (errno != EINTR) {
            finish(ses);
            return;
        }
    }
    arm(ses, refresh_idle);
}

static void session_read(struct selector_key *key) {
    struct mgmt_session *ses = key->data;
    if (!ses->used) {
        return;
    }
    if (ses->state == MGMT_LINGER) {
        char junk[256];
        ssize_t n = recv(ses->fd, junk, sizeof junk, 0);
        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) {
                return;
            }
            finish(ses);
        } else if (n == 0) {
            finish(ses);
        }
        return;
    }
    buffer_compact(&ses->in);
    size_t room = 0;
    uint8_t *dest = buffer_write_ptr(&ses->in, &room);
    if (dest == NULL || room == 0) {
        pump(ses, false);
        return;
    }
    ssize_t n = recv(ses->fd, dest, room, 0);
    if (n < 0) {
        if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) {
            return;
        }
        finish(ses);
        return;
    }
    if (n == 0) {
        ses->peer_eof = true;
        pump(ses, false);
        return;
    }
    (void)buffer_write_adv(&ses->in, (size_t)n);
    pump(ses, true);
}

static void session_write(struct selector_key *key) {
    struct mgmt_session *ses = key->data;
    if (!ses->used) {
        return;
    }
    size_t pending = 0;
    uint8_t *src = buffer_read_ptr(&ses->out, &pending);
    if (src != NULL && pending > 0) {
        ssize_t n = send(ses->fd, src, pending, NETUTIL_SEND_FLAGS);
        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) {
                return;
            }
            finish(ses);
            return;
        }
        if (n > 0) {
            (void)buffer_read_adv(&ses->out, (size_t)n);
            if (!buffer_can_read(&ses->out)) {
                ses->greeting_pending = false;
            }
            pump(ses, true);
            return;
        }
    }
    pump(ses, false);
}

static void session_timeout(struct selector_key *key) {
    struct mgmt_session *ses = key->data;
    if (!ses->used) {
        return;
    }
    if (ses->state == MGMT_DELAYING) {
        ses->state = MGMT_OPEN;
        (void)queue_status(ses);
        pump(ses, true);
        return;
    }
    if (ses->state == MGMT_OPEN) {
        if (!ses->reply_active && out_room(ses) >= LINE_ROOM) {
            mgmt_reply_error(&ses->reply, MGMT_E_STATE, "idle timeout");
            (void)queue_status(ses);
        }
        enter_closing(ses);
        pump(ses, false);
        return;
    }
    finish(ses);
}

static const fd_handler session_handler = {
    .handle_read = session_read,
    .handle_write = session_write,
    .handle_timeout = session_timeout,
    .handle_close = session_close,
};

static struct mgmt_session *session_from_access(struct access_session *access) {
    struct mgmt_peer *peer =
        (struct mgmt_peer *)((char *)access - offsetof(struct mgmt_peer, access));
    return (struct mgmt_session *)((char *)peer - offsetof(struct mgmt_session, peer));
}

static void session_revoke(struct access_session *access) {
    struct mgmt_session *ses = session_from_access(access);
    if (!ses->used || ses->state == MGMT_DONE) {
        return;
    }
    ses->revoked = true;
    if (ses->executing) {
        /* This command's reply is the one in progress; do not add a second notice. */
        ses->own_revoke = true;
        return;
    }
    if (ses->state == MGMT_OPEN && !ses->reply_active) {
        pump(ses, false);
    }
}

static void open_session(struct mgmt_server *srv, int fd, const struct sockaddr *addr,
                         socklen_t addr_len) {
    struct mgmt_session *ses = NULL;
    for (size_t i = 0; i < srv->slot_count; i++) {
        if (!srv->slots[i].used) {
            ses = &srv->slots[i];
            break;
        }
    }
    if (ses == NULL) {
        (void)close(fd);
        return;
    }
    if (selector_fd_set_nio(fd) < 0 || fcntl(fd, F_SETFD, FD_CLOEXEC) < 0 ||
        netutil_set_nosigpipe(fd) < 0) {
        (void)close(fd);
        return;
    }
    (void)netutil_set_nosigpipe(fd);
    *ses = (struct mgmt_session){
        .used = true,
        .fd = fd,
        .state = MGMT_OPEN,
        .greeting_pending = true,
        .srv = srv,
    };
    ses->peer.access.kind = ACCESS_SESSION_MGMT;
    ses->peer.access.revoke = session_revoke;
    if (addr != NULL && addr_len > 0 && (size_t)addr_len <= sizeof ses->peer.addr) {
        memcpy(&ses->peer.addr, addr, (size_t)addr_len);
    }
    mgmt_line_init(&ses->line);
    if (!buffer_init(&ses->in, sizeof ses->in_raw, ses->in_raw) ||
        !buffer_init(&ses->out, sizeof ses->out_raw, ses->out_raw) ||
        !mgmt_wire_greeting(&ses->out)) {
        (void)close(fd);
        ses->used = false;
        return;
    }
    if (selector_register(srv->selector, fd, &session_handler, OP_WRITE, ses, NULL) !=
        SELECTOR_SUCCESS) {
        log_emit(LOG_LEVEL_ERROR, "management session could not be registered");
        (void)close(fd);
        ses->used = false;
        return;
    }
    count_fd(srv, true);
    count_session(srv, true);
    arm(ses, true);
}

static void listen_close(struct selector_key *key) {
    struct mgmt_server *srv = key->data;
    srv->registered = false;
    srv->paused = false;
    if (srv->owns_fd && srv->listen_fd >= 0) {
        (void)close(srv->listen_fd);
        srv->listen_fd = -1;
        if (srv->listen_counted) {
            count_fd(srv, false);
            srv->listen_counted = false;
        }
    }
}

static void pause_listen(struct mgmt_server *srv) {
    srv->paused = true;
    log_emit(LOG_LEVEL_WARN, "management listener paused after descriptor exhaustion");
    if (selector_set_interest(srv->selector, srv->listen_fd, OP_NOOP) != SELECTOR_SUCCESS ||
        selector_set_timeout(srv->selector, srv->listen_fd, LISTEN_PAUSE_MS) != SELECTOR_SUCCESS) {
        log_emit(LOG_LEVEL_ERROR, "could not arm management listener retry");
        (void)selector_unregister_fd(srv->selector, srv->listen_fd);
    }
}

static void listen_read(struct selector_key *key) {
    struct mgmt_server *srv = key->data;
    for (int n = 0; n < ACCEPT_BURST; n++) {
        struct sockaddr_storage addr;
        socklen_t addr_len = sizeof addr;
        int fd = accept(srv->listen_fd, (struct sockaddr *)&addr, &addr_len);
        if (fd < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                return;
            }
            if (errno == EINTR || errno == ECONNABORTED) {
                continue;
            }
            if (errno == EMFILE || errno == ENFILE) {
                pause_listen(srv);
            }
            return;
        }
        open_session(srv, fd, (struct sockaddr *)&addr, addr_len);
    }
}

static void listen_timeout(struct selector_key *key) {
    resume_listen(key->data);
}

static const fd_handler listen_handler = {
    .handle_read = listen_read,
    .handle_timeout = listen_timeout,
    .handle_close = listen_close,
};

void mgmt_config_defaults(struct mgmt_config *cfg) {
    *cfg = (struct mgmt_config){
        .max_sessions = 32,
        .max_auth_failures = 3,
        .auth_delay_unit_ms = 1000,
        .close_timeout_ms = 5000,
    };
}

struct mgmt_server *mgmt_server_new(fd_selector s, int listen_fd, const struct mgmt_config *cfg,
                                    const struct mgmt_deps *deps) {
    if (s == NULL || listen_fd < 0 || cfg == NULL || cfg->max_sessions == 0) {
        return NULL;
    }
    struct mgmt_server *srv = calloc(1, sizeof(*srv));
    struct mgmt_session *slots = calloc(cfg->max_sessions, sizeof(*slots));
    if (srv == NULL || slots == NULL) {
        free(srv);
        free(slots);
        return NULL;
    }
    srv->selector = s;
    srv->listen_fd = listen_fd;
    srv->cfg = *cfg;
    if (deps != NULL) {
        srv->deps = *deps;
    }
    srv->slots = slots;
    srv->slot_count = cfg->max_sessions;
    mgmt_authlimit_init(&srv->limit);
    if (selector_fd_set_nio(listen_fd) < 0 || fcntl(listen_fd, F_SETFD, FD_CLOEXEC) < 0 ||
        selector_register(s, listen_fd, &listen_handler, OP_READ, srv, NULL) != SELECTOR_SUCCESS) {
        free(slots);
        free(srv);
        return NULL;
    }
    srv->registered = true;
    srv->owns_fd = true;
    count_fd(srv, true);
    srv->listen_counted = true;
    return srv;
}

void mgmt_server_free(struct mgmt_server *srv) {
    if (srv == NULL) {
        return;
    }
    if (srv->registered) {
        (void)selector_unregister_fd(srv->selector, srv->listen_fd);
    }
    for (size_t i = 0; i < srv->slot_count; i++) {
        if (srv->slots[i].used) {
            finish(&srv->slots[i]);
        }
    }
    free(srv->slots);
    free(srv);
}
