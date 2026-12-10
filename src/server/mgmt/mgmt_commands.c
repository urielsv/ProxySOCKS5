#include "mgmt_commands.h"

#include "common/cli.h"
#include "common/log.h"
#include "server/access/accesslog.h"
#include "server/access/settings.h"
#include "server/mgmt/mgmt_authlimit.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

static const char *const synopsis[] = {
    "HELP",
    "QUIT",
    "METRICS",
    "METRICS USERS",
    "USERS",
    "USER ADD <username> <role> <password>",
    "USER DEL <username>",
    "USER PASSWD <username> <password>",
    "USER ROLE <username> <role>",
    "SETTINGS",
    "GET <name>",
    "SET <name> <value>",
    "LOG [<n>]",
    "CREDS [<n>]",
};

const char *mgmt_code_name(enum mgmt_code code) {
    switch (code) {
    case MGMT_OK:
        return "OK";
    case MGMT_E_AUTH:
        return "AUTH";
    case MGMT_E_STATE:
        return "STATE";
    case MGMT_E_SYNTAX:
        return "SYNTAX";
    case MGMT_E_UNKNOWN:
        return "UNKNOWN";
    case MGMT_E_INVALID:
        return "INVALID";
    case MGMT_E_NOTFOUND:
        return "NOTFOUND";
    case MGMT_E_EXISTS:
        return "EXISTS";
    case MGMT_E_DENIED:
        return "DENIED";
    case MGMT_E_LIMIT:
        return "LIMIT";
    case MGMT_E_INTERNAL:
        return "INTERNAL";
    }
    return "INTERNAL";
}

void mgmt_reply_error(struct mgmt_reply *out, enum mgmt_code code, const char *text) {
    *out = (struct mgmt_reply){.code = code};
    if (text != NULL) {
        (void)snprintf(out->text, sizeof out->text, "%s", text);
    }
}

static void reply_ok(struct mgmt_reply *out, const char *text) {
    *out = (struct mgmt_reply){.code = MGMT_OK};
    if (text != NULL) {
        (void)snprintf(out->text, sizeof out->text, "%s", text);
    }
}

static uint64_t ctx_now_ms(const struct mgmt_ctx *ctx) {
    if (ctx == NULL || ctx->now.tv_sec < 0 || ctx->now.tv_nsec < 0) {
        return 0;
    }
    return (uint64_t)ctx->now.tv_sec * 1000u + (uint64_t)ctx->now.tv_nsec / 1000000u;
}

/* The password stays in the wiped line. The warn line names only a valid username. */
static void login_fail(struct mgmt_peer *peer, struct mgmt_ctx *ctx, struct mgmt_slice name,
                       struct mgmt_reply *out) {
    peer->auth_failures++;
    if (ctx != NULL && ctx->metrics != NULL) {
        metrics_mgmt_auth_failure(ctx->metrics);
    }
    bool named = name.ptr != NULL && users_valid_name((const uint8_t *)name.ptr, name.len);
    if (ctx != NULL) {
        time_t started = time(NULL);
        if (started < 0) {
            started = 0;
        }
        struct access_record record = {
            .started = started,
            .username = named ? (const uint8_t *)name.ptr : NULL,
            .username_len = named ? name.len : 0,
            .client = (const struct sockaddr *)&peer->addr,
            .requested.kind = ACCESS_DEST_NONE,
            .outcome = ACCESS_OUTCOME_AUTH_FAIL,
        };
        accesslog_append(ctx->accesslog, &record);
    }
    if (named) {
        log_emit(LOG_LEVEL_WARN, "management authentication failed for %.*s", (int)name.len,
                 name.ptr);
    } else {
        log_emit(LOG_LEVEL_WARN, "management authentication failed");
    }

    unsigned earlier = 0;
    if (ctx != NULL && ctx->authlimit != NULL) {
        earlier = mgmt_authlimit_fail(ctx->authlimit, (const struct sockaddr *)&peer->addr,
                                      ctx_now_ms(ctx));
    }
    unsigned unit_ms = 1000;
    unsigned max_failures = 3;
    if (ctx != NULL && ctx->config != NULL) {
        unit_ms = ctx->config->auth_delay_unit_ms;
        max_failures = ctx->config->max_auth_failures;
    }
    mgmt_reply_error(out, MGMT_E_AUTH, NULL);
    out->delay_ms = earlier * unit_ms;
    out->close_after = peer->auth_failures >= max_failures;
    out->event = MGMT_EVENT_LOGIN_FAILED;
}

