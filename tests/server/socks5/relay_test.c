#include "common/netutil.h"
#include "server/access/sha256.h"
#include "server/socks5/relay.h"
#include "support/test_main.h"

#include <errno.h>
#include <poll.h>
#include <string.h>
#include <unistd.h>

struct fixture {
    struct relay relay;
    int client[2], dest[2];
    buffer c2d, d2c;
    uint8_t up[8192], down[8192];
};

static void pair(int fd[2]) {
    ck_assert_int_eq(socketpair(AF_UNIX, SOCK_STREAM, 0, fd), 0);
    const int small = 512;
    for (size_t i = 0; i < 2; i++) {
        ck_assert_int_eq(selector_fd_set_nio(fd[i]), 0);
        ck_assert_int_eq(netutil_set_nosigpipe(fd[i]), 0);
        ck_assert_int_eq(setsockopt(fd[i], SOL_SOCKET, SO_SNDBUF, &small, sizeof(small)), 0);
        ck_assert_int_eq(setsockopt(fd[i], SOL_SOCKET, SO_RCVBUF, &small, sizeof(small)), 0);
    }
}

static void open_relay(struct fixture *f, size_t cap, const struct dissector *d, void *state) {
    pair(f->client);
    pair(f->dest);
    ck_assert(buffer_init(&f->c2d, cap, f->up));
    ck_assert(buffer_init(&f->d2c, cap, f->down));
    relay_init(&f->relay, f->client[1], f->dest[1], &f->c2d, &f->d2c, d, state, NULL);
}

static void close_relay(struct fixture *f) {
    for (size_t i = 0; i < 2; i++) {
        if (f->client[i] >= 0) {
            ck_assert_int_eq(close(f->client[i]), 0);
        }
        ck_assert_int_eq(close(f->dest[i]), 0);
    }
}

static void assert_interest(struct relay *r, fd_interest client, fd_interest dest) {
    fd_interest actual_client, actual_dest;
    relay_interest(r, &actual_client, &actual_dest);
    ck_assert_int_eq(actual_client, client);
    ck_assert_int_eq(actual_dest, dest);
}

/* NFR-007, NFR-024 */
START_TEST(backpressure_and_compaction) {
    struct fixture f;
    open_relay(&f, sizeof(f.up), NULL, NULL);
    size_t moved;
    for (size_t i = 0; i < sizeof(f.up); i++) {
        ck_assert(buffer_write(&f.c2d, (uint8_t)i));
    }
    assert_interest(&f.relay, OP_NOOP, OP_READ | OP_WRITE);
    ck_assert_int_eq(send(f.client[0], "x", 1, NETUTIL_SEND_FLAGS), 1);
    ck_assert_int_eq(relay_on_readable(&f.relay, f.client[1], &moved), RELAY_OK);
    ck_assert_uint_eq(moved, 0);

    ck_assert_int_eq(relay_on_writable(&f.relay, f.dest[1], &moved), RELAY_OK);
    ck_assert_uint_gt(moved, 0);
    size_t sent = moved;
    ck_assert_uint_lt(sent, sizeof(f.up));
    size_t available;
    buffer_write_ptr(&f.c2d, &available);
    ck_assert_uint_eq(available, sent);
    ck_assert_int_eq(relay_on_readable(&f.relay, f.client[1], &moved), RELAY_OK);
    ck_assert_uint_eq(moved, 1);
    ck_assert_uint_eq(f.relay.bytes_up, sent);
    assert_interest(&f.relay, sent > 1 ? OP_READ : OP_NOOP, OP_READ | OP_WRITE);
    close_relay(&f);
}
END_TEST

