#ifndef PROTOCOL_H
#define PROTOCOL_H

#include <stddef.h>
#include <stdint.h>

enum {
    MSG_CHAT = 1
};
//Reads the exact number of bytes from a socket; returns 1 on success, 0 on disconnect, -1 on error. 
int recv_all(int fd, void *buf, size_t len);
//Sends all requested bytes to a socket; returns 1 on success, -1 on error.
int send_all(int fd, const void *buf, size_t len);
//Sends one complete message frame (length, type, payload); returns 1 on success, -1 on error.
int send_frame(int fd, uint8_t type, const char *payload, uint32_t payload_len);
///Receives one complete message frame and allocates payload memory; returns 1 on success, 0 on EOF, -1 on error.
int recv_frame(int fd, uint8_t *type_out, char **payload_out, uint32_t *payload_len_out);

#endif
