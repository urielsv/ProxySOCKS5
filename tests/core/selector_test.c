/* Derived from
 * reference/course-material/parches/0007-selector.c-un-muliplexor-de-entrada-salida.patch by Juan
 * F. Codagnone; rewritten and extended by the ProxySOCKS5 team. */

#include "core/selector.h"

#include "support/test_main.h"

#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

struct observations {
    unsigned reads;
    unsigned writes;
    unsigned closes;
    struct selector_key key;
};

/* Raises the soft RLIMIT_NOFILE to needed, or prints a skip notice and returns false. */
static bool nofile_at_least(rlim_t needed, const char *what) {
    struct rlimit limits;
    ck_assert_int_eq(getrlimit(RLIMIT_NOFILE, &limits), 0);
    if (limits.rlim_cur >= needed) {
        return true;
    }
    if (limits.rlim_max >= needed) {
        limits.rlim_cur = needed;
        if (setrlimit(RLIMIT_NOFILE, &limits) == 0) {
            return true;
        }
    }
    fprintf(stderr, "skip %s: RLIMIT_NOFILE cannot reach %ju\n", what, (uintmax_t)needed);
    return false;
}

static void record_read(struct selector_key *key) {
    struct observations *obs = key->data;
    obs->reads++;
    obs->key = *key;
}

static void record_write(struct selector_key *key) {
    struct observations *obs = key->data;
    obs->writes++;
    obs->key = *key;
}

static void record_close(struct selector_key *key) {
    struct observations *obs = key->data;
    obs->closes++;
}

static const fd_handler handler = {.handle_read = record_read, .handle_close = record_close};

/* C-005, NFR-002, NFR-006, NFR-007, NFR-017 */
START_TEST(registrations_are_validated_and_reused_ids_are_stale) {
    fd_selector selector = selector_new(0);
    int fds[2];
    struct observations obs = {0};
    selector_id original, reused;

    ck_assert_ptr_nonnull(selector);
    ck_assert_int_eq(pipe(fds), 0);
    ck_assert_int_eq(selector_unregister_fd(selector, -1), SELECTOR_IARGS);
    ck_assert_int_eq(selector_set_interest(selector, 900, OP_READ), SELECTOR_NOTREG);
    ck_assert_int_eq(selector_register(selector, fds[0], &handler, OP_WRITE, &obs, NULL),
                     SELECTOR_IARGS);
    ck_assert_int_eq(selector_register(selector, fds[0], &handler, OP_READ, &obs, &original),
                     SELECTOR_SUCCESS);
    ck_assert_int_eq(selector_register(selector, fds[0], &handler, OP_READ, &obs, NULL),
                     SELECTOR_FDINUSE);
    ck_assert_int_eq(selector_set_interest(selector, fds[0], OP_WRITE), SELECTOR_IARGS);
    ck_assert_int_eq(write(fds[1], "x", 1), 1);
    ck_assert_int_eq(selector_select(selector), SELECTOR_SUCCESS);
    ck_assert_uint_eq(obs.reads, 1);
    ck_assert_int_eq(selector_unregister_fd(selector, fds[0]), SELECTOR_SUCCESS);
    ck_assert_int_eq(selector_register(selector, fds[0], &handler, OP_NOOP, &obs, &reused),
                     SELECTOR_SUCCESS);
    ck_assert_uint_ne(reused.gen, original.gen);
    ck_assert_int_eq(selector_set_interest_key(&obs.key, OP_READ), SELECTOR_STALE);
    ck_assert_uint_eq(selector_count(selector), 1);

    selector_destroy(selector);
    ck_assert_uint_eq(obs.closes, 2);
    ck_assert_int_eq(close(fds[0]), 0);
    ck_assert_int_eq(close(fds[1]), 0);
}
END_TEST

struct replacement {
    int source;
    unsigned writes;
    unsigned replacement_reads;
};

static void replacement_read(struct selector_key *key) {
    struct replacement *state = key->data;
    state->replacement_reads++;
}

static const fd_handler replacement_handler = {.handle_read = replacement_read};

static void replace_on_read(struct selector_key *key) {
    struct replacement *state = key->data;
    ck_assert_int_eq(selector_unregister_fd(key->s, key->fd), SELECTOR_SUCCESS);
    ck_assert_int_eq(dup2(state->source, key->fd), key->fd);
    ck_assert_int_eq(selector_register(key->s, key->fd, &replacement_handler, OP_READ, state, NULL),
                     SELECTOR_SUCCESS);
}

