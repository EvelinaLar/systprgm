#include "protocol.h"

#include <arpa/inet.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#define MAX_PAYLOAD_LEN 65536

//Reads the exact number of bytes from the TCP socket so split incoming chunks are combined into one whole read.
int recv_all(int fd, void *buf, size_t len) {
    uint8_t *p = (uint8_t *)buf;
    size_t got = 0;

    while (got < len) {
        ssize_t n = recv(fd, p + got, len - got, 0);
        if (n == 0) {
            return 0;
        }
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        got += (size_t)n;
    }
    return 1;
}
//Sends all requested bytes over the TCP socket so partial writes do not cut off a message.
int send_all(int fd, const void *buf, size_t len) {
    const uint8_t *p = (const uint8_t *)buf;
    size_t sent = 0;

    while (sent < len) {
        ssize_t n = send(fd, p + sent, len - sent, 0);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        sent += (size_t)n;
    }
    return 1;
}
///Sends one complete message frame over TCP: payload length, message type, and then the message bytes.
int send_frame(int fd, uint8_t type, const char *payload, uint32_t payload_len) {
    if (payload_len > MAX_PAYLOAD_LEN) {
        return -1;
    }

    uint32_t net_len = htonl(payload_len);
    if (send_all(fd, &net_len, sizeof(net_len)) <= 0) {
        return -1;
    }
    if (send_all(fd, &type, sizeof(type)) <= 0) {
        return -1;
    }
    if (payload_len > 0 && send_all(fd, payload, payload_len) <= 0) {
        return -1;
    }
    return 1;
}
//Receives one complete message frame from TCP, allocates memory for the payload, and null-terminates it.
int recv_frame(int fd, uint8_t *type_out, char **payload_out, uint32_t *payload_len_out) {
    uint32_t net_len = 0;
    int r = recv_all(fd, &net_len, sizeof(net_len));
    if (r <= 0) {
        return r;
    }

    uint32_t len = ntohl(net_len);
    if (len > MAX_PAYLOAD_LEN) {
        return -1;
    }

    uint8_t type = 0;
    r = recv_all(fd, &type, sizeof(type));
    if (r <= 0) {
        return r;
    }

    char *buf = malloc((size_t)len + 1);
    if (!buf) {
        return -1;
    }

    if (len > 0) {
        r = recv_all(fd, buf, len);
        if (r <= 0) {
            free(buf);
            return r;
        }
    }
    buf[len] = '\0';

    *type_out = type;
    *payload_out = buf;
    *payload_len_out = len;
    return 1;
}
