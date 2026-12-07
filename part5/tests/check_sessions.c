#include "server.h"
#include "snapshot.h"
#include "sim_clock.h"
#include "io.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static Datagram request(uint32_t type, uint32_t seq, uint64_t client, uint64_t token, const char *body) {
    Datagram in = { .type = type, .seq = seq, .client = client, .server = token ? 7 : 0, .token = token, .size = strlen(body) };
    strcpy(in.body, body); return in;
}
int main(int argc, char **argv) {
    assert(argc == 2);
    SimParams params = { .spots_count = {1, 0, 0}, .cars_count = {3, 0, 0}, .queue_capacity = 2,
        .tick_ms = 1, .seed = 7, .park_time_min = 100000, .park_time_max = 100000, .max_wait_time = 100000 };
    assert(strlen(argv[1]) < sizeof(params.log_path)); strcpy(params.log_path, argv[1]);
    Server s = { .session = 7, .next_token = 100, .fd = -1 };
    s.peers = calloc(UDP_MAX_PEERS, sizeof(*s.peers)); assert(s.peers);
    assert(model_create(&s.model, &params) == 0);
    struct sockaddr_in address = { .sin_family = AF_INET, .sin_port = 1234 };
    Datagram in = request(NET_HELLO, 1, 11, 0, "1 1"), out;
    assert(server_request(&s, &address, &in, &out) && out.type == NET_WELCOME);
    uint64_t token = out.token; Datagram welcome = out;
    assert(token && !s.model.parking.state->clock.start_ns);
    assert(server_request(&s, &address, &in, &out) && !memcmp(&out, &welcome, sizeof(out)));
    Datagram duplicate = request(NET_HELLO, 1, 12, 0, "1 1");
    assert(server_request(&s, &address, &duplicate, &out) && out.type == NET_ERROR);
    in = request(NET_ARRIVE, 2, 11, token, "1 0");
    assert(server_request(&s, &address, &in, &out) && out.type == NET_STATE);
    Datagram state = out; long long end = s.model.slots[0].park_end;
    assert(server_request(&s, &address, &in, &out) && !memcmp(&out, &state, sizeof(out)));
    assert(s.model.parking.state->cars_generated == 1 && s.model.parking.state->cars_served == 1);
    in.seq = 3; assert(server_request(&s, &address, &in, &out));
    assert(s.model.slots[0].park_end == end && s.model.parking.state->cars_generated == 1);
    in.seq = 2; assert(!server_request(&s, &address, &in, &out));
    in.seq = 3; strcpy(in.body, "1 1"); assert(!server_request(&s, &address, &in, &out));
    in = request(NET_DETACH, 4, 11, token, "");
    assert(server_request(&s, &address, &in, &out) && out.type == NET_ACK);
    assert(server_request(&s, &address, &in, &out) && out.type == NET_ACK);
    in = request(NET_HELLO, 1, 13, 0, "1 1");
    assert(server_request(&s, &address, &in, &out) && out.type == NET_WELCOME && out.token != token);
    uint64_t new_token = out.token;
    in = request(NET_PING, 2, 13, new_token, ""); assert(server_request(&s, &address, &in, &out));
    assert(out.type == NET_STATE && s.model.slots[0].park_end == end);
    in.token = token; assert(!server_request(&s, &address, &in, &out));
    in.token = new_token; in.server = 8; assert(!server_request(&s, &address, &in, &out));
    in = request(NET_HELLO, 1, 20, 0, "3 0"); assert(server_request(&s, &address, &in, &out));
    uint64_t monitor_token = out.token;
    assert(!s.snapshot_bytes);
    Client monitor = {0};
    uint32_t seq = 2;
    size_t pieces = 0;
    for (;;) {
        char body[80]; snprintf(body, sizeof(body), "%llu %zu", (unsigned long long)monitor.snapshot_id, monitor.snapshot_offset);
        in = request(NET_SNAPSHOT, seq++, 20, monitor_token, body);
        assert(server_request(&s, &address, &in, &out) && out.type == NET_SNAPSHOT);
        Datagram saved = out;
        assert(server_request(&s, &address, &in, &out) && !memcmp(&out, &saved, sizeof(out)));
        NetFrame complete;
        int rc = client_snapshot(&monitor, &out, &complete); assert(rc >= 0); pieces++;
        if (rc == 1) {
            assert(strstr(complete.body, "СОСТОЯНИЕ ПАРКОВКИ") && strstr(complete.body, "ПОСЛЕДНИЕ СОБЫТИЯ"));
            net_frame_free(&complete); break;
        }
        assert(monitor.snapshot && monitor.snapshot_offset < monitor.snapshot_size);
    }
    assert(pieces > 1 && !s.snapshot_bytes);
    // Проверяем общий предел памяти без выделения всех 16 МиБ.
    s.snapshot_bytes = UDP_SNAPSHOT_BUDGET;
    in = request(NET_SNAPSHOT, seq++, 20, monitor_token, "0 0");
    assert(server_request(&s, &address, &in, &out) && out.type == NET_ERROR);
    assert(!s.peers[2].snapshot && s.snapshot_bytes == UDP_SNAPSHOT_BUDGET);
    s.snapshot_bytes = 0;
    Datagram malformed = { .type = NET_SNAPSHOT, .size = 9, .body = "1 100 0\nx" };
    NetFrame complete; assert(client_snapshot(&monitor, &malformed, &complete) == -1);
    for (int i = 0; i < UDP_MAX_PEERS; i++) if (s.peers[i].active) s.peers[i].last_input = 1;
    server_expire(&s, UDP_TIMEOUT_NS + 2);
    assert(!s.peers[1].active && !s.snapshot_bytes);
    in = request(NET_HELLO, 1, 13, 0, "1 1");
    assert(server_request(&s, &address, &in, &out) && out.type == NET_ERROR);
    in = request(NET_HELLO, 1, 30, 0, "2 0");
    assert(server_request(&s, &address, &in, &out) && out.type == NET_WELCOME);
    uint64_t generator_token = out.token;
    server_stop(&s, "СИМУЛЯЦИЯ ЗАВЕРШЕНА (проверка)");
    in = request(NET_HELLO, 1, 99, 0, "1 2");
    assert(server_request(&s, &address, &in, &out) && out.type == NET_STOP);
    in = request(NET_ACK, 2, 30, generator_token, "");
    assert(server_request(&s, &address, &in, &out) && out.type == NET_ACK);
    assert(server_request(&s, &address, &in, &out) && out.type == NET_ACK);
    for (int i = 0; i < UDP_MAX_PEERS; i++) server_release_snapshot(&s, &s.peers[i]);
    free(s.peers); model_destroy(&s.model);
    return 0;
}
