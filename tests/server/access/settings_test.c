#include "server/access/settings.h"
#include "support/test_main.h"

#include <fcntl.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "common/log.h"

static void assert_render(const struct settings *s, enum setting_id id, const char *expected) {
    char rendered[SETTINGS_VALUE_MAX];
    memset(rendered, 'x', sizeof(rendered));
    ck_assert_uint_eq(settings_render(s, id, rendered), strlen(expected));
    ck_assert_str_eq(rendered, expected);
}

/* FR-031, NFR-008, NFR-009, NFR-024 */
START_TEST(canonical_names_and_defaults) {
    static const char *const names[] = {
        "no-auth",
        "allow-loopback",
        "max-clients",
        "io-buffer-size",
        "handshake-timeout",
        "resolve-timeout",
        "connect-timeout",
        "idle-timeout",
        "mgmt-idle-timeout",
        "log-level",
        "keep-sessions-on-delete",
        "dissectors",
    };
    static const char *const defaults[] = {
        "off", "off", "1000", "4096", "10", "5", "5", "300", "300", "info", "off", "on",
    };
    struct settings *s = settings_new();
    ck_assert_ptr_nonnull(s);
    ck_assert_uint_eq(SETTING_COUNT, sizeof(names) / sizeof(names[0]));
    for (size_t i = 0; i < SETTING_COUNT; i++) {
        enum setting_id id = SETTING_COUNT;
        ck_assert(settings_lookup(names[i], strlen(names[i]), &id));
        ck_assert_uint_eq(id, i);
        ck_assert_str_eq(settings_name(id), names[i]);
        assert_render(s, id, defaults[i]);
    }
    const char uppercase[] = {'M', 'a', 'X', '-', 'C', 'L', 'I', 'E', 'N', 'T', 'S'};
    enum setting_id id = SETTING_COUNT;
    ck_assert(settings_lookup(uppercase, sizeof(uppercase), &id));
    ck_assert_int_eq(id, SETTING_MAX_CLIENTS);
    ck_assert(!settings_lookup(uppercase, sizeof(uppercase) - 1, &id));
    ck_assert(!settings_lookup("max-clients-extra", 17, &id));
    ck_assert_int_eq(id, SETTING_MAX_CLIENTS);
    ck_assert_int_eq(settings_set(s, SETTING_COUNT, "on", 2), SETTINGS_UNKNOWN);
    ck_assert_int_eq(settings_set(s, (enum setting_id) - 1, "on", 2), SETTINGS_UNKNOWN);
    settings_free(s);
}
END_TEST

static void check_uint(struct settings *s, enum setting_id id, uint32_t n, bool allowed) {
    uint32_t previous = settings_uint(s, id);
    char text[SETTINGS_VALUE_MAX];
    int len = snprintf(text, sizeof(text), "%" PRIu32, n);
    ck_assert_int_gt(len, 0);
    ck_assert_uint_lt((size_t)len, sizeof(text));
    ck_assert_int_eq(settings_set(s, id, text, (size_t)len),
                     allowed ? SETTINGS_OK : SETTINGS_INVALID);
    ck_assert_uint_eq(settings_uint(s, id), allowed ? n : previous);
    if (allowed) {
        assert_render(s, id, text);
    }
}

/* FR-031, NFR-008, NFR-009, NFR-013, NFR-024 */
START_TEST(numeric_boundaries_and_strict_values) {
    static const struct {
        enum setting_id id;
        uint32_t min;
        uint32_t max;
    } ranges[] = {
        {SETTING_MAX_CLIENTS, 1, 65535},        {SETTING_IO_BUFFER_SIZE, 512, 65536},
        {SETTING_HANDSHAKE_TIMEOUT, 1, 600},    {SETTING_RESOLVE_TIMEOUT, 1, 60},
        {SETTING_CONNECT_TIMEOUT, 1, 60},       {SETTING_IDLE_TIMEOUT, 1, 86400},
        {SETTING_MGMT_IDLE_TIMEOUT, 10, 86400},
    };
    struct settings *s = settings_new();
    ck_assert_ptr_nonnull(s);
    for (size_t i = 0; i < sizeof(ranges) / sizeof(ranges[0]); i++) {
        check_uint(s, ranges[i].id, ranges[i].min, true);
        check_uint(s, ranges[i].id, ranges[i].min - 1, false);
        check_uint(s, ranges[i].id, ranges[i].max, true);
        check_uint(s, ranges[i].id, ranges[i].max + 1, false);
    }
    static const char *const invalid[] = {
        "", "-1", "+5", "05", " 5", "5 ", "5\t", "5\n", "5x", "9999999999", "99999999999",
    };
    const char span[] = {'1', '0'};
    ck_assert_int_eq(settings_set(s, SETTING_MAX_CLIENTS, span, sizeof(span)), SETTINGS_OK);
    for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); i++) {
        ck_assert_int_eq(settings_set(s, SETTING_MAX_CLIENTS, invalid[i], strlen(invalid[i])),
                         SETTINGS_INVALID);
    }
    const char embedded[] = {'1', '0', '\0', '9'};
    ck_assert_int_eq(settings_set(s, SETTING_MAX_CLIENTS, embedded, sizeof(embedded)),
                     SETTINGS_INVALID);
    assert_render(s, SETTING_MAX_CLIENTS, "10");
    settings_free(s);
}
END_TEST

