#ifndef PHONEMIC_NET_SERVER_H
#define PHONEMIC_NET_SERVER_H

#include "audio_engine.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define PHONEMIC_HTTPS_PORT 8443
#define PHONEMIC_HTTP_PORT  8080
#define PHONEMIC_NATIVE_PORT 5555

typedef struct NetServer NetServer;

typedef struct {
    bool running;
    bool client_connected;
    char client_ip[64];
    char client_proto[32];
    uint64_t bytes_received;
    uint64_t packets_received;
    double kbps;
} NetStats;

NetServer *net_server_new(AudioEngine *engine);
void net_server_free(NetServer *srv);

bool net_server_start(NetServer *srv,
                      uint16_t https_port,
                      uint16_t http_port,
                      uint16_t native_port,
                      char *err_buf,
                      size_t err_len);
void net_server_stop(NetServer *srv);
bool net_server_is_running(const NetServer *srv);

void net_server_get_stats(NetServer *srv, NetStats *out);

/* Utility: detects primary non-loopback IPv4 LAN address (e.g. 192.168.x.x). */
bool net_get_local_ipv4(char *out, size_t out_len);

#endif /* PHONEMIC_NET_SERVER_H */
