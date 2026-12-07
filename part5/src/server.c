#include "server.h"
#include "io.h"
#include "sim_clock.h"
#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int serve(Server *s) {
    for (;;) {
        long long now = monotonic_ns();
        server_expire(s, now);
        if (!s->stopping_at) {
            model_advance(&s->model);
            ParkingState *state = s->model.parking.state;
            if (udp_interrupted) server_stop(s, udp_interrupted == SIGINT ? "СИМУЛЯЦИЯ ПРЕРВАНА (Ctrl+C)" : "СИМУЛЯЦИЯ ПРЕРВАНА (SIGTERM)");
            else if (model_done(&s->model)) server_stop(s, "СИМУЛЯЦИЯ ЗАВЕРШЕНА");
            else if (state->clock.start_ns && state->params.max_ticks &&
                now - state->clock.start_ns >= ticks_ns(&state->clock, state->params.max_ticks))
                server_stop(s, "СИМУЛЯЦИЯ ЗАВЕРШЕНА (лимит времени)");
        }
        if (s->stopping_at) {
            int waiting = 0;
            for (int i = 0; i < UDP_MAX_PEERS; i++) {
                Peer *p = &s->peers[i];
                if (!p->active || p->stopped) continue;
                waiting++;
                if (now >= p->stop_at) {
                    Datagram stop = { .type = NET_STOP, .server = s->session, .client = p->nonce, .token = p->token };
                    strcpy(stop.body, s->summary); stop.size = strlen(stop.body);
                    // Ошибка адресата не останавливает доставку остальным участникам.
                    udp_send(s->fd, &p->address, &stop); p->stop_at = now + 200000000LL;
                }
            }
            if (now - s->stopping_at >= 2000000000LL || (!waiting && now - s->stopping_at >= 500000000LL)) return 0;
        }
        struct pollfd descriptor = { .fd = s->fd, .events = POLLIN };
        int ready = poll(&descriptor, 1, 5);
        if (ready < 0 && errno != EINTR) return -1;
        // Лимит приёма гарантирует регулярное обслуживание серверных сроков.
        for (int count = 0; ready > 0 && count < 64; count++) {
            Datagram in, out; struct sockaddr_in address;
            int received = udp_receive(s->fd, &in, &address);
            if (received < 0) { if (errno == ECONNREFUSED) break; return -1; }
            if (!received) break;
            if (server_request(s, &address, &in, &out)) udp_send(s->fd, &address, &out);
        }
    }
}
int main(int argc, char **argv) {
    if (udp_signals() < 0) { report_error("sigaction"); return 1; }
    if (argc < 3) { client_print("Использование: parking_server IP ПОРТ [флаги модели]\n"); return 1; }
    SimParams params;
    if (parse_params(argc - 2, argv + 2, &params) < 0) return 1;
    Server s = { .fd = -1, .session = udp_nonce(), .next_token = udp_nonce() };
    if (!s.session || !s.next_token) { report_error("идентификатор UDP-сеанса"); return 1; }
    s.peers = calloc(UDP_MAX_PEERS, sizeof(*s.peers));
    if (!s.peers) { report_error("таблица участников"); return 1; }
    s.fd = udp_socket(argv[1], argv[2], true);
    if (s.fd < 0) { report_error("UDP bind"); free(s.peers); return 1; }
    int rc = model_create(&s.model, &params);
    if (rc < 0) report_error("модель парковки или журнал");
    else {
        char message[256]; snprintf(message, sizeof(message), "UDP-сервер готов: %s:%s, сеанс %llu\n",
            argv[1], argv[2], (unsigned long long)s.session); client_print(message);
        rc = serve(&s); if (rc < 0) report_error("цикл UDP-сервера");
    }
    for (int i = 0; i < UDP_MAX_PEERS; i++) server_release_snapshot(&s, &s.peers[i]);
    close(s.fd); free(s.peers); model_destroy(&s.model);
    return rc == 0 ? 0 : 1;
}
