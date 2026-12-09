#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>

#include "client/ctl_args.h"
#include "client/ctl_conn.h"
#include "common/secret.h"
#include "common/version.h"

struct output_state {
    bool failed;
};

static const char usage[] =
    "Usage: socks5ctl [-L address] [-P port] [-u user:pass] [-w seconds] [command [arg...]]\n"
    "  -h             Show this help\n"
    "  -v             Show version\n"
    "  -L address     Numeric management address (default 127.0.0.1)\n"
    "  -P port        Management port, 1..65535 (default 8080)\n"
    "  -u user:pass   Administrator credentials, overriding S5MP_USER/S5MP_PASS\n"
    "  -w seconds     Print METRICS every 1..3600 seconds until SIGINT\n"
    "Commands: HELP, QUIT, METRICS [USERS], USERS, USER ADD/DEL/PASSWD/ROLE,\n"
    "          SETTINGS, GET, SET, LOG [count], CREDS [count]\n"
    "Exit codes: 0 success, 1 server error, 2 usage error, 3 connection/protocol error\n";

static volatile sig_atomic_t stop_requested;
static fd_selector signal_selector;

/* Signal-safe: the flag and selector_wake are the only effects (FR-054). */
static void on_sigint(int signum) {
    (void)signum;
    stop_requested = 1;
    selector_wake(signal_selector);
}

/* The client uses stdio for shell output, as specified by 0005 criterion 54. */
static void write_line(struct output_state *output, FILE *stream, const char *line, size_t len) {
    if (fwrite(line, 1, len, stream) != len || fputc('\n', stream) == EOF ||
        fflush(stream) == EOF) {
        output->failed = true;
    }
}

static void stdout_line(void *ctx, const char *line, size_t len) {
    write_line(ctx, stdout, line, len);
}

static void stderr_line(void *ctx, const char *line, size_t len) {
    write_line(ctx, stderr, line, len);
}

static const char *environment(const char *name) {
    return getenv(name);
}

int main(int argc, char *argv[]) {
    struct ctl_args args;
    char error[128];
    if (ctl_args_parse(argc, argv, environment, &args, error, sizeof(error)) < 0) {
        if (fprintf(stderr, "socks5ctl: %s\nUse -h for help.\n", error) < 0) {
            return CTL_EXIT_CONN;
        }
        return CTL_EXIT_USAGE;
    }
    if (args.action == CTL_HELP || args.action == CTL_VERSION) {
        int printed = args.action == CTL_HELP ? fputs(usage, stdout)
                                              : printf("socks5ctl %s\n", PROJECT_VERSION);
        return printed < 0 || fflush(stdout) == EOF ? CTL_EXIT_CONN : CTL_EXIT_OK;
    }
    struct output_state output = {0};
    fd_selector selector = selector_new(8);
    if (selector == NULL) {
        secret_wipe(&args, sizeof(args));
        stderr_line(&output, "Cannot initialize management selector", 37);
        return CTL_EXIT_CONN;
    }
    struct ctl_conn_params params = {
        .args = &args,
        .step_timeout_ms = 10000,
        .sink = {.out = stdout_line, .err = stderr_line, .ctx = &output}};
    struct sigaction previous = {0};
    bool watching = false;
    if (args.watch_s != 0) {
        stop_requested = 0;
        signal_selector = selector;
        struct sigaction action = {.sa_handler = on_sigint};
        if (sigemptyset(&action.sa_mask) < 0 || sigaction(SIGINT, &action, &previous) < 0) {
            signal_selector = NULL;
            selector_destroy(selector);
            secret_wipe(&args, sizeof(args));
            stderr_line(&output, "Cannot install SIGINT handler", 29);
            return CTL_EXIT_CONN;
        }
        params.stop = &stop_requested;
        watching = true;
    }
    enum ctl_exit result = ctl_conn_run(selector, &params);
    if (watching) {
        signal_selector = NULL;
        if (sigaction(SIGINT, &previous, NULL) < 0) {
            result = CTL_EXIT_CONN;
        }
    }
    selector_destroy(selector);
    secret_wipe(&args, sizeof(args));
    if (fflush(stdout) == EOF || fflush(stderr) == EOF || output.failed) {
        return CTL_EXIT_CONN;
    }
    return result;
}
