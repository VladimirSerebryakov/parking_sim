#define _POSIX_C_SOURCE 200809L
#include "client.h"
#include "snapshot.h"
#include "sim_clock.h"
#include "io.h"
#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

volatile sig_atomic_t udp_interrupted;
static void interrupted(int sig) { udp_interrupted = sig; }
int udp_signals(void) {
    struct sigaction action = { .sa_handler = interrupted };
    sigemptyset(&action.sa_mask);
    return sigaction(SIGINT, &action, NULL) < 0 || sigaction(SIGTERM, &action, NULL) < 0 ? -1 : 0;
}
void client_print(const char *text) { write_all(STDOUT_FILENO, text, strlen(text)); }
int text_numbers(const char *text, long long *values, size_t count) {
    for (size_t i = 0; i < count; i++) {
        while (*text == ' ') text++;
        if (!*text || (*text != '-' && (*text < '0' || *text > '9'))) { errno = EPROTO; return -1; }
        char *end; errno = 0; values[i] = strtoll(text, &end, 10);
        if (errno || end == text || (*end && *end != ' ')) { errno = EPROTO; return -1; }
        text = end;
    }
    while (*text == ' ') text++;
    if (*text) { errno = EPROTO; return -1; }
    return 0;
}
int client_send(Client *c, uint32_t type, const char *body) {
    size_t size = strlen(body);
    if (size > UDP_BODY || c->seq == UINT32_MAX) { errno = EOVERFLOW; return -1; }
    // Прикладная команда может заменить незавершённый служебный опрос.
    // Его поздний ответ будет отброшен по seq; модель от PING не меняется.
    if (c->pending && c->request.type != NET_PING && c->request.type != NET_SNAPSHOT && type != NET_DETACH && type != NET_ACK) {
        errno = EBUSY; return -1;
    }
    c->request = (Datagram){ .type = type, .seq = ++c->seq, .server = c->session, .client = c->nonce,
        .token = c->token, .size = size };
    memcpy(c->request.body, body, size + 1);
    c->pending = true; c->request_at = monotonic_ns(); c->retry_at = 0; c->retry_ms = 100;
    return 0;
}
static bool addressed(const Client *c, const Datagram *in) {
    if (in->client != c->nonce || !in->server) return false;
    if (c->session) return in->server == (uint64_t)c->session && in->token == c->token;
    return in->type == NET_WELCOME || in->type == NET_ERROR || in->type == NET_STOP;
}
static int retry(Client *c) {
    long long now = monotonic_ns();
    if (c->pending && now - c->request_at >= UDP_TIMEOUT_NS) { errno = ETIMEDOUT; return -1; }
    if (!c->pending || now < c->retry_at) return 0;
    if (udp_send(c->fd, NULL, &c->request) < 0 && (c->session || errno != ECONNREFUSED)) return -1;
    c->retry_at = now + (long long)(c->retry_ms + c->nonce % 17) * 1000000LL;
    if (c->retry_ms < 800) c->retry_ms *= 2;
    return 0;
}
static void poll_socket(int fd, int wait_ms) {
    struct pollfd descriptor = { .fd = fd, .events = POLLIN };
    poll(&descriptor, 1, wait_ms);
}
static void finish_exchange(Client *c, uint32_t type, int timeout_ms) {
    c->pending = false;
    if (client_send(c, type, "") < 0) return;
    long long end = monotonic_ns() + (long long)timeout_ms * 1000000LL;
    while (monotonic_ns() < end) {
        if (retry(c) < 0) break;
        Datagram in;
        int rc = udp_receive(c->fd, &in, NULL);
        if (rc < 0) break;
        if (rc == 1 && addressed(c, &in) && in.type == NET_ACK && in.seq == c->seq) break;
        if (rc == 1 && addressed(c, &in) && in.type == NET_STOP && type == NET_DETACH) {
            // STOP может пересечься с собственным отключением. Уже завершённому
            // клиенту остаётся подтвердить остановку тем же обменом.
            c->stopped = true; c->stop_ack_sent = true;
            c->pending = false;
            if (client_send(c, NET_ACK, "") < 0) break;
            type = NET_ACK;
        }
        poll_socket(c->fd, 10);
    }
    c->pending = false;
}
void client_ack_stop(Client *c) {
    if (!c->stopped || c->stop_ack_sent) return;
    c->stop_ack_sent = true;
    finish_exchange(c, NET_ACK, 700);
}
int client_next(Client *c, NetFrame *out, int wait_ms) {
    long long now = monotonic_ns();
    if (now - c->last_input > UDP_TIMEOUT_NS) { errno = ETIMEDOUT; return -1; }
    if (!c->pending && c->session && !c->stopped && now >= c->next_poll) {
        char body[80] = "";
        uint32_t type = NET_PING;
        if (c->role == ROLE_MONITOR) {
            type = NET_SNAPSHOT;
            snprintf(body, sizeof(body), "%llu %zu", (unsigned long long)c->snapshot_id, c->snapshot_offset);
        }
        if (client_send(c, type, body) < 0) return -1;
    }
    if (retry(c) < 0) return -1;
    poll_socket(c->fd, wait_ms);
    // Не даём потоку старых/чужих пакетов отложить проверку сроков.
    for (int count = 0; count < 32; count++) {
        Datagram in;
        int rc = udp_receive(c->fd, &in, NULL);
        if (rc < 0) return !c->session && errno == ECONNREFUSED ? 0 : -1;
        if (!rc) return 0;
        if (!addressed(c, &in)) continue;
        if (in.type == NET_STOP) {
            c->session = in.server; c->token = in.token; c->stopped = true; c->pending = false;
            if (in.size >= sizeof(c->summary)) { errno = EPROTO; return -1; }
            memcpy(c->summary, in.body, in.size + 1); client_print(c->summary);
            if (!c->defer_stop_ack) client_ack_stop(c);
            return 2;
        }
        if (!c->pending || in.seq != c->request.seq) continue;
        c->last_input = monotonic_ns(); c->pending = false;
        int ms = c->tick_ms;
        if (ms < 50) ms = 50;
        if (ms > 500) ms = 500;
        if (c->role == ROLE_GENERATOR) ms = 1000;
        c->next_poll = c->last_input + (long long)ms * 1000000LL;
        if (in.type == NET_ERROR) {
            client_print("Ошибка сервера: "); client_print(in.body); client_print("\n"); errno = EPROTO; return -1;
        }
        if (in.type == NET_PONG) return 0;
        if (in.type == NET_SNAPSHOT) return client_snapshot(c, &in, out);
        out->body = malloc(in.size + 1);
        if (!out->body) return -1;
        out->type = in.type; out->seq = in.seq; out->size = in.size;
        memcpy(out->body, in.body, in.size + 1);
        // WELCOME передаёт серверное поколение только после проверки client_open.
        if (!c->session && in.type == NET_WELCOME) { c->session = in.server; c->token = in.token; }
        return 1;
    }
    return 0;
}
int client_open(Client *c, const char *host, const char *port, int role, int id) {
    *c = (Client){ .fd = -1, .id = id, .role = role, .nonce = udp_nonce(), .last_input = monotonic_ns() };
    if (!c->nonce) return -1;
    c->fd = udp_socket(host, port, false);
    if (c->fd < 0) return -1;
    char hello[64]; snprintf(hello, sizeof(hello), "%d %d", role, id);
    if (client_send(c, NET_HELLO, hello) < 0) goto fail;
    while (!udp_interrupted) {
        NetFrame f;
        int rc = client_next(c, &f, 10);
        if (rc < 0) goto fail;
        if (rc == 2) { errno = ECANCELED; goto fail; }
        if (rc == 1) {
            long long v[6];
            bool valid = f.type == NET_WELCOME && f.seq == 1 && c->token && text_numbers(f.body, v, 6) == 0 &&
                v[0] == id && v[1] >= 0 && v[1] <= 2 && v[2] >= 1 && v[2] <= 2147483647 &&
                v[3] >= 0 && v[3] <= 4096 && v[4] >= 0 && (unsigned long long)v[4] <= UINT32_MAX &&
                v[5] > 0 && v[5] == c->session;
            net_frame_free(&f);
            if (!valid) { errno = EPROTO; goto fail; }
            c->type = (int)v[1]; c->tick_ms = (int)v[2]; c->total = (int)v[3];
            c->next_poll = 0; return 0;
        }
    }
    errno = ECANCELED;
fail:
    { int saved = errno; client_close(c); errno = saved; return -1; }
}
void client_detach(Client *c) {
    if (!c->stopped && c->fd >= 0) finish_exchange(c, NET_DETACH, 700);
}
void client_close(Client *c) {
    if (c->fd >= 0) close(c->fd);
    c->fd = -1; free(c->snapshot); c->snapshot = NULL;
}
