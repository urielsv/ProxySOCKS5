#include "mgmt_commands.h"

#include "common/log.h"
#include "server/access/accesslog.h"
#include "server/mgmt/mgmt_authlimit.h"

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
        snprintf(out->text, sizeof out->text, "%s", text);
    }
}

static void reply_ok(struct mgmt_reply *out, const char *text) {
    *out = (struct mgmt_reply){.code = MGMT_OK};
    if (text != NULL) {
        snprintf(out->text, sizeof out->text, "%s", text);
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
    snprintf(text, sizeof text, "welcome %.*s", (int)name.len, name.ptr);
    reply_ok(out, text);
    out->event = MGMT_EVENT_LOGIN_OK;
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
    case MGMT_CMD_METRICS:
    case MGMT_CMD_METRICS_USERS:
    case MGMT_CMD_USERS:
    case MGMT_CMD_USER_ADD:
    case MGMT_CMD_USER_DEL:
    case MGMT_CMD_USER_PASSWD:
    case MGMT_CMD_USER_ROLE:
    case MGMT_CMD_SETTINGS:
    case MGMT_CMD_GET:
    case MGMT_CMD_SET:
    case MGMT_CMD_LOG:
        break;
    }
    mgmt_reply_error(out, MGMT_E_INTERNAL, NULL);
}

bool mgmt_reply_next(struct mgmt_reply *reply, const struct mgmt_ctx *ctx, char *buf, size_t cap,
                     size_t *len) {
    (void)ctx;
    if (reply == NULL || buf == NULL || len == NULL || cap == 0 || reply->body != MGMT_BODY_HELP ||
        reply->cursor.index >= sizeof synopsis / sizeof synopsis[0]) {
        return false;
    }
    const char *line = synopsis[reply->cursor.index++];
    size_t n = strlen(line);
    if (n >= cap) {
        n = cap - 1;
    }
    memcpy(buf, line, n);
    buf[n] = '\0';
    *len = n;
    return true;
}