/* NFR-007, ADR-0021 */
START_TEST(both_half_closes_flush_buffered_data) {
    struct fixture f;
    open_relay(&f, 16, NULL, NULL);
    size_t moved;
    ck_assert_int_eq(send(f.client[0], "up", 2, NETUTIL_SEND_FLAGS), 2);
    ck_assert_int_eq(shutdown(f.client[0], SHUT_WR), 0);
    ck_assert_int_eq(relay_on_readable(&f.relay, f.client[1], &moved), RELAY_OK);
    ck_assert_uint_eq(moved, 2);
    ck_assert_int_eq(relay_on_readable(&f.relay, f.client[1], &moved), RELAY_OK);
    ck_assert_uint_eq(moved, 0);
    ck_assert_int_eq(relay_on_writable(&f.relay, f.dest[1], &moved), RELAY_OK);

    char bytes[8];
    ck_assert_int_eq(recv(f.dest[0], bytes, sizeof(bytes), 0), 2);
    ck_assert_int_eq(memcmp(bytes, "up", 2), 0);
    ck_assert_int_eq(recv(f.dest[0], bytes, sizeof(bytes), 0), 0);

    ck_assert_int_eq(send(f.dest[0], "down", 4, NETUTIL_SEND_FLAGS), 4);
    ck_assert_int_eq(shutdown(f.dest[0], SHUT_WR), 0);
    ck_assert_int_eq(relay_on_readable(&f.relay, f.dest[1], &moved), RELAY_OK);
    ck_assert_uint_eq(moved, 4);
    ck_assert_int_eq(relay_on_readable(&f.relay, f.dest[1], &moved), RELAY_OK);
    ck_assert_int_eq(relay_on_writable(&f.relay, f.client[1], &moved), RELAY_DONE);
    ck_assert_int_eq(recv(f.client[0], bytes, sizeof(bytes), 0), 4);
    ck_assert_int_eq(memcmp(bytes, "down", 4), 0);
    ck_assert_int_eq(recv(f.client[0], bytes, sizeof(bytes), 0), 0);
    ck_assert_uint_eq(f.relay.bytes_up, 2);
    ck_assert_uint_eq(f.relay.bytes_down, 4);
    assert_interest(&f.relay, OP_NOOP, OP_NOOP);
    close_relay(&f);
}
END_TEST

/* NFR-007, ADR-0021 */
START_TEST(both_eof_drains) {
    struct fixture f;
    open_relay(&f, 16, NULL, NULL);
    const int sources[] = {f.client[0], f.dest[0]};
    const int sides[] = {f.client[1], f.dest[1]};
    size_t moved;
    for (size_t i = 0; i < 2; i++) {
        char byte = (char)('a' + i);
        ck_assert_int_eq(send(sources[i], &byte, 1, NETUTIL_SEND_FLAGS), 1);
        ck_assert_int_eq(shutdown(sources[i], SHUT_WR), 0);
        ck_assert_int_eq(relay_on_readable(&f.relay, sides[i], &moved), RELAY_OK);
        ck_assert_uint_eq(moved, 1);
        ck_assert_int_eq(relay_on_readable(&f.relay, sides[i], &moved), RELAY_OK);
        ck_assert_uint_eq(moved, 0);
    }
    assert_interest(&f.relay, OP_WRITE, OP_WRITE);
    for (size_t i = 0; i < 2; i++) {
        char byte;
        ck_assert_int_eq(recv(sources[i], &byte, 1, 0), -1);
        ck_assert(errno == EAGAIN || errno == EWOULDBLOCK);
    }
    for (size_t i = 0; i < 2; i++) {
        ck_assert_int_eq(relay_on_writable(&f.relay, sides[i], &moved),
                         i == 0 ? RELAY_OK : RELAY_DONE);
        ck_assert_uint_eq(moved, 1);
        char byte;
        ck_assert_int_eq(recv(sources[i], &byte, 1, 0), 1);
        ck_assert_int_eq(byte, i == 0 ? 'b' : 'a');
        ck_assert_int_eq(recv(sources[i], &byte, 1, 0), 0);
    }
    close_relay(&f);
}
END_TEST

