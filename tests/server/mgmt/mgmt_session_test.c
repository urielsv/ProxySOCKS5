#include "server/access/accesslog.h"
#include "server/access/metrics.h"
#include "server/access/secret.h"
#include "server/access/users.h"
#include "server/mgmt/mgmt_session.h"
#include "support/test_main.h"

#include "core/selector.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <unistd.h>

#define LOOPBACK htonl(0x7f000001)

static uint64_t metric(struct metrics *m, const char *name) {
    struct metric_value snapshot[METRICS_COUNT];
    const struct timespec now = {0};
    ck_assert_uint_eq(metrics_snapshot(m, &now, snapshot), METRICS_COUNT);
    for (size_t i = 0; i < METRICS_COUNT; i++) {
        if (strcmp(snapshot[i].name, name) == 0) {
            return snapshot[i].value;
        }
    }
    ck_abort_msg("missing %s", name);
    return 0;
}

struct harness {
    fd_selector selector;
    struct mgmt_server *server;
    struct metrics *metrics;
    struct accesslog *log;
    struct secret *secret;
    struct users *users;
    int client;
    uint16_t port;
};

static int listen_loopback(uint16_t *port) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in addr = {.sin_family = AF_INET, .sin_addr.s_addr = LOOPBACK};
    ck_assert_int_ge(fd, 0);
    ck_assert_int_eq(bind(fd, (struct sockaddr *)&addr, sizeof addr), 0);
    ck_assert_int_eq(listen(fd, 16), 0);
    socklen_t len = sizeof addr;
    ck_assert_int_eq(getsockname(fd, (struct sockaddr *)&addr, &len), 0);
    *port = ntohs(addr.sin_port);
    return fd;
}

static int connect_loopback(uint16_t port, int rcvbuf) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    ck_assert_int_ge(fd, 0);
    if (rcvbuf > 0) {
        ck_assert_int_eq(setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &rcvbuf, sizeof rcvbuf), 0);
    }
    struct sockaddr_in addr = {
        .sin_family = AF_INET,
        .sin_port = htons(port),
        .sin_addr.s_addr = LOOPBACK,
    };
    ck_assert_int_eq(connect(fd, (struct sockaddr *)&addr, sizeof addr), 0);
    ck_assert_int_eq(fcntl(fd, F_SETFL, O_NONBLOCK), 0);
    return fd;
}

static struct harness start_at(unsigned max_sessions, int rcvbuf, unsigned delay_ms,
                               unsigned idle_ms, bool provide_log) {
    const struct timespec origin = {0};
    struct harness harness = {0};
    uint16_t port = 0;
    int listen_fd = listen_loopback(&port);
    harness.port = port;
    struct mgmt_config cfg;
    mgmt_config_defaults(&cfg);
    cfg.max_sessions = max_sessions;
    cfg.idle_timeout_ms = idle_ms;
    cfg.close_timeout_ms = 5000;
    cfg.auth_delay_unit_ms = delay_ms;
    harness.selector = selector_new(16);
    harness.metrics = metrics_new(&origin);
    harness.secret = calloc(1, sizeof(*harness.secret));
    ck_assert_ptr_nonnull(harness.secret);
    harness.users = users_new(8, harness.secret);
    if (provide_log) {
        harness.log = accesslog_new(S5MP_BODY_LINES_MAX, harness.metrics);
        ck_assert_ptr_nonnull(harness.log);
    }
    struct mgmt_deps deps = {
        .metrics = harness.metrics,
        .users = harness.users,
        .accesslog = harness.log,
    };
    ck_assert_ptr_nonnull(harness.selector);
    ck_assert_ptr_nonnull(harness.metrics);
    ck_assert_ptr_nonnull(harness.users);
    harness.server = mgmt_server_new(harness.selector, listen_fd, &cfg, &deps);
    ck_assert_ptr_nonnull(harness.server);
    harness.client = connect_loopback(port, rcvbuf);
    return harness;
}

static struct harness start(unsigned max_sessions, int rcvbuf) {
    return start_at(max_sessions, rcvbuf, 1000, 60000, true);
}

static void stop(struct harness *harness) {
    if (harness->client >= 0) {
        ck_assert_int_eq(close(harness->client), 0);
    }
    mgmt_server_free(harness->server);
    selector_destroy(harness->selector);
    users_free(harness->users);
    secret_destroy(harness->secret);
    free(harness->secret);
    accesslog_free(harness->log);
    metrics_free(harness->metrics);
}

