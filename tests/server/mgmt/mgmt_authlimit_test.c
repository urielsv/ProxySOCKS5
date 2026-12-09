#include "server/mgmt/mgmt_authlimit.h"
#include "support/test_main.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <string.h>

static struct sockaddr_in v4(uint32_t host) {
    struct sockaddr_in addr = {
        .sin_family = AF_INET,
        .sin_addr.s_addr = htonl(host),
    };
    return addr;
}

static struct sockaddr_in6 v4mapped(uint32_t host) {
    struct sockaddr_in6 addr = {.sin6_family = AF_INET6};
    addr.sin6_addr.s6_addr[10] = 0xff;
    addr.sin6_addr.s6_addr[11] = 0xff;
    uint32_t net = htonl(host);
    memcpy(addr.sin6_addr.s6_addr + 12, &net, 4);
    return addr;
}

/* NFR-014 */
START_TEST(earlier_failures_inside_the_window_are_counted_and_capped) {
    struct mgmt_authlimit limit;
    mgmt_authlimit_init(&limit);
    struct sockaddr_in addr = v4(0x7f000001);
    ck_assert_uint_eq(mgmt_authlimit_fail(NULL, (struct sockaddr *)&addr, 0), 0);
    ck_assert_uint_eq(mgmt_authlimit_fail(&limit, NULL, 0), 0);

    unsigned earlier = 0;
    for (unsigned i = 0; i < MGMT_AUTHLIMIT_HISTORY + 1; i++) {
        earlier = mgmt_authlimit_fail(&limit, (struct sockaddr *)&addr, 1000 + i);
        unsigned expect = i < MGMT_AUTHLIMIT_HISTORY ? i : MGMT_AUTHLIMIT_HISTORY;
        ck_assert_uint_eq(earlier, expect);
    }
}
END_TEST

/* NFR-014 */
START_TEST(the_window_expires_at_60000ms_and_mapped_ipv6_shares_the_slot) {
    struct mgmt_authlimit limit;
    mgmt_authlimit_init(&limit);
    struct sockaddr_in addr = v4(0x7f000001);
    ck_assert_uint_eq(mgmt_authlimit_fail(&limit, (struct sockaddr *)&addr, 0), 0);
    ck_assert_uint_eq(mgmt_authlimit_fail(&limit, (struct sockaddr *)&addr, 59999), 1);

    mgmt_authlimit_init(&limit);
    ck_assert_uint_eq(mgmt_authlimit_fail(&limit, (struct sockaddr *)&addr, 0), 0);
    ck_assert_uint_eq(mgmt_authlimit_fail(&limit, (struct sockaddr *)&addr, 60000), 0);

    mgmt_authlimit_init(&limit);
    struct sockaddr_in6 mapped = v4mapped(0x7f000001);
    ck_assert_uint_eq(mgmt_authlimit_fail(&limit, (struct sockaddr *)&addr, 10), 0);
    ck_assert_uint_eq(mgmt_authlimit_fail(&limit, (struct sockaddr *)&mapped, 20), 1);

    struct sockaddr_in other = v4(0x0a000001);
    ck_assert_uint_eq(mgmt_authlimit_fail(&limit, (struct sockaddr *)&other, 30), 0);

    struct sockaddr_in6 plain = {.sin6_family = AF_INET6};
    plain.sin6_addr.s6_addr[15] = 1;
    ck_assert_uint_eq(mgmt_authlimit_fail(&limit, (struct sockaddr *)&plain, 40), 0);
}
END_TEST

/* NFR-014 */
START_TEST(a_full_table_evicts_the_slot_whose_newest_failure_is_oldest) {
    struct mgmt_authlimit limit;
    mgmt_authlimit_init(&limit);
    for (uint32_t host = 1; host <= MGMT_AUTHLIMIT_SLOTS; host++) {
        struct sockaddr_in addr = v4(host);
        ck_assert_uint_eq(mgmt_authlimit_fail(&limit, (struct sockaddr *)&addr, host), 0);
    }

    struct sockaddr_in extra = v4(1000);
    ck_assert_uint_eq(mgmt_authlimit_fail(&limit, (struct sockaddr *)&extra, 1000), 0);

    struct sockaddr_in kept = v4(2);
    ck_assert_uint_eq(mgmt_authlimit_fail(&limit, (struct sockaddr *)&kept, 1002), 1);

    struct sockaddr_in evicted = v4(1);
    ck_assert_uint_eq(mgmt_authlimit_fail(&limit, (struct sockaddr *)&evicted, 1003), 0);
}
END_TEST

/* NFR-014 */
START_TEST(a_full_history_drops_a_failure_that_is_exactly_one_window_old) {
    struct mgmt_authlimit limit;
    mgmt_authlimit_init(&limit);
    struct sockaddr_in addr = v4(1);
    for (unsigned i = 0; i < MGMT_AUTHLIMIT_HISTORY; i++) {
        ck_assert_uint_eq(mgmt_authlimit_fail(&limit, (struct sockaddr *)&addr, i), i);
    }
    ck_assert_uint_eq(mgmt_authlimit_fail(&limit, (struct sockaddr *)&addr, 60000),
                      MGMT_AUTHLIMIT_HISTORY - 1);
}
END_TEST

Suite *test_suite(void) {
    Suite *suite = suite_create("mgmt_authlimit");
    TCase *limits = tcase_create("limits");
    tcase_add_test(limits, earlier_failures_inside_the_window_are_counted_and_capped);
    tcase_add_test(limits, the_window_expires_at_60000ms_and_mapped_ipv6_shares_the_slot);
    tcase_add_test(limits, a_full_table_evicts_the_slot_whose_newest_failure_is_oldest);
    tcase_add_test(limits, a_full_history_drops_a_failure_that_is_exactly_one_window_old);
    suite_add_tcase(suite, limits);
    return suite;
}