static void login_ok(struct mgmt_peer *peer, struct mgmt_ctx *ctx, struct mgmt_slice name,
                     struct users_entry *entry, struct mgmt_reply *out) {
    peer->authenticated = true;
    memcpy(peer->user, name.ptr, name.len);
    peer->user_len = name.len;
    peer->access.kind = ACCESS_SESSION_MGMT;
    users_attach(ctx->users, entry, &peer->access);
    char text[sizeof out->text];
    (void)snprintf(text, sizeof text, "welcome %.*s", (int)name.len, name.ptr);
    reply_ok(out, text);
    out->event = MGMT_EVENT_LOGIN_OK;
}

static bool store_ready(const struct mgmt_ctx *ctx, struct mgmt_reply *out) {
    if (ctx != NULL && ctx->users != NULL) {
        return true;
    }
    mgmt_reply_error(out, MGMT_E_INTERNAL, NULL);
    return false;
}

static void fail_users(struct mgmt_reply *out, enum users_result result) {
    enum mgmt_code code = MGMT_E_INTERNAL;
    switch (result) {
    case USERS_OK:
        code = MGMT_OK;
        break;
    case USERS_INVALID:
        code = MGMT_E_INVALID;
        break;
    case USERS_EXISTS:
        code = MGMT_E_EXISTS;
        break;
    case USERS_NOTFOUND:
        code = MGMT_E_NOTFOUND;
        break;
    case USERS_DENIED:
        code = MGMT_E_DENIED;
        break;
    case USERS_LIMIT:
        code = MGMT_E_LIMIT;
        break;
    }
    mgmt_reply_error(out, code, NULL);
}

static void command_metrics(struct mgmt_ctx *ctx, struct mgmt_reply *out) {
    struct metric_value snapshot[METRICS_COUNT] = {0};
    if (ctx != NULL && ctx->metrics != NULL) {
        metrics_snapshot(ctx->metrics, &ctx->now, snapshot);
    }
    reply_ok(out, NULL);
    out->body = MGMT_BODY_METRICS;
    memcpy(out->metrics, snapshot, sizeof snapshot);
}

static void command_get(const struct mgmt_command *cmd, struct mgmt_ctx *ctx,
                        struct mgmt_reply *out) {
    enum setting_id id;
    struct mgmt_slice name = cmd->argv[0];
    if (ctx == NULL || ctx->settings == NULL || name.ptr == NULL ||
        !settings_lookup(name.ptr, name.len, &id)) {
        mgmt_reply_error(out, MGMT_E_UNKNOWN, NULL);
        return;
    }
    char value[SETTINGS_VALUE_MAX];
    settings_render(ctx->settings, id, value);
    reply_ok(out, value);
}

static void command_set(const struct mgmt_command *cmd, struct mgmt_ctx *ctx,
                        struct mgmt_reply *out) {
    enum setting_id id;
    struct mgmt_slice name = cmd->argv[0];
    struct mgmt_slice value = cmd->argv[1];
    if (ctx == NULL || ctx->settings == NULL || name.ptr == NULL || value.ptr == NULL ||
        !settings_lookup(name.ptr, name.len, &id)) {
        mgmt_reply_error(out, MGMT_E_UNKNOWN, NULL);
        return;
    }
    if (settings_set(ctx->settings, id, value.ptr, value.len) != SETTINGS_OK) {
        mgmt_reply_error(out, MGMT_E_INVALID, NULL);
        return;
    }
    char rendered[SETTINGS_VALUE_MAX];
    settings_render(ctx->settings, id, rendered);
    char text[64];
    (void)snprintf(text, sizeof text, "%s %s", settings_name(id), rendered);
    reply_ok(out, text);
}