/* FR-003, NFR-017 */
START_TEST(reset_ends_the_relay) {
    struct sockaddr_storage address;
    socklen_t len;
    ck_assert(netutil_parse_ip("127.0.0.1", 0, &address, &len));
    int listener = socket(AF_INET, SOCK_STREAM, 0);
    ck_assert_int_ge(listener, 0);
    ck_assert_int_eq(bind(listener, (const struct sockaddr *)&address, len), 0);
    ck_assert_int_eq(listen(listener, 1), 0);
    ck_assert_int_eq(getsockname(listener, (struct sockaddr *)&address, &len), 0);

    int peer = socket(AF_INET, SOCK_STREAM, 0);
    ck_assert_int_ge(peer, 0);
    ck_assert_int_eq(connect(peer, (const struct sockaddr *)&address, len), 0);
    int client = accept(listener, NULL, NULL);
    ck_assert_int_ge(client, 0);
    ck_assert_int_eq(close(listener), 0);
    ck_assert_int_eq(selector_fd_set_nio(client), 0);

    struct fixture f = {.client = {-1, client}};
    pair(f.dest);
    ck_assert(buffer_init(&f.c2d, sizeof(f.up), f.up));
    ck_assert(buffer_init(&f.d2c, sizeof(f.down), f.down));
    relay_init(&f.relay, client, f.dest[1], &f.c2d, &f.d2c, NULL, NULL, NULL);

    const struct linger linger = {.l_onoff = 1, .l_linger = 0};
    ck_assert_int_eq(setsockopt(peer, SOL_SOCKET, SO_LINGER, &linger, sizeof(linger)), 0);
    ck_assert_int_eq(close(peer), 0);
    struct pollfd ready = {.fd = client, .events = POLLIN};
    ck_assert_int_eq(poll(&ready, 1, 1000), 1);
    size_t moved;
    ck_assert_int_eq(relay_on_readable(&f.relay, client, &moved), RELAY_ERROR);
    ck_assert_uint_eq(moved, 0);
    close_relay(&f);
}
END_TEST

struct tap {
    const buffer *input;
    size_t seen;
    enum relay_dir direction;
    const char *expected;
};

static void tap_bytes(void *arg, enum relay_dir dir, const uint8_t *bytes, size_t len,
                      struct credential_sink *sink) {
    struct tap *tap = arg;
    ck_assert_ptr_null(sink);
    ck_assert(!buffer_can_read(tap->input));
    ck_assert_int_eq(dir, tap->direction);
    ck_assert_uint_eq(len, strlen(tap->expected));
    ck_assert_int_eq(memcmp(bytes, tap->expected, len), 0);
    tap->seen++;
}

/* FR-061, ADR-0022, NFR-017 */
START_TEST(tap_runs_before_writing_and_broken_peer_ends_relay) {
    struct fixture f;
    struct tap tap = {.expected = "out", .input = &f.c2d, .direction = RELAY_CLIENT_TO_DEST};
    const struct dissector fake = {.feed = tap_bytes};
    open_relay(&f, 16, &fake, &tap);
    ck_assert_int_eq(send(f.client[0], "out", 3, NETUTIL_SEND_FLAGS), 3);
    size_t moved;
    ck_assert_int_eq(relay_on_readable(&f.relay, f.client[1], &moved), RELAY_OK);
    ck_assert_uint_eq(tap.seen, 1);
    ck_assert_int_eq(relay_on_writable(&f.relay, f.dest[1], &moved), RELAY_OK);
    ck_assert_uint_eq(tap.seen, 1);

    tap.input = &f.d2c;
    tap.expected = "in";
    tap.direction = RELAY_DEST_TO_CLIENT;
    ck_assert_int_eq(send(f.dest[0], "in", 2, NETUTIL_SEND_FLAGS), 2);
    ck_assert_int_eq(relay_on_readable(&f.relay, f.dest[1], &moved), RELAY_OK);
    ck_assert_uint_eq(tap.seen, 2);
    ck_assert_int_eq(close(f.client[0]), 0);
    f.client[0] = -1;
    ck_assert_int_eq(relay_on_writable(&f.relay, f.client[1], &moved), RELAY_ERROR);
    ck_assert_uint_eq(moved, 0);
    close_relay(&f);
}
END_TEST

struct transfer_tap {
    const uint8_t *payload[2];
    size_t len;
    size_t seen[2];
};

static void tap_transfer(void *arg, enum relay_dir dir, const uint8_t *bytes, size_t len,
                         struct credential_sink *sink) {
    struct transfer_tap *tap = arg;
    ck_assert_ptr_null(sink);
    size_t index = dir == RELAY_CLIENT_TO_DEST ? 0 : 1;
    ck_assert_uint_le(len, tap->len - tap->seen[index]);
    ck_assert_int_eq(memcmp(bytes, tap->payload[index] + tap->seen[index], len), 0);
    tap->seen[index] += len;
}