static void unexpected_write(struct selector_key *key) {
    struct replacement *state = key->data;
    state->writes++;
}

/* NFR-017, criterion 34 */
START_TEST(dispatch_skips_a_replaced_descriptor_until_the_next_poll) {
    fd_selector s = selector_new(1);
    ck_assert_ptr_nonnull(s);
    int original[2], next[2];
    ck_assert_int_eq(socketpair(AF_UNIX, SOCK_STREAM, 0, original), 0);
    ck_assert_int_eq(pipe(next), 0);
    struct replacement state = {.source = next[0]};
    const fd_handler both = {.handle_read = replace_on_read, .handle_write = unexpected_write};
    ck_assert_int_eq(selector_register(s, original[0], &both, OP_READ | OP_WRITE, &state, NULL),
                     SELECTOR_SUCCESS);
    ck_assert_int_eq(write(original[1], "x", 1), 1);
    ck_assert_int_eq(write(next[1], "x", 1), 1);
    ck_assert_int_eq(selector_select(s), SELECTOR_SUCCESS);
    ck_assert_uint_eq(state.writes, 0);
    ck_assert_uint_eq(state.replacement_reads, 0);
    ck_assert_int_eq(selector_select(s), SELECTOR_SUCCESS);
    ck_assert_uint_eq(state.replacement_reads, 1);
    selector_destroy(s);
    ck_assert_int_eq(close(original[0]), 0);
    ck_assert_int_eq(close(original[1]), 0);
    ck_assert_int_eq(close(next[0]), 0);
    ck_assert_int_eq(close(next[1]), 0);
}
END_TEST

/* NFR-006, NFR-007, NFR-017, criteria 35-36 */
START_TEST(hangup_and_invalid_descriptors_leave_other_registrations_usable) {
    fd_selector s = selector_new(0);
    ck_assert_ptr_nonnull(s);
    int dead[2], muted[2], invalid[2];
    struct observations hung = {0}, quiet = {0}, bad = {0};
    ck_assert_int_eq(pipe(dead), 0);
    ck_assert_int_eq(pipe(muted), 0);
    ck_assert_int_eq(pipe(invalid), 0);
    ck_assert_int_eq(selector_register(s, dead[0], &handler, OP_READ, &hung, NULL),
                     SELECTOR_SUCCESS);
    ck_assert_int_eq(selector_register(s, muted[0], &handler, OP_NOOP, &quiet, NULL),
                     SELECTOR_SUCCESS);
    ck_assert_int_eq(selector_register(s, invalid[0], &handler, OP_READ, &bad, NULL),
                     SELECTOR_SUCCESS);
    ck_assert_int_eq(close(dead[1]), 0);
    ck_assert_int_eq(close(muted[1]), 0);
    ck_assert_int_eq(close(invalid[0]), 0);

    ck_assert_int_eq(selector_select(s), SELECTOR_SUCCESS);
    ck_assert_uint_eq(hung.reads, 1);
    ck_assert_uint_eq(quiet.reads, 0);
    ck_assert_uint_eq(bad.reads, 0);
    ck_assert_uint_eq(bad.closes, 1);
    ck_assert_int_eq(selector_select(s), SELECTOR_SUCCESS);
    ck_assert_uint_eq(hung.reads, 2);
    ck_assert_uint_eq(quiet.reads, 0);
    ck_assert_uint_eq(bad.reads, 0);
    ck_assert_uint_eq(bad.closes, 1);
    selector_destroy(s);
    ck_assert_uint_eq(bad.closes, 1);
    ck_assert_int_eq(close(dead[0]), 0);
    ck_assert_int_eq(close(muted[0]), 0);
    ck_assert_int_eq(close(invalid[1]), 0);
}
END_TEST

