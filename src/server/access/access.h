#ifndef PROXYSOCKS5_SERVER_ACCESS_ACCESS_H
#define PROXYSOCKS5_SERVER_ACCESS_ACCESS_H

#include <stddef.h>
#include <time.h>

#include "secret.h"

struct accesslog;
struct metrics;
struct settings;
struct users;

struct access_limits {
    size_t users_capacity;
    size_t log_capacity;
};

struct access {
    struct secret secret;
    struct users *users;
    struct settings *settings;
    struct metrics *metrics;
    struct accesslog *log;
};

/* Initialize before binding listeners. Keep the aggregate at a stable address. */
int access_init(struct access *a, const struct access_limits *lim, const struct timespec *start);
void access_destroy(struct access *a);

#endif
