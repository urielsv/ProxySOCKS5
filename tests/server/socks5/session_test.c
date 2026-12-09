#include "server/socks5/session.h"

#include <check.h>
#include <errno.h>
#include <netinet/in.h>
#include <string.h>
#include <unistd.h>

#include "server/access/access.h"
#include "server/access/settings.h"
#include "server/access/users.h"
#include "support/test_main.h"

struct fixture {
    struct access access;
    fd_selector selector;
    struct socks5_server *server;
    int peer, client;
    size_t initial_registrations;
};

static void setup(struct fixture *f, bool short_deadlines) {
    const struct timespec start = {0};
    const struct access_limits limits = {4, 4};
    ck_assert_int_eq(access_init(&f->access, &limits, &start), 0);
    ck_assert_int_eq(users_add(f->access.users, (const uint8_t *)"u", 1, (const uint8_t *)"p", 1,
                               USER_ROLE_USER),
                     USERS_OK);
    ck_assert_int_eq(settings_set(f->access.settings, SETTING_ALLOW_LOOPBACK, "on", 2),
                     SETTINGS_OK);
    if (short_deadlines) {
        ck_assert_int_eq(settings_set(f->access.settings, SETTING_HANDSHAKE_TIMEOUT, "1", 1),
                         SETTINGS_OK);
        ck_assert_int_eq(settings_set(f->access.settings, SETTING_IDLE_TIMEOUT, "1", 1),
                         SETTINGS_OK);
    }
    f->selector = selector_new(8);
    ck_assert_ptr_nonnull(f->selector);
    f->initial_registrations = selector_count(f->selector);
    struct socks5_server_deps deps = {.selector = f->selector, .access = &f->access};
    f->server = socks5_server_new(&deps);
    ck_assert_ptr_nonnull(f->server);
    int fds[2];
    ck_assert_int_eq(socketpair(AF_UNIX, SOCK_STREAM, 0, fds), 0);
    ck_assert_int_eq(selector_fd_set_nio(fds[0]), 0);
    ck_assert_int_eq(selector_fd_set_nio(fds[1]), 0);
    f->client = fds[0];
    f->peer = fds[1];
    struct sockaddr_in client = {.sin_family = AF_INET};
    ck_assert_ptr_nonnull(socks5_session_new(f->server, &deps, fds[0],
                                             (const struct sockaddr *)&client, sizeof(client)));
    ck_assert_uint_eq(socks5_server_sessions(f->server), 1);
}

static void cleanup(struct fixture *f) {
    socks5_server_close(f->server);
    ck_assert_uint_eq(socks5_server_sessions(f->server), 0);
    ck_assert_uint_eq(selector_count(f->selector), f->initial_registrations);
    socks5_server_free(f->server);
    selector_destroy(f->selector);
    ck_assert_int_eq(close(f->peer), 0);
    access_destroy(&f->access);
}

static void tick(struct fixture *f) {
    selector_wake(f->selector);
    ck_assert_int_eq(selector_select(f->selector), SELECTOR_SUCCESS);
}

/* The peer and the target are non-blocking, so one read can be short or early. */
static ssize_t read_ready(struct fixture *f, int fd, void *buf, size_t len) {
    uint8_t *out = buf;
    size_t got = 0;
    for (int i = 0; i < 40 && got < len; i++) {
        ssize_t n = read(fd, out + got, len - got);
        if (n > 0) {
            got += (size_t)n;
            continue;
        }
        if (n == 0) {
            return got == 0 ? 0 : (ssize_t)got;
        }
        ck_assert(errno == EAGAIN || errno == EWOULDBLOCK);
        tick(f);
    }
    return (ssize_t)got;
}

static int accept_ready(struct fixture *f, int listener) {
    for (int i = 0; i < 40; i++) {
        int fd = accept(listener, NULL, NULL);
        if (fd >= 0) {
            return fd;
        }
        ck_assert(errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR);
        tick(f);
    }
    return -1;
}

/* FR-009, FR-010, FR-011, FR-015, NFR-017 */
START_TEST(pipelined_handshake_and_linger) {
    struct fixture f;
    setup(&f, false);
    const uint8_t handshake[] = {5, 1, 2, 1, 1, 'u', 1, 'p', 5, 2, 0, 1, 127, 0, 0, 1, 0, 1};
    const uint8_t expected[] = {5, 2, 1, 0, 5, 7, 0, 1, 0, 0, 0, 0, 0, 0};
    ck_assert_int_eq(write(f.peer, handshake, sizeof(handshake)), sizeof(handshake));
    for (size_t i = 0; i < 4; ++i) {
        tick(&f);
    }
    uint8_t reply[sizeof(expected)];
    ck_assert_int_eq(read_ready(&f, f.peer, reply, sizeof(reply)), (ssize_t)sizeof(reply));
    ck_assert_mem_eq(reply, expected, sizeof(reply));
    ck_assert_int_eq(read(f.peer, reply, sizeof(reply)), 0);
    ck_assert_uint_eq(socks5_server_sessions(f.server), 1);
    ck_assert_int_eq(shutdown(f.peer, SHUT_WR), 0);
    tick(&f);
    ck_assert_uint_eq(socks5_server_sessions(f.server), 0);
    cleanup(&f);
}
END_TEST

