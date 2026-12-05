#ifndef PROTOCOL_H
#define PROTOCOL_H

#include <stddef.h>
#include <stdint.h>

enum {
    MSG_CHAT = 1
};

int recv_all(int fd, void *buf, size_t len);
int send_all(int fd, const void *buf, size_t len);
int send_frame(int fd, uint8_t type, const char *payload, uint32_t payload_len);
int recv_frame(int fd, uint8_t *type_out, char **payload_out, uint32_t *payload_len_out);

#endif
