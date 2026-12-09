#include "server/access/accesslog.h"
#include "server/access/metrics.h"
#include "server/access/secret.h"
#include "server/access/settings.h"
#include "server/access/users.h"
#include "server/mgmt/mgmt_authlimit.h"
#include "server/mgmt/mgmt_commands.h"
#include "server/mgmt/mgmt_parse.h"
#include "server/mgmt/mgmt_session.h"
#include "support/test_main.h"

#include "common/log.h"

#include <arpa/inet.h>
#include <fcntl.h>
#include <string.h>
#include <unistd.h>

static struct mgmt_reply execute(const char *line, bool authenticated) {
    struct mgmt_command cmd;
    struct mgmt_peer peer = {.authenticated = authenticated};
    struct mgmt_reply reply;
    ck_assert_int_eq(mgmt_parse(line, strlen(line), &cmd), MGMT_PARSE_OK);
    mgmt_execute(&cmd, &peer, NULL, &reply);
    return reply;
}

struct env {
    struct secret secret;
    struct users *users;
    struct metrics *metrics;
    struct accesslog *log;
    struct settings *settings;
    struct mgmt_authlimit limit;
    struct mgmt_config cfg;
    struct mgmt_peer peer;
    struct mgmt_ctx ctx;
};

static void env_init(struct env *env) {
    const struct timespec origin = {0};
    memset(env, 0, sizeof(*env));
    env->users = users_new(8, &env->secret);
    env->metrics = metrics_new(&origin);
    env->log = accesslog_new(8, NULL);
    env->settings = settings_new();
    ck_assert_ptr_nonnull(env->users);
    ck_assert_ptr_nonnull(env->metrics);
    ck_assert_ptr_nonnull(env->log);
    ck_assert_ptr_nonnull(env->settings);
    mgmt_authlimit_init(&env->limit);
    mgmt_config_defaults(&env->cfg);
    env->ctx.users = env->users;
    env->ctx.metrics = env->metrics;
    env->ctx.accesslog = env->log;
    env->ctx.settings = env->settings;
    env->ctx.authlimit = &env->limit;
    env->ctx.config = &env->cfg;
    struct sockaddr_in *addr = (struct sockaddr_in *)&env->peer.addr;
    addr->sin_family = AF_INET;
    addr->sin_addr.s_addr = htonl(0x7f000001);
    ck_assert_int_eq(users_add(env->users, (const uint8_t *)"root", 4, (const uint8_t *)"s3cret", 6,
                               USER_ROLE_ADMIN),
                     USERS_OK);
    ck_assert_int_eq(users_add(env->users, (const uint8_t *)"bob", 3, (const uint8_t *)"bob-pass",
                               8, USER_ROLE_USER),
                     USERS_OK);
}

static void env_free(struct env *env) {
    accesslog_free(env->log);
    settings_free(env->settings);
    users_free(env->users);
    metrics_free(env->metrics);
    secret_destroy(&env->secret);
}

static uint64_t metric(struct metrics *m, const char *name) {
    struct metric_value snapshot[METRICS_COUNT];
    const struct timespec now = {0};
    ck_assert_uint_eq(metrics_snapshot(m, &now, snapshot), METRICS_COUNT);
    for (size_t i = 0; i < METRICS_COUNT; i++) {
        if (strcmp(snapshot[i].name, name) == 0) {
            return snapshot[i].value;
        }
    }
    ck_abort_msg("missing %s", name);
    return 0;
}

static void authenticate(struct env *env, const char *name) {
    env->peer.authenticated = true;
    env->peer.user_len = strlen(name);
    memcpy(env->peer.user, name, env->peer.user_len);
}

static struct mgmt_reply run(struct env *env, const char *line) {
    struct mgmt_command cmd;
    struct mgmt_reply reply;
    ck_assert_int_eq(mgmt_parse(line, strlen(line), &cmd), MGMT_PARSE_OK);
    mgmt_execute(&cmd, &env->peer, &env->ctx, &reply);
    return reply;
}

static const char *record_line(struct accesslog *log, uint64_t seq) {
    const char *line = NULL;
    size_t len = 0;
    ck_assert(accesslog_get(log, seq, &line, &len));
    return line;
}

