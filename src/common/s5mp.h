#ifndef PROXYSOCKS5_COMMON_S5MP_H
#define PROXYSOCKS5_COMMON_S5MP_H

#define S5MP_VERSION_TOKEN  "S5MP/1"
#define S5MP_DEFAULT_PORT   8080
#define S5MP_LINE_MAX       512  /* Request line including its terminator. */
#define S5MP_REPLY_TEXT_MAX 1024 /* Reply line after dot-stuffing, excluding CRLF. */
#define S5MP_BODY_LINES_MAX 1000
#define S5MP_CRED_MAX       255

#endif
