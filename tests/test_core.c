#define _POSIX_C_SOURCE 200809L

#include "audio_engine.h"
#include "net_server.h"

#include <arpa/inet.h>
#include <assert.h>
#include <math.h>
#include <netinet/in.h>
#include <openssl/ssl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

static int tcp_connect_local(uint16_t port) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    assert(fd >= 0);
    struct sockaddr_in addr = {0};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
    int rc = connect(fd, (struct sockaddr *)&addr, sizeof(addr));
    assert(rc == 0);
    return fd;
}

static void test_http_and_ws(uint16_t http_port) {
    /* 1. HTTP GET /index.html */
    int fd = tcp_connect_local(http_port);
    const char *req = "GET / HTTP/1.1\r\nHost: localhost\r\n\r\n";
    assert(send(fd, req, strlen(req), 0) == (ssize_t)strlen(req));
    char buf[4096];
    ssize_t n = recv(fd, buf, sizeof(buf) - 1, 0);
    assert(n > 0);
    buf[n] = '\0';
    assert(strstr(buf, "200 OK") != NULL);
    assert(strstr(buf, "PhoneMic Web") != NULL);
    close(fd);

    /* 2. WebSocket handshake + binary PCM frame */
    fd = tcp_connect_local(http_port);
    const char *ws_req =
        "GET /ws HTTP/1.1\r\n"
        "Host: localhost\r\n"
        "Upgrade: websocket\r\n"
        "Connection: Upgrade\r\n"
        "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n"
        "Sec-WebSocket-Version: 13\r\n\r\n";
    assert(send(fd, ws_req, strlen(ws_req), 0) == (ssize_t)strlen(ws_req));
    n = recv(fd, buf, sizeof(buf) - 1, 0);
    assert(n > 0);
    buf[n] = '\0';
    assert(strstr(buf, "101 Switching Protocols") != NULL);
    assert(strstr(buf, "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=") != NULL);

    /* Send masked WebSocket text "ping" */
    uint8_t ping_frame[10] = {0x81, 0x84, 0x12, 0x34, 0x56, 0x78,
                              'p' ^ 0x12, 'i' ^ 0x34, 'n' ^ 0x56, 'g' ^ 0x78};
    assert(send(fd, ping_frame, sizeof(ping_frame), 0) == sizeof(ping_frame));

    uint8_t pong_buf[16];
    n = recv(fd, pong_buf, sizeof(pong_buf), 0);
    assert(n == 6);
    assert(pong_buf[0] == 0x81 && pong_buf[1] == 0x04);
    assert(memcmp(pong_buf + 2, "pong", 4) == 0);
    close(fd);
}

static void test_https_tls(uint16_t https_port) {
    SSL_CTX *ctx = SSL_CTX_new(TLS_client_method());
    assert(ctx != NULL);
    int fd = tcp_connect_local(https_port);
    SSL *ssl = SSL_new(ctx);
    SSL_set_fd(ssl, fd);
    assert(SSL_connect(ssl) == 1);

    const char *req = "GET /processor.js HTTP/1.1\r\nHost: localhost\r\n\r\n";
    assert(SSL_write(ssl, req, (int)strlen(req)) > 0);
    char buf[4096];
    int n = SSL_read(ssl, buf, sizeof(buf) - 1);
    assert(n > 0);
    buf[n] = '\0';
    assert(strstr(buf, "200 OK") != NULL);
    assert(strstr(buf, "phonemic-processor") != NULL);

    SSL_shutdown(ssl);
    SSL_free(ssl);
    close(fd);
    SSL_CTX_free(ctx);
}

static void test_udp_and_tcp_native(AudioEngine *audio, NetServer *srv, uint16_t native_port) {
    /* UDP PING -> PONG and PCM audio */
    int ufd = socket(AF_INET, SOCK_DGRAM, 0);
    assert(ufd >= 0);
    struct sockaddr_in addr = {0};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(native_port);
    inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);

    uint8_t ping[12] = {'P', 'M', 'I', 'C', 1, 2, 0, 1, 0, 0, 0, 42};
    assert(sendto(ufd, ping, sizeof(ping), 0, (struct sockaddr *)&addr, sizeof(addr)) == 12);

    struct timeval tv = {.tv_sec = 1, .tv_usec = 0};
    setsockopt(ufd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    uint8_t pong[16];
    ssize_t rn = recvfrom(ufd, pong, sizeof(pong), 0, NULL, NULL);
    assert(rn == 12);
    assert(pong[5] == 4 && pong[11] == 42);

    /* Send PCM sine burst */
    uint8_t pkt[12 + 480 * 2];
    memcpy(pkt, "PMIC", 4);
    pkt[4] = 1; pkt[5] = 1;
    pkt[6] = 0; pkt[7] = 2;
    memset(pkt + 8, 0, 4);
    int16_t *pcm = (int16_t *)(pkt + 12);
    for (int i = 0; i < 480; i++) {
        pcm[i] = (int16_t)(12000.0 * sin(2.0 * 3.14159 * 440.0 * i / 48000.0));
    }
    assert(sendto(ufd, pkt, sizeof(pkt), 0, (struct sockaddr *)&addr, sizeof(addr)) == (ssize_t)sizeof(pkt));
    close(ufd);

    struct timespec ts = {.tv_sec = 0, .tv_nsec = 50000000L};
    nanosleep(&ts, NULL);
    assert(audio_engine_get_rms_level(audio) > 0.05f);

    NetStats st;
    net_server_get_stats(srv, &st);
    assert(st.running);
    assert(st.client_connected);
    assert(strcmp(st.client_proto, "Android UDP") == 0);

    /* TCP native PING -> PONG */
    int tfd = tcp_connect_local(native_port);
    uint8_t tcp_ping[8] = {0, 0, 0, 4, 2, 0, 0x12, 0x34};
    assert(send(tfd, tcp_ping, sizeof(tcp_ping), 0) == 8);
    uint8_t tcp_pong[8];
    assert(recv(tfd, tcp_pong, sizeof(tcp_pong), 0) == 8);
    assert(tcp_pong[4] == 4 && tcp_pong[6] == 0x12 && tcp_pong[7] == 0x34);
    close(tfd);
}

int main(void) {
    /* Use ephemeral-ish high ports to avoid conflicts with any running instance */
    const uint16_t https_port = 18443;
    const uint16_t http_port = 18080;
    const uint16_t native_port = 15555;

    AudioEngine *audio = audio_engine_new();
    assert(audio != NULL);

    NetServer *srv = net_server_new(audio);
    assert(srv != NULL);

    char err[256] = {0};
    bool ok = net_server_start(srv, https_port, http_port, native_port, err, sizeof(err));
    if (!ok) {
        fprintf(stderr, "net_server_start failed: %s\n", err);
        return 1;
    }

    test_http_and_ws(http_port);
    test_https_tls(https_port);
    test_udp_and_tcp_native(audio, srv, native_port);

    net_server_stop(srv);
    net_server_free(srv);
    audio_engine_free(audio);

    printf("ALL PHONEMIC CORE TESTS PASSED\n");
    return 0;
}
