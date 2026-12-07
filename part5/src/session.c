#include "server.h"
#include "snapshot.h"
#include "sim_clock.h"
#include "io.h"
#include <stdio.h>
#include <string.h>

static bool same_address(const struct sockaddr_in *a, const struct sockaddr_in *b) {
    return a->sin_family == b->sin_family && a->sin_port == b->sin_port && a->sin_addr.s_addr == b->sin_addr.s_addr;
}
static bool active(const Server *s, int role, int id) {
    for (int i = 0; i < UDP_MAX_PEERS; i++)
        if (s->peers[i].active && s->peers[i].role == role && s->peers[i].id == id) return true;
    return false;
}
void server_expire(Server *s, long long now) {
    for (int i = 0; i < UDP_MAX_PEERS; i++) {
        Peer *p = &s->peers[i];
        if (p->used && now - p->last_input > UDP_TIMEOUT_NS) {
            server_release_snapshot(s, p); p->active = false;
            // Ещё один срок сохраняем tombstone: поздний HELLO не оживляет это поколение.
            if (now - p->last_input > 2 * UDP_TIMEOUT_NS) *p = (Peer){0};
        }
    }
}
static void car_state(Server *s, Peer *p, Datagram *out) {
    out->type = NET_STATE; model_state(&s->model, p->id, out->body, sizeof(out->body));
}
bool server_request(Server *s, const struct sockaddr_in *address, const Datagram *in, Datagram *out) {
    if (!in->client || !in->seq || (in->server && in->server != s->session)) return false;
    *out = (Datagram){ .type = NET_ERROR, .seq = in->seq, .server = s->session, .client = in->client, .token = in->token };
    Peer *p = NULL;
    for (int i = 0; i < UDP_MAX_PEERS; i++) if (s->peers[i].used && s->peers[i].nonce == in->client &&
        same_address(&s->peers[i].address, address)) { p = &s->peers[i]; break; }
    // В финальной фазе даже ещё не зарегистрированные дети генератора получают STOP.
    if (s->stopping_at) {
        if (p && in->token == p->token && in->server == s->session && in->type == NET_ACK && !in->size) {
            p->stopped = true; out->type = NET_ACK;
        } else if (in->type == NET_ACK && !in->size && in->server == s->session) out->type = NET_ACK;
        else { out->type = NET_STOP; strcpy(out->body, s->summary); }
        out->size = strlen(out->body); return true;
    }
    bool hello = in->type == NET_HELLO && in->seq == 1 && !in->server && !in->token;
    if (hello && !p) {
        long long v[2];
        if (text_numbers(in->body, v, 2) < 0 || v[0] < ROLE_CAR || v[0] > ROLE_MONITOR ||
            (v[0] == ROLE_CAR ? v[1] < 1 || v[1] > s->model.parking.state->total_cars : v[1] != 0)) {
            strcpy(out->body, "Неверная роль или номер автомобиля"); goto done;
        }
        if (v[0] != ROLE_MONITOR && active(s, (int)v[0], (int)v[1])) {
            strcpy(out->body, "Этот участник уже подключён"); goto done;
        }
        for (int i = 0; i < UDP_MAX_PEERS; i++) if (!s->peers[i].used) { p = &s->peers[i]; break; }
        if (!p) { strcpy(out->body, "Таблица участников заполнена"); goto done; }
        *p = (Peer){ .used = true, .active = true, .role = (int)v[0], .id = (int)v[1],
            .nonce = in->client, .token = ++s->next_token, .address = *address };
    } else if (!p || (!hello && (in->server != s->session || in->token != p->token))) return false;
    out->token = p->token;
    if (!p->active && in->type != NET_DETACH) {
        strcpy(out->body, "Подключение завершено; запустите клиент заново"); goto done;
    }
    // Дубликат должен совпадать целиком. Старые номера не меняют ни кэш, ни модель.
    if (in->seq == p->request.seq) {
        if (in->type != p->request.type || in->size != p->request.size || memcmp(in->body, p->request.body, in->size)) return false;
        if (p->active) p->last_input = monotonic_ns();
        *out = p->reply; return true;
    }
    if (in->seq < p->request.seq) return false;
    if (!p->active) { strcpy(out->body, "Подключение завершено; запустите клиент заново"); goto done; }
    p->last_input = monotonic_ns();
    if (hello) {
        out->type = NET_WELCOME;
        int type = p->role == ROLE_CAR ? s->model.parking.cars[p->id - 1].type : 0;
        snprintf(out->body, sizeof(out->body), "%d %d %d %d %u %llu", p->id, type,
            s->model.parking.state->params.tick_ms, s->model.parking.state->total_cars,
            s->model.parking.state->params.seed, (unsigned long long)s->session);
        if (p->role == ROLE_GENERATOR) model_start(&s->model);
    } else if (in->type == NET_DETACH && !in->size) {
        p->active = false; server_release_snapshot(s, p); out->type = NET_ACK;
    } else if (in->type == NET_PING && !in->size) {
        if (p->role == ROLE_CAR) car_state(s, p, out);
        else out->type = NET_PONG;
    } else if (in->type == NET_ARRIVE && p->role == ROLE_CAR) {
        long long v[2];
        if (text_numbers(in->body, v, 2) < 0 || v[0] != p->id || v[1] < 0 || v[1] > 2 ||
            model_arrive(&s->model, p->id, (int)v[1]) < 0) strcpy(out->body, "Неверные номер или тип при прибытии");
        else { model_advance(&s->model); car_state(s, p, out); }
    } else if (in->type == NET_LEAVE && !in->size && p->role == ROLE_CAR) {
        model_advance(&s->model); car_state(s, p, out);
    } else if (in->type == NET_PLAN && p->role == ROLE_GENERATOR) {
        int id;
        if (net_number(in->body, 1, s->model.parking.state->total_cars, &id) < 0) strcpy(out->body, "Неверный номер плана");
        else {
            ModelCar *slot = &s->model.slots[id - 1]; out->type = NET_PLAN_REPLY;
            snprintf(out->body, sizeof(out->body), "%d %d %d %d %d", id, slot->interval,
                slot->arrived, slot->finished, active(s, ROLE_CAR, id));
        }
    } else if (in->type == NET_SNAPSHOT && p->role == ROLE_MONITOR) server_snapshot(s, p, in, out);
    else strcpy(out->body, "Недопустимая команда для этой роли");
    out->size = strlen(out->body); p->request = *in; p->reply = *out;
    return true;
done:
    out->size = strlen(out->body); return true;
}
void server_stop(Server *s, const char *reason) {
    if (s->stopping_at) return;
    s->stopping_at = monotonic_ns();
    record_event(&s->model.parking, "%s", reason); model_stop(&s->model);
    model_summary(&s->model, reason, s->summary, sizeof(s->summary));
    client_print(s->summary); write_all(s->model.parking.log_fd, s->summary, strlen(s->summary));
    for (int i = 0; i < UDP_MAX_PEERS; i++) server_release_snapshot(s, &s->peers[i]);
}