static size_t pull(int fd, char *buf, size_t len, size_t cap) {
    while (len < cap) {
        ssize_t n = recv(fd, buf + len, cap - len, 0);
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            break;
        }
        ck_assert_msg(n >= 0, "recv: %s", strerror(errno));
        if (n == 0) {
            break;
        }
        len += (size_t)n;
    }
    return len;
}

static int body_ends(const char *buf) {
    int count = 0;
    for (const char *p = buf; (p = strstr(p, "\r\n.\r\n")) != NULL; p += 5) {
        count++;
    }
    return count;
}

/* A reply already in the client socket must be read before select, or the idle deadline blocks. */
static size_t step_client(struct harness *harness, char *buf, size_t len, size_t cap) {
    if (harness->client >= 0) {
        struct pollfd ready = {.fd = harness->client, .events = POLLIN};
        if (poll(&ready, 1, 20) > 0 && (ready.revents & POLLIN) != 0) {
            size_t before = len;
            len = pull(harness->client, buf, len, cap - 1);
            buf[len] = '\0';
            if (len > before) {
                return len;
            }
        }
    }
    /* A reply can arrive just after the client poll. Do not block on the idle deadline. */
    selector_wake(harness->selector);
    ck_assert_int_eq(selector_select(harness->selector), SELECTOR_SUCCESS);
    if (harness->client >= 0) {
        len = pull(harness->client, buf, len, cap - 1);
        buf[len] = '\0';
    }
    return len;
}

static size_t drive(struct harness *harness, char *buf, size_t cap, const char *until) {
    size_t len = strlen(buf);
    for (int i = 0; i < 40 && (until == NULL || strstr(buf, until) == NULL); i++) {
        /* An idle selector blocks until the 60s deadline. Stop once the session is gone. */
        if (until == NULL && metric(harness->metrics, "mgmt_sessions_current") == 0) {
            break;
        }
        /* A finished reply sits in the client buffer while the session is idle. Selecting
         * first would wait out the idle deadline, so drain the client before the next select. */
        if (harness->client >= 0) {
            struct pollfd ready = {.fd = harness->client, .events = POLLIN};
            if (poll(&ready, 1, 20) > 0 && (ready.revents & POLLIN) != 0) {
                size_t before = len;
                len = pull(harness->client, buf, len, cap - 1);
                buf[len] = '\0';
                if (len > before) {
                    continue;
                }
            }
        }
        if (until != NULL) {
            /* A reply can reach the client just after poll times out. Bound this
             * selector step so the next iteration can read it. */
            selector_wake(harness->selector);
        }
        ck_assert_int_eq(selector_select(harness->selector), SELECTOR_SUCCESS);
        if (harness->client < 0) {
            continue;
        }
        len = pull(harness->client, buf, len, cap - 1);
        buf[len] = '\0';
    }
    return len;
}

struct sink {
    char *buf;
    size_t len;
    size_t cap;
    bool one_byte;
};

static void sink_read(struct selector_key *key) {
    struct sink *sink = key->data;
    if (sink->len + 1 >= sink->cap) {
        (void)selector_set_interest(key->s, key->fd, OP_NOOP);
        return;
    }
    size_t room = sink->cap - 1 - sink->len;
    if (sink->one_byte) {
        room = 1;
    }
    ssize_t n = recv(key->fd, sink->buf + sink->len, room, 0);
    if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
        return;
    }
    if (n <= 0) {
        (void)selector_set_interest(key->s, key->fd, OP_NOOP);
        return;
    }
    sink->len += (size_t)n;
    sink->buf[sink->len] = '\0';
}

static const fd_handler sink_handler = {.handle_read = sink_read};

static void await_bodies(struct harness *harness, const struct sink *sink, int bodies) {
    for (int i = 0; i < 8000 && body_ends(sink->buf) < bodies; i++) {
        ck_assert_int_eq(selector_select(harness->selector), SELECTOR_SUCCESS);
    }
}

/* FR-052, FR-021 */
START_TEST(an_accepted_connection_receives_the_greeting) {
    struct harness harness = start(4, 0);
    char buf[128] = {0};
    size_t len = drive(&harness, buf, sizeof buf, "ready\r\n");
    ck_assert_uint_gt(len, 0);
    ck_assert_str_eq(buf, "+OK S5MP/1 1.0.0 ready\r\n");
    ck_assert_uint_eq(metric(harness.metrics, "mgmt_sessions_current"), 1);
    ck_assert_uint_eq(metric(harness.metrics, "fds_in_use"), 2);
    ck_assert_int_eq(close(harness.client), 0);
    harness.client = -1;
    char extra[8] = {0};
    (void)drive(&harness, extra, sizeof extra, NULL);
    ck_assert_uint_eq(metric(harness.metrics, "mgmt_sessions_current"), 0);
    ck_assert_uint_eq(metric(harness.metrics, "fds_in_use"), 1);
    stop(&harness);
}
END_TEST

