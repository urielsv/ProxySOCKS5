#include "mgmt_parse.h"

#include <string.h>

#include "common/s5mp.h"
#include "common/util.h"

struct grammar {
    const char *keyword;
    const char *subkeyword;
    size_t min_args, max_args;
    bool rest;
    bool before_login;
};

static const struct grammar commands[] = {
    [MGMT_CMD_LOGIN] = {"LOGIN", NULL, 2, 2, true, true},
    [MGMT_CMD_HELP] = {"HELP", NULL, 0, 0, false, true},
    [MGMT_CMD_QUIT] = {"QUIT", NULL, 0, 0, false, true},
    [MGMT_CMD_METRICS] = {"METRICS", NULL, 0, 0, false, false},
    [MGMT_CMD_METRICS_USERS] = {"METRICS", "USERS", 0, 0, false, false},
    [MGMT_CMD_USERS] = {"USERS", NULL, 0, 0, false, false},
    [MGMT_CMD_USER_ADD] = {"USER", "ADD", 3, 3, true, false},
    [MGMT_CMD_USER_DEL] = {"USER", "DEL", 1, 1, false, false},
    [MGMT_CMD_USER_PASSWD] = {"USER", "PASSWD", 2, 2, true, false},
    [MGMT_CMD_USER_ROLE] = {"USER", "ROLE", 2, 2, false, false},
    [MGMT_CMD_SETTINGS] = {"SETTINGS", NULL, 0, 0, false, false},
    [MGMT_CMD_GET] = {"GET", NULL, 1, 1, false, false},
    [MGMT_CMD_SET] = {"SET", NULL, 2, 2, false, false},
    [MGMT_CMD_LOG] = {"LOG", NULL, 0, 1, false, false},
    [MGMT_CMD_CREDS] = {"CREDS", NULL, 0, 1, false, false},
};

static struct mgmt_slice next_token(struct mgmt_slice *tail) {
    while (tail->len > 0 && tail->ptr[0] == ' ') {
        tail->ptr++;
        tail->len--;
    }
    struct mgmt_slice token = {.ptr = tail->ptr};
    while (token.len < tail->len && token.ptr[token.len] != ' ') {
        token.len++;
    }
    tail->ptr += token.len;
    tail->len -= token.len;
    return token;
}

static bool keyword_matches(struct mgmt_slice token, const char *keyword) {
    if (token.len != strlen(keyword)) {
        return false;
    }
    for (size_t i = 0; i < token.len; i++) {
        unsigned char byte = (unsigned char)token.ptr[i];
        if (byte >= 'a' && byte <= 'z') {
            byte -= 'a' - 'A';
        }
        if (byte != (unsigned char)keyword[i]) {
            return false;
        }
    }
    return true;
}

static enum mgmt_parse_result find_command(struct mgmt_slice *tail, enum mgmt_cmd_kind *kind) {
    struct mgmt_slice keyword = next_token(tail);
    if (keyword.len == 0) {
        return MGMT_PARSE_SYNTAX;
    }

    struct mgmt_slice after_sub = *tail;
    struct mgmt_slice subkeyword = next_token(&after_sub);
    size_t plain = ARRAY_LEN(commands);
    bool has_subcommands = false;
    for (size_t i = 0; i < ARRAY_LEN(commands); i++) {
        const struct grammar *rule = &commands[i];
        if (!keyword_matches(keyword, rule->keyword)) {
            continue;
        }
        if (rule->subkeyword == NULL) {
            plain = i;
        } else if (keyword_matches(subkeyword, rule->subkeyword)) {
            *kind = (enum mgmt_cmd_kind)i;
            *tail = after_sub;
            return MGMT_PARSE_OK;
        } else {
            has_subcommands = true;
        }
    }
    if (plain != ARRAY_LEN(commands)) {
        *kind = (enum mgmt_cmd_kind)plain;
        return MGMT_PARSE_OK;
    }
    return has_subcommands && subkeyword.len == 0 ? MGMT_PARSE_SYNTAX : MGMT_PARSE_UNKNOWN;
}

enum mgmt_parse_result mgmt_parse(const char *line, size_t len, struct mgmt_command *out) {
    if (len == 0 || len >= S5MP_LINE_MAX || memchr(line, '\0', len) != NULL ||
        memchr(line, '\r', len) != NULL || memchr(line, '\n', len) != NULL) {
        return MGMT_PARSE_SYNTAX;
    }

    struct mgmt_slice tail = {.ptr = line, .len = len};
    enum mgmt_cmd_kind kind;
    enum mgmt_parse_result result = find_command(&tail, &kind);
    if (result != MGMT_PARSE_OK) {
        return result;
    }

    const struct grammar *rule = &commands[kind];
    struct mgmt_command parsed = {.kind = kind};
    while (tail.len != 0) {
        if (rule->rest && parsed.argc == rule->max_args - 1) {
            /* next_token leaves the first separating space in tail. */
            parsed.argv[parsed.argc++] = (struct mgmt_slice){tail.ptr + 1, tail.len - 1};
            break;
        }
        struct mgmt_slice arg = next_token(&tail);
        if (arg.len != 0) {
            if (parsed.argc < ARRAY_LEN(parsed.argv)) {
                parsed.argv[parsed.argc] = arg;
            }
            parsed.argc++;
        }
    }
    parsed.arity_ok = parsed.argc >= rule->min_args && parsed.argc <= rule->max_args;
    *out = parsed;
    return MGMT_PARSE_OK;
}

bool mgmt_command_allowed_before_login(enum mgmt_cmd_kind kind) {
    return (unsigned)kind < ARRAY_LEN(commands) && commands[kind].before_login;
}
