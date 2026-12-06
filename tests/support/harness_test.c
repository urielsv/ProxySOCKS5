#include "support/test_main.h"

#include <stdlib.h>

START_TEST(inner_pass) {
    ck_assert_int_eq(1, 1);
}
END_TEST

START_TEST(inner_fail) {
    ck_assert_int_eq(0, 1);
}
END_TEST

START_TEST(inner_crash) {
    abort();
}
END_TEST

static Suite *suite_with(const char *name, const TTest *test) {
    Suite *suite = suite_create(name);
    TCase *tcase = tcase_create(name);
    tcase_add_test(tcase, test);
    suite_add_tcase(suite, tcase);
    return suite;
}

/* Inner suites stay CK_SILENT. The failing one forks: check's no-fork
 * failure longjmps through a nested runner into the outer test. */
START_TEST(passing_suite_exits_success) {
    setenv("CK_FORK", "no", 1);
    ck_assert_int_eq(test_run(suite_with("pass", inner_pass), CK_SILENT), EXIT_SUCCESS);
}
END_TEST

START_TEST(failing_suite_exits_failure) {
    unsetenv("CK_FORK");
    ck_assert_int_eq(test_run(suite_with("fail", inner_fail), CK_SILENT), EXIT_FAILURE);
}
END_TEST

START_TEST(empty_suite_exits_failure) {
    Suite *suite = suite_create("empty");
    setenv("CK_FORK", "no", 1);
    ck_assert_int_eq(test_run(suite, CK_SILENT), EXIT_FAILURE);
}
END_TEST

START_TEST(crashing_suite_exits_failure) {
    unsetenv("CK_FORK");
    ck_assert_int_eq(test_run(suite_with("crash", inner_crash), CK_SILENT), EXIT_FAILURE);
}
END_TEST

Suite *test_suite(void) {
    Suite *suite = suite_create("harness");
    TCase *tcase = tcase_create("harness");
    tcase_add_test(tcase, passing_suite_exits_success);
    tcase_add_test(tcase, failing_suite_exits_failure);
    tcase_add_test(tcase, empty_suite_exits_failure);
    tcase_add_test(tcase, crashing_suite_exits_failure);
    suite_add_tcase(suite, tcase);
    return suite;
}