/* FR-050, FR-052, FR-053 */
START_TEST(pipelined_lines_are_answered_in_order) {
    struct harness harness = start(4, 0);
    char buf[1024] = {0};
    (void)drive(&harness, buf, sizeof buf, "ready\r\n");
    ck_assert_int_eq(send(harness.client, "METRICS\r\nHELP\r\nQUIT\r\n", 22, 0), 22);
    memset(buf, 0, sizeof buf);
    size_t len = drive(&harness, buf, sizeof buf, "+OK bye\r\n");
    ck_assert_ptr_nonnull(strstr(buf, "-ERR STATE authentication required\r\n"));
    ck_assert_ptr_nonnull(strstr(buf, "\r\nHELP\r\n"));
    ck_assert_ptr_nonnull(strstr(buf, "\r\n.\r\n"));
    ck_assert_ptr_nonnull(strstr(buf, "+OK bye\r\n"));
    const char *state = strstr(buf, "-ERR STATE");
    const char *help = strstr(buf, "\r\nHELP\r\n");
    const char *bye = strstr(buf, "+OK bye\r\n");
    ck_assert_ptr_nonnull(state);
    ck_assert_ptr_nonnull(help);
    ck_assert_ptr_nonnull(bye);
    ck_assert(state < help);
    ck_assert(help < bye);
    (void)len;
    ck_assert_int_eq(close(harness.client), 0);
    harness.client = -1;
    char extra[8] = {0};
    (void)drive(&harness, extra, sizeof extra, NULL);
    ck_assert_uint_eq(metric(harness.metrics, "mgmt_sessions_current"), 0);
    stop(&harness);
}
END_TEST

/* NFR-013 */
START_TEST(an_empty_line_and_a_long_line_are_syntax_errors) {
    struct harness harness = start(2, 0);
    char buf[256] = {0};
    (void)drive(&harness, buf, sizeof buf, "ready\r\n");
    char long_line[600];
    memset(long_line, 'A', sizeof long_line);
    memcpy(long_line, "\n", 1);
    memcpy(long_line + 513, "\nHELP\r\n", 7);
    ck_assert_int_eq(send(harness.client, long_line, 520, 0), 520);
    memset(buf, 0, sizeof buf);
    (void)drive(&harness, buf, sizeof buf, "HELP\r\n");
    ck_assert_ptr_nonnull(strstr(buf, "-ERR SYNTAX\r\n"));
    ck_assert_ptr_nonnull(strstr(buf, "-ERR SYNTAX line too long\r\n"));
    ck_assert_ptr_nonnull(strstr(buf, "\r\nHELP\r\n"));
    stop(&harness);
}
END_TEST

/* NFR-003 */
START_TEST(a_command_arrives_one_byte_at_a_time) {
    struct harness harness = start(2, 0);
    char buf[512] = {0};
    (void)drive(&harness, buf, sizeof buf, "ready\r\n");
    const char cmd[] = "HELP\r\n";
    for (size_t i = 0; i < sizeof cmd - 1; i++) {
        ck_assert_int_eq(send(harness.client, cmd + i, 1, 0), 1);
        ck_assert_int_eq(selector_select(harness.selector), SELECTOR_SUCCESS);
    }
    memset(buf, 0, sizeof buf);
    size_t len = pull(harness.client, buf, 0, sizeof buf - 1);
    buf[len] = '\0';
    if (strstr(buf, "\r\n.\r\n") == NULL) {
        (void)drive(&harness, buf, sizeof buf, "\r\n.\r\n");
    }
    ck_assert_ptr_nonnull(strstr(buf, "\r\nHELP\r\n"));
    ck_assert_ptr_nonnull(strstr(buf, "\r\nCREDS [<n>]\r\n"));
    ck_assert_ptr_nonnull(strstr(buf, "\r\n.\r\n"));
    stop(&harness);
}
END_TEST

