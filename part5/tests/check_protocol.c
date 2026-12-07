#include "net.h"
#include <assert.h>
#include <errno.h>
#include <string.h>
int main(void) {
    Datagram source = { .type = NET_ARRIVE, .seq = 0x01020304, .server = UINT64_C(0x0123456789abcdef),
        .client = UINT64_C(0xfedcba9876543210), .token = UINT64_C(0x1020304050607080), .size = 3, .body = "1 0" }, decoded;
    unsigned char wire[UDP_DATAGRAM + 1];
    int size = udp_encode(&source, wire, sizeof(wire));
    assert(size == 43 && wire[0] == 0x50 && wire[3] == 1 && wire[12] == 1 && wire[15] == 4);
    assert(wire[16] == 1 && wire[23] == 0xef && wire[24] == 0xfe && wire[39] == 0x80);
    assert(udp_decode(&decoded, wire, (size_t)size) == 0);
    assert(decoded.type == source.type && decoded.seq == source.seq && decoded.server == source.server &&
        decoded.client == source.client && decoded.token == source.token && decoded.size == 3 && !strcmp(decoded.body, "1 0"));
    for (int n = 0; n < size; n++) assert(udp_decode(&decoded, wire, (size_t)n) == -1);
    wire[3] = 2; assert(udp_decode(&decoded, wire, (size_t)size) == -1); wire[3] = 1;
    wire[7] = 99; assert(udp_decode(&decoded, wire, (size_t)size) == -1); wire[7] = NET_ARRIVE;
    wire[11] = 4; assert(udp_decode(&decoded, wire, (size_t)size) == -1); wire[11] = 3;
    wire[41] = 0; assert(udp_decode(&decoded, wire, (size_t)size) == -1);
    assert(udp_decode(&decoded, wire, UDP_DATAGRAM + 1) == -1);
    source.size = UDP_BODY; memset(source.body, 'x', UDP_BODY); source.body[UDP_BODY] = 0;
    assert(udp_encode(&source, wire, UDP_DATAGRAM) == UDP_DATAGRAM);
    assert(udp_decode(&decoded, wire, UDP_DATAGRAM) == 0 && decoded.size == UDP_BODY);
    source.size++; assert(udp_encode(&source, wire, sizeof(wire)) == -1);
    int value;
    assert(net_number("65535", 1, 65535, &value) == 0 && value == 65535);
    assert(net_number("65536", 1, 65535, &value) == -1);
    assert(net_number("1x", 1, 65535, &value) == -1);
    return 0;
}