/* NFR-002, C-005, criteria 29, 43 */
START_TEST(high_descriptors_and_existing_file_flags_are_supported) {
    fd_selector s = selector_new(0);
    int fds[2];
    struct observations obs = {0};
    ck_assert_ptr_nonnull(s);
    ck_assert_int_eq(pipe(fds), 0);
    int fd = fds[0];
    if (nofile_at_least(1026, "fd 1025 registration")) {
        fd = fcntl(fds[0], F_DUPFD, 1025);
        ck_assert_int_ge(fd, 1025);
    }
    ck_assert_int_eq(fcntl(fds[1], F_SETFL, O_APPEND), 0);
    ck_assert_int_eq(selector_fd_set_nio(fds[1]), 0);
    const int flags = fcntl(fds[1], F_GETFL);
    ck_assert_int_ge(flags, 0);
    ck_assert_int_eq(flags & (O_APPEND | O_NONBLOCK), O_APPEND | O_NONBLOCK);
    ck_assert_int_eq(selector_register(s, fd, &handler, OP_READ, &obs, NULL), SELECTOR_SUCCESS);
    ck_assert_int_eq(write(fds[1], "x", 1), 1);
    ck_assert_int_eq(selector_select(s), SELECTOR_SUCCESS);
    ck_assert_uint_eq(obs.reads, 1);
    selector_destroy(s);
    if (fd != fds[0]) {
        ck_assert_int_eq(close(fd), 0);
    }
    ck_assert_int_eq(close(fds[0]), 0);
    ck_assert_int_eq(close(fds[1]), 0);
}
END_TEST

enum { TRANSFER_LENGTH = 1024 * 1024, CHUNK_LENGTH = 8192 };
struct transfer {
    size_t sent, received;
    unsigned writes, short_sends, would_block;
};

static void fill_pattern(unsigned char *data, size_t length, size_t offset) {
    for (size_t i = 0; i < length; i++) {
        data[i] = (unsigned char)((offset + i) % 251);
    }
}

static void transfer_write(struct selector_key *key) {
    struct transfer *transfer = key->data;
    unsigned char data[CHUNK_LENGTH];
    size_t remaining = TRANSFER_LENGTH - transfer->sent;
    const size_t count = remaining < sizeof data ? remaining : sizeof data;
    fill_pattern(data, count, transfer->sent);
    const ssize_t sent = send(key->fd, data, count, 0);
    if (sent < 0) {
        ck_assert(errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR);
        transfer->would_block += errno != EINTR;
        return;
    }
    ck_assert_int_gt(sent, 0);
    transfer->short_sends += (size_t)sent < count;
    transfer->sent += (size_t)sent;
    transfer->writes++;
    if (transfer->sent == TRANSFER_LENGTH) {
        ck_assert_int_eq(selector_set_interest_key(key, OP_NOOP), SELECTOR_SUCCESS);
    }
}

static void transfer_read(struct selector_key *key) {
    struct transfer *transfer = key->data;
    unsigned char data[CHUNK_LENGTH];
    const ssize_t received = recv(key->fd, data, sizeof data, 0);
    if (received < 0) {
        ck_assert(errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR);
        return;
    }
    ck_assert_int_gt(received, 0);
    const size_t count = (size_t)received;
    ck_assert_uint_le(count, TRANSFER_LENGTH - transfer->received);
    unsigned char expected[CHUNK_LENGTH];
    fill_pattern(expected, count, transfer->received);
    ck_assert_msg(memcmp(data, expected, count) == 0, "incorrect bytes at offset %zu",
                  transfer->received);
    transfer->received += count;
}

/* NFR-007, C-005 */
START_TEST(nonblocking_socketpair_transfers_a_megabyte_across_iterations) {
    fd_selector s = selector_new(0);
    int fds[2];
    struct transfer transfer = {0};
    const fd_handler reader = {.handle_read = transfer_read};
    const fd_handler writer = {.handle_write = transfer_write};
    const int send_buffer = 1024;
    ck_assert_ptr_nonnull(s);
    ck_assert_int_eq(socketpair(AF_UNIX, SOCK_STREAM, 0, fds), 0);
    ck_assert_int_eq(setsockopt(fds[0], SOL_SOCKET, SO_SNDBUF, &send_buffer, sizeof send_buffer),
                     0);
    ck_assert_int_eq(selector_fd_set_nio(fds[0]), 0);
    ck_assert_int_eq(selector_fd_set_nio(fds[1]), 0);
    ck_assert_int_eq(selector_register(s, fds[0], &writer, OP_WRITE, &transfer, NULL),
                     SELECTOR_SUCCESS);
    ck_assert_int_eq(selector_register(s, fds[1], &reader, OP_READ, &transfer, NULL),
                     SELECTOR_SUCCESS);
    for (size_t iterations = 0; transfer.received < TRANSFER_LENGTH && iterations < 4096;
         iterations++) {
        ck_assert_int_eq(selector_select(s), SELECTOR_SUCCESS);
    }

    ck_assert_uint_eq(transfer.received, TRANSFER_LENGTH);
    ck_assert_uint_gt(transfer.writes, 1);
    ck_assert_uint_gt(transfer.short_sends + transfer.would_block, 0);
    selector_destroy(s);
    ck_assert_int_eq(close(fds[0]), 0);
    ck_assert_int_eq(close(fds[1]), 0);
}
END_TEST