/* FR-050 */
START_TEST(quit_discards_lines_queued_behind_it) {
    struct harness harness = start(2, 0);
    char buf[256] = {0};
    (void)drive(&harness, buf, sizeof buf, "ready\r\n");
    ck_assert_int_eq(send(harness.client, "QUIT\r\nHELP\r\n", 12, 0), 12);
    memset(buf, 0, sizeof buf);
    (void)drive(&harness, buf, sizeof buf, "+OK bye\r\n");
    ck_assert_ptr_eq(strstr(buf, "HELP"), NULL);
    ck_assert_ptr_eq(strstr(buf, "STATE"), NULL);
    ck_assert_int_eq(close(harness.client), 0);
    harness.client = -1;
    char extra[8] = {0};
    (void)drive(&harness, extra, sizeof extra, NULL);
    ck_assert_uint_eq(metric(harness.metrics, "mgmt_sessions_current"), 0);
    stop(&harness);
}
END_TEST

/* NFR-017 */
START_TEST(a_reset_closes_the_session_at_once) {
    struct harness harness = start(2, 0);
    char buf[128] = {0};
    (void)drive(&harness, buf, sizeof buf, "ready\r\n");
    ck_assert_int_eq(send(harness.client, "HELP\r\n", 6, 0), 6);
    struct linger reset = {.l_onoff = 1, .l_linger = 0};
    ck_assert_int_eq(setsockopt(harness.client, SOL_SOCKET, SO_LINGER, &reset, sizeof reset), 0);
    ck_assert_int_eq(close(harness.client), 0);
    harness.client = -1;
    char extra[8] = {0};
    (void)drive(&harness, extra, sizeof extra, NULL);
    ck_assert_uint_eq(metric(harness.metrics, "mgmt_sessions_current"), 0);
    ck_assert_uint_eq(metric(harness.metrics, "fds_in_use"), 1);
    stop(&harness);
}
END_TEST

/* NFR-003, NFR-007 */
START_TEST(a_slow_reader_receives_the_same_bytes_as_a_fast_one) {
    enum { bodies = 4 };
    char burst[bodies * 6];
    for (int i = 0; i < bodies; i++) {
        memcpy(burst + (size_t)i * 6, "HELP\r\n", 6);
    }

    struct harness slow = start(2, 256);
    char slow_buf[2048] = {0};
    struct sink slow_sink = {.buf = slow_buf, .cap = sizeof slow_buf, .one_byte = true};
    ck_assert_int_eq(
        selector_register(slow.selector, slow.client, &sink_handler, OP_READ, &slow_sink, NULL),
        SELECTOR_SUCCESS);
    ck_assert_int_eq(send(slow.client, burst, sizeof burst, 0), (ssize_t)sizeof burst);
    await_bodies(&slow, &slow_sink, bodies);
    ck_assert_int_eq(body_ends(slow_buf), bodies);
    ck_assert_int_eq(selector_unregister_fd(slow.selector, slow.client), SELECTOR_SUCCESS);
    ck_assert_int_eq(close(slow.client), 0);
    slow.client = -1;
    char extra[8] = {0};
    (void)drive(&slow, extra, sizeof extra, NULL);
    stop(&slow);

    struct harness fast = start(2, 0);
    char fast_buf[2048] = {0};
    struct sink fast_sink = {.buf = fast_buf, .cap = sizeof fast_buf, .one_byte = false};
    ck_assert_int_eq(
        selector_register(fast.selector, fast.client, &sink_handler, OP_READ, &fast_sink, NULL),
        SELECTOR_SUCCESS);
    ck_assert_int_eq(send(fast.client, burst, sizeof burst, 0), (ssize_t)sizeof burst);
    await_bodies(&fast, &fast_sink, bodies);
    ck_assert_uint_eq(slow_sink.len, fast_sink.len);
    ck_assert_mem_eq(slow_buf, fast_buf, fast_sink.len);
    ck_assert_int_eq(selector_unregister_fd(fast.selector, fast.client), SELECTOR_SUCCESS);
    stop(&fast);
}
END_TEST

/* NFR-006 */
START_TEST(a_peer_that_does_not_read_does_not_stall_another_session) {
    struct harness harness = start(4, 256);
    char burst[20 * 6];
    for (int i = 0; i < 20; i++) {
        memcpy(burst + (size_t)i * 6, "HELP\r\n", 6);
    }
    ck_assert_int_eq(send(harness.client, burst, sizeof burst, 0), (ssize_t)sizeof burst);

    int other = connect_loopback(harness.port, 0);
    char buf[1024] = {0};
    struct sink sink = {.buf = buf, .cap = sizeof buf, .one_byte = false};
    ck_assert_int_eq(
        selector_register(harness.selector, other, &sink_handler, OP_READ, &sink, NULL),
        SELECTOR_SUCCESS);
    ck_assert_int_eq(send(other, "HELP\r\n", 6, 0), 6);
    await_bodies(&harness, &sink, 1);
    ck_assert_ptr_nonnull(strstr(buf, "ready\r\n"));
    ck_assert_ptr_nonnull(strstr(buf, "\r\nHELP\r\n"));
    ck_assert_ptr_nonnull(strstr(buf, "\r\n.\r\n"));
    ck_assert_uint_ge(metric(harness.metrics, "mgmt_sessions_current"), 1);
    ck_assert_int_eq(selector_unregister_fd(harness.selector, other), SELECTOR_SUCCESS);
    ck_assert_int_eq(close(other), 0);
    stop(&harness);
}
END_TEST

