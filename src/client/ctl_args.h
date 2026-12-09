#ifndef PROXYSOCKS5_CLIENT_CTL_ARGS_H
#define PROXYSOCKS5_CLIENT_CTL_ARGS_H

#include <sys/socket.h>

#include "common/cli.h"
#include "common/s5mp.h"

enum ctl_action { CTL_RUN, CTL_HELP, CTL_VERSION };

struct ctl_args {
    enum ctl_action action;
    struct sockaddr_storage addr;
    socklen_t addr_len;
    struct cli_credentials cred;
    unsigned watch_s;
    char line[S5MP_LINE_MAX - 2];
    size_t line_len;
};

int ctl_args_parse(int argc, char *argv[], const char *(*env)(const char *), struct ctl_args *out,
                   char *err, size_t errcap);
bool ctl_command_multiline(const char *line, size_t len);

#endif
