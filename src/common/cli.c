/* Derived from reference/course-material/args/args.c
 * by Course staff; rewritten and extended by the ProxySOCKS5 team. */

#include "common/cli.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

enum cli_status cli_parse_uint(const char *s, unsigned long min, unsigned long max,
                               unsigned long *out) {
    if (s == NULL || *s == '\0') {
        return CLI_EEMPTY;
    }
    for (const char *digit = s; *digit != '\0'; digit++) {
        if (*digit < '0' || *digit > '9') {
            return CLI_EFORMAT;
        }
    }

    errno = 0;
    const unsigned long value = strtoul(s, NULL, 10);
    if (errno == ERANGE || value < min || value > max) {
        return CLI_ERANGE;
    }
    *out = value;
    return CLI_OK;
}

enum cli_status cli_parse_port(const char *s, uint16_t *out) {
    unsigned long value;
    const enum cli_status status = cli_parse_uint(s, 1, UINT16_MAX, &value);
    if (status == CLI_OK) {
        *out = (uint16_t)value;
    }
    return status;
}

bool cli_username_valid(const char *s, size_t len) {
    if (s == NULL || len == 0 || len > CLI_CRED_MAX) {
        return false;
    }
    for (size_t i = 0; i < len; i++) {
        const unsigned char byte = (unsigned char)s[i];
        if (byte < 0x21 || byte > 0x7e || byte == ':') {
            return false;
        }
    }
    return true;
}

enum cli_status cli_parse_credentials(const char *arg, struct cli_credentials *out) {
    if (arg == NULL || *arg == '\0') {
        return CLI_EEMPTY;
    }

    const char *separator = strchr(arg, ':');
    if (separator == NULL) {
        return CLI_EFORMAT;
    }

    const char *password = separator + 1;
    const size_t user_len = (size_t)(separator - arg);
    const size_t pass_len = strnlen(password, CLI_CRED_MAX + 1);
    if (user_len == 0 || pass_len == 0) {
        return CLI_EEMPTY;
    }
    if (user_len > CLI_CRED_MAX || pass_len > CLI_CRED_MAX) {
        return CLI_ETOOLONG;
    }
    if (!cli_username_valid(arg, user_len)) {
        return CLI_ECHARSET;
    }

    *out = (struct cli_credentials){.user_len = user_len, .pass_len = pass_len};
    memcpy(out->user, arg, user_len);
    memcpy(out->pass, password, pass_len);
    return CLI_OK;
}

const char *cli_strerror(enum cli_status st) {
    switch (st) {
    case CLI_OK:
        return "success";
    case CLI_EEMPTY:
        return "empty value";
    case CLI_EFORMAT:
        return "invalid format";
    case CLI_ERANGE:
        return "value out of range";
    case CLI_ETOOLONG:
        return "value too long";
    case CLI_ECHARSET:
        return "invalid username character";
    }
    return "unknown CLI status";
}