/* FR-052 */
START_TEST(unauthenticated_commands_other_than_help_and_quit_are_rejected) {
    struct mgmt_reply reply = execute("METRICS", false);
    ck_assert_int_eq(reply.code, MGMT_E_STATE);
    ck_assert_str_eq(mgmt_code_name(reply.code), "STATE");

    reply = execute("HELP extra", false);
    ck_assert_int_eq(reply.code, MGMT_E_SYNTAX);

    reply = execute("QUIT", false);
    ck_assert_int_eq(reply.code, MGMT_OK);
    ck_assert_str_eq(reply.text, "bye");
    ck_assert(reply.close_after);
}
END_TEST

/* FR-053, BR-011 */
START_TEST(help_lists_every_section_4_command_and_creds_is_unknown) {
    struct mgmt_reply reply = execute("HELP", false);
    ck_assert_int_eq(reply.code, MGMT_OK);
    ck_assert_int_eq(reply.body, MGMT_BODY_HELP);
    char line[64];
    size_t len = 0;
    size_t count = 0;
    bool saw_creds = false;
    while (mgmt_reply_next(&reply, NULL, line, sizeof line, &len)) {
        count++;
        if (len >= 5 && memcmp(line, "CREDS", 5) == 0) {
            saw_creds = true;
        }
        ck_assert_uint_eq(len, strlen(line));
    }
    ck_assert_uint_eq(count, 14);
    ck_assert(saw_creds);

    reply = execute("CREDS", true);
    ck_assert_int_eq(reply.code, MGMT_E_UNKNOWN);
    reply = execute("CREDS", false);
    ck_assert_int_eq(reply.code, MGMT_E_STATE);
}
END_TEST

/* FR-052, NFR-011, NFR-014 */
START_TEST(every_login_failure_has_the_same_auth_reply) {
    struct env env;
    env_init(&env);
    const char *lines[] = {
        "LOGIN a:b s3cret",
        "LOGIN root ",
        "LOGIN root s3cret-nope",
        "LOGIN ghost s3cret",
        "LOGIN bob bob-pass",
    };
    for (size_t i = 0; i < sizeof lines / sizeof lines[0]; i++) {
        struct mgmt_reply reply = run(&env, lines[i]);
        ck_assert_int_eq(reply.code, MGMT_E_AUTH);
        ck_assert_str_eq(reply.text, "");
        ck_assert_ptr_eq(strstr(reply.text, "s3cret"), NULL);
        ck_assert(!env.peer.authenticated);
        ck_assert_ptr_eq(env.peer.access.user, NULL);
    }

    char long_line[11 + 256 + 1];
    memcpy(long_line, "LOGIN root ", 11);
    memset(long_line + 11, 'P', 256);
    long_line[11 + 256] = '\0';
    struct mgmt_reply reply = run(&env, long_line);
    ck_assert_int_eq(reply.code, MGMT_E_AUTH);
    ck_assert_str_eq(reply.text, "");
    ck_assert_ptr_eq(strstr(reply.text, "PPP"), NULL);
    ck_assert_uint_eq(env.peer.auth_failures, 6);
    ck_assert_uint_eq(metric(env.metrics, "mgmt_auth_failures"), 6);
    env_free(&env);
}
END_TEST

/* NFR-014 */
START_TEST(failures_delay_and_the_third_closes) {
    struct env env;
    env_init(&env);
    struct mgmt_reply first = run(&env, "LOGIN root nope");
    ck_assert_uint_eq(first.delay_ms, 0);
    ck_assert(!first.close_after);
    ck_assert_int_eq(first.event, MGMT_EVENT_LOGIN_FAILED);

    struct mgmt_reply second = run(&env, "LOGIN root nope");
    ck_assert_uint_eq(second.delay_ms, env.cfg.auth_delay_unit_ms);
    ck_assert(!second.close_after);

    struct mgmt_reply third = run(&env, "LOGIN root nope");
    ck_assert_uint_eq(third.delay_ms, 2 * env.cfg.auth_delay_unit_ms);
    ck_assert(third.close_after);
    ck_assert_uint_eq(env.peer.auth_failures, 3);
    env_free(&env);
}
END_TEST

