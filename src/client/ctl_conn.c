#include "ctl_conn.h"

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <unistd.h>

#include "client/ctl_reply.h"
#include "common/netutil.h"
#include "common/secret.h"

/* FR-053, FR-054, FR-055, NFR-003, NFR-011, C-005. */
enum conversation_step { CONNECTING, GREETING, LOGIN, COMMAND, WAITING, QUIT };

struct conversation {
    fd_selector selector;
    int fd;
    const struct ctl_conn_params *params;
    enum conversation_step step;
    enum ctl_exit result;
    bool sending, done, multiline, command_quit;
    struct ctl_reply reply;
    buffer in;
    uint8_t in_raw[4096], out[1024];
    size_t out_len, sent;
};

static void fail(struct conversation *c, const char *message) {
    if (c->done) {
        return;
    }
    if (c->step != QUIT) {
        c->result = CTL_EXIT_CONN;
        c->params->sink.err(c->params->sink.ctx, message, strlen(message));
    }
    c->done = true;
}

static bool interest(struct conversation *c, fd_interest want) {
    if (selector_set_interest(c->selector, c->fd, want) != SELECTOR_SUCCESS) {
        fail(c, "Cannot update management connection");
        return false;
    }
    return true;
}

static void begin_step(struct conversation *c, enum conversation_step step) {
    c->step = step;
    ctl_reply_start(&c->reply, step == COMMAND && c->multiline);
    if (selector_set_timeout(c->selector, c->fd, c->params->step_timeout_ms) != SELECTOR_SUCCESS) {
        fail(c, "Cannot set management deadline");
    }
}

static void queue_line(struct conversation *c, enum conversation_step step, const char *line,
                       size_t len) {
    begin_step(c, step);
    memcpy(c->out, line, len);
    memcpy(c->out + len, "\r\n", 2);
    c->out_len = len + 2;
    c->sent = 0;
    c->sending = true;
    if (!c->done) {
        (void)interest(c, OP_WRITE);
    }
}

static bool stopped(const struct conversation *c) {
    return c->params->stop != NULL && *c->params->stop != 0;
}

static bool watching(const struct conversation *c) {
    return c->params->args->watch_s != 0;
}

/* WAITING is OP_NOOP plus the -w deadline. The next tick sends METRICS again (FR-054). */
static void enter_waiting(struct conversation *c) {
    c->step = WAITING;
    c->sending = false;
    unsigned delay_ms = c->params->args->watch_s * 1000u;
    if (!interest(c, OP_NOOP) ||
        selector_set_timeout(c->selector, c->fd, delay_ms) != SELECTOR_SUCCESS) {
        fail(c, "Cannot arm watch interval");
    }
}

static void send_quit(struct conversation *c) {
    queue_line(c, QUIT, "QUIT", 4);
}

static void next_step(struct conversation *c) {
    struct ctl_args *args = c->params->args;
    switch (c->step) {
    case GREETING: {
        char login[S5MP_LINE_MAX];
        size_t len = 6;
        memcpy(login, "LOGIN ", len);
        memcpy(login + len, args->cred.user, args->cred.user_len);
        len += args->cred.user_len;
        login[len++] = ' ';
        memcpy(login + len, args->cred.pass, args->cred.pass_len);
        len += args->cred.pass_len;
        queue_line(c, LOGIN, login, len);
        secret_wipe(login, sizeof(login));
        break;
    }
    case LOGIN:
        if (!c->reply.ok) {
            c->result = CTL_EXIT_ERR;
            c->done = true;
        } else if (stopped(c)) {
            send_quit(c);
        } else if (watching(c)) {
            queue_line(c, COMMAND, "METRICS", 7);
        } else {
            queue_line(c, COMMAND, args->line, args->line_len);
        }
        secret_wipe(args->line, sizeof(args->line));
        args->line_len = 0;
        break;
    case COMMAND:
        c->result = c->reply.ok ? CTL_EXIT_OK : CTL_EXIT_ERR;
        if (c->command_quit) {
            c->done = true;
        } else if (watching(c) && c->reply.ok && !stopped(c)) {
            c->params->sink.out(c->params->sink.ctx, "", 0);
            enter_waiting(c);
        } else {
            if (watching(c) && c->reply.ok) {
                c->params->sink.out(c->params->sink.ctx, "", 0);
            }
            send_quit(c);
        }
        break;
    case WAITING:
    case CONNECTING:
        fail(c, "Invalid management conversation");
        break;
    case QUIT:
        c->done = true;
        break;
    }
}

