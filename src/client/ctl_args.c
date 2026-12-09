#include "ctl_args.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "common/netutil.h"
#include "common/secret.h"

static bool safe_password(const char *pass, size_t len) {
    return len != 0 && len <= CLI_CRED_MAX && memchr(pass, '\r', len) == NULL &&
           memchr(pass, '\n', len) == NULL;
}

static bool credentials(const char *spec, const char *(*env)(const char *),
                        struct cli_credentials *out) {
    if (spec != NULL) {
        return cli_parse_credentials(spec, out) == CLI_OK &&
               safe_password(out->pass, out->pass_len);
    }
    const char *user = env("S5MP_USER");
    const char *pass = env("S5MP_PASS");
    if (user == NULL || pass == NULL) {
        return false;
    }
    size_t ulen = strnlen(user, CLI_CRED_MAX + 1);
    size_t plen = strnlen(pass, CLI_CRED_MAX + 1);
    if (!cli_username_valid(user, ulen) || !safe_password(pass, plen)) {
        return false;
    }
    *out = (struct cli_credentials){.user_len = ulen, .pass_len = plen};
    memcpy(out->user, user, ulen);
    memcpy(out->pass, pass, plen);
    return true;
}

/* Restrict getopt to the option prefix so operands beginning with '-' stay operands. */
static int option_count(int argc, char *argv[]) {
    for (int i = 1; i < argc; i++) {
        const char *token = argv[i];
        if (strcmp(token, "--") == 0) {
            return i + 1;
        }
        if (token[0] != '-' || token[1] == '\0') {
            return i;
        }
        for (size_t j = 1; token[j] != '\0'; j++) {
            if (strchr("LPuw", token[j]) != NULL) {
                if (token[j + 1] == '\0' && i + 1 < argc) {
                    i++;
                }
                break;
            }
        }
    }
    return argc;
}

int ctl_args_parse(int argc, char *argv[], const char *(*env)(const char *), struct ctl_args *out,
                   char *err, size_t errcap) {
    *out = (struct ctl_args){0};
    struct ctl_args args = {0};
    const char *address = "127.0.0.1", *spec = NULL, *error = NULL;
    uint16_t port = S5MP_DEFAULT_PORT;
    int count = option_count(argc, argv);
    int old_opterr = opterr;
    opterr = 0;
    int option;
    while (error == NULL && (option = getopt(count, argv, ":hvL:P:u:w:")) != -1) {
        switch (option) {
        case 'h':
            args.action = CTL_HELP;
            break;
        case 'v':
            args.action = CTL_VERSION;
            break;
        case 'L':
            address = optarg;
            break;
        case 'P':
            if (cli_parse_port(optarg, &port) != CLI_OK) {
                error = "Port must be between 1 and 65535";
            }
            break;
        case 'u':
            spec = optarg;
            break;
        case 'w': {
            char *end = NULL;
            errno = 0;
            unsigned long value = strtoul(optarg, &end, 10);
            if (end == optarg || *end != '\0' || errno == ERANGE || value < 1 || value > 3600) {
                error = "Watch interval must be between 1 and 3600 seconds";
            } else {
                args.watch_s = (unsigned)value;
            }
            break;
        }
        default:
            error = "Unknown option or missing option argument";
            break;
        }
    }
    opterr = old_opterr;
    if (error == NULL && !netutil_parse_ip(address, port, &args.addr, &args.addr_len)) {
        error = "Management address must be numeric IPv4 or IPv6";
    }
    if (error == NULL && args.action == CTL_RUN) {
        if (args.watch_s != 0 && optind != argc) {
            error = "Watch mode does not take a command";
        } else if (!credentials(spec, env, &args.cred)) {
            error = "Missing or invalid administrator credentials";
        } else if (args.cred.user_len + args.cred.pass_len + 7 > sizeof(args.line)) {
            error = "LOGIN line exceeds the request limit";
        } else if (args.watch_s == 0 && optind == argc) {
            error = "A command is required";
        }
        for (int i = optind; error == NULL && args.watch_s == 0 && i < argc; i++) {
            size_t len = strlen(argv[i]);
            size_t space = i == optind ? 0 : 1;
            if (strchr(argv[i], '\r') != NULL || strchr(argv[i], '\n') != NULL ||
                space + len > sizeof(args.line) - args.line_len) {
                error = "Invalid or overlong command line";
                break;
            }
            if (space) {
                args.line[args.line_len++] = ' ';
            }
            memcpy(args.line + args.line_len, argv[i], len);
            args.line_len += len;
        }
        if (error == NULL && args.watch_s == 0 && args.line_len == 0) {
            error = "A command is required";
        }
    }
    if (errcap != 0 && snprintf(err, errcap, "%s", error == NULL ? "" : error) < 0) {
        err[0] = '\0';
    }
    if (error == NULL) {
        *out = args;
    }
    secret_wipe(&args, sizeof(args));
    return error == NULL ? 0 : -1;
}

bool ctl_command_multiline(const char *line, size_t len) {
    while (len > 0 && *line == ' ') {
        line++;
        len--;
    }
    size_t keyword_len = 0;
    while (keyword_len < len && line[keyword_len] != ' ') {
        keyword_len++;
    }
    static const char *const commands[] = {"HELP", "METRICS", "USERS", "SETTINGS", "LOG"};
    for (size_t i = 0; i < sizeof(commands) / sizeof(commands[0]); i++) {
        if (strlen(commands[i]) != keyword_len) {
            continue;
        }
        size_t j = 0;
        for (; j < keyword_len; j++) {
            unsigned char byte = (unsigned char)line[j];
            if (byte >= 'a' && byte <= 'z') {
                byte -= 'a' - 'A';
            }
            if (byte != (unsigned char)commands[i][j]) {
                break;
            }
        }
        if (j == keyword_len) {
            return true;
        }
    }
    return false;
}