/* FR-031, NFR-013, NFR-021 */
START_TEST(booleans_and_log_levels_use_exact_tokens) {
    struct settings *s = settings_new();
    ck_assert_ptr_nonnull(s);
    log_init("socks5d", -1);
    static const enum setting_id booleans[] = {
        SETTING_NO_AUTH,
        SETTING_ALLOW_LOOPBACK,
        SETTING_KEEP_SESSIONS_ON_DELETE,
        SETTING_DISSECTORS,
    };
    for (size_t i = 0; i < sizeof(booleans) / sizeof(booleans[0]); i++) {
        enum setting_id id = booleans[i];
        ck_assert_int_eq(settings_set(s, id, "On", 2), SETTINGS_INVALID);
        ck_assert_int_eq(settings_set(s, id, "off ", 4), SETTINGS_INVALID);
        ck_assert_int_eq(settings_set(s, id, "1", 1), SETTINGS_INVALID);
        ck_assert_int_eq(settings_set(s, id, "on", 2), SETTINGS_OK);
        ck_assert(settings_bool(s, id));
        assert_render(s, id, "on");
        ck_assert_int_eq(settings_set(s, id, "off", 3), SETTINGS_OK);
        ck_assert(!settings_bool(s, id));
        assert_render(s, id, "off");
    }

    static const char *const levels[] = {"error", "warn", "info", "debug"};
    for (size_t i = 0; i < sizeof(levels) / sizeof(levels[0]); i++) {
        ck_assert_int_eq(settings_set(s, SETTING_LOG_LEVEL, levels[i], strlen(levels[i])),
                         SETTINGS_OK);
        ck_assert_uint_eq(log_get_level(), i);
        ck_assert_uint_eq(settings_uint(s, SETTING_LOG_LEVEL), i);
        assert_render(s, SETTING_LOG_LEVEL, levels[i]);
    }
    ck_assert_int_eq(settings_set(s, SETTING_LOG_LEVEL, "DEBUG", 5), SETTINGS_INVALID);
    ck_assert_int_eq(settings_set(s, SETTING_LOG_LEVEL, "info\0x", 6), SETTINGS_INVALID);
    ck_assert_int_eq(log_get_level(), LOG_LEVEL_DEBUG);
    assert_render(s, SETTING_LOG_LEVEL, "debug");
    log_init("socks5d", -1);
    settings_free(s);
}
END_TEST

/* FR-031, NFR-021, ADR-0008 */
START_TEST(warnings_follow_the_no_auth_exposure_transition) {
    int fds[2];
    ck_assert_int_eq(pipe(fds), 0);
    int flags = fcntl(fds[1], F_GETFL);
    ck_assert_int_ge(flags, 0);
    ck_assert_int_eq(fcntl(fds[1], F_SETFL, flags | O_NONBLOCK), 0);
    log_init("socks5d", fds[1]);
    log_attach(NULL, NULL);

    struct settings *s = settings_new();
    ck_assert_ptr_nonnull(s);
    ck_assert_int_eq(settings_set(s, SETTING_LOG_LEVEL, "error", 5), SETTINGS_OK);
    ck_assert_int_eq(settings_set(s, SETTING_NO_AUTH, "on", 2), SETTINGS_OK);
    ck_assert(!log_pending());
    settings_set_socks_nonloopback(s, true);
    ck_assert(log_pending());
    ck_assert_int_eq(log_drain(), LOG_DRAIN_EMPTY);
    ck_assert_int_eq(settings_set(s, SETTING_NO_AUTH, "on", 2), SETTINGS_OK);
    ck_assert(!log_pending());
    ck_assert_int_eq(settings_set(s, SETTING_NO_AUTH, "off", 3), SETTINGS_OK);
    ck_assert(!log_pending());
    ck_assert_int_eq(settings_set(s, SETTING_NO_AUTH, "on", 2), SETTINGS_OK);
    ck_assert(log_pending());
    ck_assert_int_eq(log_get_level(), LOG_LEVEL_ERROR);
    ck_assert_int_eq(log_drain(), LOG_DRAIN_EMPTY);

    log_detach(LOG_DETACH_DISCARD);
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
    const char *first = strstr(output, " warn: ");
    ck_assert_ptr_nonnull(first);
    ck_assert_ptr_nonnull(strstr(first + 1, " warn: "));
    ck_assert_ptr_nonnull(strstr(first, "no-auth"));
    settings_free(s);
}
END_TEST

Suite *test_suite(void) {
    Suite *suite = suite_create("settings");
    TCase *cases = tcase_create("settings");
    tcase_add_test(cases, canonical_names_and_defaults);
    tcase_add_test(cases, numeric_boundaries_and_strict_values);
    tcase_add_test(cases, booleans_and_log_levels_use_exact_tokens);
    tcase_add_test(cases, warnings_follow_the_no_auth_exposure_transition);
    suite_add_tcase(suite, cases);
    return suite;
}