/* FR-052, NFR-011 */
START_TEST(an_admin_is_welcomed_and_the_password_stays_out_of_the_reply) {
    struct env env;
    env_init(&env);
    ck_assert_int_eq(users_add(env.users, (const uint8_t *)"ada", 3,
                               (const uint8_t *)"hello world", 11, USER_ROLE_ADMIN),
                     USERS_OK);
    struct mgmt_reply reply = run(&env, "LOGIN ada hello world");
    ck_assert_int_eq(reply.code, MGMT_OK);
    ck_assert_str_eq(reply.text, "welcome ada");
    ck_assert_ptr_eq(strstr(reply.text, "hello"), NULL);
    ck_assert(env.peer.authenticated);
    ck_assert_uint_eq(env.peer.user_len, 3);
    ck_assert_mem_eq(env.peer.user, "ada", 3);
    ck_assert_ptr_nonnull(env.peer.access.user);
    ck_assert_int_eq(reply.event, MGMT_EVENT_LOGIN_OK);
    ck_assert_uint_eq(reply.delay_ms, 0);
    ck_assert(!reply.close_after);
    ck_assert_uint_eq(env.peer.auth_failures, 0);
    env_free(&env);
}
END_TEST

/* FR-052 */
START_TEST(login_in_the_wrong_state_or_with_too_few_arguments_does_not_count) {
    struct env env;
    env_init(&env);
    struct mgmt_reply reply = run(&env, "LOGIN root");
    ck_assert_int_eq(reply.code, MGMT_E_SYNTAX);
    ck_assert_uint_eq(env.peer.auth_failures, 0);
    ck_assert_uint_eq(metric(env.metrics, "mgmt_auth_failures"), 0);
    ck_assert_uint_eq(accesslog_end(env.log), 0);

    reply = run(&env, "LOGIN root s3cret");
    ck_assert_int_eq(reply.code, MGMT_OK);

    reply = run(&env, "LOGIN");
    ck_assert_int_eq(reply.code, MGMT_E_STATE);
    ck_assert_str_eq(reply.text, "already authenticated");
    ck_assert_uint_eq(env.peer.auth_failures, 0);
    ck_assert(env.peer.authenticated);
    env_free(&env);
}
END_TEST

/* FR-042, NFR-011, NFR-014 */
START_TEST(a_failed_login_records_the_username_and_never_the_password) {
    struct env env;
    env_init(&env);
    int fds[2];
    ck_assert_int_eq(pipe(fds), 0);
    ck_assert_int_eq(fcntl(fds[0], F_SETFL, O_NONBLOCK), 0);
    log_init("mgmt", fds[1]);

    struct mgmt_reply reply = run(&env, "LOGIN root nope");
    ck_assert_int_eq(reply.code, MGMT_E_AUTH);
    const char *valid = record_line(env.log, 0);
    ck_assert_ptr_nonnull(strstr(valid, "auth-fail"));
    ck_assert_ptr_nonnull(strstr(valid, " root "));
    ck_assert_ptr_eq(strstr(valid, "nope"), NULL);

    reply = run(&env, "LOGIN a:b nope");
    ck_assert_int_eq(reply.code, MGMT_E_AUTH);
    const char *invalid = record_line(env.log, 1);
    ck_assert_ptr_nonnull(strstr(invalid, "auth-fail"));
    ck_assert_ptr_nonnull(strstr(invalid, " - "));
    ck_assert_ptr_eq(strstr(invalid, "a:b"), NULL);
    ck_assert_ptr_eq(strstr(invalid, "nope"), NULL);

    char logged[1024] = {0};
    ssize_t n = read(fds[0], logged, sizeof logged - 1);
    ck_assert_int_gt(n, 0);
    ck_assert_ptr_nonnull(strstr(logged, "management authentication failed for root"));
    ck_assert_ptr_nonnull(strstr(logged, "management authentication failed"));
    ck_assert_ptr_eq(strstr(logged, "nope"), NULL);
    ck_assert_ptr_eq(strstr(logged, "a:b"), NULL);

    log_init("socks5", STDERR_FILENO);
    ck_assert_int_eq(close(fds[0]), 0);
    ck_assert_int_eq(close(fds[1]), 0);
    env_free(&env);
}
END_TEST

