#include "support/test_main.h"

#include <stdlib.h>

int test_run(Suite *suite, enum print_output mode) {
    SRunner *runner = srunner_create(suite);
    int failed;
    int ran;

    if (runner == NULL) {
        return EXIT_FAILURE;
    }
    srunner_run_all(runner, mode);
    failed = srunner_ntests_failed(runner);
    ran = srunner_ntests_run(runner);
    srunner_free(runner);
    if (ran == 0 || failed != 0) {
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}

int main(void) {
    return test_run(test_suite(), CK_ENV);
}
