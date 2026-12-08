/* Derived from reference/course-material/parches/0004-netutils.c-peque-as-utilidades.patch
 * by Juan F. Codagnone; rewritten and extended by the ProxySOCKS5 team. */

#include "common/netutil.h"

#include "common/util.h"
#include "support/test_main.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

static void assert_format(const struct sockaddr *sa, const char *expected) {
    const size_t length = strlen(expected);
    char untouched = 'x';

    ck_assert_int_eq(netutil_sockaddr_format(NULL, 0, sa), (int)length);
    ck_assert_int_eq(netutil_sockaddr_format(&untouched, 0, sa), (int)length);
    ck_assert_int_eq(untouched, 'x');

    for (size_t size = 1; size <= length + 1; size++) {
        char *buf = malloc(size);
        ck_assert_ptr_nonnull(buf);
        memset(buf, 'x', size);
        ck_assert_int_eq(netutil_sockaddr_format(buf, size, sa), (int)length);
        ck_assert_int_eq(memcmp(buf, expected, size - 1), 0);
        ck_assert_int_eq(buf[size - 1], '\0');
        free(buf);
    }
}

/* FR-041, NFR-016 */
START_TEST(format_preserves_length_and_terminates_at_every_size) {
    struct sockaddr_in v4 = {.sin_family = AF_INET, .sin_port = htons(80)};
    struct sockaddr_in6 v6 = {.sin6_family = AF_INET6, .sin6_port = htons(65535)};
    struct sockaddr_un local = {.sun_family = AF_UNIX};

    ck_assert_int_eq(inet_pton(AF_INET, "192.0.2.1", &v4.sin_addr), 1);
    assert_format((const struct sockaddr *)&v4, "192.0.2.1:80");

    ck_assert_int_eq(inet_pton(AF_INET6, "2001:db8::1", &v6.sin6_addr), 1);
    assert_format((const struct sockaddr *)&v6, "[2001:db8::1]:65535");

    ck_assert_int_eq(inet_pton(AF_INET6, "::ffff:192.0.2.1", &v6.sin6_addr), 1);
    assert_format((const struct sockaddr *)&v6, "[::ffff:192.0.2.1]:65535");

    assert_format((const struct sockaddr *)&local, "-");
    assert_format(NULL, "-");
}
END_TEST

/* FR-016 */
START_TEST(parse_fills_sockaddr_and_preserves_the_port) {
    struct sockaddr_storage storage;
    struct sockaddr_in v4;
    struct sockaddr_in6 v6;
    socklen_t length;

    ck_assert(netutil_parse_ip("1.2.3.4", 12345, &storage, &length));
    ck_assert_uint_eq(length, sizeof v4);
    memcpy(&v4, &storage, sizeof v4);
    ck_assert_int_eq(v4.sin_family, AF_INET);
    ck_assert_uint_eq(ntohs(v4.sin_port), 12345);
    ck_assert_uint_eq(ntohl(v4.sin_addr.s_addr), UINT32_C(0x01020304));

    const uint8_t loopback[16] = {[15] = 1};
    ck_assert(netutil_parse_ip("::1", 65535, &storage, &length));
    ck_assert_uint_eq(length, sizeof v6);
    memcpy(&v6, &storage, sizeof v6);
    ck_assert_int_eq(v6.sin6_family, AF_INET6);
    ck_assert_uint_eq(ntohs(v6.sin6_port), 65535);
    ck_assert_int_eq(memcmp(&v6.sin6_addr, loopback, sizeof loopback), 0);
    ck_assert_uint_eq(v6.sin6_scope_id, 0);

    const uint8_t mapped[16] = {[10] = 255, 255, 1, 2, 3, 4};
    ck_assert(netutil_parse_ip("::ffff:1.2.3.4", 0, &storage, &length));
    ck_assert_uint_eq(length, sizeof v6);
    memcpy(&v6, &storage, sizeof v6);
    ck_assert_int_eq(v6.sin6_family, AF_INET6);
    ck_assert_uint_eq(ntohs(v6.sin6_port), 0);
    ck_assert_int_eq(memcmp(&v6.sin6_addr, mapped, sizeof mapped), 0);
}
END_TEST

