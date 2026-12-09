#include "server/access/metrics.h"
#include "server/access/secret.h"
#include "server/access/settings.h"
#include "server/access/users.h"
#include "server/mgmt/mgmt_commands.h"
#include "server/mgmt/mgmt_parse.h"
#include "support/test_main.h"

#include <stdio.h>
#include <string.h>

static const char *const metric_names[METRICS_COUNT] = {
    "uptime_seconds",
    "sessions_total",
    "sessions_current",
    "sessions_peak",
    "sessions_rejected_max_clients",
    "bytes_client_to_destination",
    "bytes_destination_to_client",
    "auth_success",
    "auth_failure",
    "mgmt_sessions_current",
    "mgmt_auth_failures",
    "reply_00",
    "reply_01",
    "reply_02",
    "reply_03",
    "reply_04",
    "reply_05",
    "reply_06",
    "reply_07",
    "reply_08",
    "connect_attempts",
    "connect_fallbacks",
    "resolve_total",
    "resolve_failures",
    "resolve_latency_ms_avg",
    "resolve_latency_ms_max",
    "fds_in_use",
    "log_dropped",
};

struct env {
    struct secret secret;
    struct users *users;
    struct metrics *metrics;
    struct settings *settings;
    struct mgmt_peer peer;
    struct mgmt_ctx ctx;
};

static void env_init(struct env *env) {
    const struct timespec origin = {0};
    memset(env, 0, sizeof(*env));
    env->users = users_new(8, &env->secret);
    env->metrics = metrics_new(&origin);
    env->settings = settings_new();
    ck_assert_ptr_nonnull(env->users);
    ck_assert_ptr_nonnull(env->metrics);
    ck_assert_ptr_nonnull(env->settings);
    env->ctx.users = env->users;
    env->ctx.metrics = env->metrics;
    env->ctx.settings = env->settings;
    env->peer.authenticated = true;
}

static void env_free(struct env *env) {
    settings_free(env->settings);
    users_free(env->users);
    metrics_free(env->metrics);
    secret_destroy(&env->secret);
}

static struct mgmt_reply run(struct env *env, const char *line) {
    struct mgmt_command cmd;
    struct mgmt_reply reply;
    ck_assert_int_eq(mgmt_parse(line, strlen(line), &cmd), MGMT_PARSE_OK);
    mgmt_execute(&cmd, &env->peer, &env->ctx, &reply);
    return reply;
}

static bool next_line(struct mgmt_reply *reply, struct mgmt_ctx *ctx, char *buf, size_t cap) {
    size_t len = 0;
    if (!mgmt_reply_next(reply, ctx, buf, cap, &len)) {
        return false;
    }
    ck_assert_uint_eq(len, strlen(buf));
    return true;
}

/* FR-022, FR-031 */
START_TEST(metrics_body_is_one_snapshot_in_rfc_order) {
    struct env env;
    env_init(&env);
    env.ctx.now.tv_sec = 50;
    struct mgmt_reply reply = run(&env, "METRICS");
    ck_assert_int_eq(reply.code, MGMT_OK);
    ck_assert_int_eq(reply.body, MGMT_BODY_METRICS);

    env.ctx.now.tv_sec = 90;
    metrics_session_opened(env.metrics);
    char line[128];
    for (size_t i = 0; i < METRICS_COUNT; i++) {
        ck_assert(next_line(&reply, &env.ctx, line, sizeof line));
        char expected[128];
        uint64_t value = i == 0 ? 50 : 0;
        ck_assert_int_lt(snprintf(expected, sizeof expected, "%s %llu", metric_names[i],
                                  (unsigned long long)value),
                         (int)sizeof expected);
        ck_assert_str_eq(line, expected);
    }
    ck_assert(!next_line(&reply, &env.ctx, line, sizeof line));
    env_free(&env);
}
END_TEST

static void noop_revoke(struct access_session *session) {
    (void)session;
}