/* NFR-007, NFR-017 */
START_TEST(eof_answers_a_complete_line_and_a_reset_closes) {
    struct harness harness = start(2, 0);
    char buf[256] = {0};
    (void)drive(&harness, buf, sizeof buf, "ready\r\n");
    ck_assert_int_eq(send(harness.client, "QUIT\r\nNOPE", 9, 0), 9);
    ck_assert_int_eq(shutdown(harness.client, SHUT_WR), 0);
    memset(buf, 0, sizeof buf);
    (void)drive(&harness, buf, sizeof buf, "+OK bye\r\n");
    ck_assert_ptr_eq(strstr(buf, "UNKNOWN"), NULL);
    char extra[8] = {0};
    (void)drive(&harness, extra, sizeof extra, NULL);
    ck_assert_uint_eq(metric(harness.metrics, "mgmt_sessions_current"), 0);
    stop(&harness);
}
END_TEST

static void add_admin(struct users *users, const char *name, const char *pass) {
    ck_assert_int_eq(users_add(users, (const uint8_t *)name, strlen(name), (const uint8_t *)pass,
                               strlen(pass), USER_ROLE_ADMIN),
                     USERS_OK);
}

/* FR-052 */
START_TEST(login_accepts_an_admin) {
    struct harness harness = start(2, 0);
    add_admin(harness.users, "root", "secret");
    char buf[256] = {0};
    (void)drive(&harness, buf, sizeof buf, "ready\r\n");
    ck_assert_int_eq(send(harness.client, "LOGIN root secret\r\n", 19, 0), 19);
    memset(buf, 0, sizeof buf);
    (void)drive(&harness, buf, sizeof buf, "welcome root\r\n");
    ck_assert_ptr_nonnull(strstr(buf, "+OK welcome root\r\n"));
    ck_assert_ptr_eq(strstr(buf, "secret"), NULL);

    ck_assert_int_eq(send(harness.client, "METRICS\r\n", 9, 0), 9);
    memset(buf, 0, sizeof buf);
    (void)drive(&harness, buf, sizeof buf, "uptime_seconds ");
    ck_assert_ptr_nonnull(strstr(buf, "+OK\r\n"));
    ck_assert_ptr_eq(strstr(buf, "authentication required"), NULL);
    stop(&harness);
}
END_TEST

/* NFR-006, NFR-014 */
START_TEST(a_login_delay_does_not_hold_up_another_session) {
    struct harness harness = start_at(4, 0, 400, 60000, true);
    add_admin(harness.users, "root", "secret");
    char buf[256] = {0};
    (void)drive(&harness, buf, sizeof buf, "ready\r\n");
    ck_assert_int_eq(send(harness.client, "LOGIN root nope\r\n", 17, 0), 17);
    memset(buf, 0, sizeof buf);
    (void)drive(&harness, buf, sizeof buf, "-ERR AUTH\r\n");
    ck_assert_uint_eq(metric(harness.metrics, "mgmt_auth_failures"), 1);
    ck_assert_uint_eq(metric(harness.metrics, "mgmt_sessions_current"), 1);

    memset(buf, 0, sizeof buf);
    ck_assert_int_eq(send(harness.client, "LOGIN root nope\r\n", 17, 0), 17);
    int other = connect_loopback(harness.port, 0);
    char other_buf[1024] = {0};
    struct sink sink = {.buf = other_buf, .cap = sizeof other_buf, .one_byte = false};
    ck_assert_int_eq(
        selector_register(harness.selector, other, &sink_handler, OP_READ, &sink, NULL),
        SELECTOR_SUCCESS);
    ck_assert_int_eq(send(other, "HELP\r\n", 6, 0), 6);

    bool help_done = false;
    size_t len = 0;
    for (int i = 0; i < 80 && !help_done; i++) {
        len = step_client(&harness, buf, len, sizeof buf);
        help_done = body_ends(other_buf) >= 1;
    }
    ck_assert(help_done);
    ck_assert_ptr_nonnull(strstr(other_buf, "\r\nHELP\r\n"));
    ck_assert_ptr_eq(strstr(buf, "-ERR AUTH"), NULL);

    for (int i = 0; i < 80 && strstr(buf, "-ERR AUTH") == NULL; i++) {
        len = step_client(&harness, buf, len, sizeof buf);
    }
    ck_assert_ptr_nonnull(strstr(buf, "-ERR AUTH\r\n"));
    ck_assert_uint_eq(metric(harness.metrics, "mgmt_sessions_current"), 2);
    ck_assert_int_eq(selector_unregister_fd(harness.selector, other), SELECTOR_SUCCESS);
    ck_assert_int_eq(close(other), 0);
    stop(&harness);
}
END_TEST