static int target_listener(struct sockaddr_in *address) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    ck_assert_int_ge(fd, 0);
    *address =
        (struct sockaddr_in){.sin_family = AF_INET, .sin_addr.s_addr = htonl(0x7f000001)};
    ck_assert_int_eq(bind(fd, (const struct sockaddr *)address, sizeof(*address)), 0);
    ck_assert_int_eq(listen(fd, 1), 0);
    ck_assert_int_eq(selector_fd_set_nio(fd), 0);
    socklen_t len = sizeof(*address);
    ck_assert_int_eq(getsockname(fd, (struct sockaddr *)address, &len), 0);
    return fd;
}

static void send_connect(int peer, const struct sockaddr_in *address) {
    uint8_t handshake[] = {
        5, 1, 2, 1, 1, 'u', 1, 'p', 5, 1, 0, 1, 127, 0, 0, 1, 0, 0, 'e', 'a', 'r', 'l', 'y',
    };
    memcpy(handshake + 16, &address->sin_port, sizeof(address->sin_port));
    ck_assert_int_eq(write(peer, handshake, sizeof(handshake)), sizeof(handshake));
}

static void drive(struct fixture *f, unsigned ticks) {
    for (unsigned i = 0; i < ticks; ++i) {
        tick(f);
    }
}

/* FR-003, FR-014, NFR-007, NFR-008 */
START_TEST(early_data_and_idle_timeout) {
    struct fixture f;
    setup(&f, true);
    struct sockaddr_in address;
    int listener = target_listener(&address);
    send_connect(f.peer, &address);
    drive(&f, 8);
    int dest = accept_ready(&f, listener);
    ck_assert_int_ge(dest, 0);
    ck_assert_int_eq(selector_fd_set_nio(dest), 0);

    uint8_t data[14];
    ck_assert_int_eq(read_ready(&f, f.peer, data, sizeof(data)), (ssize_t)sizeof(data));
    const uint8_t prefix[] = {5, 2, 1, 0, 5, 0, 0, 1};
    ck_assert_mem_eq(data, prefix, sizeof(prefix));
    ck_assert_int_eq(read_ready(&f, dest, data, 5), 5);
    ck_assert_mem_eq(data, "early", 5);
    ck_assert_int_eq(write(dest, "pong", 4), 4);
    drive(&f, 3);
    ck_assert_int_eq(read_ready(&f, f.peer, data, 4), 4);
    ck_assert_mem_eq(data, "pong", 4);

    /* The first deadline may re-arm when it predates the last transfer. */
    for (unsigned i = 0; i < 3 && socks5_server_sessions(f.server) != 0; ++i) {
        ck_assert_int_eq(selector_select(f.selector), SELECTOR_SUCCESS);
    }
    ck_assert_uint_eq(socks5_server_sessions(f.server), 0);
    ck_assert_int_eq(read(f.peer, data, sizeof(data)), 0);
    ck_assert_int_eq(close(dest), 0);
    ck_assert_int_eq(close(listener), 0);
    cleanup(&f);
}
END_TEST

/* FR-012, NFR-017 */
START_TEST(close_while_connecting) {
    struct fixture f;
    setup(&f, false);
    struct sockaddr_in address;
    int listener = target_listener(&address);
    send_connect(f.peer, &address);
    drive(&f, 3);
    ck_assert_uint_eq(selector_count(f.selector), f.initial_registrations + 2);
    cleanup(&f);
    ck_assert_int_eq(close(listener), 0);
}
END_TEST

/* C-005, FR-015, NFR-007 */
START_TEST(linger_partial_write) {
    struct fixture f;
    setup(&f, false);
    uint8_t filler[4096] = {0};
    size_t queued = 0;
    for (unsigned i = 0; i < 128; ++i) {
        ssize_t n = send(f.client, filler, sizeof(filler), 0);
        if (n < 0) {
            ck_assert(errno == EAGAIN || errno == EWOULDBLOCK);
            break;
        }
        queued += (size_t)n;
    }
    ck_assert_uint_gt(queued, 0);
    ck_assert_uint_lt(queued, 128 * sizeof(filler));

    const uint8_t hello[] = {5, 1, 0};
    ck_assert_int_eq(write(f.peer, hello, sizeof(hello)), sizeof(hello));
    drive(&f, 3);
    ck_assert_uint_eq(socks5_server_sessions(f.server), 1);
    while (queued > 0) {
        size_t size = queued < sizeof(filler) ? queued : sizeof(filler);
        ssize_t n = read(f.peer, filler, size);
        ck_assert_int_gt(n, 0);
        queued -= (size_t)n;
    }
    drive(&f, 2);
    ck_assert_int_eq(read(f.peer, filler, sizeof(filler)), 2);
    const uint8_t expected[] = {5, 0xff};
    ck_assert_mem_eq(filler, expected, sizeof(expected));
    ck_assert_int_eq(read(f.peer, filler, sizeof(filler)), 0);
    ck_assert_int_eq(shutdown(f.peer, SHUT_WR), 0);
    tick(&f);
    ck_assert_uint_eq(socks5_server_sessions(f.server), 0);
    cleanup(&f);
}
END_TEST

