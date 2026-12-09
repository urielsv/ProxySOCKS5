/* Derived from reference/course-material/args/args.c by Juan F. Codagnone;
 * rewritten and extended by the ProxySOCKS5 team. */

#include "options.h"

#include <unistd.h>

#include "common/cli.h"
#include "common/netutil.h"
#include "common/s5mp.h"
#include "common/version.h"

static bool numeric_address(const char *text) {
    struct sockaddr_storage addr;
    socklen_t len;
    return netutil_parse_ip(text, 0, &addr, &len);
}

enum options_result options_parse(int argc, char *argv[], struct server_options *out,
                                  struct seed_user *seeds, size_t seeds_cap, char *err,
                                  size_t err_len) {
    struct server_options options = {
        .socks_port = 1080,
        .mgmt_addr = "127.0.0.1",
        .mgmt_port = S5MP_DEFAULT_PORT,
        .seed = {.users = seeds, .dissectors_enabled = true},
    };
    enum options_result result = OPTIONS_RUN;
    const char *error = NULL;
    const int previous_opterr = opterr;
    opterr = 0;
    int option;
    while (error == NULL && (option = getopt(argc, argv, ":a:hl:L:Np:P:u:v")) != -1) {
        switch (option) {
        case 'l':
            if (!numeric_address(optarg)) {
                error = "SOCKS address must be a numeric IPv4 or IPv6 address";
            }
            options.socks_addr = optarg;
            break;
        case 'L':
            if (!numeric_address(optarg)) {
                error = "Management address must be a numeric IPv4 or IPv6 address";
            }
            options.mgmt_addr = optarg;
            break;
        case 'p':
            if (cli_parse_port(optarg, &options.socks_port) != CLI_OK) {
                error = "SOCKS port must be between 1 and 65535";
            }
            break;
        case 'P':
            if (cli_parse_port(optarg, &options.mgmt_port) != CLI_OK) {
                error = "Management port must be between 1 and 65535";
            }
            break;
        case 'a':
        case 'u':
            if (options.seed.user_count >= seeds_cap) {
                error = "Too many user seeds";
                break;
            }
            options.seed.users[options.seed.user_count++] = (struct seed_user){
                .spec = optarg,
                .role = option == 'a' ? USER_ROLE_ADMIN : USER_ROLE_USER,
            };
            break;
        case 'N':
            options.seed.dissectors_enabled = false;
            break;
        case 'h':
            result = OPTIONS_HELP;
            break;
        case 'v':
            result = OPTIONS_VERSION;
            break;
        case ':':
            error = "Missing option argument";
            break;
        default:
            error = "Unknown option";
            break;
        }
    }
    opterr = previous_opterr;
    if (error == NULL && optind < argc) {
        error = "Unexpected positional argument";
    }
    if (err_len != 0) {
        if (snprintf(err, err_len, "%s", error == NULL ? "" : error) < 0) {
            err[0] = '\0';
        }
    }
    if (error != NULL) {
        return OPTIONS_USAGE;
    }
    *out = options;
    return result;
}

void options_print_help(FILE *out) {
    /* The caller owns the stream and can check its error indicator. */
    (void)fputs("Usage: socks5d [OPTION]...\n"
                "  -h             Show this help\n"
                "  -v             Show the server version\n"
                "  -l ADDRESS     Numeric SOCKS listen address\n"
                "  -p PORT        SOCKS port (default 1080)\n"
                "  -L ADDRESS     Numeric management listen address (default 127.0.0.1)\n"
                "  -P PORT        Management port (default 8080)\n"
                "  -u NAME:PASS   Seed a SOCKS user\n"
                "  -a NAME:PASS   Seed an administrator\n"
                "  -N             Disable dissectors\n",
                out);
}

void options_print_version(FILE *out) {
    (void)fputs("socks5d " PROJECT_VERSION "\n", out);
}
