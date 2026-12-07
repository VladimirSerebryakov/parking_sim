#ifndef PARKING_UDP_SNAPSHOT_H
#define PARKING_UDP_SNAPSHOT_H
#include "server.h"
void server_snapshot(Server *s, Peer *p, const Datagram *in, Datagram *out);
int client_snapshot(Client *c, const Datagram *in, NetFrame *out);
#endif
