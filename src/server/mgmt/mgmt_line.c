#include "mgmt_line.h"

void mgmt_line_init(struct mgmt_line *line) {
    *line = (struct mgmt_line){0};
}

enum mgmt_line_event mgmt_line_feed(struct mgmt_line *line, buffer *in) {
    if (line->ready) {
        line->len = 0;
        line->ready = false;
    }

    uint8_t byte;
    while (buffer_read(in, &byte)) {
        if (line->discarding) {
            line->discarding = byte != '\n';
        } else if (byte == '\n') {
            if (line->len != 0 && line->data[line->len - 1] == '\r') {
                line->len--;
            }
            line->ready = true;
            return MGMT_LINE_READY;
        } else if (line->len == S5MP_LINE_MAX - 1) {
            mgmt_line_wipe(line);
            line->discarding = true;
            return MGMT_LINE_TOO_LONG;
        } else {
            ((unsigned char *)line->data)[line->len++] = byte;
        }
    }
    return MGMT_LINE_NEED_MORE;
}

const char *mgmt_line_text(const struct mgmt_line *line, size_t *len) {
    *len = line->ready ? line->len : 0;
    return line->data;
}

void mgmt_line_wipe(struct mgmt_line *line) {
    volatile unsigned char *bytes = (volatile unsigned char *)line->data;
    for (size_t i = 0; i < sizeof(line->data); i++) {
        bytes[i] = 0;
    }
    line->len = 0;
    line->ready = false;
}
