#ifndef PARKING_UDP_SERVER_H
#define PARKING_UDP_SERVER_H
#include "client.h"
#include "model.h"
#define UDP_MAX_PEERS 1024
#define UDP_SNAPSHOT_BUDGET (16U * UDP_SNAPSHOT_MAX)
typedef struct {
    bool used, active, stopped; // Неактивная запись временно хранит последний ответ
    int role, id;
    struct sockaddr_in address;
    uint64_t nonce, token;
    long long last_input, stop_at;
    Datagram request, reply; // Только последняя пара: клиент работает stop-and-wait
    char *snapshot;
    size_t snapshot_size;
    uint64_t snapshot_id;
} Peer;
typedef struct {
    Model model;
    Peer *peers;
    int fd;
    uint64_t session, next_token, next_snapshot;
    long long stopping_at;
    size_t snapshot_bytes;
    char summary[1024];
} Server;
void server_expire(Server *s, long long now);
void server_release_snapshot(Server *s, Peer *p);
// Возвращает готовый ответ; повтор команды возвращает сохранённый ответ без изменений модели.
bool server_request(Server *s, const struct sockaddr_in *address, const Datagram *in, Datagram *out);
void server_stop(Server *s, const char *reason);
#endif
