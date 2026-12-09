#ifndef PROXYSOCKS5_CLIENT_CTL_REPLY_H
#define PROXYSOCKS5_CLIENT_CTL_REPLY_H

#include "common/buffer.h"
#include "common/s5mp.h"

enum ctl_reply_event {
    CTL_REPLY_NEED_MORE,
    CTL_REPLY_STATUS,
    CTL_REPLY_LINE,
    CTL_REPLY_END,
    CTL_REPLY_ERROR
};

struct ctl_reply {
    bool multiline_if_ok, ok, in_body, done;
    bool ready, failed;
    char line[S5MP_REPLY_TEXT_MAX + 1];
    size_t len, body_lines;
};

void ctl_reply_start(struct ctl_reply *r, bool multiline_if_ok);
/* Returned text is borrowed until the next feed. Single-line STATUS is followed by END. */
enum ctl_reply_event ctl_reply_feed(struct ctl_reply *r, buffer *in, const char **text,
                                    size_t *len);

#endif
