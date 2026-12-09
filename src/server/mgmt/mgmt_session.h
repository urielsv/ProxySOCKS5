#ifndef PROXYSOCKS5_MGMT_SESSION_H
#define PROXYSOCKS5_MGMT_SESSION_H

#include "core/selector.h"
#include "server/mgmt/mgmt_commands.h"

struct mgmt_config {
    unsigned max_sessions;
    unsigned max_auth_failures;
    unsigned auth_delay_unit_ms;
    unsigned close_timeout_ms;
    unsigned idle_timeout_ms; /* 0 reads mgmt-idle-timeout when the deadline is armed. */
};

struct mgmt_deps {
    struct users *users;
    struct settings *settings;
    struct metrics *metrics;
    struct accesslog *accesslog;
};

struct mgmt_server;

void mgmt_config_defaults(struct mgmt_config *cfg);
/* Owns listen_fd from here on. NULL leaves listen_fd open and registers nothing. */
struct mgmt_server *mgmt_server_new(fd_selector s, int listen_fd, const struct mgmt_config *cfg,
                                    const struct mgmt_deps *deps);
void mgmt_server_free(struct mgmt_server *srv);

#endif