static void disable_registration(struct selector_key *key) {
    const int *fd = key->data;
    ck_assert_int_eq(selector_set_interest(key->s, *fd, OP_NOOP), SELECTOR_SUCCESS);
}

/* NFR-006, NFR-017 */
START_TEST(disabling_an_invalid_descriptor_does_not_hide_pollnval) {
    fd_selector s = selector_new(0);
    ck_assert_ptr_nonnull(s);
    int ready[2], bad[2];
    struct observations obs = {0};
    const fd_handler disabler = {.handle_read = disable_registration};
    ck_assert_int_eq(pipe(ready), 0);
    ck_assert_int_eq(pipe(bad), 0);
    ck_assert_int_eq(selector_register(s, ready[0], &disabler, OP_READ, &bad[0], NULL),
                     SELECTOR_SUCCESS);
    ck_assert_int_eq(selector_register(s, bad[0], &handler, OP_READ, &obs, NULL), SELECTOR_SUCCESS);
    ck_assert_int_eq(close(bad[0]), 0);
    ck_assert_int_eq(write(ready[1], "x", 1), 1);
    ck_assert_int_eq(selector_select(s), SELECTOR_SUCCESS);
    ck_assert_uint_eq(obs.closes, 1);
    ck_assert_uint_eq(obs.reads, 0);
    selector_destroy(s);
    ck_assert_int_eq(close(ready[0]), 0);
    ck_assert_int_eq(close(ready[1]), 0);
    ck_assert_int_eq(close(bad[1]), 0);
}
END_TEST

/* NFR-002 */
START_TEST(selector_keeps_more_than_1024_registrations) {
    enum { DESCRIPTORS = 1025, FD_BUDGET = DESCRIPTORS + 32 };
    struct rlimit initial;
    ck_assert_int_eq(getrlimit(RLIMIT_NOFILE, &initial), 0);
    if (!nofile_at_least(FD_BUDGET, "more than 1024 registrations")) {
        return;
    }
    fd_selector s = selector_new(0);
    ck_assert_ptr_nonnull(s);
    int pipe_fds[2], fds[DESCRIPTORS];
    struct observations obs = {0};
    ck_assert_int_eq(pipe(pipe_fds), 0);
    const size_t baseline = selector_count(s);
    for (size_t i = 0; i < DESCRIPTORS; i++) {
        fds[i] = dup(pipe_fds[0]);
        ck_assert_int_ge(fds[i], 0);
        ck_assert_int_eq(selector_register(s, fds[i], &handler, OP_NOOP, &obs, NULL),
                         SELECTOR_SUCCESS);
    }
    ck_assert_uint_eq(selector_count(s), baseline + DESCRIPTORS);
    ck_assert_int_eq(selector_set_interest(s, fds[DESCRIPTORS - 1], OP_READ), SELECTOR_SUCCESS);
    ck_assert_int_eq(write(pipe_fds[1], "x", 1), 1);
    ck_assert_int_eq(selector_select(s), SELECTOR_SUCCESS);
    ck_assert_uint_eq(obs.reads, 1);
    selector_destroy(s);
    ck_assert_uint_eq(obs.closes, DESCRIPTORS);
    for (size_t i = 0; i < DESCRIPTORS; i++) {
        ck_assert_int_eq(close(fds[i]), 0);
    }
    ck_assert_int_eq(close(pipe_fds[0]), 0);
    ck_assert_int_eq(close(pipe_fds[1]), 0);
    if (initial.rlim_cur < FD_BUDGET) {
        ck_assert_int_eq(setrlimit(RLIMIT_NOFILE, &initial), 0);
    }
}
END_TEST

struct growth {
    struct observations obs; /* first, so record_write can treat data as observations */
    int source, target, high;
    unsigned high_reads;
};