/* NFR-014 */
START_TEST(the_third_failure_answers_and_closes) {
    struct harness harness = start_at(2, 0, 80, 60000, true);
    add_admin(harness.users, "root", "secret");
    char buf[128] = {0};
    (void)drive(&harness, buf, sizeof buf, "ready\r\n");
    for (int i = 0; i < 3; i++) {
        ck_assert_int_eq(send(harness.client, "LOGIN root nope\r\n", 17, 0), 17);
        memset(buf, 0, sizeof buf);
        (void)drive(&harness, buf, sizeof buf, "-ERR AUTH\r\n");
    }
    ck_assert_uint_eq(metric(harness.metrics, "mgmt_auth_failures"), 3);
    ck_assert_int_eq(close(harness.client), 0);
    harness.client = -1;
    char extra[8] = {0};
    (void)drive(&harness, extra, sizeof extra, NULL);
    ck_assert_uint_eq(metric(harness.metrics, "mgmt_sessions_current"), 0);
    stop(&harness);
}
END_TEST

/* FR-032, NFR-011 */
START_TEST(deleting_the_logged_in_user_finishes_the_reply_then_revokes) {
    struct harness harness = start(2, 0);
    add_admin(harness.users, "root", "secret");
    add_admin(harness.users, "other", "secret");
    char buf[2048] = {0};
    (void)drive(&harness, buf, sizeof buf, "ready\r\n");
    ck_assert_int_eq(send(harness.client, "LOGIN root secret\r\n", 19, 0), 19);
    memset(buf, 0, sizeof buf);
    (void)drive(&harness, buf, sizeof buf, "welcome root\r\n");

    memset(buf, 0, sizeof buf);
    ck_assert_int_eq(send(harness.client, "HELP\r\n", 6, 0), 6);
    size_t len = 0;
    for (int i = 0; i < 80 && strstr(buf, "+OK\r\n") == NULL; i++) {
        len = step_client(&harness, buf, len, sizeof buf);
    }
    ck_assert_ptr_nonnull(strstr(buf, "+OK\r\n"));

    size_t revoked = 0;
    ck_assert_int_eq(users_delete(harness.users, (const uint8_t *)"root", 4,
                                  (const uint8_t *)"other", 5, false, &revoked),
                     USERS_OK);
    ck_assert_uint_eq(revoked, 1);
    ck_assert_int_eq(send(harness.client, "HELP\r\n", 6, 0), 6);
    for (int i = 0; i < 80 && strstr(buf, "-ERR AUTH revoked\r\n") == NULL; i++) {
        len = step_client(&harness, buf, len, sizeof buf);
    }
    const char *body_end = strstr(buf, "\r\n.\r\n");
    const char *notice = strstr(buf, "-ERR AUTH revoked\r\n");
    ck_assert_ptr_nonnull(body_end);
    ck_assert_ptr_nonnull(notice);
    ck_assert(body_end < notice);
    ck_assert_int_eq(body_ends(buf), 1);

    ck_assert_int_eq(close(harness.client), 0);
    harness.client = -1;
    char extra[8] = {0};
    (void)drive(&harness, extra, sizeof extra, NULL);
    ck_assert_uint_eq(metric(harness.metrics, "mgmt_sessions_current"), 0);
    stop(&harness);
}
END_TEST

/* NFR-008, FR-012 */
START_TEST(idle_timeout_sends_a_notice_then_releases_the_slot) {
    struct harness harness = start_at(2, 0, 1000, 50, true);
    char output[256] = {0};
    (void)drive(&harness, output, sizeof(output), "-ERR STATE idle timeout\r\n");
    ck_assert_str_eq(output, "+OK S5MP/1 1.0.0 ready\r\n-ERR STATE idle timeout\r\n");
    ck_assert_int_eq(shutdown(harness.client, SHUT_WR), 0);
    (void)drive(&harness, output, sizeof(output), NULL);
    ck_assert_uint_eq(metric(harness.metrics, "mgmt_sessions_current"), 0);
    ck_assert_uint_eq(metric(harness.metrics, "fds_in_use"), 1);
    stop(&harness);
}
END_TEST

