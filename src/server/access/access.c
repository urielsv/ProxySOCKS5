#include "access.h"

#include <errno.h>

#include "accesslog.h"
#include "metrics.h"
#include "settings.h"
#include "users.h"

int access_init(struct access *a, const struct access_limits *lim, const struct timespec *start) {
    *a = (struct access){0};
    if (lim->users_capacity == 0 || lim->users_capacity > USERS_CAPACITY_MAX ||
        lim->log_capacity == 0) {
        errno = EINVAL;
        return -1;
    }
    if (secret_init(&a->secret) < 0) {
        return -1;
    }

    a->users = users_new(lim->users_capacity, &a->secret);
    if (a->users != NULL) {
        a->settings = settings_new();
    }
    if (a->settings != NULL) {
        a->metrics = metrics_new(start);
    }
    if (a->metrics != NULL) {
        a->log = accesslog_new(lim->log_capacity, a->metrics);
    }
    if (a->log == NULL) {
        int error = errno;
        access_destroy(a);
        errno = error;
        return -1;
    }
    return 0;
}

void access_destroy(struct access *a) {
    accesslog_free(a->log);
    metrics_free(a->metrics);
    settings_free(a->settings);
    users_free(a->users);
    secret_destroy(&a->secret);
    *a = (struct access){0};
}