/* FR-003, FR-004, FR-005, NFR-007 */
START_TEST(megabyte_each_way_survives_small_socket_buffers) {
    static uint8_t payload[2][1024 * 1024];
    static uint8_t received[2][1024 * 1024];
    uint32_t rng = 46;
    for (size_t i = 0; i < sizeof(payload[0]); i++) {
        for (size_t d = 0; d < 2; d++) {
            rng = rng * UINT32_C(1664525) + UINT32_C(1013904223);
            payload[d][i] = (uint8_t)(rng >> 24);
        }
    }
    struct fixture f;
    struct transfer_tap tap = {.payload = {payload[0], payload[1]}, .len = sizeof(payload[0])};
    const struct dissector dissector = {.feed = tap_transfer};
    open_relay(&f, sizeof(f.up), &dissector, &tap);
    struct pollfd fds[] = {
        {.fd = f.client[0]}, {.fd = f.dest[0]}, {.fd = f.client[1]}, {.fd = f.dest[1]}};
    size_t tx[2] = {0}, rx[2] = {0};
    while (rx[0] < sizeof(received[0]) || rx[1] < sizeof(received[1])) {
        fd_interest interest[2];
        relay_interest(&f.relay, &interest[0], &interest[1]);
        for (size_t i = 0; i < 2; i++) {
            fds[i].events = (rx[i] < sizeof(received[i]) ? POLLIN : 0) |
                            (tx[i] < sizeof(payload[i]) ? POLLOUT : 0);
            fds[i + 2].events =
                (interest[i] & OP_READ ? POLLIN : 0) | (interest[i] & OP_WRITE ? POLLOUT : 0);
        }
        ck_assert_int_gt(poll(fds, 4, 1000), 0);
        for (size_t i = 0; i < 2; i++) {
            if (fds[i].revents & POLLOUT) {
                ssize_t n = send(fds[i].fd, payload[i] + tx[i], sizeof(payload[i]) - tx[i],
                                 NETUTIL_SEND_FLAGS);
                ck_assert_int_gt(n, 0);
                tx[i] += (size_t)n;
            }
            if (fds[i].revents & POLLIN) {
                ssize_t n = recv(fds[i].fd, received[i] + rx[i], sizeof(received[i]) - rx[i], 0);
                ck_assert_int_gt(n, 0);
                rx[i] += (size_t)n;
            }
            size_t moved;
            if (fds[i + 2].revents & POLLIN) {
                ck_assert_int_eq(relay_on_readable(&f.relay, fds[i + 2].fd, &moved), RELAY_OK);
            }
            if (fds[i + 2].revents & POLLOUT) {
                ck_assert_int_eq(relay_on_writable(&f.relay, fds[i + 2].fd, &moved), RELAY_OK);
                ck_assert_uint_le(f.relay.bytes_up, tap.seen[0]);
                ck_assert_uint_le(f.relay.bytes_down, tap.seen[1]);
            }
        }
    }
    for (size_t i = 0; i < 2; i++) {
        uint8_t sent[SHA256_DIGEST_LEN], actual[SHA256_DIGEST_LEN];
        sha256_digest(payload[i], sizeof(payload[i]), sent);
        sha256_digest(received[1 - i], sizeof(received[0]), actual);
        ck_assert_int_eq(memcmp(sent, actual, sizeof(sent)), 0);
    }
    ck_assert_uint_eq(tap.seen[0], sizeof(payload[0]));
    ck_assert_uint_eq(tap.seen[1], sizeof(payload[1]));
    ck_assert_uint_eq(f.relay.bytes_up, sizeof(payload[0]));
    ck_assert_uint_eq(f.relay.bytes_down, sizeof(payload[1]));
    close_relay(&f);
}
END_TEST

Suite *test_suite(void) {
    Suite *suite = suite_create("relay");
    TCase *cases = tcase_create("transfer");
    tcase_set_timeout(cases, 20);
    tcase_add_test(cases, backpressure_and_compaction);
    tcase_add_test(cases, both_half_closes_flush_buffered_data);
    tcase_add_test(cases, both_eof_drains);
    tcase_add_test(cases, reset_ends_the_relay);
    tcase_add_test(cases, tap_runs_before_writing_and_broken_peer_ends_relay);
    tcase_add_test(cases, megabyte_each_way_survives_small_socket_buffers);
    suite_add_tcase(suite, cases);
    return suite;
}