/* NFR-010 */
START_TEST(descriptor_exhaustion_pauses_accept_until_a_session_closes) {
    struct harness harness = start(2, 0);
    char output[256] = {0};
    (void)drive(&harness, output, sizeof(output), "ready\r\n");
    int waiting = connect_loopback(harness.port, 0);

    struct rlimit saved;
    ck_assert_int_eq(getrlimit(RLIMIT_NOFILE, &saved), 0);
    struct rlimit lowered = saved;
    if (lowered.rlim_cur > 64) {
        lowered.rlim_cur = 64;
    }
    ck_assert_int_eq(setrlimit(RLIMIT_NOFILE, &lowered), 0);
    int files[64];
    size_t count = 0;
    bool exhausted = false;
    while (count < sizeof(files) / sizeof(files[0])) {
        int fd = open("/dev/null", O_RDONLY);
        if (fd < 0) {
            ck_assert_int_eq(errno, EMFILE);
            exhausted = true;
            break;
        }
        files[count++] = fd;
    }
    ck_assert(exhausted);
    ck_assert_uint_gt(count, 0);
    ck_assert_int_eq(selector_select(harness.selector), SELECTOR_SUCCESS);

    ck_assert_int_eq(close(files[--count]), 0);
    selector_wake(harness.selector);
    ck_assert_int_eq(selector_select(harness.selector), SELECTOR_SUCCESS);
    ck_assert_uint_eq(metric(harness.metrics, "mgmt_sessions_current"), 1);
    ssize_t received = recv(waiting, output, sizeof(output), 0);
    /* Darwin drops the queued socket on EMFILE; use a fresh peer to observe the pause. */
    if (received == 0 || (received < 0 && errno == ECONNRESET)) {
        ck_assert_int_eq(close(waiting), 0);
        waiting = connect_loopback(harness.port, 0);
        selector_wake(harness.selector);
        ck_assert_int_eq(selector_select(harness.selector), SELECTOR_SUCCESS);
        received = recv(waiting, output, sizeof(output), 0);
    }
    ck_assert_int_eq(received, -1);
    ck_assert(errno == EAGAIN || errno == EWOULDBLOCK);
    ck_assert_uint_eq(metric(harness.metrics, "mgmt_sessions_current"), 1);
    ck_assert_uint_eq(metric(harness.metrics, "fds_in_use"), 2);

    ck_assert_int_eq(close(harness.client), 0);
    harness.client = waiting;
    memset(output, 0, sizeof(output));
    (void)drive(&harness, output, sizeof(output), "ready\r\n");
    ck_assert_str_eq(output, "+OK S5MP/1 1.0.0 ready\r\n");
    ck_assert_uint_eq(metric(harness.metrics, "mgmt_sessions_current"), 1);

    while (count > 0) {
        ck_assert_int_eq(close(files[--count]), 0);
    }
    ck_assert_int_eq(setrlimit(RLIMIT_NOFILE, &saved), 0);
    stop(&harness);
}
END_TEST

/* FR-043, NFR-006, NFR-015 */
START_TEST(a_stalled_log_reader_does_not_block_another_management_session) {
    struct harness harness = start(4, 256);
    add_admin(harness.users, "admin", "pw");
    uint8_t name[USERS_NAME_MAX];
    memset(name, 'a', sizeof(name));
    struct access_record record = {
        .username = name,
        .username_len = sizeof(name),
        .outcome = ACCESS_OUTCOME_AUTH_FAIL,
    };
    for (unsigned i = 0; i < S5MP_BODY_LINES_MAX; ++i) {
        accesslog_append(harness.log, &record);
    }
    const char query[] = "LOGIN admin pw\r\nLOG 1000\r\n";
    ck_assert_int_eq(send(harness.client, query, sizeof(query) - 1, 0), sizeof(query) - 1);
    char header[4096] = {0};
    (void)drive(&harness, header, sizeof(header), "+OK 1000 records\r\n");
    ck_assert_ptr_nonnull(strstr(header, "+OK 1000 records\r\n"));

    int other = connect_loopback(harness.port, 0);
    char output[1024] = {0};
    struct sink sink = {.buf = output, .cap = sizeof(output)};
    ck_assert_int_eq(
        selector_register(harness.selector, other, &sink_handler, OP_READ, &sink, NULL),
        SELECTOR_SUCCESS);
    ck_assert_int_eq(send(other, "HELP\r\n", 6, 0), 6);
    await_bodies(&harness, &sink, 1);
    ck_assert_ptr_nonnull(strstr(output, "\r\n.\r\n"));
    ck_assert_int_eq(selector_unregister_fd(harness.selector, other), SELECTOR_SUCCESS);
    ck_assert_int_eq(close(other), 0);
    stop(&harness);
}
END_TEST

