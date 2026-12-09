#include "mgmt_wire.h"

#include "common/version.h"

#include <stdio.h>
#include <string.h>

static bool append_bytes(buffer *out, const char *bytes, size_t len) {
    size_t space = 0;
    uint8_t *dest = buffer_write_ptr(out, &space);
    if (space < len) {
        buffer_compact(out);
        dest = buffer_write_ptr(out, &space);
    }
    if (dest == NULL || space < len) {
        return false;
    }
    memcpy(dest, bytes, len);
    return buffer_write_adv(out, len);
}

bool mgmt_wire_greeting(buffer *out) {
    char line[64];
    int len = snprintf(line, sizeof line, "+OK %s %s ready\r\n", S5MP_VERSION_TOKEN,
                       PROJECT_VERSION);
    if (len < 0 || (size_t)len >= sizeof line) {
        return false;
    }
    return append_bytes(out, line, (size_t)len);
}

bool mgmt_wire_status(buffer *out, const struct mgmt_reply *reply) {
    char line[sizeof reply->text + 32];
    char text[sizeof reply->text];
    size_t used = 0;
    for (size_t i = 0; reply->text[i] != '\0' && used + 1 < sizeof text; i++) {
        unsigned char byte = (unsigned char)reply->text[i];
        text[used++] = (byte == '\r' || byte == '\n' || byte == '\0') ? '?' : (char)byte;
    }
    text[used] = '\0';

    int len;
    if (reply->code == MGMT_OK) {
        len = text[0] == '\0' ? snprintf(line, sizeof line, "+OK\r\n")
                              : snprintf(line, sizeof line, "+OK %s\r\n", text);
    } else if (text[0] == '\0') {
        len = snprintf(line, sizeof line, "-ERR %s\r\n", mgmt_code_name(reply->code));
    } else {
        len = snprintf(line, sizeof line, "-ERR %s %s\r\n", mgmt_code_name(reply->code), text);
    }
    if (len < 0 || (size_t)len >= sizeof line) {
        return false;
    }
    return append_bytes(out, line, (size_t)len);
}

bool mgmt_wire_body_line(buffer *out, const char *line, size_t len) {
    const bool stuffed = len > 0 && line[0] == '.';
    if (len + (stuffed ? 1 : 0) > S5MP_REPLY_TEXT_MAX) {
        return false;
    }
    char raw[S5MP_REPLY_TEXT_MAX + 2];
    size_t used = 0;
    if (stuffed) {
        raw[used++] = '.';
    }
    for (size_t i = 0; i < len; i++) {
        unsigned char byte = (unsigned char)line[i];
        raw[used++] = (byte == '\r' || byte == '\n' || byte == '\0') ? '?' : (char)byte;
    }
    raw[used++] = '\r';
    raw[used++] = '\n';
    return append_bytes(out, raw, used);
}

bool mgmt_wire_body_end(buffer *out) {
    return append_bytes(out, ".\r\n", 3);
}
