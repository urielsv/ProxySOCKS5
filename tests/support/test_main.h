#include <check.h>

/* Defined once by each *_test.c: the suite that file contributes. */
Suite *test_suite(void);

/* Runs suite. EXIT_SUCCESS only if at least one test ran and none failed.
 * mode is CK_ENV for normal runs (CK_VERBOSITY decides), CK_SILENT for nested runs. */
int test_run(Suite *suite, enum print_output mode);
