#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif

#include "audio_engine.h"
#include "net_server.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
typedef SOCKET sock_t;
#define INVALID_SOCK INVALID_SOCKET
#define close_sock(s) closesocket(s)
static void sleep_ms(DWORD ms) { Sleep(ms); }
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>
typedef int sock_t;
#define INVALID_SOCK (-1)
#define close_sock(s) close(s)
static void sleep_ms(unsigned int ms) {
    struct timespec ts = {.tv_sec = ms / 1000, .tv_nsec = (long)(ms % 1000) * 1000000L};
    nanosleep(&ts, NULL);
}
#endif

#include <assert.h>
#include <math.h>
#include <openssl/ssl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static sock_t tcp_connect_local(uint16_t port) {
    sock_t fd = socket(AF_INET, SOCK_STREAM, 0);
    assert(fd != INVALID_SOCK);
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
    sock_t fd = tcp_connect_local(http_port);
    const char *req = "GET / HTTP/1.1\r\nHost: localhost\r\n\r\n";
    assert(send(fd, req, (int)strlen(req), 0) == (int)strlen(req));
    char buf[4096];
    int n = recv(fd, buf, (int)sizeof(buf) - 1, 0);
    assert(n > 0);
    buf[n] = '\0';
    assert(strstr(buf, "200 OK") != NULL);
    assert(strstr(buf, "PhoneMic Web") != NULL);
    close_sock(fd);

    /* 2. WebSocket handshake + binary PCM frame */
    fd = tcp_connect_local(http_port);
    const char *ws_req =
        "GET /ws HTTP/1.1\r\n"
        "Host: localhost\r\n"
        "Upgrade: websocket\r\n"
        "Connection: Upgrade\r\n"
        "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n"
        "Sec-WebSocket-Version: 13\r\n\r\n";
    assert(send(fd, ws_req, (int)strlen(ws_req), 0) == (int)strlen(ws_req));
    n = recv(fd, buf, (int)sizeof(buf) - 1, 0);
    assert(n > 0);
    buf[n] = '\0';
    assert(strstr(buf, "101 Switching Protocols") != NULL);
    assert(strstr(buf, "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=") != NULL);

    /* Send masked WebSocket text "ping" */
    uint8_t ping_frame[10] = {0x81, 0x84, 0x12, 0x34, 0x56, 0x78,
                              'p' ^ 0x12, 'i' ^ 0x34, 'n' ^ 0x56, 'g' ^ 0x78};
    assert(send(fd, (const char *)ping_frame, (int)sizeof(ping_frame), 0) == (int)sizeof(ping_frame));

    uint8_t pong_buf[16];
    n = recv(fd, (char *)pong_buf, (int)sizeof(pong_buf), 0);
    assert(n == 6);
    assert(pong_buf[0] == 0x81 && pong_buf[1] == 0x04);
    assert(memcmp(pong_buf + 2, "pong", 4) == 0);
    close_sock(fd);
}

static void test_https_tls(uint16_t https_port) {
    SSL_CTX *ctx = SSL_CTX_new(TLS_client_method());
    assert(ctx != NULL);
    sock_t fd = tcp_connect_local(https_port);
    SSL *ssl = SSL_new(ctx);
    SSL_set_fd(ssl, (int)fd);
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
    close_sock(fd);
    SSL_CTX_free(ctx);
}

static void test_udp_and_tcp_native(AudioEngine *audio, NetServer *srv, uint16_t native_port) {
    /* UDP PING -> PONG and PCM audio */
    sock_t ufd = socket(AF_INET, SOCK_DGRAM, 0);
    assert(ufd != INVALID_SOCK);
    struct sockaddr_in addr = {0};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(native_port);
    inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);

    uint8_t ping[12] = {'P', 'M', 'I', 'C', 1, 2, 0, 1, 0, 0, 0, 42};
    assert(sendto(ufd, (const char *)ping, (int)sizeof(ping), 0, (struct sockaddr *)&addr, sizeof(addr)) == 12);

#ifdef _WIN32
    DWORD tv = 1000;
    setsockopt(ufd, SOL_SOCKET, SO_RCVTIMEO, (const char *)&tv, sizeof(tv));
#else
    struct timeval tv = {.tv_sec = 1, .tv_usec = 0};
    setsockopt(ufd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
#endif
    uint8_t pong[16];
    int rn = recvfrom(ufd, (char *)pong, (int)sizeof(pong), 0, NULL, NULL);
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
    assert(sendto(ufd, (const char *)pkt, (int)sizeof(pkt), 0, (struct sockaddr *)&addr, sizeof(addr)) == (int)sizeof(pkt));
    close_sock(ufd);

    sleep_ms(50);
    assert(audio_engine_get_rms_level(audio) > 0.05f);

    NetStats st;
    net_server_get_stats(srv, &st);
    assert(st.running);
    assert(st.client_connected);
    assert(strcmp(st.client_proto, "Android UDP") == 0);

    /* TCP native PING -> PONG */
    sock_t tfd = tcp_connect_local(native_port);
    uint8_t tcp_ping[8] = {0, 0, 0, 4, 2, 0, 0x12, 0x34};
    assert(send(tfd, (const char *)tcp_ping, (int)sizeof(tcp_ping), 0) == 8);
    uint8_t tcp_pong[8];
    assert(recv(tfd, (char *)tcp_pong, (int)sizeof(tcp_pong), 0) == 8);
    assert(tcp_pong[4] == 4 && tcp_pong[6] == 0x12 && tcp_pong[7] == 0x34);
    close_sock(tfd);
}

static void test_audio_controls_and_devices(AudioEngine *audio) {
    AudioOutputDevice devs[16];
    size_t count = audio_engine_list_output_devices(devs, 16);
    assert(count <= 16);

    audio_engine_set_gain(audio, 1.5f);
    assert(fabsf(audio_engine_get_gain(audio) - 1.5f) < 0.01f);

    audio_engine_set_noise_gate(audio, 0.05f);
    assert(fabsf(audio_engine_get_noise_gate(audio) - 0.05f) < 0.001f);

    audio_engine_set_muted(audio, true);
    assert(audio_engine_is_muted(audio) == true);
    assert(audio_engine_get_rms_level(audio) == 0.0f);
    audio_engine_set_muted(audio, false);
    assert(audio_engine_is_muted(audio) == false);

    assert(strcmp(audio_engine_get_active_device_name(audio), "Inactive") == 0);
}

int main(void) {
#ifdef _WIN32
    WSADATA wsa;
    assert(WSAStartup(MAKEWORD(2, 2), &wsa) == 0);
#endif

    /* Use ephemeral-ish high ports to avoid conflicts with any running instance */
    const uint16_t https_port = 18443;
    const uint16_t http_port = 18080;
    const uint16_t native_port = 15555;

    char ip[64] = {0};
    net_get_local_ipv4(ip, sizeof(ip));
    assert(ip[0] != '\0');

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
    test_audio_controls_and_devices(audio);

    net_server_stop(srv);
    net_server_free(srv);
    audio_engine_free(audio);

#ifdef _WIN32
    WSACleanup();
#endif

    printf("ALL PHONEMIC CORE TESTS PASSED\n");
    return 0;
}