static void growth_high_read(struct selector_key *key) {
    struct growth *g = key->data;
    g->high_reads++;
}

static const fd_handler growth_high_handler = {.handle_read = growth_high_read};

static void grow_on_read(struct selector_key *key) {
    struct growth *g = key->data;
    g->obs.reads++;
    g->high = fcntl(g->source, F_DUPFD, g->target);
    ck_assert_int_ge(g->high, g->target);
    ck_assert_int_eq(selector_register(key->s, g->high, &growth_high_handler, OP_READ, g, NULL),
                     SELECTOR_SUCCESS);
}

/* NFR-002, NFR-017, criteria 30, 34: the write handler runs on the grown table, not freed memory.
 */
START_TEST(growth_during_read_keeps_the_same_registration_write_handler_valid) {
    enum { TARGET = 512 };
    if (!nofile_at_least(TARGET + 32, "slot growth from a read handler")) {
        return;
    }
    fd_selector s = selector_new(1);
    ck_assert_ptr_nonnull(s);
    int pair[2], next[2];
    ck_assert_int_eq(socketpair(AF_UNIX, SOCK_STREAM, 0, pair), 0);
    ck_assert_int_eq(pipe(next), 0);
    ck_assert_int_lt(pair[0], TARGET / 2);
    struct growth g = {.source = next[0], .target = TARGET, .high = -1};
    const fd_handler both = {.handle_read = grow_on_read, .handle_write = record_write};
    ck_assert_int_eq(selector_register(s, pair[0], &both, OP_READ | OP_WRITE, &g, NULL),
                     SELECTOR_SUCCESS);
    ck_assert_int_eq(write(pair[1], "x", 1), 1);
    ck_assert_int_eq(write(next[1], "x", 1), 1);

    ck_assert_int_eq(selector_select(s), SELECTOR_SUCCESS);
    ck_assert_uint_eq(g.obs.reads, 1);
    ck_assert_uint_eq(g.obs.writes, 1);
    ck_assert_int_eq(g.obs.key.fd, pair[0]);
    ck_assert_ptr_eq(g.obs.key.data, &g);
    ck_assert_uint_eq(g.high_reads, 0);
    ck_assert_int_eq(selector_set_interest(s, pair[0], OP_NOOP), SELECTOR_SUCCESS);
    ck_assert_int_eq(selector_select(s), SELECTOR_SUCCESS);
    ck_assert_uint_eq(g.high_reads, 1);
    selector_destroy(s);
    ck_assert_int_eq(close(g.high), 0);
    for (size_t i = 0; i < 2; i++) {
        ck_assert_int_eq(close(pair[i]), 0);
        ck_assert_int_eq(close(next[i]), 0);
    }
}
END_TEST

struct chained {
    int other;
    unsigned closes;
    selector_status other_status;
};

static void close_other(struct selector_key *key) {
    struct chained *c = key->data;
    c->closes++;
    c->other_status = selector_unregister_fd(key->s, c->other);
}

/* NFR-017, criterion 38 */
START_TEST(destroy_runs_each_handle_close_once_when_one_unregisters_another) {
    fd_selector s = selector_new(0);
    ck_assert_ptr_nonnull(s);
    int forward[2], backward[2];
    ck_assert_int_eq(pipe(forward), 0);
    ck_assert_int_eq(pipe(backward), 0);
    struct chained first = {.other = forward[1]}, last = {.other = backward[0]};
    struct observations forward_peer = {0}, backward_peer = {0};
    const fd_handler chain = {.handle_close = close_other};
    ck_assert_int_eq(selector_register(s, forward[0], &chain, OP_NOOP, &first, NULL),
                     SELECTOR_SUCCESS);
    ck_assert_int_eq(selector_register(s, forward[1], &handler, OP_NOOP, &forward_peer, NULL),
                     SELECTOR_SUCCESS);
    ck_assert_int_eq(selector_register(s, backward[0], &handler, OP_NOOP, &backward_peer, NULL),
                     SELECTOR_SUCCESS);
    ck_assert_int_eq(selector_register(s, backward[1], &chain, OP_NOOP, &last, NULL),
                     SELECTOR_SUCCESS);

    selector_destroy(s);
    ck_assert_uint_eq(first.closes, 1);
    ck_assert_int_eq(first.other_status, SELECTOR_SUCCESS);
    ck_assert_uint_eq(forward_peer.closes, 1);
    ck_assert_uint_eq(backward_peer.closes, 1);
    ck_assert_uint_eq(last.closes, 1);
    ck_assert_int_eq(last.other_status, SELECTOR_NOTREG);
    for (size_t i = 0; i < 2; i++) {
        ck_assert_int_eq(close(forward[i]), 0);
        ck_assert_int_eq(close(backward[i]), 0);
    }
}
END_TEST

