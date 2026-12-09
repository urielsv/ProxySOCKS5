#ifndef PROXYSOCKS5_MGMT_LINE_H
#define PROXYSOCKS5_MGMT_LINE_H

#include "common/buffer.h"
#include "common/s5mp.h"

enum mgmt_line_event { MGMT_LINE_NEED_MORE, MGMT_LINE_READY, MGMT_LINE_TOO_LONG };

struct mgmt_line {
    char data[S5MP_LINE_MAX];
    size_t len;
    bool discarding;
    bool ready;
};

void mgmt_line_init(struct mgmt_line *line);
enum mgmt_line_event mgmt_line_feed(struct mgmt_line *line, buffer *in);
/* After READY until the next feed or wipe. The returned slice excludes one trailing CR. */
const char *mgmt_line_text(const struct mgmt_line *line, size_t *len);
void mgmt_line_wipe(struct mgmt_line *line);

#endif