/* FR-031, FR-030 */
START_TEST(user_lists_stay_sorted_when_the_store_changes_mid_walk) {
    struct env env;
    env_init(&env);
    ck_assert_int_eq(users_add(env.users, (const uint8_t *)".ada", 4, (const uint8_t *)"pw", 2,
                               USER_ROLE_USER),
                     USERS_OK);
    ck_assert_int_eq(users_add(env.users, (const uint8_t *)"ada", 3, (const uint8_t *)"pw", 2,
                               USER_ROLE_ADMIN),
                     USERS_OK);
    ck_assert_int_eq(users_add(env.users, (const uint8_t *)"bob", 3, (const uint8_t *)"pw", 2,
                               USER_ROLE_USER),
                     USERS_OK);
    struct users_entry *bob =
        users_authenticate(env.users, (const uint8_t *)"bob", 3, (const uint8_t *)"pw", 2);
    struct access_session socks = {.kind = ACCESS_SESSION_SOCKS, .revoke = noop_revoke};
    users_attach(env.users, bob, &socks);
    users_add_bytes(&socks, 4, 9);

    struct mgmt_reply users = run(&env, "USERS");
    char line[128];
    ck_assert(next_line(&users, &env.ctx, line, sizeof line));
    ck_assert_str_eq(line, ".ada user 0");
    size_t revoked = 0;
    ck_assert_int_eq(users_delete(env.users, (const uint8_t *)"bob", 3, (const uint8_t *)"ada", 3,
                                  false, &revoked),
                     USERS_OK);
    ck_assert(next_line(&users, &env.ctx, line, sizeof line));
    ck_assert_str_eq(line, "ada admin 0");
    ck_assert(!next_line(&users, &env.ctx, line, sizeof line));

    ck_assert_int_eq(users_add(env.users, (const uint8_t *)"bob", 3, (const uint8_t *)"pw", 2,
                               USER_ROLE_USER),
                     USERS_OK);
    bob = users_authenticate(env.users, (const uint8_t *)"bob", 3, (const uint8_t *)"pw", 2);
    memset(&socks, 0, sizeof socks);
    socks.kind = ACCESS_SESSION_SOCKS;
    socks.revoke = noop_revoke;
    users_attach(env.users, bob, &socks);
    users_add_bytes(&socks, 4, 9);

    struct mgmt_reply traffic = run(&env, "METRICS USERS");
    ck_assert_int_eq(traffic.body, MGMT_BODY_METRICS_USERS);
    ck_assert(next_line(&traffic, &env.ctx, line, sizeof line));
    ck_assert_str_eq(line, ".ada 0 0 0");
    ck_assert(next_line(&traffic, &env.ctx, line, sizeof line));
    ck_assert_str_eq(line, "ada 0 0 0");
    ck_assert(next_line(&traffic, &env.ctx, line, sizeof line));
    ck_assert_str_eq(line, "bob 4 9 1");
    ck_assert(!next_line(&traffic, &env.ctx, line, sizeof line));
    env_free(&env);
}
END_TEST

/* FR-020 */
START_TEST(settings_body_renders_the_live_value) {
    struct env env;
    env_init(&env);
    struct mgmt_reply reply = run(&env, "SETTINGS");
    ck_assert_int_eq(reply.body, MGMT_BODY_SETTINGS);
    char line[128];
    ck_assert(next_line(&reply, &env.ctx, line, sizeof line));
    ck_assert_str_eq(line, "no-auth off");
    ck_assert(next_line(&reply, &env.ctx, line, sizeof line));
    ck_assert_str_eq(line, "allow-loopback off");
    ck_assert_int_eq(settings_set(env.settings, SETTING_MAX_CLIENTS, "10", 2), SETTINGS_OK);
    ck_assert(next_line(&reply, &env.ctx, line, sizeof line));
    ck_assert_str_eq(line, "max-clients 10");
    size_t rest = 1;
    while (next_line(&reply, &env.ctx, line, sizeof line)) {
        rest++;
    }
    ck_assert_uint_eq(rest, SETTING_COUNT - 2);
    ck_assert_str_eq(line, "dissectors on");
    env_free(&env);
}
END_TEST

Suite *test_suite(void) {
    Suite *suite = suite_create("mgmt_reply");
    TCase *reply = tcase_create("reply");
    tcase_add_test(reply, metrics_body_is_one_snapshot_in_rfc_order);
    tcase_add_test(reply, user_lists_stay_sorted_when_the_store_changes_mid_walk);
    tcase_add_test(reply, settings_body_renders_the_live_value);
    suite_add_tcase(suite, reply);
    return suite;
}
