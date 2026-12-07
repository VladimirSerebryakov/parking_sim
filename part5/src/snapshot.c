#include "snapshot.h"
#include "sim_clock.h"
#include "ui.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void server_release_snapshot(Server *s, Peer *p) {
    s->snapshot_bytes -= p->snapshot_size;
    free(p->snapshot); p->snapshot = NULL; p->snapshot_size = 0;
}
void server_snapshot(Server *s, Peer *p, const Datagram *in, Datagram *out) {
    long long v[2];
    if (text_numbers(in->body, v, 2) < 0 || v[0] < 0 || v[1] < 0) goto invalid;
    if (!v[0] && !v[1]) {
        server_release_snapshot(s, p);
        int length = 0;
        char *screen = build_dashboard(&s->model.parking, &length);
        if (!screen || length <= 0 || (unsigned)length > UDP_SNAPSHOT_MAX ||
            s->snapshot_bytes + (size_t)length > UDP_SNAPSHOT_BUDGET) {
            free(screen); out->type = NET_ERROR;
            strcpy(out->body, "Превышен бюджет снимков наблюдателей"); return;
        }
        p->snapshot = screen; p->snapshot_size = (size_t)length;
        p->snapshot_id = ++s->next_snapshot; s->snapshot_bytes += p->snapshot_size;
    } else if (!p->snapshot || (uint64_t)v[0] != p->snapshot_id) goto invalid;
    size_t offset = (size_t)v[1];
    if (offset >= p->snapshot_size || offset % UDP_CHUNK) goto invalid;
    size_t count = p->snapshot_size - offset;
    if (count > UDP_CHUNK) count = UDP_CHUNK;
    int prefix = snprintf(out->body, sizeof(out->body), "%llu %zu %zu\n",
        (unsigned long long)p->snapshot_id, p->snapshot_size, offset);
    memcpy(out->body + prefix, p->snapshot + offset, count);
    out->body[prefix + count] = 0; out->type = NET_SNAPSHOT;
    // Последняя часть сохраняется в кэше ответа: её повтор не требует держать весь снимок.
    if (offset + count == p->snapshot_size) server_release_snapshot(s, p);
    return;
invalid:
    out->type = NET_ERROR; strcpy(out->body, "Неверная часть снимка");
}
int client_snapshot(Client *c, const Datagram *in, NetFrame *out) {
    const char *separator = memchr(in->body, '\n', in->size);
    if (!separator || separator - in->body >= 80) goto invalid;
    char header[80]; size_t prefix = (size_t)(separator - in->body);
    memcpy(header, in->body, prefix); header[prefix] = 0;
    long long v[3];
    if (text_numbers(header, v, 3) < 0 || v[0] <= 0 || v[1] <= 0 || v[1] > UDP_SNAPSHOT_MAX ||
        v[2] < 0 || (size_t)v[2] != c->snapshot_offset) goto invalid;
    size_t count = in->size - prefix - 1;
    if (c->snapshot_offset >= (size_t)v[1]) goto invalid;
    size_t left = (size_t)v[1] - c->snapshot_offset;
    if (count != (left > UDP_CHUNK ? UDP_CHUNK : left)) goto invalid;
    if (!c->snapshot_offset) {
        free(c->snapshot); c->snapshot = malloc((size_t)v[1] + 1);
        if (!c->snapshot) return -1;
        c->snapshot_id = (uint64_t)v[0]; c->snapshot_size = (size_t)v[1];
    } else if ((uint64_t)v[0] != c->snapshot_id || (size_t)v[1] != c->snapshot_size) goto invalid;
    memcpy(c->snapshot + c->snapshot_offset, separator + 1, count);
    c->snapshot_offset += count;
    if (c->snapshot_offset < c->snapshot_size) {
        c->next_poll = monotonic_ns() + 1000000LL; // Без залповой рассылки всех частей.
        return 0;
    }
    c->snapshot[c->snapshot_size] = 0;
    *out = (NetFrame){ .type = NET_SNAPSHOT, .seq = in->seq, .size = c->snapshot_size, .body = c->snapshot };
    c->snapshot = NULL; c->snapshot_size = c->snapshot_offset = 0; c->snapshot_id = 0;
    return 1;
invalid:
    errno = EPROTO; return -1;
}
