#ifndef PARKING_UDP_CLIENT_H
#define PARKING_UDP_CLIENT_H
#include "net.h"
#include <signal.h>
enum { ROLE_CAR = 1, ROLE_GENERATOR = 2, ROLE_MONITOR = 3 };
typedef struct {
    int fd, role, id, type, tick_ms, total; // Сокет и параметры роли
    long long session; // Положительный идентификатор; тип сохранён для вывода роли part4
    uint64_t nonce, token; // Поколение клиента и выданный сервером токен
    uint32_t seq;
    Datagram request; // Единственный ожидающий ответа запрос
    bool pending, stopped, defer_stop_ack, stop_ack_sent;
    long long retry_at, request_at, last_input, next_poll;
    unsigned int retry_ms; // Увеличивается от 100 до 800 мс
    char *snapshot; // Невидимый до полной сборки снимок
    size_t snapshot_size, snapshot_offset;
    uint64_t snapshot_id;
    char summary[1024];
} Client;
extern volatile sig_atomic_t udp_interrupted;
int udp_signals(void);
int text_numbers(const char *text, long long *values, size_t count);
int client_open(Client *c, const char *host, const char *port, int role, int id);
int client_send(Client *c, uint32_t type, const char *body);
int client_next(Client *c, NetFrame *f, int wait_ms);
void client_detach(Client *c);
void client_ack_stop(Client *c);
void client_close(Client *c);
void client_print(const char *text);
int car_drive(Client *c);
#endif
