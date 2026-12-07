#ifndef PARKING_UDP_NET_H
#define PARKING_UDP_NET_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <netinet/in.h>

#define UDP_MAGIC UINT32_C(0x504b3501)
#define UDP_HEADER 40U
#define UDP_DATAGRAM 1200U
#define UDP_BODY (UDP_DATAGRAM - UDP_HEADER)
#define UDP_SNAPSHOT_MAX (1024U * 1024U)
#define UDP_TIMEOUT_NS 5000000000LL
#define UDP_CHUNK 1024U
typedef enum {
    NET_HELLO = 1, NET_WELCOME, NET_ARRIVE, NET_STATE, NET_LEAVE,
    NET_PLAN, NET_PLAN_REPLY, NET_SNAPSHOT, NET_STOP, NET_ACK,
    NET_DETACH, NET_ERROR, NET_PING, NET_PONG
} NetType;
typedef struct {
    uint32_t type, seq; // Команда и её номер; 0 только у STOP
    uint64_t server, client, token; // Экземпляр сервера, nonce клиента, выданный сервером токен
    size_t size; // Число байтов полезной части
    char body[UDP_BODY + 1]; // Локальный текст с дополнительным NUL
} Datagram;
// Интерфейс событий совпадает с part4, поэтому роли используют прежние исходники.
typedef struct {
    uint32_t type, seq;
    size_t size;
    char *body;
} NetFrame;
int udp_encode(const Datagram *p, unsigned char *wire, size_t capacity);
int udp_decode(Datagram *p, const unsigned char *wire, size_t size);
int udp_receive(int fd, Datagram *p, struct sockaddr_in *address); // 1 пакет, 0 EAGAIN/неверный пакет, -1 ошибка
int udp_send(int fd, const struct sockaddr_in *address, const Datagram *p);
int udp_socket(const char *host, const char *port, bool server);
uint64_t udp_nonce(void);
int net_number(const char *text, int low, int high, int *value);
void net_frame_free(NetFrame *f);
#endif