/* FR-016 */
START_TEST(parse_rejects_invalid_literals_and_leaves_outputs_untouched) {
    static const char *const invalid[] = {"1.2.3",       "256.0.0.1", "fe80::1%en0", "",
                                          "example.org", "[::1]",     "::1%1",       NULL};
    struct sockaddr_storage storage;
    unsigned char original[sizeof storage];
    socklen_t length = 17;
    memset(original, 0xa5, sizeof original);
    memcpy(&storage, original, sizeof original);

    for (size_t i = 0; i < ARRAY_LEN(invalid); i++) {
        ck_assert_msg(!netutil_parse_ip(invalid[i], 80, &storage, &length),
                      "accepted invalid literal: %s", invalid[i] == NULL ? "(null)" : invalid[i]);
        ck_assert_uint_eq(length, 17);
        ck_assert_int_eq(memcmp(&storage, original, sizeof original), 0);
    }

    struct in_addr address;
    const char *leading_zero = "01.2.3.4";
    ck_assert_int_eq(netutil_parse_ip(leading_zero, 80, &storage, &length),
                     inet_pton(AF_INET, leading_zero, &address) == 1);
}
END_TEST

static int send_after_peer_close(int send_flags) {
    struct sigaction action = {.sa_handler = SIG_DFL};
    if (sigemptyset(&action.sa_mask) < 0 || sigaction(SIGPIPE, &action, NULL) < 0 ||
        sigaddset(&action.sa_mask, SIGPIPE) < 0 ||
        sigprocmask(SIG_UNBLOCK, &action.sa_mask, NULL) < 0) {
        return EXIT_FAILURE;
    }

    int sockets[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sockets) < 0) {
        return EXIT_FAILURE;
    }

    int result = EXIT_FAILURE;
    const int flags = fcntl(sockets[0], F_GETFL);
    /* Darwin rejects socket options after both directions have shut down. */
    const bool configured = flags >= 0 && fcntl(sockets[0], F_SETFL, flags | O_NONBLOCK) == 0 &&
                            netutil_set_nosigpipe(sockets[0]) == 0;
    if (close(sockets[1]) == 0 && configured) {
        const ssize_t sent = send(sockets[0], "x", 1, send_flags);
        if (sent == -1 && errno == EPIPE) {
            result = EXIT_SUCCESS;
        }
    }
    if (close(sockets[0]) < 0) {
        return EXIT_FAILURE;
    }
    return result;
}

static void assert_send_survives(int send_flags) {
    pid_t child = fork();
    ck_assert_msg(child >= 0, "fork failed");
    if (child == 0) {
        _exit(send_after_peer_close(send_flags));
    }

    int status;
    pid_t waited;
    do {
        waited = waitpid(child, &status, 0);
    } while (waited < 0 && errno == EINTR);
    ck_assert_int_eq(waited, child);
    ck_assert_msg(WIFEXITED(status), "the send test child did not exit normally (status %d)",
                  status);
    ck_assert_int_eq(WEXITSTATUS(status), EXIT_SUCCESS);
}

/* NFR-023, C-005 */
START_TEST(send_returns_epipe_with_default_sigpipe_disposition) {
    assert_send_survives(NETUTIL_SEND_FLAGS);
#ifdef __APPLE__
    /* MSG_NOSIGNAL could otherwise hide a missing SO_NOSIGPIPE option. */
    assert_send_survives(0);
#endif
}
END_TEST

Suite *test_suite(void) {
    Suite *suite = suite_create("netutil");
    TCase *addresses = tcase_create("addresses");
    tcase_add_test(addresses, format_preserves_length_and_terminates_at_every_size);
    tcase_add_test(addresses, parse_fills_sockaddr_and_preserves_the_port);
    tcase_add_test(addresses, parse_rejects_invalid_literals_and_leaves_outputs_untouched);
    suite_add_tcase(suite, addresses);
    TCase *sockets = tcase_create("sockets");
    tcase_add_test(sockets, send_returns_epipe_with_default_sigpipe_disposition);
    suite_add_tcase(suite, sockets);
    return suite;
}
