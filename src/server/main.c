/* Derived from reference/course-material/example/main.c by Juan F. Codagnone;
 * rewritten and extended by the ProxySOCKS5 team. */

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "access/access.h"
#include "access/accesslog.h"
#include "access/settings.h"
#include "common/log.h"
#include "core/logsink.h"
#include "core/resolver.h"
#include "listen.h"
#include "mgmt/mgmt_session.h"
#include "options.h"
#include "socks5/dest.h"
#include "socks5/server.h"

#define SHUTDOWN_DRAIN_MS 2000u

static volatile sig_atomic_t signals;
static fd_selector signal_selector;

static void stop(int signum) {
    (void)signum;
    if (signals < 2) {
        ++signals;
    }
    selector_wake(signal_selector);
}

static void drain_expired(struct selector_key *key) {
    bool *expired = key->data;
    if (expired != NULL) {
        *expired = true;
    }
}

static const fd_handler drain_handler = {.handle_timeout = drain_expired};

/* The selector only times out a registration, so a silent pipe carries the 2 s cap. */
static void drain_logs(fd_selector selector, struct accesslog *log) {
    if (selector == NULL || (!accesslog_pending(log) && !log_pending()) || signals >= 2) {
        return;
    }
    int ends[2] = {-1, -1};
    if (pipe(ends) < 0) {
        log_emit(LOG_LEVEL_WARN, "could not bound shutdown log drain: %s", strerror(errno));
        return;
    }
    bool expired = false;
    bool registered = false;
    if (selector_fd_set_nio(ends[0]) != 0 || selector_fd_set_nio(ends[1]) != 0 ||
        fcntl(ends[0], F_SETFD, FD_CLOEXEC) < 0 || fcntl(ends[1], F_SETFD, FD_CLOEXEC) < 0 ||
        selector_register(selector, ends[0], &drain_handler, OP_NOOP, &expired, NULL) !=
            SELECTOR_SUCCESS) {
        log_emit(LOG_LEVEL_WARN, "could not arm shutdown log drain");
    } else {
        registered = true;
        if (selector_set_timeout(selector, ends[0], SHUTDOWN_DRAIN_MS) == SELECTOR_SUCCESS) {
            while ((accesslog_pending(log) || log_pending()) && signals < 2 && !expired) {
                if (selector_select(selector) != SELECTOR_SUCCESS) {
                    break;
                }
            }
        } else {
            log_emit(LOG_LEVEL_WARN, "could not arm shutdown log drain");
        }
    }
    if (registered) {
        (void)selector_unregister_fd(selector, ends[0]);
    }
    (void)close(ends[0]);
    (void)close(ends[1]);
}

static bool loopback(const struct sockaddr_storage *addr) {
    if (addr->ss_family == AF_INET) {
        const struct sockaddr_in *a = (const struct sockaddr_in *)addr;
        return (ntohl(a->sin_addr.s_addr) >> 24) == 127;
    }
    const struct sockaddr_in6 *a = (const struct sockaddr_in6 *)addr;
    return IN6_IS_ADDR_LOOPBACK(&a->sin6_addr) ||
           (IN6_IS_ADDR_V4MAPPED(&a->sin6_addr) && a->sin6_addr.s6_addr[12] == 127);
}

static bool wildcard(const struct sockaddr_storage *addr) {
    if (addr->ss_family == AF_INET) {
        const struct sockaddr_in *a = (const struct sockaddr_in *)addr;
        return a->sin_addr.s_addr == htonl(INADDR_ANY);
    }
    const struct sockaddr_in6 *a = (const struct sockaddr_in6 *)addr;
    return IN6_IS_ADDR_UNSPECIFIED(&a->sin6_addr);
}

static void close_listener(int fd) {
    if (close(fd) < 0) {
        log_emit(LOG_LEVEL_WARN, "could not close listener");
    }
}

static int bind_socks(const struct server_options *options, struct socks5_server *server,
                      struct dest_listeners *listeners, struct settings *settings) {
    struct listen_addr addresses[2];
    size_t n = listen_socks_addrs(options->socks_addr, options->socks_port, addresses);
    bool exposed = false;
    for (size_t i = 0; i < n; ++i) {
        const struct listen_addr *a = &addresses[i];
        int fd;
        int error = listen_open(a, &fd);
        if (error != 0) {
            if (!listen_failure_fatal(a, error)) {
                log_emit(LOG_LEVEL_WARN, "default IPv6 SOCKS listener unavailable: %s",
                         strerror(error));
                continue;
            }
            log_emit(LOG_LEVEL_ERROR, "could not open SOCKS listener on port %u: %s",
                     (unsigned)options->socks_port, strerror(error));
            return -1;
        }
        if (socks5_server_listen(server, fd) < 0) {
            close_listener(fd);
            return -1;
        }
        listeners->items[listeners->n++] = (struct dest_listener){
            .addr = a->addr,
            .len = a->len,
            .wildcard = wildcard(&a->addr),
        };
        exposed |= !loopback(&a->addr);
    }
    settings_set_socks_nonloopback(settings, exposed);
    return listeners->n == 0 ? -1 : 0;
}

