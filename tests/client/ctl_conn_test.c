#include "client/ctl_conn.h"
#include "common/netutil.h"
#include "support/test_main.h"

#include <arpa/inet.h>
#include <errno.h>
#include <signal.h>
#include <string.h>
#include <unistd.h>

struct exchange {
    const char *request, *reply;
};

struct fake_server {
    fd_selector selector;
    int listener, peer;
    size_t baseline;
    const struct exchange *script;
    size_t step, sent, received;
    char request[1024];
    char output[32768], error[4096];
    size_t output_len, error_len;
    unsigned watch_s;
    unsigned metrics;
    volatile sig_atomic_t *stop;
};

static void fake_close(struct selector_key *key) {
    struct fake_server *fake = key->data;
    ck_assert_int_eq(close(key->fd), 0);
    if (key->fd == fake->listener) {
        fake->listener = -1;
    } else {
        fake->peer = -1;
    }
}

static void fake_write(struct selector_key *key) {
    struct fake_server *fake = key->data;
    const char *reply = fake->script[fake->step].reply;
    if (reply == NULL) {
        ck_assert_int_eq(selector_unregister_fd(key->s, key->fd), SELECTOR_SUCCESS);
        return;
    }
    if (*reply == '\0') {
        ck_assert_int_eq(selector_set_interest_key(key, OP_NOOP), SELECTOR_SUCCESS);
        return;
    }
    ssize_t n = send(key->fd, reply + fake->sent, 1, NETUTIL_SEND_FLAGS);
    if (n < 0) {
        ck_assert(errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR);
        return;
    }
    ck_assert_int_eq(n, 1);
    if (++fake->sent == strlen(reply)) {
        fake->step++;
        fake->sent = 0;
        if (fake->script[fake->step].request == NULL && fake->script[fake->step].reply == NULL) {
            ck_assert_int_eq(selector_unregister_fd(key->s, key->fd), SELECTOR_SUCCESS);
        } else {
            ck_assert_int_eq(selector_set_interest_key(key, OP_READ), SELECTOR_SUCCESS);
        }
    }
}

static void fake_read(struct selector_key *key) {
    struct fake_server *fake = key->data;
    ssize_t n =
        recv(key->fd, fake->request + fake->received, sizeof(fake->request) - fake->received, 0);
    if (n <= 0) {
        if (n < 0) {
            ck_assert(errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR);
        } else {
            ck_assert_int_eq(selector_unregister_fd(key->s, key->fd), SELECTOR_SUCCESS);
        }
        return;
    }
    fake->received += (size_t)n;
    ck_assert_uint_lt(fake->received, sizeof(fake->request));
    if (fake->request[fake->received - 1] != '\n') {
        return;
    }
    const char *expected = fake->script[fake->step].request;
    ck_assert_ptr_nonnull(expected);
    ck_assert_uint_eq(fake->received, strlen(expected));
    ck_assert_int_eq(memcmp(fake->request, expected, fake->received), 0);
    fake->received = 0;
    if (fake->stop != NULL && expected != NULL && strcmp(expected, "METRICS\r\n") == 0 &&
        ++fake->metrics == 3) {
        *fake->stop = 1;
    }
    ck_assert_int_eq(selector_set_interest_key(key, OP_WRITE), SELECTOR_SUCCESS);
}

static const fd_handler peer_handler = {
    .handle_read = fake_read, .handle_write = fake_write, .handle_close = fake_close};

static void fake_accept(struct selector_key *key) {
    struct fake_server *fake = key->data;
    int fd = accept(key->fd, NULL, NULL);
    if (fd < 0) {
        ck_assert(errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR);
        return;
    }
    fake->peer = fd;
    ck_assert_int_eq(selector_fd_set_nio(fd), 0);
    ck_assert_int_eq(netutil_set_nosigpipe(fd), 0);
    ck_assert_int_eq(selector_register(key->s, fd, &peer_handler, OP_WRITE, fake, NULL),
                     SELECTOR_SUCCESS);
}

static const fd_handler listener_handler = {.handle_read = fake_accept, .handle_close = fake_close};

static void capture_out(void *ctx, const char *line, size_t len) {
    struct fake_server *fake = ctx;
    ck_assert_uint_lt(fake->output_len + len + 1, sizeof(fake->output));
    memcpy(fake->output + fake->output_len, line, len);
    fake->output_len += len;
    fake->output[fake->output_len++] = '\n';
}

static void capture_err(void *ctx, const char *line, size_t len) {
    struct fake_server *fake = ctx;
    ck_assert_uint_lt(fake->error_len + len + 1, sizeof(fake->error));
    memcpy(fake->error + fake->error_len, line, len);
    fake->error_len += len;
    fake->error[fake->error_len++] = '\n';
}

/* Long enough for a step under valgrind; only a server that never greets waits it out. */
static unsigned step_timeout_ms(const struct exchange *script) {
    return script[0].reply[0] == '\0' ? 300 : 5000;
}