static void pump(struct conversation *c) {
    while (!c->done && !c->sending && c->step != WAITING) {
        const char *text;
        size_t len;
        enum ctl_reply_event event = ctl_reply_feed(&c->reply, &c->in, &text, &len);
        switch (event) {
        case CTL_REPLY_NEED_MORE:
            return;
        case CTL_REPLY_ERROR:
            fail(c, "Malformed management reply");
            return;
        case CTL_REPLY_STATUS:
            if (c->step == GREETING) {
                size_t version_len = sizeof(S5MP_VERSION_TOKEN) - 1;
                if (!c->reply.ok || len < version_len ||
                    memcmp(text, S5MP_VERSION_TOKEN, version_len) != 0 ||
                    (len > version_len && text[version_len] != ' ')) {
                    fail(c, "Unsupported management greeting");
                }
            } else if (!c->reply.ok && c->step != QUIT) {
                c->params->sink.err(c->params->sink.ctx, text, len);
            } else if (c->step == COMMAND && !c->multiline) {
                c->params->sink.out(c->params->sink.ctx, text, len);
            }
            break;
        case CTL_REPLY_LINE:
            c->params->sink.out(c->params->sink.ctx, text, len);
            break;
        case CTL_REPLY_END:
            next_step(c);
            break;
        }
    }
}

static bool would_wait(void) {
    return errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK;
}

static void on_read(struct selector_key *key) {
    struct conversation *c = key->data;
    if (c->done) {
        return;
    }
    buffer_compact(&c->in);
    size_t free_bytes;
    uint8_t *span = buffer_write_ptr(&c->in, &free_bytes);
    if (free_bytes == 0) {
        fail(c, "Management input buffer exhausted");
        return;
    }
    ssize_t n = recv(key->fd, span, free_bytes, 0);
    if (n < 0) {
        if (!would_wait()) {
            fail(c, "Cannot read management reply");
        }
    } else if (n == 0) {
        fail(c, "Management connection closed before reply completed");
    } else if (!buffer_write_adv(&c->in, (size_t)n)) {
        fail(c, "Management input buffer exhausted");
    } else {
        pump(c);
    }
}

static void on_write(struct selector_key *key) {
    struct conversation *c = key->data;
    if (c->done) {
        return;
    }
    if (c->step == CONNECTING) {
        int error = 0;
        socklen_t len = sizeof(error);
        if (getsockopt(key->fd, SOL_SOCKET, SO_ERROR, &error, &len) < 0) {
            if (errno != EINTR) {
                fail(c, "Cannot complete management connection");
            }
            return;
        }
        if (error != 0) {
            fail(c, "Cannot connect to management server");
            return;
        }
        begin_step(c, GREETING);
        if (!c->done) {
            (void)interest(c, OP_READ);
        }
        return;
    }
    ssize_t n = send(key->fd, c->out + c->sent, c->out_len - c->sent, NETUTIL_SEND_FLAGS);
    if (n < 0) {
        if (!would_wait()) {
            fail(c, "Cannot send management request");
        }
        return;
    }
    if (n == 0) {
        fail(c, "Management connection closed while sending");
        return;
    }
    secret_wipe(c->out + c->sent, (size_t)n);
    c->sent += (size_t)n;
    if (c->sent == c->out_len) {
        if (c->step == LOGIN) {
            secret_wipe(&c->params->args->cred, sizeof(c->params->args->cred));
        }
        c->sending = false;
        if (interest(c, OP_READ)) {
            pump(c);
        }
    }
}