static void command_user_add(const struct mgmt_command *cmd, struct mgmt_ctx *ctx,
                             struct mgmt_reply *out) {
    struct mgmt_slice name = cmd->argv[0];
    struct mgmt_slice role_text = cmd->argv[1];
    struct mgmt_slice pass = cmd->argv[2];
    enum user_role role;
    if (!store_ready(ctx, out)) {
        return;
    }
    if (name.ptr == NULL || role_text.ptr == NULL || pass.ptr == NULL ||
        !users_parse_role(role_text.ptr, role_text.len, &role) ||
        !users_valid_name((const uint8_t *)name.ptr, name.len) ||
        !users_valid_password((const uint8_t *)pass.ptr, pass.len)) {
        mgmt_reply_error(out, MGMT_E_INVALID, NULL);
        return;
    }

    enum users_result result = users_add(ctx->users, (const uint8_t *)name.ptr, name.len,
                                         (const uint8_t *)pass.ptr, pass.len, role);
    if (result != USERS_OK) {
        fail_users(out, result);
        return;
    }
    reply_ok(out, NULL);
}

static void command_user_del(const struct mgmt_command *cmd, struct mgmt_peer *peer,
                             struct mgmt_ctx *ctx, struct mgmt_reply *out) {
    struct mgmt_slice name = cmd->argv[0];
    if (!store_ready(ctx, out)) {
        return;
    }
    bool keep =
        ctx->settings != NULL && settings_bool(ctx->settings, SETTING_KEEP_SESSIONS_ON_DELETE);
    size_t revoked = 0;
    enum users_result result = users_delete(ctx->users, (const uint8_t *)name.ptr, name.len,
                                            peer->user, peer->user_len, keep, &revoked);
    if (result != USERS_OK) {
        fail_users(out, result);
        return;
    }
    char text[64];
    (void)snprintf(text, sizeof text, "closed %zu sessions", revoked);
    reply_ok(out, text);
}

static void command_user_passwd(const struct mgmt_command *cmd, struct mgmt_ctx *ctx,
                                struct mgmt_reply *out) {
    struct mgmt_slice name = cmd->argv[0];
    struct mgmt_slice pass = cmd->argv[1];
    if (!store_ready(ctx, out)) {
        return;
    }
    enum users_result result = USERS_INVALID;
    if (name.ptr != NULL && pass.ptr != NULL) {
        result = users_set_password(ctx->users, (const uint8_t *)name.ptr, name.len,
                                    (const uint8_t *)pass.ptr, pass.len);
    }
    if (result != USERS_OK) {
        fail_users(out, result);
        return;
    }
    reply_ok(out, NULL);
}

static void command_user_role(const struct mgmt_command *cmd, struct mgmt_ctx *ctx,
                              struct mgmt_reply *out) {
    struct mgmt_slice name = cmd->argv[0];
    struct mgmt_slice role_text = cmd->argv[1];
    enum user_role role;
    if (!store_ready(ctx, out)) {
        return;
    }
    if (name.ptr == NULL || role_text.ptr == NULL ||
        !users_parse_role(role_text.ptr, role_text.len, &role)) {
        mgmt_reply_error(out, MGMT_E_INVALID, NULL);
        return;
    }
    enum users_result result =
        users_set_role(ctx->users, (const uint8_t *)name.ptr, name.len, role);
    if (result != USERS_OK) {
        fail_users(out, result);
        return;
    }
    reply_ok(out, NULL);
}

static void login(const struct mgmt_command *cmd, struct mgmt_peer *peer, struct mgmt_ctx *ctx,
                  struct mgmt_reply *out) {
    struct mgmt_slice name = cmd->argv[0];
    struct mgmt_slice pass = cmd->argv[1];
    struct users_entry *entry = NULL;
    if (ctx != NULL && ctx->users != NULL && name.ptr != NULL && pass.ptr != NULL &&
        users_valid_name((const uint8_t *)name.ptr, name.len) &&
        users_valid_password((const uint8_t *)pass.ptr, pass.len)) {
        entry = users_authenticate(ctx->users, (const uint8_t *)name.ptr, name.len,
                                   (const uint8_t *)pass.ptr, pass.len);
    }
    if (entry != NULL && users_entry_role(entry) == USER_ROLE_ADMIN) {
        login_ok(peer, ctx, name, entry, out);
        return;
    }
    login_fail(peer, ctx, name, out);
}

