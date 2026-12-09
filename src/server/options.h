#ifndef PROXYSOCKS5_SERVER_OPTIONS_H
#define PROXYSOCKS5_SERVER_OPTIONS_H

#include <stdint.h>
#include <stdio.h>

#include "access/seed.h"

struct server_options {
    const char *socks_addr;
    uint16_t socks_port;
    const char *mgmt_addr;
    uint16_t mgmt_port;
    struct seed_config seed;
};

enum options_result { OPTIONS_RUN, OPTIONS_HELP, OPTIONS_VERSION, OPTIONS_USAGE };

enum options_result options_parse(int argc, char *argv[], struct server_options *out,
                                  struct seed_user *seeds, size_t seeds_cap, char *err,
                                  size_t err_len);
void options_print_help(FILE *out);
void options_print_version(FILE *out);

#endif
