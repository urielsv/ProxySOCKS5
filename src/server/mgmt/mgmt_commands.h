#ifndef PROXYSOCKS5_MGMT_COMMANDS_H
#define PROXYSOCKS5_MGMT_COMMANDS_H

#include "common/s5mp.h"
#include "server/access/metrics.h"
#include "server/access/users.h"
#include "server/mgmt/mgmt_parse.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/socket.h>
#include <time.h>

enum mgmt_code {
    MGMT_OK,
    MGMT_E_AUTH,
    MGMT_E_STATE,
    MGMT_E_SYNTAX,
    MGMT_E_UNKNOWN,
    MGMT_E_INVALID,
    MGMT_E_NOTFOUND,
    MGMT_E_EXISTS,
    MGMT_E_DENIED,
    MGMT_E_LIMIT,
    MGMT_E_INTERNAL,
};

const char *mgmt_code_name(enum mgmt_code code);

enum mgmt_body {
    MGMT_BODY_NONE,
    MGMT_BODY_HELP,
    MGMT_BODY_METRICS,
    MGMT_BODY_METRICS_USERS,
    MGMT_BODY_USERS,
    MGMT_BODY_SETTINGS,
    MGMT_BODY_LOG,
};

enum mgmt_event { MGMT_EVENT_NONE, MGMT_EVENT_LOGIN_OK, MGMT_EVENT_LOGIN_FAILED };

struct mgmt_reply {
    enum mgmt_code code;
    /* Holds "welcome " plus a 255-byte username (criterion 19). */
    char text[S5MP_CRED_MAX + 16];
    enum mgmt_body body;
    union {
        size_t index;
        struct {
            uint8_t after[S5MP_CRED_MAX];
            size_t after_len;
        } users;
        struct {
            uint64_t next, end;
        } log;
    } cursor;
    struct metric_value metrics[METRICS_COUNT];
    unsigned delay_ms;
    bool close_after;
    enum mgmt_event event;
};

struct users;
struct settings;
struct accesslog;
struct mgmt_authlimit;

struct mgmt_config {
    unsigned max_sessions;
    unsigned max_auth_failures;
    unsigned auth_delay_unit_ms;
    unsigned close_timeout_ms;
    unsigned idle_timeout_ms; /* 0 reads mgmt-idle-timeout when the deadline is armed. */
};

/* Authentication state of one management session. */
struct mgmt_peer {
    bool authenticated;
    uint8_t user[S5MP_CRED_MAX];
    size_t user_len;
    unsigned auth_failures;
    struct sockaddr_storage addr;
    struct access_session access; /* kind and revoke are set by the session */
};

struct mgmt_ctx {
    struct users *users;
    struct settings *settings;
    struct metrics *metrics;
    struct accesslog *accesslog;
    struct mgmt_authlimit *authlimit;
    const struct mgmt_config *config;
    struct timespec now;
};

void mgmt_execute(const struct mgmt_command *cmd, struct mgmt_peer *peer, struct mgmt_ctx *ctx,
                  struct mgmt_reply *out);
void mgmt_reply_error(struct mgmt_reply *out, enum mgmt_code code, const char *text);
/* Next body line, without dot-stuffing or CRLF. False when the body is done. */
bool mgmt_reply_next(struct mgmt_reply *reply, const struct mgmt_ctx *ctx, char *buf, size_t cap,
                     size_t *len);

#endif
