#ifndef PROXYSOCKS5_CLIENT_CTL_CONN_H
#define PROXYSOCKS5_CLIENT_CTL_CONN_H

#include <signal.h>

#include "client/ctl_args.h"
#include "core/selector.h"

enum ctl_exit { CTL_EXIT_OK = 0, CTL_EXIT_ERR = 1, CTL_EXIT_USAGE = 2, CTL_EXIT_CONN = 3 };

struct ctl_sink {
    void (*out)(void *ctx, const char *line, size_t len);
    void (*err)(void *ctx, const char *line, size_t len);
    void *ctx;
};

struct ctl_conn_params {
    struct ctl_args *args;
    unsigned step_timeout_ms;
    struct ctl_sink sink;
    /* Set by the SIGINT handler. NULL outside watch mode (FR-054). */
    volatile sig_atomic_t *stop;
};

/* Requires parsed args and a nonzero timeout. Wipes credentials and command and closes its socket.
 */
enum ctl_exit ctl_conn_run(fd_selector s, const struct ctl_conn_params *p);

#endif