/* FR-033, criterion 25 */
START_TEST(demoting_the_logged_in_admin_closes_without_a_second_notice) {
    struct harness harness = start(2, 0);
    add_admin(harness.users, "root", "secret");
    add_admin(harness.users, "other", "secret");
    char buf[256] = {0};
    (void)drive(&harness, buf, sizeof buf, "ready\r\n");
    ck_assert_int_eq(send(harness.client, "LOGIN root secret\r\n", 19, 0), 19);
    memset(buf, 0, sizeof buf);
    (void)drive(&harness, buf, sizeof buf, "welcome root\r\n");

    memset(buf, 0, sizeof buf);
    ck_assert_int_eq(send(harness.client, "USER ROLE root user\r\n", 21, 0), 21);
    size_t len = 0;
    for (int i = 0; i < 40 && strstr(buf, "+OK\r\n") == NULL; i++) {
        len = step_client(&harness, buf, len, sizeof buf);
    }
    ck_assert_ptr_nonnull(strstr(buf, "+OK\r\n"));
    for (int i = 0; i < 8; i++) {
        len = step_client(&harness, buf, len, sizeof buf);
    }
    ck_assert_ptr_eq(strstr(buf, "revoked"), NULL);

    ck_assert_int_eq(close(harness.client), 0);
    harness.client = -1;
    char extra[8] = {0};
    (void)drive(&harness, extra, sizeof extra, NULL);
    ck_assert_uint_eq(metric(harness.metrics, "mgmt_sessions_current"), 0);
    stop(&harness);
}
END_TEST

/* FR-043, FR-050: Inject the missing dependency at the session seam. */
START_TEST(unavailable_log_sends_internal_without_a_body) {
    struct harness harness = start_at(2, 0, 1000, 60000, false);
    add_admin(harness.users, "admin", "pw");
    const char commands[] = "LOGIN admin pw\r\nLOG\r\nQUIT\r\n";
    ck_assert_int_eq(send(harness.client, commands, sizeof(commands) - 1, 0), sizeof(commands) - 1);
    char output[256] = {0};
    (void)drive(&harness, output, sizeof(output), "+OK bye\r\n");
    ck_assert_str_eq(output, "+OK S5MP/1 1.0.0 ready\r\n+OK welcome admin\r\n"
                             "-ERR INTERNAL\r\n+OK bye\r\n");
    stop(&harness);
}
END_TEST

Suite *test_suite(void) {
    Suite *suite = suite_create("mgmt_session");
    TCase *session = tcase_create("session");
    tcase_add_test(session, an_accepted_connection_receives_the_greeting);
    tcase_add_test(session, pipelined_lines_are_answered_in_order);
    tcase_add_test(session, an_empty_line_and_a_long_line_are_syntax_errors);
    tcase_add_test(session, a_command_arrives_one_byte_at_a_time);
    tcase_add_test(session, quit_discards_lines_queued_behind_it);
    tcase_add_test(session, a_reset_closes_the_session_at_once);
    tcase_add_test(session, a_slow_reader_receives_the_same_bytes_as_a_fast_one);
    tcase_add_test(session, a_peer_that_does_not_read_does_not_stall_another_session);
    tcase_add_test(session, eof_answers_a_complete_line_and_a_reset_closes);
    tcase_add_test(session, login_accepts_an_admin);
    tcase_add_test(session, a_login_delay_does_not_hold_up_another_session);
    tcase_add_test(session, the_third_failure_answers_and_closes);
    tcase_add_test(session, deleting_the_logged_in_user_finishes_the_reply_then_revokes);
    tcase_add_test(session, idle_timeout_sends_a_notice_then_releases_the_slot);
    tcase_add_test(session, descriptor_exhaustion_pauses_accept_until_a_session_closes);
    tcase_add_test(session, a_stalled_log_reader_does_not_block_another_management_session);
    tcase_add_test(session, demoting_the_logged_in_admin_closes_without_a_second_notice);
    tcase_add_test(session, unavailable_log_sends_internal_without_a_body);
    suite_add_tcase(suite, session);
    return suite;
}
