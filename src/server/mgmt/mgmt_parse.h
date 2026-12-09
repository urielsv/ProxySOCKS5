#ifndef PROXYSOCKS5_MGMT_PARSE_H
#define PROXYSOCKS5_MGMT_PARSE_H

#include <stdbool.h>
#include <stddef.h>

enum mgmt_cmd_kind {
    MGMT_CMD_LOGIN,
    MGMT_CMD_HELP,
    MGMT_CMD_QUIT,
    MGMT_CMD_METRICS,
    MGMT_CMD_METRICS_USERS,
    MGMT_CMD_USERS,
    MGMT_CMD_USER_ADD,
    MGMT_CMD_USER_DEL,
    MGMT_CMD_USER_PASSWD,
    MGMT_CMD_USER_ROLE,
    MGMT_CMD_SETTINGS,
    MGMT_CMD_GET,
    MGMT_CMD_SET,
    MGMT_CMD_LOG,
    MGMT_CMD_CREDS,
};

struct mgmt_slice {
    const char *ptr;
    size_t len;
};

struct mgmt_command {
    enum mgmt_cmd_kind kind;
    bool arity_ok;
    size_t argc;               /* Total arguments, possibly larger than argv. */
    struct mgmt_slice argv[3]; /* First three arguments, borrowed from the input line. */
};

enum mgmt_parse_result { MGMT_PARSE_OK, MGMT_PARSE_UNKNOWN, MGMT_PARSE_SYNTAX };

/* Recognized commands report arity separately so the session can check state first. */
enum mgmt_parse_result mgmt_parse(const char *line, size_t len, struct mgmt_command *out);
bool mgmt_command_allowed_before_login(enum mgmt_cmd_kind kind);

#endif
