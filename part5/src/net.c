#define _POSIX_C_SOURCE 200809L
#include "net.h"
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <unistd.h>

static void put32(unsigned char *p, uint32_t n) { n = htonl(n); memcpy(p, &n, 4); }
static uint32_t get32(const unsigned char *p) { uint32_t n; memcpy(&n, p, 4); return ntohl(n); }
static void put64(unsigned char *p, uint64_t n) { put32(p, (uint32_t)(n >> 32)); put32(p + 4, (uint32_t)n); }
static uint64_t get64(const unsigned char *p) { return ((uint64_t)get32(p) << 32) | get32(p + 4); }
int udp_encode(const Datagram *p, unsigned char *wire, size_t capacity) {
    if (p->type < NET_HELLO || p->type > NET_PONG || p->size > UDP_BODY ||
        capacity < UDP_HEADER + p->size || memchr(p->body, 0, p->size)) { errno = EINVAL; return -1; }
    put32(wire, UDP_MAGIC); put32(wire + 4, p->type); put32(wire + 8, (uint32_t)p->size); put32(wire + 12, p->seq);
    put64(wire + 16, p->server); put64(wire + 24, p->client); put64(wire + 32, p->token);
    memcpy(wire + UDP_HEADER, p->body, p->size);
    return (int)(UDP_HEADER + p->size);
}
int udp_decode(Datagram *p, const unsigned char *wire, size_t size) {
    if (size < UDP_HEADER || size > UDP_DATAGRAM || get32(wire) != UDP_MAGIC) { errno = EPROTO; return -1; }
    uint32_t type = get32(wire + 4), body = get32(wire + 8);
    if (type < NET_HELLO || type > NET_PONG || body != size - UDP_HEADER || memchr(wire + UDP_HEADER, 0, body)) {
        errno = EPROTO; return -1;
    }
    *p = (Datagram){ .type = type, .seq = get32(wire + 12), .server = get64(wire + 16),
        .client = get64(wire + 24), .token = get64(wire + 32), .size = body };
    memcpy(p->body, wire + UDP_HEADER, body); p->body[body] = 0;
    return 0;
}
int udp_receive(int fd, Datagram *p, struct sockaddr_in *address) {
    unsigned char wire[UDP_DATAGRAM];
    struct iovec buffer = { .iov_base = wire, .iov_len = sizeof(wire) };
    struct msghdr message = { .msg_name = address, .msg_namelen = address ? sizeof(*address) : 0,
        .msg_iov = &buffer, .msg_iovlen = 1 };
    ssize_t n = recvmsg(fd, &message, 0);
    if (n < 0) return errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK ? 0 : -1;
    if ((message.msg_flags & MSG_TRUNC) || udp_decode(p, wire, (size_t)n) < 0) return 0;
    return 1;
}
int udp_send(int fd, const struct sockaddr_in *address, const Datagram *p) {
    unsigned char wire[UDP_DATAGRAM];
    int size = udp_encode(p, wire, sizeof(wire));
    if (size < 0) return -1;
    ssize_t n = sendto(fd, wire, (size_t)size, MSG_NOSIGNAL,
        (const struct sockaddr *)address, address ? sizeof(*address) : 0);
    if (n < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)) return 0;
    if (n != size) { if (n >= 0) errno = EIO; return -1; }
    return 0;
}
int net_number(const char *text, int low, int high, int *value) {
    char *end; errno = 0;
    long n = strtol(text, &end, 10);
    if (errno || !*text || *end || n < low || n > high) { errno = EINVAL; return -1; }
    *value = (int)n; return 0;
}
int udp_socket(const char *host, const char *port, bool server) {
    int number;
    if (net_number(port, 1, 65535, &number) < 0) return -1;
    struct addrinfo hints = { .ai_family = AF_INET, .ai_socktype = SOCK_DGRAM }, *list;
    if (getaddrinfo(host, port, &hints, &list)) { errno = EINVAL; return -1; }
    int fd = -1, saved = EADDRNOTAVAIL;
    for (struct addrinfo *a = list; a; a = a->ai_next) {
        fd = socket(a->ai_family, a->ai_socktype, a->ai_protocol);
        if (fd < 0) { saved = errno; continue; }
        // Без SO_REUSEADDR: два UDP-сервера не должны разделять один порт.
        if (fcntl(fd, F_SETFL, O_NONBLOCK) == 0 && fcntl(fd, F_SETFD, FD_CLOEXEC) == 0 &&
            (server ? bind(fd, a->ai_addr, a->ai_addrlen) : connect(fd, a->ai_addr, a->ai_addrlen)) == 0) break;
        saved = errno; close(fd); fd = -1;
    }
    freeaddrinfo(list); if (fd < 0) errno = saved;
    return fd;
}
uint64_t udp_nonce(void) {
    uint64_t value;
    ssize_t n;
    do { n = getrandom(&value, sizeof(value), 0); } while (n < 0 && errno == EINTR);
    if (n != sizeof(value)) { if (n >= 0) errno = EIO; return 0; }
    // Положительное значение также помещается в текстовые поля прежнего WELCOME.
    value &= INT64_MAX;
    return value ? value : 1;
}
void net_frame_free(NetFrame *f) { free(f->body); f->body = NULL; }
