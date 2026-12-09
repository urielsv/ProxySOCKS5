#include "server/access/seed.h"

#include <check.h>
#include <errno.h>
#include <string.h>
#include <unistd.h>

#include "common/log.h"
#include "server/access/access.h"
#include "server/access/accesslog.h"
#include "server/access/credlog.h"
#include "server/access/settings.h"
#include "support/test_main.h"

#define BYTES(s) (const uint8_t *)(s), sizeof(s) - 1

static void init_access(struct access *a, size_t capacity) {
    const struct access_limits limits = {.users_capacity = capacity, .log_capacity = 1};
    const struct timespec start = {0};
    ck_assert_int_eq(access_init(a, &limits, &start), 0);
}

/* FR-034, BR-010, NFR-011 */
START_TEST(seeds_roles_and_wipes_only_the_password) {
    struct access a;
    init_access(&a, 2);
    ck_assert_ptr_nonnull(a.metrics);
    ck_assert_ptr_nonnull(a.settings);
    ck_assert_uint_eq(accesslog_end(a.log), 0);

    char admin[] = "root:pass: word";
    char user[] = "guest:pass";
    struct seed_user seeds[] = {{admin, USER_ROLE_ADMIN}, {user, USER_ROLE_USER}};
    const struct seed_config cfg = {.users = seeds, .user_count = 2};
    struct seed_error err;
    ck_assert_int_eq(seed_apply(&a, &cfg, &err), 0);
    ck_assert_mem_eq(admin, "root:\0\0\0\0\0\0\0\0\0\0", sizeof(admin));
    ck_assert_mem_eq(user, "guest:\0\0\0\0", sizeof(user));

    struct users_entry *entry = users_authenticate(a.users, BYTES("root"), BYTES("pass: word"));
    ck_assert_ptr_nonnull(entry);
    ck_assert_int_eq(users_entry_role(entry), USER_ROLE_ADMIN);
    entry = users_authenticate(a.users, BYTES("guest"), BYTES("pass"));
    ck_assert_ptr_nonnull(entry);
    ck_assert_int_eq(users_entry_role(entry), USER_ROLE_USER);
    access_destroy(&a);
    ck_assert_ptr_null(a.users);
    ck_assert_ptr_null(a.settings);
    ck_assert_ptr_null(a.metrics);
    ck_assert_ptr_null(a.log);
    const uint8_t zero_seed[SECRET_SEED_LEN] = {0};
    ck_assert_mem_eq(a.secret.seed, zero_seed, sizeof(zero_seed));
    access_destroy(&a);
}
END_TEST

/* FR-034, NFR-011, NFR-013 */
START_TEST(errors_identify_the_seed_without_the_password) {
    struct access a;
    init_access(&a, 1);
    char admin[] = "root:p";
    struct seed_user seed = {admin, USER_ROLE_ADMIN};
    const struct seed_config cfg = {.users = &seed, .user_count = 1};
    struct seed_error err;
    ck_assert_int_eq(seed_apply(&a, &cfg, &err), 0);

    char malformed[] = "missing-colon";
    char bad_name[] = "bad name:secret";
    char bad_pass[] = "root:a\nb";
    char duplicate[] = "root:secret";
    char full[] = "other:secret";
    const struct {
        char *spec;
        enum seed_error_kind kind;
        const char *name;
    } cases[] = {
        {malformed, SEED_NO_COLON, ""},
        {bad_name, SEED_BAD_NAME, ""},
        {bad_pass, SEED_BAD_PASSWORD, "root"},
        {duplicate, SEED_DUPLICATE, "root"},
        {full, SEED_FULL, "other"},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        seed.spec = cases[i].spec;
        ck_assert_int_eq(seed_apply(&a, &cfg, &err), -1);
        ck_assert_uint_eq(err.index, 0);
        ck_assert_int_eq(err.kind, cases[i].kind);
        ck_assert_str_eq(err.name, cases[i].name);
        const char *colon = strchr(seed.spec, ':');
        if (colon != NULL) {
            ck_assert_int_eq(colon[1], 0);
        }
    }
    ck_assert_uint_eq(users_count(a.users), 1);
    ck_assert_ptr_nonnull(users_authenticate(a.users, BYTES("root"), BYTES("p")));
    access_destroy(&a);
}
END_TEST

/* ADR-0007, ADR-0008 */
START_TEST(empty_store_warns_even_at_error_log_level) {
    struct access a;
    init_access(&a, 1);
    const struct seed_config cfg = {0};
    struct seed_error err;

    for (size_t no_auth = 0; no_auth < 2; ++no_auth) {
        int fds[2];
        ck_assert_int_eq(pipe(fds), 0);
        log_init("socks5d", fds[1]);
        log_set_level(LOG_LEVEL_ERROR);
        if (no_auth) {
            ck_assert_int_eq(settings_set(a.settings, SETTING_NO_AUTH, "on", 2), SETTINGS_OK);
        }
        ck_assert_int_eq(seed_apply(&a, &cfg, &err), 0);
        log_init("socks5d", -1);
        ck_assert_int_eq(close(fds[1]), 0);

        char output[2 * LOG_LINE_MAX + 1];
        size_t used = 0;
        ssize_t n;
        while ((n = read(fds[0], output + used, sizeof(output) - 1 - used)) > 0) {
            used += (size_t)n;
        }
        ck_assert_int_eq(n, 0);
        ck_assert_int_eq(close(fds[0]), 0);
        output[used] = '\0';
        ck_assert_ptr_nonnull(strstr(output, "the management protocol cannot be used"));
        const char *rejection = strstr(output, "every SOCKS session will be rejected");
        if (no_auth) {
            ck_assert_ptr_null(rejection);
        } else {
            ck_assert_ptr_nonnull(rejection);
        }
    }
    access_destroy(&a);
}
END_TEST

/* FR-034 */
START_TEST(invalid_limits_leave_the_aggregate_safe_to_destroy) {
    struct access a;
    const struct timespec start = {0};
    const struct access_limits limits = {.users_capacity = USERS_CAPACITY_MAX + 1,
                                         .log_capacity = 1};
    ck_assert_int_eq(access_init(&a, &limits, &start), -1);
    ck_assert_int_eq(errno, EINVAL);
    ck_assert_ptr_null(a.users);
    ck_assert_ptr_null(a.log);
    access_destroy(&a);
}
END_TEST

Suite *test_suite(void) {
    Suite *suite = suite_create("seed");
    TCase *seeding = tcase_create("startup");
    tcase_add_test(seeding, seeds_roles_and_wipes_only_the_password);
    tcase_add_test(seeding, errors_identify_the_seed_without_the_password);
    tcase_add_test(seeding, empty_store_warns_even_at_error_log_level);
    tcase_add_test(seeding, invalid_limits_leave_the_aggregate_safe_to_destroy);
    suite_add_tcase(suite, seeding);
    return suite;
}