static struct mgmt_server *bind_management(fd_selector selector,
                                           const struct server_options *options,
                                           const struct access *access,
                                           struct dest_listeners *listeners) {
    struct listen_addr addresses[2];
    if (listen_socks_addrs(options->mgmt_addr, options->mgmt_port, addresses) != 1) {
        log_emit(LOG_LEVEL_ERROR, "invalid management listener address");
        return NULL;
    }
    const struct listen_addr *address = &addresses[0];
    int fd;
    int error = listen_open(address, &fd);
    if (error != 0) {
        log_emit(LOG_LEVEL_ERROR, "could not open management listener on port %u: %s",
                 (unsigned)options->mgmt_port, strerror(error));
        return NULL;
    }

    struct mgmt_config config;
    mgmt_config_defaults(&config);
    const struct mgmt_deps deps = {
        .users = access->users,
        .settings = access->settings,
        .metrics = access->metrics,
        .accesslog = access->log,
    };
    struct mgmt_server *server = mgmt_server_new(selector, fd, &config, &deps);
    if (server == NULL) {
        log_emit(LOG_LEVEL_ERROR, "could not register management listener");
        close_listener(fd);
        return NULL;
    }
    listeners->items[listeners->n++] = (struct dest_listener){
        .addr = address->addr,
        .len = address->len,
        .wildcard = wildcard(&address->addr),
    };
    if (!loopback(&address->addr)) {
        log_emit_required_warning("management protocol is plaintext on a non-loopback address");
    }
    return server;
}

static int run(const struct server_options *options, struct access *access) {
    rlim_t need = (rlim_t)settings_uint(access->settings, SETTING_MAX_CLIENTS) * 2 + 64;
    struct rlimit limit = {0};
    int error = listen_raise_nofile(need, &limit);
    if (error != 0) {
        log_emit(LOG_LEVEL_WARN, "descriptor limit %" PRIuMAX " below target %" PRIuMAX ": %s",
                 (uintmax_t)limit.rlim_cur, (uintmax_t)need, strerror(error));
    }

    fd_selector selector = selector_new(64);
    if (selector == NULL) {
        log_emit(LOG_LEVEL_ERROR, "could not create selector");
        return EXIT_FAILURE;
    }

    int result = EXIT_FAILURE;
    struct resolver *resolver = NULL;
    struct socks5_server *server = NULL;
    struct mgmt_server *management = NULL;
    struct dest_listeners listeners = {0};
    bool attached = false;
    struct sigaction action = {.sa_handler = stop};
    struct sigaction old_int, old_term;
    bool handles_int = false, handles_term = false;
    if (logsink_attach(selector, STDERR_FILENO) != SELECTOR_SUCCESS) {
        log_emit(LOG_LEVEL_ERROR, "could not attach operational log");
        goto done;
    }
    attached = true;

    /* Workers inherit this mask so only the selector thread handles shutdown signals. */
    sigset_t previous_mask;
    if (sigemptyset(&action.sa_mask) < 0 || sigaddset(&action.sa_mask, SIGINT) < 0 ||
        sigaddset(&action.sa_mask, SIGTERM) < 0 ||
        sigprocmask(SIG_BLOCK, &action.sa_mask, &previous_mask) < 0) {
        log_emit(LOG_LEVEL_ERROR, "could not block shutdown signals");
        goto done;
    }

    resolver = resolver_new(selector, NULL);
    if (resolver == NULL) {
        log_emit(LOG_LEVEL_ERROR, "could not create resolver");
        goto restore_signals;
    }
    const struct socks5_server_deps deps = {
        .selector = selector,
        .resolver = resolver,
        .access = access,
        .listeners = &listeners,
    };
    server = socks5_server_new(&deps);
    if (server == NULL) {
        log_emit(LOG_LEVEL_ERROR, "could not allocate SOCKS server");
        goto restore_signals;
    }
    if (bind_socks(options, server, &listeners, access->settings) < 0) {
        goto restore_signals;
    }
    management = bind_management(selector, options, access, &listeners);
    if (management == NULL) {
        goto restore_signals;
    }
    if (accesslog_attach(access->log, selector, STDOUT_FILENO) < 0) {
        /* Spec 0004 keeps the in-memory access log queryable if stdout is unavailable. */
        log_emit(LOG_LEVEL_ERROR, "could not attach access log to stdout");
    }

    signal_selector = selector;
    handles_int = sigaction(SIGINT, &action, &old_int) == 0;
    handles_term = handles_int && sigaction(SIGTERM, &action, &old_term) == 0;
    if (!handles_term || sigprocmask(SIG_SETMASK, &previous_mask, NULL) < 0) {
        log_emit(LOG_LEVEL_ERROR, "could not install shutdown signal handlers");
        goto restore_signals;
    }
    result = EXIT_SUCCESS;
    while (signals == 0) {
        selector_status status = selector_select(selector);
        if (status != SELECTOR_SUCCESS) {
            log_emit(LOG_LEVEL_ERROR, "selector failed: %s", selector_error(status));
            result = EXIT_FAILURE;
            break;
        }
    }
restore_signals:
    /* End sessions first so their records enter the log, then let that log flush. */
    socks5_server_close(server);
    mgmt_server_free(management);
    management = NULL;
    drain_logs(selector, access->log);
    if (sigprocmask(SIG_BLOCK, &action.sa_mask, NULL) < 0) {
        log_emit(LOG_LEVEL_ERROR, "could not block shutdown signals");
        result = EXIT_FAILURE;
    }
    accesslog_detach(access->log);
    socks5_server_free(server);
    server = NULL;
    resolver_destroy(resolver);
    resolver = NULL;
    if (handles_term && sigaction(SIGTERM, &old_term, NULL) < 0) {
        result = EXIT_FAILURE;
    }
    if (handles_int && sigaction(SIGINT, &old_int, NULL) < 0) {
        result = EXIT_FAILURE;
    }
    signal_selector = NULL;
    /* This process is exiting. Keep signals blocked after restoring their dispositions. */

done:
    if (attached) {
        logsink_detach_nowait(selector);
    }
    selector_destroy(selector);
    return result;
}