static enum ctl_exit run_script(const struct exchange *script, const char *command,
                                unsigned watch_s, volatile sig_atomic_t *stop,
                                struct fake_server *fake) {
    *fake = (struct fake_server){.script = script, .peer = -1, .watch_s = watch_s, .stop = stop};
    fake->selector = selector_new(8);
    ck_assert_ptr_nonnull(fake->selector);
    fake->baseline = selector_count(fake->selector);
    fake->listener = socket(AF_INET, SOCK_STREAM, 0);
    ck_assert_int_ge(fake->listener, 0);
    struct sockaddr_in addr = {.sin_family = AF_INET};
    ck_assert_int_eq(inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr), 1);
    ck_assert_int_eq(bind(fake->listener, (struct sockaddr *)&addr, sizeof(addr)), 0);
    ck_assert_int_eq(listen(fake->listener, 4), 0);
    ck_assert_int_eq(selector_fd_set_nio(fake->listener), 0);
    socklen_t len = sizeof(addr);
    ck_assert_int_eq(getsockname(fake->listener, (struct sockaddr *)&addr, &len), 0);
    ck_assert_int_eq(
        selector_register(fake->selector, fake->listener, &listener_handler, OP_READ, fake, NULL),
        SELECTOR_SUCCESS);
    struct ctl_args args = {.addr_len = len};
    memcpy(&args.addr, &addr, len);
    ck_assert_int_eq(cli_parse_credentials("alice:secret", &args.cred), CLI_OK);
    args.line_len = strlen(command);
    memcpy(args.line, command, args.line_len);
    args.watch_s = fake->watch_s;
    struct ctl_conn_params params = {.args = &args,
                                     .step_timeout_ms = step_timeout_ms(script),
                                     .sink = {.out = capture_out, .err = capture_err, .ctx = fake},
                                     .stop = fake->stop};
    enum ctl_exit result = ctl_conn_run(fake->selector, &params);
    ck_assert_uint_eq(args.cred.pass_len, 0);
    for (size_t i = 0; i < sizeof(args.cred.pass); i++) {
        ck_assert_int_eq(args.cred.pass[i], 0);
    }
    for (size_t i = 0; i < sizeof(args.line); i++) {
        ck_assert_int_eq(args.line[i], 0);
    }
    ck_assert_uint_eq(selector_count(fake->selector), fake->baseline + (fake->peer < 0 ? 1 : 2));
    if (fake->peer >= 0) {
        ck_assert_int_eq(selector_unregister_fd(fake->selector, fake->peer), SELECTOR_SUCCESS);
    }
    ck_assert_int_eq(selector_unregister_fd(fake->selector, fake->listener), SELECTOR_SUCCESS);
    selector_destroy(fake->selector);
    return result;
}

/* FR-053, FR-055, NFR-011, C-005: real selector, replies split at every byte. */
START_TEST(authenticate_command_and_quit) {
    const struct exchange script[] = {{NULL, "+OK S5MP/1 test ready\r\n"},
                                      {"LOGIN alice secret\r\n", "+OK\r\n"},
                                      {"USERS\r\n", "+OK\r\n..alice admin\r\nbob user\r\n.\r\n"},
                                      {"QUIT\r\n", "+OK bye\r\n"},
                                      {NULL, NULL}};
    struct fake_server fake;
    ck_assert_int_eq(run_script(script, "USERS", 0, NULL, &fake), CTL_EXIT_OK);
    ck_assert_str_eq(fake.output, ".alice admin\nbob user\n");
    ck_assert_str_eq(fake.error, "");
    ck_assert_uint_eq(fake.step, 4);
}
END_TEST

/* FR-053: an error is always single-line, even for a multiline command. */
START_TEST(server_error_and_quit_do_not_change_command_result) {
    const struct exchange script[] = {{NULL, "+OK S5MP/1 ready\r\n"},
                                      {"LOGIN alice secret\r\n", "+OK welcome alice\r\n"},
                                      {"USERS\r\n", "-ERR DENIED example\r\n"},
                                      {"QUIT\r\n", "garbage\r\n"},
                                      {NULL, NULL}};
    struct fake_server fake;
    ck_assert_int_eq(run_script(script, "USERS", 0, NULL, &fake), CTL_EXIT_ERR);
    ck_assert_str_eq(fake.output, "");
    ck_assert_str_eq(fake.error, "DENIED example\n");
}
END_TEST

/* FR-052, NFR-011: credentials rejected before the command is sent. */
START_TEST(login_error) {
    const struct exchange script[] = {
        {NULL, "+OK S5MP/1 ready\r\n"},
        {"LOGIN alice secret\r\n", "-ERR AUTH invalid credentials\r\n"},
        {NULL, NULL}};
    struct fake_server fake;
    ck_assert_int_eq(run_script(script, "USERS", 0, NULL, &fake), CTL_EXIT_ERR);
    ck_assert_str_eq(fake.error, "AUTH invalid credentials\n");
    ck_assert_str_eq(fake.output, "");
    ck_assert_uint_eq(fake.step, 2);
}
END_TEST

