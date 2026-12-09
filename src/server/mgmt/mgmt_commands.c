#include "mgmt_commands.h"

#include <stdio.h>
#include <string.h>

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

void mgmt_execute(const struct mgmt_command *cmd, struct mgmt_peer *peer, struct mgmt_ctx *ctx,
                  struct mgmt_reply *out) {
    (void)ctx;
    if (out == NULL) {
        return;
    }
    *out = (struct mgmt_reply){0};
    if (cmd == NULL || peer == NULL) {
        return;
    }
    /* State, then arity, then the command. Unknown lines never reach this function. */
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
