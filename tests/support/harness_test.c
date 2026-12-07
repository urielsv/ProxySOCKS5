#include "support/test_main.h"

#include <signal.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <unistd.h>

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

static Suite *pass_suite(void) {
    return suite_with("pass", inner_pass);
}

static Suite *fail_suite(void) {
    return suite_with("fail", inner_fail);
}

static Suite *empty_suite(void) {
    return suite_create("empty");
}

static Suite *crash_suite(void) {
    return suite_with("crash", inner_crash);
}

/* Inner suites are no-fork (design). They run in a child so a failure
 * longjmp or an abort cannot unwind this test, and so the parent's CK_FORK
 * — set to "no" when a wrapper runs the binary — stays as it was. The child
 * builds the suite, so the parent holds no Suite that LeakSanitizer reports. */
static int run_inner(Suite *(*make_suite)(void)) {
    static const int sigs[] = {SIGABRT, SIGSEGV, SIGBUS, SIGFPE, SIGILL};
    pid_t pid = fork();
    int status;
    size_t i;

    if (pid < 0) {
        ck_abort_msg("fork failed");
    }
    if (pid == 0) {
        for (i = 0; i < sizeof sigs / sizeof sigs[0]; i++) {
            if (signal(sigs[i], SIG_DFL) == SIG_ERR) {
                _exit(2);
            }
        }
        if (setenv("CK_FORK", "no", 1) != 0) {
            _exit(2);
        }
        _exit(test_run(make_suite(), CK_SILENT) == EXIT_SUCCESS ? 0 : 1);
    }
    if (waitpid(pid, &status, 0) < 0) {
        ck_abort_msg("waitpid failed");
    }
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}

START_TEST(passing_suite_exits_success) {
    ck_assert_int_eq(run_inner(pass_suite), EXIT_SUCCESS);
}
END_TEST

START_TEST(failing_suite_exits_failure) {
    ck_assert_int_eq(run_inner(fail_suite), EXIT_FAILURE);
}
END_TEST

START_TEST(empty_suite_exits_failure) {
    ck_assert_int_eq(run_inner(empty_suite), EXIT_FAILURE);
}
END_TEST

START_TEST(crashing_suite_exits_failure) {
    ck_assert_int_eq(run_inner(crash_suite), EXIT_FAILURE);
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
