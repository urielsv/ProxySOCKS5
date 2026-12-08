/* Derived from reference/course-material/args/args.h
 * by Course staff; rewritten and extended by the ProxySOCKS5 team. */

#ifndef PROXYSOCKS5_COMMON_CLI_H
#define PROXYSOCKS5_COMMON_CLI_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum cli_status { CLI_OK, CLI_EEMPTY, CLI_EFORMAT, CLI_ERANGE, CLI_ETOOLONG, CLI_ECHARSET };

#define CLI_CRED_MAX 255

struct cli_credentials {
    char user[CLI_CRED_MAX + 1];
    char pass[CLI_CRED_MAX + 1];
    size_t user_len, pass_len;
};

/* Parsing functions write their output only on success. */
enum cli_status cli_parse_port(const char *s, uint16_t *out);
enum cli_status cli_parse_uint(const char *s, unsigned long min, unsigned long max,
                               unsigned long *out);
enum cli_status cli_parse_credentials(const char *arg, struct cli_credentials *out);
bool cli_username_valid(const char *s, size_t len);
const char *cli_strerror(enum cli_status st);

#endif
