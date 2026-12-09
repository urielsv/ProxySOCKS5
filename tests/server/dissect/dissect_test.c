#include "common/netutil.h"
#include "server/dissect/dissect.h"
#include "support/test_main.h"

/* BR-011, FR-061 */
START_TEST(empty_registry) {
    struct sockaddr_storage address;
    socklen_t len;
    ck_assert(netutil_parse_ip("127.0.0.1", 110, &address, &len));
    ck_assert_ptr_null(dissect_find((const struct sockaddr *)&address));
    ck_assert(netutil_parse_ip("::1", 110, &address, &len));
    ck_assert_ptr_null(dissect_find((const struct sockaddr *)&address));
}
END_TEST

Suite *test_suite(void) {
    Suite *suite = suite_create("dissect");
    TCase *registry = tcase_create("registry");
    tcase_add_test(registry, empty_registry);
    suite_add_tcase(suite, registry);
    return suite;
}