static void wait_ms(long ms) {
    struct timespec remaining = {.tv_nsec = ms * 1000000};
    while (nanosleep(&remaining, &remaining) < 0) {
        ck_assert_int_eq(errno, EINTR);
    }
}

/* NFR-008, ADR-0021 */
START_TEST(reply_after_long_connect) {
    struct fixture f;
    setup(&f, true);
    struct sockaddr_in address;
    int listener = target_listener(&address);

    wait_ms(600);
    send_connect(f.peer, &address);
    drive(&f, 4);
    wait_ms(550);
    drive(&f, 4);
    uint8_t data[14];
    ck_assert_int_eq(read_ready(&f, f.peer, data, sizeof(data)), (ssize_t)sizeof(data));
    ck_assert_int_eq(data[5], 0);
    cleanup(&f);
    ck_assert_int_eq(close(listener), 0);
}
END_TEST

/* C-005, NFR-007 */
START_TEST(spurious_wakeup) {
    struct fixture f;
    setup(&f, false);
    drive(&f, 3);
    ck_assert_uint_eq(socks5_server_sessions(f.server), 1);
    uint8_t data;
    ck_assert_int_eq(read(f.peer, &data, sizeof(data)), -1);
    ck_assert(errno == EAGAIN || errno == EWOULDBLOCK);
    ck_assert_int_eq(shutdown(f.peer, SHUT_WR), 0);
    tick(&f);
    ck_assert_uint_eq(socks5_server_sessions(f.server), 0);
    cleanup(&f);
}
END_TEST

/* FR-004, FR-015 */
START_TEST(connect_ipv6_destination) {
    int listener = socket(AF_INET6, SOCK_STREAM, 0);
    if (listener < 0 && errno == EAFNOSUPPORT) {
        return;
    }
    ck_assert_int_ge(listener, 0);
    struct sockaddr_in6 address = {.sin6_family = AF_INET6, .sin6_addr = IN6ADDR_LOOPBACK_INIT};
    if (bind(listener, (const struct sockaddr *)&address, sizeof(address)) < 0) {
        ck_assert_int_eq(errno, EADDRNOTAVAIL);
        ck_assert_int_eq(close(listener), 0);
        return;
    }
    ck_assert_int_eq(listen(listener, 1), 0);
    socklen_t len = sizeof(address);
    ck_assert_int_eq(getsockname(listener, (struct sockaddr *)&address, &len), 0);

    struct fixture f;
    setup(&f, false);
    uint8_t handshake[31] = {5, 1, 2, 1, 1, 'u', 1, 'p', 5, 1, 0, 4};
    memcpy(handshake + 12, &address.sin6_addr, 16);
    memcpy(handshake + 28, &address.sin6_port, sizeof(address.sin6_port));
    handshake[30] = 'x';
    ck_assert_int_eq(write(f.peer, handshake, sizeof(handshake)), sizeof(handshake));
    drive(&f, 8);

    uint8_t reply[26];
    ck_assert_int_eq(read_ready(&f, f.peer, reply, sizeof(reply)), (ssize_t)sizeof(reply));
    const uint8_t expected[] = {5, 2, 1, 0, 5, 0, 0, 4};
    ck_assert_mem_eq(reply, expected, sizeof(expected));
    cleanup(&f);
    ck_assert_int_eq(close(listener), 0);
}
END_TEST

Suite *test_suite(void) {
    Suite *suite = suite_create("SOCKS sessions");
    TCase *sessions = tcase_create("selector");
    tcase_add_test(sessions, pipelined_handshake_and_linger);
    tcase_add_test(sessions, early_data_and_idle_timeout);
    tcase_add_test(sessions, close_while_connecting);
    tcase_add_test(sessions, linger_partial_write);
    tcase_add_test(sessions, reply_after_long_connect);
    tcase_add_test(sessions, spurious_wakeup);
    tcase_add_test(sessions, connect_ipv6_destination);
    suite_add_tcase(suite, sessions);
    return suite;
}