static unsigned revoke_count;

static void count_revoke(struct access_session *session) {
    (void)session;
    revoke_count++;
}

/* FR-020, FR-021, FR-034, NFR-013 */
START_TEST(get_and_set_read_and_change_settings) {
    struct env env;
    env_init(&env);
    authenticate(&env, "root");

    struct mgmt_reply reply = run(&env, "GET nope");
    ck_assert_int_eq(reply.code, MGMT_E_UNKNOWN);
    reply = run(&env, "GET NO-AUTH");
    ck_assert_int_eq(reply.code, MGMT_OK);
    ck_assert_str_eq(reply.text, "off");

    reply = run(&env, "SET max-clients 0");
    ck_assert_int_eq(reply.code, MGMT_E_INVALID);
    reply = run(&env, "GET max-clients");
    ck_assert_str_eq(reply.text, "1000");

    reply = run(&env, "SET No-Auth on");
    ck_assert_int_eq(reply.code, MGMT_OK);
    ck_assert_str_eq(reply.text, "no-auth on");
    reply = run(&env, "SET log-level debug");
    ck_assert_str_eq(reply.text, "log-level debug");
    reply = run(&env, "SET log-level info");
    ck_assert_int_eq(reply.code, MGMT_OK);

    int fds[2];
    ck_assert_int_eq(pipe(fds), 0);
    ck_assert_int_eq(fcntl(fds[0], F_SETFL, O_NONBLOCK), 0);
    log_init("mgmt", fds[1]);
    settings_set_socks_nonloopback(env.settings, true);
    reply = run(&env, "SET no-auth off");
    ck_assert_int_eq(reply.code, MGMT_OK);
    reply = run(&env, "SET no-auth on");
    ck_assert_str_eq(reply.text, "no-auth on");
    char logged[512] = {0};
    ssize_t n = read(fds[0], logged, sizeof logged - 1);
    ck_assert_int_gt(n, 0);
    ck_assert_ptr_nonnull(strstr(logged, "no-auth is enabled on a non-loopback SOCKS listener"));
    log_init("socks5", STDERR_FILENO);
    ck_assert_int_eq(close(fds[0]), 0);
    ck_assert_int_eq(close(fds[1]), 0);
    env_free(&env);
}
END_TEST

/* FR-030, FR-032, FR-033, NFR-011 */
START_TEST(user_commands_add_change_and_protect_the_last_admin) {
    struct env env;
    env_init(&env);
    authenticate(&env, "root");

    struct mgmt_reply reply = run(&env, "USER ADD ada wizard secret");
    ck_assert_int_eq(reply.code, MGMT_E_INVALID);
    reply = run(&env, "USER ADD a:b user secret");
    ck_assert_int_eq(reply.code, MGMT_E_INVALID);
    reply = run(&env, "USER ADD ada user ");
    ck_assert_int_eq(reply.code, MGMT_E_INVALID);
    reply = run(&env, "USER ADD ada user");
    ck_assert_int_eq(reply.code, MGMT_E_SYNTAX);

    reply = run(&env, "USER ADD ada user hello world");
    ck_assert_int_eq(reply.code, MGMT_OK);
    ck_assert_str_eq(reply.text, "");
    ck_assert_ptr_eq(strstr(reply.text, "hello"), NULL);
    reply = run(&env, "USER ADD ada user other");
    ck_assert_int_eq(reply.code, MGMT_E_EXISTS);

    reply = run(&env, "USER PASSWD ada fresh secret");
    ck_assert_int_eq(reply.code, MGMT_OK);
    ck_assert_ptr_eq(strstr(reply.text, "fresh"), NULL);
    ck_assert_ptr_nonnull(users_authenticate(env.users, (const uint8_t *)"ada", 3,
                                             (const uint8_t *)"fresh secret", 12));
    reply = run(&env, "USER PASSWD missing x");
    ck_assert_int_eq(reply.code, MGMT_E_NOTFOUND);

    reply = run(&env, "USER ROLE root user");
    ck_assert_int_eq(reply.code, MGMT_E_DENIED);
    reply = run(&env, "USER DEL root");
    ck_assert_int_eq(reply.code, MGMT_E_DENIED);
    reply = run(&env, "USER DEL missing");
    ck_assert_int_eq(reply.code, MGMT_E_NOTFOUND);

    reply = run(&env, "USER ADD boss admin boss-pass");
    ck_assert_int_eq(reply.code, MGMT_OK);
    reply = run(&env, "USER ROLE root user");
    ck_assert_int_eq(reply.code, MGMT_OK);
    reply = run(&env, "USER ROLE nobody admin");
    ck_assert_int_eq(reply.code, MGMT_E_NOTFOUND);
    reply = run(&env, "USER DEL root");
    ck_assert_int_eq(reply.code, MGMT_E_DENIED);

    struct secret secret = {0};
    struct users *full = users_new(1, &secret);
    ck_assert_ptr_nonnull(full);
    ck_assert_int_eq(users_add(full, (const uint8_t *)"only", 4, (const uint8_t *)"pass", 4,
                               USER_ROLE_USER),
                     USERS_OK);
    env.ctx.users = full;
    reply = run(&env, "USER ADD extra user pass");
    ck_assert_int_eq(reply.code, MGMT_E_LIMIT);
    env.ctx.users = env.users;
    users_free(full);
    secret_destroy(&secret);
    env_free(&env);
}
END_TEST