static void log_reply(const struct mgmt_command *cmd, const struct mgmt_ctx *ctx,
                      struct mgmt_reply *out) {
    unsigned long count = 20;
    if (cmd->argc != 0) {
        struct mgmt_slice arg = cmd->argv[0];
        char decimal[S5MP_LINE_MAX];
        if (arg.len >= sizeof(decimal)) {
            mgmt_reply_error(out, MGMT_E_INVALID, NULL);
            return;
        }
        memcpy(decimal, arg.ptr, arg.len);
        decimal[arg.len] = '\0';
        if (cli_parse_uint(decimal, 1, S5MP_BODY_LINES_MAX, &count) != CLI_OK) {
            mgmt_reply_error(out, MGMT_E_INVALID, NULL);
            return;
        }
    }
    if (ctx == NULL || ctx->accesslog == NULL) {
        mgmt_reply_error(out, MGMT_E_INTERNAL, NULL);
        return;
    }
    reply_ok(out, NULL);
    out->body = MGMT_BODY_LOG;
    out->cursor.log.end = accesslog_end(ctx->accesslog);
    out->cursor.log.next = accesslog_first(ctx->accesslog, (size_t)count);
    (void)snprintf(out->text, sizeof(out->text), "%" PRIu64 " records",
                   out->cursor.log.end - out->cursor.log.next);
}

void mgmt_execute(const struct mgmt_command *cmd, struct mgmt_peer *peer, struct mgmt_ctx *ctx,
                  struct mgmt_reply *out) {
    if (out == NULL) {
        return;
    }
    *out = (struct mgmt_reply){0};
    if (cmd == NULL || peer == NULL) {
        return;
    }
    /* State, then arity, then the command. Unknown lines never reach this function. */
    if (cmd->kind == MGMT_CMD_LOGIN && peer->authenticated) {
        mgmt_reply_error(out, MGMT_E_STATE, "already authenticated");
        return;
    }
    if (!mgmt_command_allowed_before_login(cmd->kind) && !peer->authenticated) {
        mgmt_reply_error(out, MGMT_E_STATE, "authentication required");
        return;
    }
    if (!cmd->arity_ok) {
        mgmt_reply_error(out, MGMT_E_SYNTAX, "wrong number of arguments");
        return;
    }
    switch (cmd->kind) {
    case MGMT_CMD_HELP:
        reply_ok(out, NULL);
        out->body = MGMT_BODY_HELP;
        return;
    case MGMT_CMD_QUIT:
        reply_ok(out, "bye");
        out->close_after = true;
        return;
    case MGMT_CMD_CREDS:
        /* D1 has no credential log. */
        mgmt_reply_error(out, MGMT_E_UNKNOWN, NULL);
        return;
    case MGMT_CMD_LOGIN:
        login(cmd, peer, ctx, out);
        return;
    case MGMT_CMD_LOG:
        log_reply(cmd, ctx, out);
        return;
    case MGMT_CMD_METRICS:
    case MGMT_CMD_METRICS_USERS:
        command_metrics(ctx, out);
        if (cmd->kind == MGMT_CMD_METRICS_USERS) {
            out->body = MGMT_BODY_METRICS_USERS;
        }
        return;
    case MGMT_CMD_USERS:
        reply_ok(out, NULL);
        out->body = MGMT_BODY_USERS;
        return;
    case MGMT_CMD_USER_ADD:
        command_user_add(cmd, ctx, out);
        return;
    case MGMT_CMD_USER_DEL:
        command_user_del(cmd, peer, ctx, out);
        return;
    case MGMT_CMD_USER_PASSWD:
        command_user_passwd(cmd, ctx, out);
        return;
    case MGMT_CMD_USER_ROLE:
        command_user_role(cmd, ctx, out);
        return;
    case MGMT_CMD_SETTINGS:
        reply_ok(out, NULL);
        out->body = MGMT_BODY_SETTINGS;
        return;
    case MGMT_CMD_GET:
        command_get(cmd, ctx, out);
        return;
    case MGMT_CMD_SET:
        command_set(cmd, ctx, out);
        return;
    }
    mgmt_reply_error(out, MGMT_E_INTERNAL, NULL);
}

static bool finish_line(size_t cap, size_t *len, int wrote) {
    if (wrote < 0 || (size_t)wrote >= cap) {
        return false;
    }
    *len = (size_t)wrote;
    return true;
}