static void on_timeout(struct selector_key *key) {
    struct conversation *c = key->data;
    if (c->done || c->step != WAITING) {
        fail(c, "Management step timed out");
        return;
    }
    if (stopped(c)) {
        send_quit(c);
    } else {
        queue_line(c, COMMAND, "METRICS", 7);
    }
}

static void on_close(struct selector_key *key) {
    struct conversation *c = key->data;
    if (close(key->fd) < 0 && errno != EINTR) {
        fail(c, "Cannot close management connection");
    }
    c->fd = -1;
}

static const fd_handler handler = {.handle_read = on_read,
                                   .handle_write = on_write,
                                   .handle_timeout = on_timeout,
                                   .handle_close = on_close};

static bool is_quit(const char *line, size_t len) {
    while (len != 0 && *line == ' ') {
        line++;
        len--;
    }
    while (len != 0 && line[len - 1] == ' ') {
        len--;
    }
    return len == 4 && (line[0] == 'Q' || line[0] == 'q') && (line[1] == 'U' || line[1] == 'u') &&
           (line[2] == 'I' || line[2] == 'i') && (line[3] == 'T' || line[3] == 't');
}

enum ctl_exit ctl_conn_run(fd_selector s, const struct ctl_conn_params *p) {
    struct conversation c = {.selector = s,
                             .fd = -1,
                             .params = p,
                             .result = CTL_EXIT_CONN,
                             .multiline = p->args->watch_s != 0 ||
                                          ctl_command_multiline(p->args->line, p->args->line_len),
                             .command_quit = is_quit(p->args->line, p->args->line_len)};
    bool registered = false;
    if (!buffer_init(&c.in, sizeof(c.in_raw), c.in_raw)) {
        fail(&c, "Cannot initialize management input");
        goto done;
    }
    c.fd = socket(p->args->addr.ss_family, SOCK_STREAM, 0);
    if (c.fd < 0) {
        fail(&c, "Cannot create management socket");
        goto done;
    }
    if (selector_fd_set_nio(c.fd) < 0 || fcntl(c.fd, F_SETFD, FD_CLOEXEC) < 0 ||
        netutil_set_nosigpipe(c.fd) < 0) {
        fail(&c, "Cannot configure management socket");
        goto done;
    }
    if (connect(c.fd, (const struct sockaddr *)&p->args->addr, p->args->addr_len) < 0 &&
        errno != EINPROGRESS && errno != EINTR) {
        fail(&c, "Cannot connect to management server");
        goto done;
    }
    if (selector_register(s, c.fd, &handler, OP_WRITE, &c, NULL) != SELECTOR_SUCCESS) {
        fail(&c, "Cannot register management socket");
        goto done;
    }
    registered = true;
    begin_step(&c, CONNECTING);
    while (!c.done) {
        if (selector_select(s) != SELECTOR_SUCCESS) {
            fail(&c, "Management selector failed");
        }
        /* A SIGINT wakes the selector. Finish nothing new: QUIT after the reply in progress. */
        if (!c.done && c.step == WAITING && stopped(&c)) {
            send_quit(&c);
        }
    }
done:
    if (registered && selector_unregister_fd(s, c.fd) != SELECTOR_SUCCESS) {
        fail(&c, "Cannot unregister management socket");
    }
    if (c.fd >= 0 && close(c.fd) < 0 && errno != EINTR) {
        fail(&c, "Cannot close management socket");
    }
    enum ctl_exit result = c.result;
    secret_wipe(&p->args->cred, sizeof(p->args->cred));
    secret_wipe(p->args->line, sizeof(p->args->line));
    p->args->line_len = 0;
    secret_wipe(&c, sizeof(c));
    return result;
}
