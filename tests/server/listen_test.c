#include "server/listen.h"
#include "support/test_main.h"

#include <errno.h>
#include <fcntl.h>
#include <unistd.h>

#include "common/netutil.h"

static void assert_address(const struct listen_addr *address, const char *expected) {
    char text[NETUTIL_ADDRSTRLEN];
    ck_assert_int_gt(
        netutil_sockaddr_format(text, sizeof(text), (const struct sockaddr *)&address->addr), 0);
    ck_assert_str_eq(text, expected);
}

/* FR-001, NFR-019, BR-010 */
START_TEST(default_and_explicit_addresses) {
    struct listen_addr addresses[2];
    ck_assert_uint_eq(listen_socks_addrs(NULL, 1080, addresses), 2);
    assert_address(&addresses[0], "0.0.0.0:1080");
    assert_address(&addresses[1], "[::]:1080");
    ck_assert(!addresses[0].is_default_v6);
    ck_assert(addresses[1].is_default_v6);
    ck_assert(addresses[1].v6only);
    ck_assert(!listen_failure_fatal(&addresses[1], EAFNOSUPPORT));
    ck_assert(!listen_failure_fatal(&addresses[1], EADDRNOTAVAIL));
    ck_assert(listen_failure_fatal(&addresses[1], EADDRINUSE));
    ck_assert(listen_failure_fatal(&addresses[0], EAFNOSUPPORT));

    ck_assert_uint_eq(listen_socks_addrs("0.0.0.0", 1080, addresses), 1);
    assert_address(&addresses[0], "0.0.0.0:1080");
    ck_assert_uint_eq(listen_socks_addrs("::", 1081, addresses), 1);
    assert_address(&addresses[0], "[::]:1081");
    ck_assert(!addresses[0].v6only);
    ck_assert(listen_failure_fatal(&addresses[0], EADDRNOTAVAIL));
    ck_assert_uint_eq(listen_socks_addrs("::1", 1082, addresses), 1);
    assert_address(&addresses[0], "[::1]:1082");
    ck_assert_uint_eq(listen_socks_addrs("example.org", 1080, addresses), 0);
}
END_TEST

/* FR-001, C-005, NFR-017 */
START_TEST(listener_socket_flags_and_failed_bind) {
    struct listen_addr addresses[2];
    ck_assert_uint_eq(listen_socks_addrs("127.0.0.1", 0, addresses), 1);
    int fd = -1;
    ck_assert_int_eq(listen_open(&addresses[0], &fd), 0);
    ck_assert_int_ge(fd, 0);

    int status_flags = fcntl(fd, F_GETFL);
    int descriptor_flags = fcntl(fd, F_GETFD);
    ck_assert_int_ge(status_flags, 0);
    ck_assert_int_ge(descriptor_flags, 0);
    ck_assert(status_flags & O_NONBLOCK);
    ck_assert(descriptor_flags & FD_CLOEXEC);
    int reuse = 0;
    socklen_t len = sizeof(reuse);
    ck_assert_int_eq(getsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &reuse, &len), 0);
    ck_assert_int_ne(reuse, 0);

    ck_assert_int_eq(getsockname(fd, (struct sockaddr *)&addresses[0].addr, &addresses[0].len), 0);
    int unused = -1;
    ck_assert_int_eq(listen_open(&addresses[0], &unused), EADDRINUSE);
    ck_assert_int_eq(unused, -1);
    ck_assert_int_eq(close(fd), 0);
}
END_TEST

/* FR-001, BR-010 */
START_TEST(ipv6_listener_sets_v6only_in_the_kernel) {
    struct listen_addr addresses[2];
    ck_assert_uint_eq(listen_socks_addrs(NULL, 0, addresses), 2);
    int fd = -1;
    int error = listen_open(&addresses[1], &fd);
    if (error != 0) {
        ck_assert(!listen_failure_fatal(&addresses[1], error));
        ck_assert_int_eq(fd, -1);
        return;
    }

    int v6only = 0;
    socklen_t len = sizeof(v6only);
    ck_assert_int_eq(getsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, &v6only, &len), 0);
    ck_assert_int_ne(v6only, 0);
    ck_assert_int_eq(close(fd), 0);

    ck_assert_uint_eq(listen_socks_addrs("::", 0, addresses), 1);
    ck_assert_int_eq(listen_open(&addresses[0], &fd), 0);
    len = sizeof(v6only);
    ck_assert_int_eq(getsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, &v6only, &len), 0);
    ck_assert_int_eq(v6only, 0);
    ck_assert_int_eq(close(fd), 0);
}
END_TEST

/* NFR-002, NFR-009 */
START_TEST(nofile_target_caps_requests_without_lowering_the_soft_limit) {
    ck_assert_uint_eq(listen_nofile_target(200, 300, 500), 300);
    ck_assert_uint_eq(listen_nofile_target(600, 300, 500), 500);
    ck_assert_uint_eq(listen_nofile_target(600, 300, RLIM_INFINITY), 600);
    ck_assert_uint_eq(listen_nofile_target(200, RLIM_INFINITY, RLIM_INFINITY), RLIM_INFINITY);
    struct rlimit before, after;
    ck_assert_int_eq(getrlimit(RLIMIT_NOFILE, &before), 0);
    ck_assert_int_eq(listen_raise_nofile(before.rlim_cur, &after), 0);
    ck_assert_uint_eq(after.rlim_cur, before.rlim_cur);
    ck_assert_uint_eq(after.rlim_max, before.rlim_max);
}
END_TEST

Suite *test_suite(void) {
    Suite *suite = suite_create("listen");
    TCase *cases = tcase_create("startup");
    tcase_add_test(cases, default_and_explicit_addresses);
    tcase_add_test(cases, listener_socket_flags_and_failed_bind);
    tcase_add_test(cases, ipv6_listener_sets_v6only_in_the_kernel);
    tcase_add_test(cases, nofile_target_caps_requests_without_lowering_the_soft_limit);
    suite_add_tcase(suite, cases);
    return suite;
}