static bool next_help(struct mgmt_reply *reply, char *buf, size_t cap, size_t *len) {
    if (reply->cursor.index >= sizeof synopsis / sizeof synopsis[0]) {
        return false;
    }
    const char *line = synopsis[reply->cursor.index++];
    return finish_line(cap, len, snprintf(buf, cap, "%s", line));
}

static bool next_settings(struct mgmt_reply *reply, const struct mgmt_ctx *ctx, char *buf,
                          size_t cap, size_t *len) {
    if (ctx == NULL || ctx->settings == NULL || reply->cursor.index >= SETTING_COUNT) {
        return false;
    }
    enum setting_id id = (enum setting_id)reply->cursor.index++;
    char value[SETTINGS_VALUE_MAX];
    size_t vlen = settings_render(ctx->settings, id, value);
    return finish_line(cap, len,
                       snprintf(buf, cap, "%s %.*s", settings_name(id), (int)vlen, value));
}

static bool next_metrics(struct mgmt_reply *reply, char *buf, size_t cap, size_t *len) {
    if (reply->cursor.index >= METRICS_COUNT) {
        return false;
    }
    const struct metric_value *metric = &reply->metrics[reply->cursor.index++];
    const char *name = metric->name != NULL ? metric->name : "-";
    return finish_line(cap, len, snprintf(buf, cap, "%s %" PRIu64, name, metric->value));
}

static bool next_users(struct mgmt_reply *reply, const struct mgmt_ctx *ctx, char *buf, size_t cap,
                       size_t *len) {
    if (ctx == NULL || ctx->users == NULL) {
        return false;
    }
    struct users_info info;
    if (!users_next(ctx->users, reply->cursor.users.after, reply->cursor.users.after_len, &info)) {
        return false;
    }
    int wrote;
    if (reply->body == MGMT_BODY_USERS) {
        const char *role = users_role_name(info.role);
        wrote = snprintf(buf, cap, "%.*s %s %" PRIu32, (int)info.name_len, (const char *)info.name,
                         role != NULL ? role : "-", info.open_sessions);
    } else {
        wrote =
            snprintf(buf, cap, "%.*s %" PRIu64 " %" PRIu64 " %" PRIu64, (int)info.name_len,
                     (const char *)info.name, info.bytes_up, info.bytes_down, info.sessions_total);
    }
    if (!finish_line(cap, len, wrote)) {
        return false;
    }
    memcpy(reply->cursor.users.after, info.name, info.name_len);
    reply->cursor.users.after_len = info.name_len;
    return true;
}

static bool log_next(struct mgmt_reply *reply, const struct accesslog *log, char *buf, size_t cap,
                     size_t *len) {
    uint64_t first = accesslog_first(log, SIZE_MAX);
    if (reply->cursor.log.next < first) {
        reply->cursor.log.next = first;
    }
    if (reply->cursor.log.next >= reply->cursor.log.end) {
        return false;
    }

    const char *line;
    size_t n;
    if (!accesslog_get(log, reply->cursor.log.next, &line, &n)) {
        return false;
    }
    /* The ring stores LF, while the reply writer adds CRLF. */
    if (n > 0 && line[n - 1] == '\n') {
        --n;
    }
    if (n >= cap) {
        return false;
    }
    memcpy(buf, line, n);
    buf[n] = '\0';
    *len = n;
    ++reply->cursor.log.next;
    return true;
}

bool mgmt_reply_next(struct mgmt_reply *reply, const struct mgmt_ctx *ctx, char *buf, size_t cap,
                     size_t *len) {
    if (reply == NULL || buf == NULL || len == NULL || cap == 0) {
        return false;
    }
    switch (reply->body) {
    case MGMT_BODY_HELP:
        return next_help(reply, buf, cap, len);
    case MGMT_BODY_SETTINGS:
        return next_settings(reply, ctx, buf, cap, len);
    case MGMT_BODY_METRICS:
        return next_metrics(reply, buf, cap, len);
    case MGMT_BODY_METRICS_USERS:
    case MGMT_BODY_USERS:
        return next_users(reply, ctx, buf, cap, len);
    case MGMT_BODY_LOG:
        return ctx != NULL && ctx->accesslog != NULL &&
               log_next(reply, ctx->accesslog, buf, cap, len);
    case MGMT_BODY_NONE:
        return false;
    }
    return false;
}
