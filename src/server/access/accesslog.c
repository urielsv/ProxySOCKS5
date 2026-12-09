#include "accesslog.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "common/netutil.h"

#define ESCAPED_FIELD_MAX 255
#define TRUNCATION_MARK   ".."
#define DESTINATION_SIZE  (ESCAPED_FIELD_MAX + sizeof(":65535"))
#define TIMESTAMP_SIZE    sizeof("YYYY-MM-DDThh:mm:ssZ")

static void format_timestamp(time_t started, char out[TIMESTAMP_SIZE]) {
    struct tm utc;
    if (gmtime_r(&started, &utc) != NULL && utc.tm_year >= -1900 && utc.tm_year <= 8099) {
        int len =
            snprintf(out, TIMESTAMP_SIZE, "%04d-%02d-%02dT%02d:%02d:%02dZ", utc.tm_year + 1900,
                     utc.tm_mon + 1, utc.tm_mday, utc.tm_hour, utc.tm_min, utc.tm_sec);
        if (len == (int)TIMESTAMP_SIZE - 1) {
            return;
        }
    }
    memcpy(out, "-", sizeof("-"));
}

static void escape_field(const uint8_t *bytes, size_t len, char out[ESCAPED_FIELD_MAX + 1]) {
    if (bytes == NULL || len == 0) {
        memcpy(out, "-", sizeof("-"));
        return;
    }

    static const char hex[] = "0123456789ABCDEF";
    size_t used = 0;
    /* Reserve room for the marker only if the complete field cannot fit. */
    size_t truncation_boundary = 0;
    for (size_t i = 0; i < len; i++) {
        const uint8_t byte = bytes[i];
        const size_t width = byte >= 0x21 && byte <= 0x7e ? 1 : 4;
        if (width > ESCAPED_FIELD_MAX - used) {
            memcpy(out + truncation_boundary, TRUNCATION_MARK, sizeof(TRUNCATION_MARK));
            return;
        }
        if (width == 1) {
            out[used++] = (char)byte;
        } else {
            out[used++] = '\\';
            out[used++] = 'x';
            out[used++] = hex[byte >> 4];
            out[used++] = hex[byte & 0x0f];
        }
        if (used <= ESCAPED_FIELD_MAX - (sizeof(TRUNCATION_MARK) - 1)) {
            truncation_boundary = used;
        }
    }
    out[used] = '\0';
}

static void format_address(const struct sockaddr *address, char *out, size_t cap) {
    int len = netutil_sockaddr_format(out, cap, address);
    if (len < 0 || (size_t)len >= cap) {
        memcpy(out, "-", sizeof("-"));
    }
}

static void format_destination(const struct access_dest *dest, char out[DESTINATION_SIZE]) {
    switch (dest->kind) {
    case ACCESS_DEST_IPV4: {
        struct sockaddr_in address = {
            .sin_family = AF_INET, .sin_port = htons(dest->port), .sin_addr = dest->addr.v4};
        format_address((const struct sockaddr *)&address, out, DESTINATION_SIZE);
        return;
    }
    case ACCESS_DEST_IPV6: {
        struct sockaddr_in6 address = {
            .sin6_family = AF_INET6, .sin6_port = htons(dest->port), .sin6_addr = dest->addr.v6};
        format_address((const struct sockaddr *)&address, out, DESTINATION_SIZE);
        return;
    }
    case ACCESS_DEST_DOMAIN:
        if (dest->addr.domain.name != NULL && dest->addr.domain.len != 0) {
            escape_field(dest->addr.domain.name, dest->addr.domain.len, out);
            size_t used = strlen(out);
            size_t available = DESTINATION_SIZE - used;
            int len = snprintf(out + used, available, ":%u", (unsigned)dest->port);
            if (len >= 0 && (size_t)len < available) {
                return;
            }
        }
        break;
    case ACCESS_DEST_NONE:
        break;
    }
    memcpy(out, "-", sizeof("-"));
}

static const char *format_outcome(const struct access_record *record, char reply[5]) {
    if (record->outcome == ACCESS_OUTCOME_AUTH_FAIL) {
        return "auth-fail";
    }
    if (record->outcome == ACCESS_OUTCOME_REPLY && record->reply <= 8) {
        memcpy(reply, "0x00", sizeof("0x00"));
        reply[3] = (char)('0' + record->reply);
        return reply;
    }
    return "-";
}

size_t accesslog_format(const struct access_record *r, char out[ACCESSLOG_LINE_MAX]) {
    char timestamp[TIMESTAMP_SIZE];
    char username[ESCAPED_FIELD_MAX + 1];
    char client[NETUTIL_ADDRSTRLEN];
    char requested[DESTINATION_SIZE];
    char connected[NETUTIL_ADDRSTRLEN];
    char reply[5];

    format_timestamp(r->started, timestamp);
    escape_field(r->username, r->username_len, username);
    format_address(r->client, client, sizeof(client));
    format_destination(&r->requested, requested);
    format_address(r->connected, connected, sizeof(connected));
    const char *outcome = format_outcome(r, reply);
    int len = snprintf(out, ACCESSLOG_LINE_MAX,
                       "%s %s %s %s %s %s %" PRIu64 " %" PRIu64 " %" PRIu64 ".%03" PRIu64 "\n",
                       timestamp, username, client, requested, connected, outcome, r->bytes_up,
                       r->bytes_down, r->duration_ms / 1000, r->duration_ms % 1000);
    if (len < 0 || len >= ACCESSLOG_LINE_MAX) {
        out[0] = '\0';
        return 0;
    }
    return (size_t)len;
}