int main(int argc, char *argv[]) {
    log_init("socks5d", STDERR_FILENO);
    struct seed_user seeds[USERS_CAPACITY_MAX];
    struct server_options options;
    char error[256];
    switch (options_parse(argc, argv, &options, seeds, USERS_CAPACITY_MAX, error, sizeof(error))) {
    case OPTIONS_HELP:
        options_print_help(stdout);
        return EXIT_SUCCESS;
    case OPTIONS_VERSION:
        options_print_version(stdout);
        return EXIT_SUCCESS;
    case OPTIONS_USAGE:
        log_emit(LOG_LEVEL_ERROR, "%s", error);
        return EXIT_FAILURE;
    case OPTIONS_RUN:
        break;
    }
    struct sigaction ignored = {.sa_handler = SIG_IGN};
    if (sigemptyset(&ignored.sa_mask) < 0 || sigaction(SIGPIPE, &ignored, NULL) < 0) {
        log_emit(LOG_LEVEL_ERROR, "could not ignore SIGPIPE");
        return EXIT_FAILURE;
    }
    const struct access_limits limits = {USERS_CAPACITY_DEFAULT, ACCESSLOG_CAPACITY_DEFAULT};
    struct timespec started;
    struct access access;
    if (clock_gettime(CLOCK_MONOTONIC, &started) < 0 ||
        access_init(&access, &limits, &started) < 0) {
        log_emit(LOG_LEVEL_ERROR, "could not initialize access: %s", strerror(errno));
        return EXIT_FAILURE;
    }

    int result = EXIT_FAILURE;
    struct seed_error seed_error;
    if (seed_apply(&access, &options.seed, &seed_error) < 0) {
        static const char *const reasons[] = {
            [SEED_NO_COLON] = "expected name:password", [SEED_BAD_NAME] = "invalid username",
            [SEED_BAD_PASSWORD] = "invalid password",   [SEED_DUPLICATE] = "duplicate username",
            [SEED_FULL] = "user store is full",
        };
        log_emit(LOG_LEVEL_ERROR, "user seed %zu: %s", seed_error.index + 1,
                 reasons[seed_error.kind]);
    } else if (!options.seed.dissectors_enabled &&
               settings_set(access.settings, SETTING_DISSECTORS, "off", 3) != SETTINGS_OK) {
        log_emit(LOG_LEVEL_ERROR, "could not disable dissectors");
    } else {
        result = run(&options, &access);
    }
    access_destroy(&access);
    return result;
}
