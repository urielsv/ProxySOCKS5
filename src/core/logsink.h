#ifndef PROXYSOCKS5_CORE_LOGSINK_H
#define PROXYSOCKS5_CORE_LOGSINK_H

#include "core/selector.h"

/* The fd must match log_init and stays caller-owned.
 * For pipe output, the application ignores SIGPIPE so writes can report EPIPE. */
selector_status logsink_attach(fd_selector s, int fd);
void logsink_detach(fd_selector s);
/* Discard pending output and restore the caller's flags after the selector drain. */
void logsink_detach_nowait(fd_selector s);

#endif