/* FR-032, FR-033 */
START_TEST(user_del_reports_how_many_sessions_were_revoked) {
    struct env env;
    env_init(&env);
    authenticate(&env, "root");
    struct users_entry *bob =
        users_authenticate(env.users, (const uint8_t *)"bob", 3, (const uint8_t *)"bob-pass", 8);
    ck_assert_ptr_nonnull(bob);

    revoke_count = 0;
    struct access_session socks = {.kind = ACCESS_SESSION_SOCKS, .revoke = count_revoke};
    struct access_session mgmt = {.kind = ACCESS_SESSION_MGMT, .revoke = count_revoke};
    users_attach(env.users, bob, &socks);
    users_attach(env.users, bob, &mgmt);
    struct mgmt_reply reply = run(&env, "SET keep-sessions-on-delete on");
    ck_assert_int_eq(reply.code, MGMT_OK);
    reply = run(&env, "USER DEL bob");
    ck_assert_int_eq(reply.code, MGMT_OK);
    ck_assert_str_eq(reply.text, "closed 1 sessions");
    ck_assert_uint_eq(revoke_count, 1);

    ck_assert_int_eq(users_add(env.users, (const uint8_t *)"bob", 3, (const uint8_t *)"bob-pass", 8,
                               USER_ROLE_USER),
                     USERS_OK);
    bob = users_authenticate(env.users, (const uint8_t *)"bob", 3, (const uint8_t *)"bob-pass", 8);
    memset(&socks, 0, sizeof socks);
    socks.kind = ACCESS_SESSION_SOCKS;
    socks.revoke = count_revoke;
    users_attach(env.users, bob, &socks);
    reply = run(&env, "SET keep-sessions-on-delete off");
    reply = run(&env, "USER DEL bob");
    ck_assert_str_eq(reply.text, "closed 1 sessions");
    ck_assert_uint_eq(revoke_count, 2);
    env_free(&env);
}
END_TEST

Suite *test_suite(void) {
    Suite *suite = suite_create("mgmt_commands");
    TCase *commands = tcase_create("commands");
    tcase_add_test(commands, unauthenticated_commands_other_than_help_and_quit_are_rejected);
    tcase_add_test(commands, help_lists_every_section_4_command_and_creds_is_unknown);
    tcase_add_test(commands, every_login_failure_has_the_same_auth_reply);
    tcase_add_test(commands, failures_delay_and_the_third_closes);
    tcase_add_test(commands, an_admin_is_welcomed_and_the_password_stays_out_of_the_reply);
    tcase_add_test(commands, login_in_the_wrong_state_or_with_too_few_arguments_does_not_count);
    tcase_add_test(commands, a_failed_login_records_the_username_and_never_the_password);
    tcase_add_test(commands, get_and_set_read_and_change_settings);
    tcase_add_test(commands, user_commands_add_change_and_protect_the_last_admin);
    tcase_add_test(commands, user_del_reports_how_many_sessions_were_revoked);
    suite_add_tcase(suite, commands);
    return suite;
}
