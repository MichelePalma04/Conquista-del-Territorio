#include "protocol.h"

#include <arpa/inet.h>
#include <errno.h>
#include <sys/socket.h>

ssize_t send_all(int fd, const void *buf, size_t len){
    const char *ptr = (const char *)buf;
    size_t total_sent = 0;

    while(total_sent < len){
        ssize_t n = send(fd, ptr + total_sent, len - total_sent, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        if (n == 0) {
            return -1;
        }
        total_sent += (size_t)n;
    }

    return (ssize_t)total_sent;
}

ssize_t recv_all(int fd, void *buf, size_t len) {
    char *ptr = (char *)buf;
    size_t total_rcvd = 0;

    while (total_rcvd < len) {
        ssize_t n = recv(fd, ptr + total_rcvd, len - total_rcvd, 0);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        if (n == 0) {
            /* EOF: se non abbiamo ancora letto byte del frame ritorna 0, altrimenti frame troncato */
            if (total_rcvd == 0) {
                return 0;
            }
            return -1;
        }
        total_rcvd += (size_t)n;
    }

    return (ssize_t)total_rcvd;
}

int send_packet(int fd, uint32_t type, uint32_t owned_cells, uint32_t time_left, const void *payload, uint32_t payload_len) {
    PacketHeader net_hdr;

    if (payload_len >= MAX_LEN_PAYLOAD) {
        return -1;
    }
    if (payload_len > 0 && payload == NULL) {
        return -1;
    }

    net_hdr.type        = htonl(type);
    net_hdr.payload_len = htonl(payload_len);
    net_hdr.owned_cells = htonl(owned_cells);
    net_hdr.time_left   = htonl(time_left);

    if (send_all(fd, &net_hdr, sizeof(PacketHeader)) != (ssize_t)sizeof(PacketHeader)) {
        return -1;
    }

    if (payload_len > 0) {
        if (send_all(fd, payload, (size_t)payload_len) != (ssize_t)payload_len) {
            return -1;
        }
    }

    return 0;
}

int recv_packet(int fd, PacketHeader *out_hdr, char *payload_buf, size_t buf_size) {
    PacketHeader net_hdr;
    ssize_t r;

    if (out_hdr == NULL) {
        return -1;
    }

    r = recv_all(fd, &net_hdr, sizeof(PacketHeader));
    if (r == 0) {
        return 0; /* EOF pulito */
    }
    if (r != (ssize_t)sizeof(PacketHeader)) {
        return -1;
    }

    out_hdr->type        = ntohl(net_hdr.type);
    out_hdr->payload_len = ntohl(net_hdr.payload_len);
    out_hdr->owned_cells = ntohl(net_hdr.owned_cells);
    out_hdr->time_left   = ntohl(net_hdr.time_left);

    if (out_hdr->payload_len >= MAX_LEN_PAYLOAD) {
        return -1;
    }

    if (out_hdr->payload_len > 0) {
        if (payload_buf == NULL || (size_t)out_hdr->payload_len >= buf_size) {
            return -1;
        }
        r = recv_all(fd, payload_buf, (size_t)out_hdr->payload_len);
        if (r != (ssize_t)out_hdr->payload_len) {
            return -1;
        }
        payload_buf[out_hdr->payload_len] = '\0';
    } else if (payload_buf != NULL && buf_size > 0) {
        payload_buf[0] = '\0';
    }

    return 1;
}