/* NFR-006, criterion 44: data is left unread, so every registration stays ready. */
START_TEST(each_ready_registration_gets_one_callback_per_event_kind_per_iteration) {
    fd_selector s = selector_new(0);
    ck_assert_ptr_nonnull(s);
    int left[2], right[2], pair[2];
    struct observations a = {0}, b = {0}, both_obs = {0};
    const fd_handler both = {.handle_read = record_read, .handle_write = record_write};
    ck_assert_int_eq(pipe(left), 0);
    ck_assert_int_eq(pipe(right), 0);
    ck_assert_int_eq(socketpair(AF_UNIX, SOCK_STREAM, 0, pair), 0);
    ck_assert_int_eq(selector_register(s, left[0], &handler, OP_READ, &a, NULL), SELECTOR_SUCCESS);
    ck_assert_int_eq(selector_register(s, right[0], &handler, OP_READ, &b, NULL), SELECTOR_SUCCESS);
    ck_assert_int_eq(selector_register(s, pair[0], &both, OP_READ | OP_WRITE, &both_obs, NULL),
                     SELECTOR_SUCCESS);
    ck_assert_int_eq(write(left[1], "x", 1), 1);
    ck_assert_int_eq(write(right[1], "x", 1), 1);
    ck_assert_int_eq(write(pair[1], "x", 1), 1);
    for (unsigned i = 1; i <= 3; i++) {
        ck_assert_int_eq(selector_select(s), SELECTOR_SUCCESS);
        ck_assert_uint_eq(a.reads, i);
        ck_assert_uint_eq(b.reads, i);
        ck_assert_uint_eq(both_obs.reads, i);
        ck_assert_uint_eq(both_obs.writes, i);
    }
    selector_destroy(s);
    for (size_t i = 0; i < 2; i++) {
        ck_assert_int_eq(close(left[i]), 0);
        ck_assert_int_eq(close(right[i]), 0);
        ck_assert_int_eq(close(pair[i]), 0);
    }
}
END_TEST

/* NFR-006, NFR-007, criterion 35: poll must sleep until the wake byte, not spin on the hang-up. */
START_TEST(hangup_on_a_noop_registration_does_not_spin) {
    fd_selector s = selector_new(0);
    ck_assert_ptr_nonnull(s);
    int muted[2], wake[2];
    struct observations quiet = {0}, woken = {0};
    ck_assert_int_eq(pipe(muted), 0);
    ck_assert_int_eq(pipe(wake), 0);
    ck_assert_int_eq(selector_register(s, muted[0], &handler, OP_READ, &quiet, NULL),
                     SELECTOR_SUCCESS);
    ck_assert_int_eq(selector_set_interest(s, muted[0], OP_NOOP), SELECTOR_SUCCESS);
    ck_assert_int_eq(selector_register(s, wake[0], &handler, OP_READ, &woken, NULL),
                     SELECTOR_SUCCESS);
    ck_assert_int_eq(close(muted[1]), 0);

    const pid_t child = fork();
    ck_assert_int_ge(child, 0);
    if (child == 0) {
        const struct timespec delay = {.tv_nsec = 50 * 1000 * 1000};
        (void)nanosleep(&delay, NULL);
        _exit(write(wake[1], "x", 1) == 1 ? 0 : 1);
    }
    unsigned iterations = 0;
    while (woken.reads == 0 && iterations < 1000) {
        ck_assert_int_eq(selector_select(s), SELECTOR_SUCCESS);
        iterations++;
    }
    int status;
    ck_assert_int_eq(waitpid(child, &status, 0), child);
    ck_assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    ck_assert_uint_eq(woken.reads, 1);
    ck_assert_uint_le(iterations, 2);
    ck_assert_uint_eq(quiet.reads, 0);
    selector_destroy(s);
    ck_assert_int_eq(close(muted[0]), 0);
    ck_assert_int_eq(close(wake[0]), 0);
    ck_assert_int_eq(close(wake[1]), 0);
}
END_TEST

