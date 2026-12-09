#include "ctl_reply.h"

#include <string.h>

void ctl_reply_start(struct ctl_reply *r, bool multiline_if_ok) {
    *r = (struct ctl_reply){.multiline_if_ok = multiline_if_ok};
}

static enum ctl_reply_event completed_line(struct ctl_reply *r, const char **text, size_t *len) {
    if (r->len != 0 && r->line[r->len - 1] == '\r') {
        r->len--;
    }
    r->line[r->len] = '\0';
    r->ready = true;

    if (r->in_body) {
        if (r->len == 1 && r->line[0] == '.') {
            r->done = true;
            return CTL_REPLY_END;
        }
        size_t skip = r->len != 0 && r->line[0] == '.' ? 1 : 0;
        if ((skip && (r->len < 2 || r->line[1] != '.')) || ++r->body_lines > S5MP_BODY_LINES_MAX) {
            return CTL_REPLY_ERROR;
        }
        *text = r->line + skip;
        *len = r->len - skip;
        return CTL_REPLY_LINE;
    }

    size_t prefix;
    if (r->len >= 3 && memcmp(r->line, "+OK", 3) == 0 && (r->len == 3 || r->line[3] == ' ')) {
        r->ok = true;
        prefix = r->len == 3 ? 3 : 4;
    } else if (r->len > 5 && memcmp(r->line, "-ERR ", 5) == 0 && r->line[5] != ' ') {
        prefix = 5;
    } else {
        return CTL_REPLY_ERROR;
    }
    *text = r->line + prefix;
    *len = r->len - prefix;
    r->in_body = r->ok && r->multiline_if_ok;
    r->done = !r->in_body;
    return CTL_REPLY_STATUS;
}

enum ctl_reply_event ctl_reply_feed(struct ctl_reply *r, buffer *in, const char **text,
                                    size_t *len) {
    *text = NULL;
    *len = 0;
    if (r->failed) {
        return CTL_REPLY_ERROR;
    }
    if (r->done) {
        return CTL_REPLY_END;
    }
    if (r->ready) {
        r->len = 0;
        r->ready = false;
    }
    uint8_t byte;
    while (buffer_read(in, &byte)) {
        if (byte == '\n') {
            enum ctl_reply_event event = completed_line(r, text, len);
            r->failed = event == CTL_REPLY_ERROR;
            return event;
        }
        if (byte == 0 || (r->len != 0 && r->line[r->len - 1] == '\r') ||
            r->len == sizeof(r->line) || (r->len == S5MP_REPLY_TEXT_MAX && byte != '\r')) {
            r->failed = true;
            return CTL_REPLY_ERROR;
        }
        r->line[r->len++] = (char)byte;
    }
    return CTL_REPLY_NEED_MORE;
}