/* FR-052, FR-055, NFR-008: wrong protocol, a silent peer, and truncated bodies. */
START_TEST(protocol_and_timeout_failures) {
    const struct exchange bad_version[] = {{NULL, "+OK S5MP/2 ready\r\n"}, {NULL, NULL}};
    const struct exchange silent[] = {{NULL, ""}, {NULL, NULL}};
    const struct exchange truncated[] = {{NULL, "+OK S5MP/1 ready\r\n"},
                                         {"LOGIN alice secret\r\n", "+OK\r\n"},
                                         {"USERS\r\n", "+OK\r\nalice admin\r\nunterminated"},
                                         {NULL, NULL}};
    const struct exchange *scripts[] = {bad_version, silent, truncated};
    struct fake_server fake;
    ck_assert_int_eq(run_script(scripts[_i], "USERS", 0, NULL, &fake), CTL_EXIT_CONN);
    ck_assert_ptr_nonnull(strstr(fake.error, _i == 0   ? "greeting"
                                             : _i == 1 ? "timed out"
                                                       : "closed"));
    ck_assert_ptr_null(strstr(fake.error, "secret"));
}
END_TEST

/* FR-053: print only the successful status text and preserve it when QUIT fails. */
START_TEST(single_line_and_explicit_quit) {
    const char *command = _i ? "qUiT" : "GET max-clients";
    const struct exchange single[] = {{NULL, "+OK S5MP/1 ready\n"},
                                      {"LOGIN alice secret\r\n", "+OK\n"},
                                      {"GET max-clients\r\n", "+OK 512\n"},
                                      {"QUIT\r\n", NULL},
                                      {NULL, NULL}};
    const struct exchange quit[] = {{NULL, "+OK S5MP/1 ready\r\n"},
                                    {"LOGIN alice secret\r\n", "+OK\r\n"},
                                    {"qUiT\r\n", "+OK bye\r\n"},
                                    {NULL, NULL}};
    struct fake_server fake;
    ck_assert_int_eq(run_script(_i ? quit : single, command, 0, NULL, &fake), CTL_EXIT_OK);
    ck_assert_str_eq(fake.output, _i ? "bye\n" : "512\n");
    ck_assert_str_eq(fake.error, "");
    ck_assert_uint_eq(fake.step, 3);
}
END_TEST

/* NFR-003: a body larger than the input buffer is emitted a line at a time. */
START_TEST(stream_large_reply) {
    char reply[16384] = "+OK\r\n";
    for (int i = 0; i < 300; i++) {
        strcat(reply, "some-metric 1234567890\r\n");
    }
    strcat(reply, ".\r\n");
    const struct exchange script[] = {{NULL, "+OK S5MP/1 ready\r\n"},
                                      {"LOGIN alice secret\r\n", "+OK\r\n"},
                                      {"METRICS\r\n", reply},
                                      {"QUIT\r\n", "+OK bye\r\n"},
                                      {NULL, NULL}};
    struct fake_server fake;
    ck_assert_int_eq(run_script(script, "METRICS", 0, NULL, &fake), CTL_EXIT_OK);
    ck_assert_uint_eq(fake.output_len, 300 * strlen("some-metric 1234567890\n"));
    ck_assert_str_eq(fake.error, "");
}
END_TEST

/* FR-054: two watch ticks, then *stop, then QUIT without changing the success status. */
START_TEST(watch_quits_after_two_ticks) {
    const struct exchange script[] = {{NULL, "+OK S5MP/1 ready\r\n"},
                                      {"LOGIN alice secret\r\n", "+OK\r\n"},
                                      {"METRICS\r\n", "+OK\r\nsessions_total 1\r\n.\r\n"},
                                      {"METRICS\r\n", "+OK\r\nsessions_total 2\r\n.\r\n"},
                                      {"METRICS\r\n", "+OK\r\nsessions_total 3\r\n.\r\n"},
                                      {"QUIT\r\n", "+OK bye\r\n"},
                                      {NULL, NULL}};
    volatile sig_atomic_t stop = 0;
    struct fake_server fake;
    ck_assert_int_eq(run_script(script, "", 1, &stop, &fake), CTL_EXIT_OK);
    ck_assert_str_eq(fake.output, "sessions_total 1\n\nsessions_total 2\n\nsessions_total 3\n\n");
    ck_assert_str_eq(fake.error, "");
    ck_assert_uint_eq(fake.step, 6);
    ck_assert_int_eq(stop, 1);
}
END_TEST

Suite *test_suite(void) {
    Suite *suite = suite_create("ctl_conn");
    TCase *wire = tcase_create("wire");
    tcase_add_test(wire, authenticate_command_and_quit);
    tcase_add_test(wire, server_error_and_quit_do_not_change_command_result);
    tcase_add_test(wire, login_error);
    tcase_add_loop_test(wire, protocol_and_timeout_failures, 0, 3);
    tcase_add_loop_test(wire, single_line_and_explicit_quit, 0, 2);
    tcase_add_test(wire, stream_large_reply);
    tcase_add_test(wire, watch_quits_after_two_ticks);
    tcase_set_timeout(wire, 8);
    suite_add_tcase(suite, wire);
    return suite;
}