/* NFR-016, criterion 30: a capacity whose byte size overflows size_t fails before allocating. */
START_TEST(an_unrepresentable_initial_capacity_is_rejected) {
    ck_assert_ptr_null(selector_new(SIZE_MAX));
    ck_assert_ptr_null(selector_new(SIZE_MAX / 2));
}
END_TEST

static void destroy_on_read(struct selector_key *key) {
    struct observations *obs = key->data;
    obs->reads++;
    selector_destroy(key->s);
}

static void destroy_on_close(struct selector_key *key) {
    struct observations *obs = key->data;
    obs->closes++;
    selector_destroy(key->s);
}

/* NFR-017, criterion 38: destroy from a callback is deferred until the selector call unwinds. */
START_TEST(destroy_from_a_callback_is_deferred_until_the_call_returns) {
    fd_selector s = selector_new(0);
    ck_assert_ptr_nonnull(s);
    int first[2], second[2];
    struct observations a = {0}, b = {0};
    const fd_handler destroyer = {.handle_read = destroy_on_read, .handle_close = record_close};
    ck_assert_int_eq(pipe(first), 0);
    ck_assert_int_eq(pipe(second), 0);
    ck_assert_int_eq(selector_register(s, first[0], &destroyer, OP_READ, &a, NULL),
                     SELECTOR_SUCCESS);
    ck_assert_int_eq(selector_register(s, second[0], &handler, OP_READ, &b, NULL),
                     SELECTOR_SUCCESS);
    ck_assert_int_eq(write(first[1], "x", 1), 1);
    ck_assert_int_eq(write(second[1], "x", 1), 1);
    ck_assert_int_eq(selector_select(s), SELECTOR_SUCCESS);
    ck_assert_uint_eq(a.reads, 1);
    ck_assert_uint_eq(b.reads, 0);
    ck_assert_uint_eq(a.closes, 1);
    ck_assert_uint_eq(b.closes, 1);

    s = selector_new(0);
    ck_assert_ptr_nonnull(s);
    struct observations c = {0}, d = {0};
    const fd_handler closer = {.handle_read = record_read, .handle_close = destroy_on_close};
    ck_assert_int_eq(selector_register(s, first[0], &closer, OP_READ, &c, NULL), SELECTOR_SUCCESS);
    ck_assert_int_eq(selector_register(s, second[0], &handler, OP_READ, &d, NULL),
                     SELECTOR_SUCCESS);
    ck_assert_int_eq(selector_unregister_fd(s, first[0]), SELECTOR_SUCCESS);
    ck_assert_uint_eq(c.closes, 1);
    ck_assert_uint_eq(d.closes, 1);
    for (size_t i = 0; i < 2; i++) {
        ck_assert_int_eq(close(first[i]), 0);
        ck_assert_int_eq(close(second[i]), 0);
    }
}
END_TEST

Suite *test_suite(void) {
    Suite *suite = suite_create("selector");
    TCase *tc = tcase_create("dispatch");
    tcase_add_test(tc, registrations_are_validated_and_reused_ids_are_stale);
    tcase_add_test(tc, dispatch_skips_a_replaced_descriptor_until_the_next_poll);
    tcase_add_test(tc, hangup_and_invalid_descriptors_leave_other_registrations_usable);
    tcase_add_test(tc, high_descriptors_and_existing_file_flags_are_supported);
    tcase_add_test(tc, nonblocking_socketpair_transfers_a_megabyte_across_iterations);
    tcase_add_test(tc, disabling_an_invalid_descriptor_does_not_hide_pollnval);
    tcase_add_test(tc, selector_keeps_more_than_1024_registrations);
    tcase_add_test(tc, destroy_from_a_callback_is_deferred_until_the_call_returns);
    tcase_add_test(tc, growth_during_read_keeps_the_same_registration_write_handler_valid);
    tcase_add_test(tc, destroy_runs_each_handle_close_once_when_one_unregisters_another);
    tcase_add_test(tc, each_ready_registration_gets_one_callback_per_event_kind_per_iteration);
    tcase_add_test(tc, hangup_on_a_noop_registration_does_not_spin);
    tcase_add_test(tc, an_unrepresentable_initial_capacity_is_rejected);
    suite_add_tcase(suite, tc);
    return suite;
}
