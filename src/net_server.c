#ifndef _WIN32
#define _GNU_SOURCE
#endif

#include "net_server.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <windows.h>
#include <direct.h>
#include <io.h>
#include <sys/stat.h>
#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif
typedef SOCKET sock_t;
#define INVALID_SOCK INVALID_SOCKET
#define close_sock(s) closesocket(s)
#else
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>
typedef int sock_t;
#define INVALID_SOCK (-1)
#define close_sock(s) close(s)
#endif

#include <gio/gio.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/sha.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define MAX_CLIENTS 16
#define RX_BUF_CAP  (128 * 1024)
#define TX_BUF_CAP  (256 * 1024)

typedef enum {
    CONN_HTTP_TLS = 1,
    CONN_HTTP_PLAIN = 2,
    CONN_NATIVE_TCP = 3
} ConnKind;

typedef enum {
    STATE_TLS_HANDSHAKE = 0,
    STATE_HTTP_REQ,
    STATE_WS_OPEN,
    STATE_NATIVE_TCP_OPEN
} ConnState;

typedef struct {
    sock_t fd;
    ConnKind kind;
    ConnState state;
    SSL *ssl;
    char ip[64];

    uint8_t *rx;
    size_t rx_len;
    size_t rx_cap;

    uint8_t *tx;
    size_t tx_len;
    size_t tx_sent;
    size_t tx_cap;

    /* WebSocket fragmentation reassembly */
    uint8_t *ws_frag;
    size_t ws_frag_len;
    size_t ws_frag_cap;
    uint8_t ws_frag_opcode;
    bool close_after_tx;
} ClientConn;

struct NetServer {
    AudioEngine *engine;

    pthread_t thread;
    atomic_bool running;
    sock_t wake_fd;
#ifdef _WIN32
    sock_t wake_tx_fd;
    struct sockaddr_in wake_addr;
#endif

    uint16_t https_port;
    uint16_t http_port;
    uint16_t native_port;

    sock_t listen_https_fd;
    sock_t listen_http_fd;
    sock_t listen_tcp_fd;
    sock_t udp_fd;

    SSL_CTX *ssl_ctx;
    ClientConn *clients[MAX_CLIENTS];

    pthread_mutex_t stats_lock;
    bool client_connected;
    char client_ip[64];
    char client_proto[32];
    uint64_t bytes_rx;
    uint64_t packets_rx;
    uint64_t last_rx_ms;
    uint64_t kbps_window_start_ms;
    uint64_t kbps_window_bytes;
    double kbps;
};

#ifdef _WIN32
static INIT_ONCE wsa_init_once = INIT_ONCE_STATIC_INIT;

static BOOL CALLBACK wsa_init_cb(PINIT_ONCE once, PVOID param, PVOID *ctx) {
    (void)once; (void)param; (void)ctx;
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
    return TRUE;
}

static void ensure_net_init(void) {
    InitOnceExecuteOnce(&wsa_init_once, wsa_init_cb, NULL, NULL);
}

static bool sock_would_block(void) {
    int err = WSAGetLastError();
    return err == WSAEWOULDBLOCK || err == WSAEINTR;
}

static void sock_err_str(char *buf, size_t len) {
    int err = WSAGetLastError();
    DWORD n = FormatMessageA(
        FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
        NULL, (DWORD)err, MAKELANGID(LANG_ENGLISH, SUBLANG_ENGLISH_US),
        buf, (DWORD)len, NULL);
    if (n == 0) {
        snprintf(buf, len, "WSA error %d", err);
    } else {
        while (n > 0 && (buf[n - 1] == '\r' || buf[n - 1] == '\n' || buf[n - 1] == ' ')) {
            buf[--n] = '\0';
        }
    }
}
#else
static void ensure_net_init(void) {}

static bool sock_would_block(void) {
    return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR;
}

static void sock_err_str(char *buf, size_t len) {
    snprintf(buf, len, "%s", strerror(errno));
}
#endif

static uint64_t now_ms(void) {
#ifdef _WIN32
    return (uint64_t)GetTickCount64();
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000ULL);
#endif
}

static void set_nonblocking(sock_t fd) {
#ifdef _WIN32
    u_long mode = 1;
    ioctlsocket(fd, FIONBIO, &mode);
#else
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags >= 0) {
        fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    }
#endif
}

static void set_tcp_nodelay(sock_t fd) {
    int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, (const char *)&one, sizeof(one));
}

bool net_get_local_ipv4(char *out, size_t out_len) {
    if (!out || out_len == 0) return false;
    ensure_net_init();
    snprintf(out, out_len, "127.0.0.1");

    /* Prefer UDP route probe (doesn't send packets, asks kernel for default route IP) */
    sock_t sock = socket(AF_INET, SOCK_DGRAM, 0);
    if (sock != INVALID_SOCK) {
        struct sockaddr_in dst = {0};
        dst.sin_family = AF_INET;
        dst.sin_port = htons(53);
        inet_pton(AF_INET, "192.168.1.1", &dst.sin_addr);
        if (connect(sock, (struct sockaddr *)&dst, sizeof(dst)) == 0) {
            struct sockaddr_in local = {0};
            socklen_t len = sizeof(local);
            if (getsockname(sock, (struct sockaddr *)&local, &len) == 0) {
                char buf[INET_ADDRSTRLEN];
                if (inet_ntop(AF_INET, &local.sin_addr, buf, sizeof(buf)) &&
                    strcmp(buf, "127.0.0.1") != 0 && strcmp(buf, "0.0.0.0") != 0) {
                    snprintf(out, out_len, "%s", buf);
                    close_sock(sock);
                    return true;
                }
            }
        }
        close_sock(sock);
    }

#ifdef _WIN32
    ULONG buf_len = 16384;
    IP_ADAPTER_ADDRESSES *addrs = malloc(buf_len);
    if (!addrs) return false;

    DWORD ret = GetAdaptersAddresses(
        AF_INET,
        GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER,
        NULL, addrs, &buf_len);
    if (ret == ERROR_BUFFER_OVERFLOW) {
        IP_ADAPTER_ADDRESSES *nb = realloc(addrs, buf_len);
        if (!nb) {
            free(addrs);
            return false;
        }
        addrs = nb;
        ret = GetAdaptersAddresses(
            AF_INET,
            GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER,
            NULL, addrs, &buf_len);
    }

    bool found = false;
    if (ret == NO_ERROR) {
        for (IP_ADAPTER_ADDRESSES *a = addrs; a != NULL; a = a->Next) {
            if (a->OperStatus != IfOperStatusUp) continue;
            if (a->IfType == IF_TYPE_SOFTWARE_LOOPBACK) continue;
            for (IP_ADAPTER_UNICAST_ADDRESS *ua = a->FirstUnicastAddress; ua != NULL; ua = ua->Next) {
                if (!ua->Address.lpSockaddr || ua->Address.lpSockaddr->sa_family != AF_INET) continue;
                struct sockaddr_in *sa = (struct sockaddr_in *)ua->Address.lpSockaddr;
                char buf[INET_ADDRSTRLEN];
                if (inet_ntop(AF_INET, &sa->sin_addr, buf, sizeof(buf))) {
                    if (strncmp(buf, "127.", 4) == 0 || strncmp(buf, "169.254.", 8) == 0) continue;
                    snprintf(out, out_len, "%s", buf);
                    found = true;
                    if (strncmp(buf, "192.168.", 8) == 0 || strncmp(buf, "10.", 3) == 0) {
                        free(addrs);
                        return true;
                    }
                }
            }
        }
    }
    free(addrs);
    return found;
#else
    struct ifaddrs *ifaddr = NULL;
    if (getifaddrs(&ifaddr) != 0) return false;

    bool found = false;
    for (struct ifaddrs *ifa = ifaddr; ifa != NULL; ifa = ifa->ifa_next) {
        if (!ifa->ifa_addr || ifa->ifa_addr->sa_family != AF_INET) continue;
        if (ifa->ifa_flags & IFF_LOOPBACK) continue;
        if (!(ifa->ifa_flags & IFF_UP)) continue;

        struct sockaddr_in *sa = (struct sockaddr_in *)ifa->ifa_addr;
        char buf[INET_ADDRSTRLEN];
        if (inet_ntop(AF_INET, &sa->sin_addr, buf, sizeof(buf))) {
            if (strncmp(buf, "169.254.", 8) == 0) continue;
            snprintf(out, out_len, "%s", buf);
            found = true;
            if (strncmp(buf, "192.168.", 8) == 0 || strncmp(buf, "10.", 3) == 0) {
                break;
            }
        }
    }
    freeifaddrs(ifaddr);
    return found;
#endif
}

static void mkdir_p(const char *path) {
    char tmp[512];
    snprintf(tmp, sizeof(tmp), "%s", path);
    char *start = tmp + 1;
#ifdef _WIN32
    if (tmp[0] && tmp[1] == ':' && (tmp[2] == '\\' || tmp[2] == '/')) {
        start = tmp + 3;
    }
#endif
    for (char *p = start; *p; p++) {
        if (*p == '/' || *p == '\\') {
            char orig = *p;
            *p = '\0';
#ifdef _WIN32
            _mkdir(tmp);
#else
            mkdir(tmp, 0700);
#endif
            *p = orig;
        }
    }
#ifdef _WIN32
    _mkdir(tmp);
#else
    mkdir(tmp, 0700);
#endif
}

static bool ensure_tls_cert(const char *cert_path, const char *key_path, const char *lan_ip) {
    struct stat st1, st2;
    if (stat(cert_path, &st1) == 0 && stat(key_path, &st2) == 0) {
        return true;
    }

    EVP_PKEY *pkey = EVP_PKEY_Q_keygen(NULL, NULL, "EC", "P-256");
    if (!pkey) return false;

    X509 *x509 = X509_new();
    if (!x509) {
        EVP_PKEY_free(pkey);
        return false;
    }

    X509_set_version(x509, 2);
    ASN1_INTEGER_set(X509_get_serialNumber(x509), (long)time(NULL));
    X509_gmtime_adj(X509_getm_notBefore(x509), -86400L);
    X509_gmtime_adj(X509_getm_notAfter(x509), 3650L * 86400L);
    X509_set_pubkey(x509, pkey);

    X509_NAME *name = X509_NAME_new();
    if (!name) {
        X509_free(x509);
        EVP_PKEY_free(pkey);
        return false;
    }
    X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC, (const unsigned char *)"PhoneMic Local", -1, -1, 0);
    X509_set_subject_name(x509, name);
    X509_set_issuer_name(x509, name);
    X509_NAME_free(name);

    char san_buf[256];
    snprintf(san_buf, sizeof(san_buf), "DNS:localhost,IP:127.0.0.1,IP:%s",
             (lan_ip && lan_ip[0]) ? lan_ip : "127.0.0.1");

    X509V3_CTX ctx;
    X509V3_set_ctx_nodb(&ctx);
    X509V3_set_ctx(&ctx, x509, x509, NULL, NULL, 0);
    X509_EXTENSION *ext = X509V3_EXT_conf_nid(NULL, &ctx, NID_subject_alt_name, san_buf);
    if (ext) {
        X509_add_ext(x509, ext, -1);
        X509_EXTENSION_free(ext);
    }

    bool ok = false;
    if (X509_sign(x509, pkey, EVP_sha256()) > 0) {
        FILE *fk = fopen(key_path, "wb");
        FILE *fc = fopen(cert_path, "wb");
        if (fk && fc) {
            if (PEM_write_PrivateKey(fk, pkey, NULL, NULL, 0, NULL, NULL) &&
                PEM_write_X509(fc, x509)) {
                ok = true;
            }
        }
        if (fk) fclose(fk);
        if (fc) fclose(fc);
#ifdef _WIN32
        if (ok) _chmod(key_path, _S_IREAD | _S_IWRITE);
#else
        if (ok) chmod(key_path, 0600);
#endif
    }

    X509_free(x509);
    EVP_PKEY_free(pkey);
    return ok;
}

static SSL_CTX *create_ssl_ctx(char *err_buf, size_t err_len) {
    const char *data_dir = g_get_user_data_dir();
    char dir_path[512];
    char cert_path[576];
    char key_path[576];
    snprintf(dir_path, sizeof(dir_path), "%s/phonemic", data_dir);
    mkdir_p(dir_path);
    snprintf(cert_path, sizeof(cert_path), "%s/cert.pem", dir_path);
    snprintf(key_path, sizeof(key_path), "%s/key.pem", dir_path);

    char lan_ip[64];
    net_get_local_ipv4(lan_ip, sizeof(lan_ip));

    if (!ensure_tls_cert(cert_path, key_path, lan_ip)) {
        if (err_buf) snprintf(err_buf, err_len, "Failed to generate local TLS certificate");
        return NULL;
    }

    SSL_CTX *ctx = SSL_CTX_new(TLS_server_method());
    if (!ctx) {
        if (err_buf) snprintf(err_buf, err_len, "Failed to create SSL_CTX");
        return NULL;
    }

    SSL_CTX_set_min_proto_version(ctx, TLS1_2_VERSION);

    if (SSL_CTX_use_certificate_file(ctx, cert_path, SSL_FILETYPE_PEM) <= 0 ||
        SSL_CTX_use_PrivateKey_file(ctx, key_path, SSL_FILETYPE_PEM) <= 0 ||
        !SSL_CTX_check_private_key(ctx)) {
        SSL_CTX_free(ctx);
        if (err_buf) snprintf(err_buf, err_len, "Failed to load TLS certificate/key");
        return NULL;
    }

    return ctx;
}

static sock_t create_tcp_listener(uint16_t port, char *err_buf, size_t err_len) {
    sock_t fd = socket(AF_INET6, SOCK_STREAM, 0);
    if (fd == INVALID_SOCK) {
        if (err_buf) {
            char se[128];
            sock_err_str(se, sizeof(se));
            snprintf(err_buf, err_len, "socket(TCP) failed: %s", se);
        }
        return INVALID_SOCK;
    }

    int one = 1;
    int zero = 0;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, (const char *)&one, sizeof(one));
    setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, (const char *)&zero, sizeof(zero));
    set_nonblocking(fd);

    struct sockaddr_in6 addr = {0};
    addr.sin6_family = AF_INET6;
    addr.sin6_addr = in6addr_any;
    addr.sin6_port = htons(port);

    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        if (err_buf) {
            char se[128];
            sock_err_str(se, sizeof(se));
            snprintf(err_buf, err_len, "bind(TCP:%u) failed: %s", port, se);
        }
        close_sock(fd);
        return INVALID_SOCK;
    }

    if (listen(fd, 16) < 0) {
        if (err_buf) {
            char se[128];
            sock_err_str(se, sizeof(se));
            snprintf(err_buf, err_len, "listen(TCP:%u) failed: %s", port, se);
        }
        close_sock(fd);
        return INVALID_SOCK;
    }
    return fd;
}

static sock_t create_udp_listener(uint16_t port, char *err_buf, size_t err_len) {
    sock_t fd = socket(AF_INET6, SOCK_DGRAM, 0);
    if (fd == INVALID_SOCK) {
        if (err_buf) {
            char se[128];
            sock_err_str(se, sizeof(se));
            snprintf(err_buf, err_len, "socket(UDP) failed: %s", se);
        }
        return INVALID_SOCK;
    }

    int one = 1;
    int zero = 0;
    int rcvbuf = 256 * 1024;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, (const char *)&one, sizeof(one));
    setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, (const char *)&zero, sizeof(zero));
    setsockopt(fd, SOL_SOCKET, SO_RCVBUF, (const char *)&rcvbuf, sizeof(rcvbuf));
    set_nonblocking(fd);

    struct sockaddr_in6 addr = {0};
    addr.sin6_family = AF_INET6;
    addr.sin6_addr = in6addr_any;
    addr.sin6_port = htons(port);

    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        if (err_buf) {
            char se[128];
            sock_err_str(se, sizeof(se));
            snprintf(err_buf, err_len, "bind(UDP:%u) failed: %s", port, se);
        }
        close_sock(fd);
        return INVALID_SOCK;
    }
    return fd;
}

static void record_rx_activity(NetServer *srv, const char *ip, const char *proto, size_t bytes) {
    uint64_t t = now_ms();
    pthread_mutex_lock(&srv->stats_lock);
    srv->client_connected = true;
    snprintf(srv->client_ip, sizeof(srv->client_ip), "%s", ip);
    snprintf(srv->client_proto, sizeof(srv->client_proto), "%s", proto);
    srv->bytes_rx += bytes;
    srv->packets_rx++;
    srv->last_rx_ms = t;

    if (srv->kbps_window_start_ms == 0) {
        srv->kbps_window_start_ms = t;
    }
    srv->kbps_window_bytes += bytes;
    uint64_t elapsed = t - srv->kbps_window_start_ms;
    if (elapsed >= 500) {
        srv->kbps = ((double)srv->kbps_window_bytes * 8.0) / (double)elapsed; /* kbps */
        srv->kbps_window_bytes = 0;
        srv->kbps_window_start_ms = t;
    }
    pthread_mutex_unlock(&srv->stats_lock);
}

static void mark_client_disconnected(NetServer *srv) {
    pthread_mutex_lock(&srv->stats_lock);
    srv->client_connected = false;
    srv->kbps = 0.0;
    srv->kbps_window_bytes = 0;
    srv->kbps_window_start_ms = 0;
    pthread_mutex_unlock(&srv->stats_lock);
}

static ClientConn *client_new(sock_t fd, ConnKind kind, SSL *ssl, const char *ip) {
    ClientConn *c = calloc(1, sizeof(ClientConn));
    if (!c) return NULL;
    c->fd = fd;
    c->kind = kind;
    c->ssl = ssl;
    snprintf(c->ip, sizeof(c->ip), "%s", ip);
    c->rx_cap = RX_BUF_CAP;
    c->rx = malloc(c->rx_cap);
    c->tx_cap = TX_BUF_CAP;
    c->tx = malloc(c->tx_cap);

    if (kind == CONN_HTTP_TLS) {
        c->state = STATE_TLS_HANDSHAKE;
    } else if (kind == CONN_HTTP_PLAIN) {
        c->state = STATE_HTTP_REQ;
    } else {
        c->state = STATE_NATIVE_TCP_OPEN;
    }
    return c;
}

static void client_free(ClientConn *c) {
    if (!c) return;
    if (c->ssl) {
        SSL_shutdown(c->ssl);
        SSL_free(c->ssl);
    }
    if (c->fd != INVALID_SOCK) close_sock(c->fd);
    free(c->rx);
    free(c->tx);
    free(c->ws_frag);
    free(c);
}

static bool client_queue_tx(ClientConn *c, const void *data, size_t len) {
    if (c->tx_len - c->tx_sent + len > c->tx_cap) {
        if (c->tx_sent > 0) {
            memmove(c->tx, c->tx + c->tx_sent, c->tx_len - c->tx_sent);
            c->tx_len -= c->tx_sent;
            c->tx_sent = 0;
        }
        if (c->tx_len + len > c->tx_cap) {
            size_t new_cap = (c->tx_len + len) * 2;
            uint8_t *nb = realloc(c->tx, new_cap);
            if (!nb) return false;
            c->tx = nb;
            c->tx_cap = new_cap;
        }
    }
    memcpy(c->tx + c->tx_len, data, len);
    c->tx_len += len;
    return true;
}

static void ws_queue_frame(ClientConn *c, uint8_t opcode, const void *payload, size_t len) {
    uint8_t hdr[10];
    size_t hlen = 2;
    hdr[0] = (uint8_t)(0x80 | (opcode & 0x0F));
    if (len < 126) {
        hdr[1] = (uint8_t)len;
    } else if (len <= 65535) {
        hdr[1] = 126;
        hdr[2] = (uint8_t)((len >> 8) & 0xFF);
        hdr[3] = (uint8_t)(len & 0xFF);
        hlen = 4;
    } else {
        hdr[1] = 127;
        for (int i = 0; i < 8; i++) {
            hdr[2 + i] = (uint8_t)((len >> ((7 - i) * 8)) & 0xFF);
        }
        hlen = 10;
    }
    client_queue_tx(c, hdr, hlen);
    if (len > 0 && payload) client_queue_tx(c, payload, len);
}

static void send_http_response(ClientConn *c,
                               const char *status,
                               const char *content_type,
                               const void *body,
                               size_t body_len) {
    char hdr[512];
    int hlen = snprintf(hdr, sizeof(hdr),
                        "HTTP/1.1 %s\r\n"
                        "Content-Type: %s\r\n"
                        "Content-Length: %zu\r\n"
                        "Cache-Control: no-store\r\n"
                        "Connection: close\r\n"
                        "\r\n",
                        status, content_type, body_len);
    client_queue_tx(c, hdr, (size_t)hlen);
    if (body && body_len > 0) client_queue_tx(c, body, body_len);
    c->close_after_tx = true;
}

static bool compute_ws_accept(const char *client_key, char *out, size_t out_len) {
    static const char *GUID = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
    char concat[256];
    snprintf(concat, sizeof(concat), "%s%s", client_key, GUID);

    unsigned char sha1[SHA_DIGEST_LENGTH];
    unsigned int sha_len = 0;
    if (!EVP_Digest(concat, strlen(concat), sha1, &sha_len, EVP_sha1(), NULL)) {
        return false;
    }
    if (out_len < 32) return false;
    EVP_EncodeBlock((unsigned char *)out, sha1, (int)sha_len);
    return true;
}

static const char *find_header_value(const char *headers, const char *name, char *out, size_t out_len) {
    size_t nlen = strlen(name);
    const char *p = headers;
    while (*p) {
        const char *eol = strstr(p, "\r\n");
        if (!eol) break;
        if (eol == p) break;
        if ((size_t)(eol - p) > nlen + 1 &&
            g_ascii_strncasecmp(p, name, nlen) == 0 &&
            p[nlen] == ':') {
            const char *val = p + nlen + 1;
            while (val < eol && (*val == ' ' || *val == '\t')) val++;
            size_t vlen = (size_t)(eol - val);
            if (vlen >= out_len) vlen = out_len - 1;
            memcpy(out, val, vlen);
            out[vlen] = '\0';
            return out;
        }
        p = eol + 2;
    }
    return NULL;
}

static bool handle_http_request(NetServer *srv, ClientConn *c) {
    /* Look for end of HTTP headers */
    c->rx[c->rx_len < c->rx_cap ? c->rx_len : c->rx_cap - 1] = '\0';
    char *hdr_end = strstr((char *)c->rx, "\r\n\r\n");
    if (!hdr_end) {
        if (c->rx_len >= 16384) return false;
        return true;
    }

    size_t consumed = (size_t)((hdr_end + 4) - (char *)c->rx);
    char method[16] = {0};
    char path[256] = {0};
    if (sscanf((char *)c->rx, "%15s %255s", method, path) != 2) {
        return false;
    }

    /* Strip query string */
    char *q = strchr(path, '?');
    if (q) *q = '\0';

    if (strcmp(path, "/ws") == 0) {
        char ws_key[128] = {0};
        if (!find_header_value((char *)c->rx, "Sec-WebSocket-Key", ws_key, sizeof(ws_key))) {
            const char *msg = "Missing Sec-WebSocket-Key";
            send_http_response(c, "400 Bad Request", "text/plain", msg, strlen(msg));
            return true;
        }
        char accept[64] = {0};
        if (!compute_ws_accept(ws_key, accept, sizeof(accept))) {
            return false;
        }
        char resp[512];
        int rlen = snprintf(resp, sizeof(resp),
                            "HTTP/1.1 101 Switching Protocols\r\n"
                            "Upgrade: websocket\r\n"
                            "Connection: Upgrade\r\n"
                            "Sec-WebSocket-Accept: %s\r\n"
                            "\r\n",
                            accept);
        client_queue_tx(c, resp, (size_t)rlen);
        c->state = STATE_WS_OPEN;
        memmove(c->rx, c->rx + consumed, c->rx_len - consumed);
        c->rx_len -= consumed;
        record_rx_activity(srv, c->ip, c->kind == CONN_HTTP_TLS ? "WebSocket (WSS)" : "WebSocket (USB)", 0);
        return true;
    }

    const char *res_path = NULL;
    const char *mime = "text/html; charset=utf-8";

    if (strcmp(path, "/") == 0 || strcmp(path, "/index.html") == 0) {
        res_path = "/org/phonemic/app/web/index.html";
        mime = "text/html; charset=utf-8";
    } else if (strcmp(path, "/app.js") == 0) {
        res_path = "/org/phonemic/app/web/app.js";
        mime = "application/javascript; charset=utf-8";
    } else if (strcmp(path, "/processor.js") == 0) {
        res_path = "/org/phonemic/app/web/processor.js";
        mime = "application/javascript; charset=utf-8";
    } else if (strcmp(path, "/health") == 0) {
        const char *ok = "{\"status\":\"ok\"}";
        send_http_response(c, "200 OK", "application/json", ok, strlen(ok));
        memmove(c->rx, c->rx + consumed, c->rx_len - consumed);
        c->rx_len -= consumed;
        return true;
    }

    if (res_path) {
        GError *err = NULL;
        GBytes *bytes = g_resources_lookup_data(res_path, G_RESOURCE_LOOKUP_FLAGS_NONE, &err);
        if (bytes) {
            gsize len = 0;
            const void *ptr = g_bytes_get_data(bytes, &len);
            send_http_response(c, "200 OK", mime, ptr, (size_t)len);
            g_bytes_unref(bytes);
        } else {
            if (err) g_error_free(err);
            const char *nf = "Resource not found";
            send_http_response(c, "404 Not Found", "text/plain", nf, strlen(nf));
        }
    } else {
        const char *nf = "Not Found";
        send_http_response(c, "404 Not Found", "text/plain", nf, strlen(nf));
    }

    memmove(c->rx, c->rx + consumed, c->rx_len - consumed);
    c->rx_len -= consumed;
    return true;
}

static void process_ws_payload(NetServer *srv, ClientConn *c, uint8_t opcode, const uint8_t *data, size_t len) {
    const char *proto = c->kind == CONN_HTTP_TLS ? "WebSocket (WSS)" : "WebSocket (USB)";
    if (opcode == 0x2) {
        /* Binary PCM S16_LE 48kHz mono */
        size_t n_samples = len / sizeof(int16_t);
        if (n_samples > 0) {
            audio_engine_push_samples(srv->engine, (const int16_t *)data, n_samples);
            record_rx_activity(srv, c->ip, proto, len);
        }
    } else if (opcode == 0x1) {
        if (len == 4 && memcmp(data, "ping", 4) == 0) {
            ws_queue_frame(c, 0x1, "pong", 4);
        }
        record_rx_activity(srv, c->ip, proto, len);
    } else if (opcode == 0x9) {
        ws_queue_frame(c, 0xA, data, len);
    }
}

static bool handle_ws_frames(NetServer *srv, ClientConn *c) {
    while (c->rx_len >= 2) {
        uint8_t b0 = c->rx[0];
        uint8_t b1 = c->rx[1];
        bool fin = (b0 & 0x80) != 0;
        uint8_t opcode = b0 & 0x0F;
        bool masked = (b1 & 0x80) != 0;
        uint64_t plen = b1 & 0x7F;
        size_t hdr_len = 2;

        if (plen == 126) {
            if (c->rx_len < 4) return true;
            plen = ((uint64_t)c->rx[2] << 8) | c->rx[3];
            hdr_len = 4;
        } else if (plen == 127) {
            if (c->rx_len < 10) return true;
            plen = 0;
            for (int i = 0; i < 8; i++) {
                plen = (plen << 8) | c->rx[2 + i];
            }
            hdr_len = 10;
        }

        if (plen > 1024 * 1024) return false;
        size_t mask_len = masked ? 4 : 0;
        size_t total = hdr_len + mask_len + (size_t)plen;
        if (c->rx_len < total) return true;

        uint8_t mask[4] = {0};
        if (masked) memcpy(mask, c->rx + hdr_len, 4);

        uint8_t *payload = c->rx + hdr_len + mask_len;
        if (masked) {
            for (size_t i = 0; i < (size_t)plen; i++) {
                payload[i] ^= mask[i & 3];
            }
        }

        if (opcode == 0x8) {
            /* Close */
            ws_queue_frame(c, 0x8, NULL, 0);
            c->close_after_tx = true;
            mark_client_disconnected(srv);
            memmove(c->rx, c->rx + total, c->rx_len - total);
            c->rx_len -= total;
            return true;
        }

        /* Control frames (PING/PONG) can arrive mid-fragment */
        if (opcode >= 0x8) {
            process_ws_payload(srv, c, opcode, payload, (size_t)plen);
        } else {
            if (opcode != 0) {
                c->ws_frag_opcode = opcode;
                c->ws_frag_len = 0;
            }
            if (fin && c->ws_frag_len == 0) {
                process_ws_payload(srv, c, c->ws_frag_opcode, payload, (size_t)plen);
            } else {
                if (c->ws_frag_len + plen > c->ws_frag_cap) {
                    size_t ncap = (c->ws_frag_len + (size_t)plen) * 2;
                    uint8_t *nb = realloc(c->ws_frag, ncap);
                    if (!nb) return false;
                    c->ws_frag = nb;
                    c->ws_frag_cap = ncap;
                }
                memcpy(c->ws_frag + c->ws_frag_len, payload, (size_t)plen);
                c->ws_frag_len += (size_t)plen;
                if (fin) {
                    process_ws_payload(srv, c, c->ws_frag_opcode, c->ws_frag, c->ws_frag_len);
                    c->ws_frag_len = 0;
                }
            }
        }

        memmove(c->rx, c->rx + total, c->rx_len - total);
        c->rx_len -= total;
    }
    return true;
}

static bool handle_native_tcp_frames(NetServer *srv, ClientConn *c) {
    /* Frame: [4B len_be][1B type][1B flags][2B seq_be][payload...] */
    while (c->rx_len >= 8) {
        uint32_t body_len = ((uint32_t)c->rx[0] << 24) |
                            ((uint32_t)c->rx[1] << 16) |
                            ((uint32_t)c->rx[2] << 8) |
                            (uint32_t)c->rx[3];
        if (body_len < 4 || body_len > 256 * 1024) return false;
        size_t total = 4 + body_len;
        if (c->rx_len < total) return true;

        uint8_t type = c->rx[4];
        const uint8_t *payload = c->rx + 8;
        size_t plen = body_len - 4;

        if (type == 1) {
            size_t n_samples = plen / sizeof(int16_t);
            if (n_samples > 0) {
                audio_engine_push_samples(srv->engine, (const int16_t *)payload, n_samples);
                record_rx_activity(srv, c->ip, "Android TCP", plen);
            }
        } else if (type == 2) {
            /* PING -> reply PONG (type=4) */
            uint8_t pong[8];
            pong[0] = 0; pong[1] = 0; pong[2] = 0; pong[3] = 4;
            pong[4] = 4; pong[5] = c->rx[5]; pong[6] = c->rx[6]; pong[7] = c->rx[7];
            client_queue_tx(c, pong, sizeof(pong));
            record_rx_activity(srv, c->ip, "Android TCP", 0);
        } else if (type == 3) {
            mark_client_disconnected(srv);
            return false;
        }

        memmove(c->rx, c->rx + total, c->rx_len - total);
        c->rx_len -= total;
    }
    return true;
}

static void handle_udp_packets(NetServer *srv) {
    uint8_t buf[8192];
    struct sockaddr_storage src;
    for (;;) {
        socklen_t slen = sizeof(src);
        int n = recvfrom(srv->udp_fd, (char *)buf, (int)sizeof(buf), 0, (struct sockaddr *)&src, &slen);
        if (n < 0) {
            if (sock_would_block()) break;
            break;
        }
        if (n < 12) continue;
        if (buf[0] != 'P' || buf[1] != 'M' || buf[2] != 'I' || buf[3] != 'C') continue;
        if (buf[4] != 1) continue;

        char ip[64] = "unknown";
        if (src.ss_family == AF_INET) {
            inet_ntop(AF_INET, &((struct sockaddr_in *)&src)->sin_addr, ip, sizeof(ip));
        } else if (src.ss_family == AF_INET6) {
            struct sockaddr_in6 *s6 = (struct sockaddr_in6 *)&src;
            if (IN6_IS_ADDR_V4MAPPED(&s6->sin6_addr)) {
                struct in_addr v4;
                memcpy(&v4, &s6->sin6_addr.s6_addr[12], 4);
                inet_ntop(AF_INET, &v4, ip, sizeof(ip));
            } else {
                inet_ntop(AF_INET6, &s6->sin6_addr, ip, sizeof(ip));
            }
        }

        uint8_t type = buf[5];
        if (type == 1) {
            size_t plen = (size_t)(n - 12);
            size_t n_samples = plen / sizeof(int16_t);
            if (n_samples > 0) {
                audio_engine_push_samples(srv->engine, (const int16_t *)(buf + 12), n_samples);
                record_rx_activity(srv, ip, "Android UDP", plen);
            }
        } else if (type == 2) {
            /* PING -> echo PONG (type=4) */
            buf[5] = 4;
            sendto(srv->udp_fd, (const char *)buf, 12, 0, (struct sockaddr *)&src, slen);
            record_rx_activity(srv, ip, "Android UDP", 0);
        } else if (type == 3) {
            mark_client_disconnected(srv);
        }
    }
}

static void format_peer_ip(const struct sockaddr_storage *ss, char *out, size_t out_len) {
    if (ss->ss_family == AF_INET) {
        inet_ntop(AF_INET, &((const struct sockaddr_in *)ss)->sin_addr, out, out_len);
    } else if (ss->ss_family == AF_INET6) {
        const struct sockaddr_in6 *s6 = (const struct sockaddr_in6 *)ss;
        if (IN6_IS_ADDR_V4MAPPED(&s6->sin6_addr)) {
            struct in_addr v4;
            memcpy(&v4, &s6->sin6_addr.s6_addr[12], 4);
            inet_ntop(AF_INET, &v4, out, out_len);
        } else {
            inet_ntop(AF_INET6, &s6->sin6_addr, out, out_len);
        }
    } else {
        snprintf(out, out_len, "unknown");
    }
}

static void accept_on(NetServer *srv, sock_t listen_fd, ConnKind kind) {
    for (;;) {
        struct sockaddr_storage ss;
        socklen_t slen = sizeof(ss);
        sock_t cfd = accept(listen_fd, (struct sockaddr *)&ss, &slen);
        if (cfd == INVALID_SOCK) break;

        set_nonblocking(cfd);
        set_tcp_nodelay(cfd);

        int slot = -1;
        for (int i = 0; i < MAX_CLIENTS; i++) {
            if (!srv->clients[i]) {
                slot = i;
                break;
            }
        }
        if (slot < 0) {
            close_sock(cfd);
            continue;
        }

        char ip[64];
        format_peer_ip(&ss, ip, sizeof(ip));

        SSL *ssl = NULL;
        if (kind == CONN_HTTP_TLS) {
            ssl = SSL_new(srv->ssl_ctx);
            if (!ssl) {
                close_sock(cfd);
                continue;
            }
            SSL_set_fd(ssl, (int)cfd);
            SSL_set_accept_state(ssl);
        }

        srv->clients[slot] = client_new(cfd, kind, ssl, ip);
        if (!srv->clients[slot]) {
            if (ssl) SSL_free(ssl);
            close_sock(cfd);
        }
    }
}

static bool process_client_read(NetServer *srv, ClientConn *c) {
    if (c->state == STATE_TLS_HANDSHAKE) {
        int r = SSL_accept(c->ssl);
        if (r == 1) {
            c->state = STATE_HTTP_REQ;
        } else {
            int err = SSL_get_error(c->ssl, r);
            if (err == SSL_ERROR_WANT_READ || err == SSL_ERROR_WANT_WRITE) {
                return true;
            }
            return false;
        }
    }

    for (;;) {
        if (c->rx_len >= c->rx_cap) {
            if (c->rx_cap >= 1024 * 1024) return false;
            size_t ncap = c->rx_cap * 2;
            uint8_t *nb = realloc(c->rx, ncap);
            if (!nb) return false;
            c->rx = nb;
            c->rx_cap = ncap;
        }

        int n;
        if (c->ssl) {
            n = SSL_read(c->ssl, c->rx + c->rx_len, (int)(c->rx_cap - c->rx_len));
            if (n <= 0) {
                int err = SSL_get_error(c->ssl, n);
                if (err == SSL_ERROR_WANT_READ || err == SSL_ERROR_WANT_WRITE) break;
                return false;
            }
        } else {
            n = recv(c->fd, (char *)(c->rx + c->rx_len), (int)(c->rx_cap - c->rx_len), 0);
            if (n < 0) {
                if (sock_would_block()) break;
                return false;
            }
            if (n == 0) return false;
        }
        c->rx_len += (size_t)n;

        if (c->state == STATE_HTTP_REQ) {
            if (!handle_http_request(srv, c)) return false;
        }
        if (c->state == STATE_WS_OPEN) {
            if (!handle_ws_frames(srv, c)) return false;
        } else if (c->state == STATE_NATIVE_TCP_OPEN) {
            if (!handle_native_tcp_frames(srv, c)) return false;
        }

        if (c->ssl && SSL_pending(c->ssl) > 0) continue;
        if (!c->ssl) break;
    }
    return true;
}

static bool process_client_write(ClientConn *c) {
    while (c->tx_sent < c->tx_len) {
        size_t rem = c->tx_len - c->tx_sent;
        int n;
        if (c->ssl) {
            n = SSL_write(c->ssl, c->tx + c->tx_sent, (int)rem);
            if (n <= 0) {
                int err = SSL_get_error(c->ssl, n);
                if (err == SSL_ERROR_WANT_READ || err == SSL_ERROR_WANT_WRITE) return true;
                return false;
            }
        } else {
            n = send(c->fd, (const char *)(c->tx + c->tx_sent), (int)rem, MSG_NOSIGNAL);
            if (n < 0) {
                if (sock_would_block()) return true;
                return false;
            }
        }
        c->tx_sent += (size_t)n;
    }
    c->tx_len = 0;
    c->tx_sent = 0;
    if (c->close_after_tx) return false;
    return true;
}

static void *server_thread_fn(void *arg) {
    NetServer *srv = arg;

    while (atomic_load_explicit(&srv->running, memory_order_acquire)) {
#ifdef _WIN32
        WSAPOLLFD fds[5 + MAX_CLIENTS];
#else
        struct pollfd fds[5 + MAX_CLIENTS];
#endif
        int map_idx[5 + MAX_CLIENTS];
        int nfds = 0;

        fds[nfds].fd = srv->wake_fd;
        fds[nfds].events = POLLIN;
        fds[nfds].revents = 0;
        map_idx[nfds++] = -1;

        fds[nfds].fd = srv->listen_https_fd;
        fds[nfds].events = POLLIN;
        fds[nfds].revents = 0;
        map_idx[nfds++] = -2;

        fds[nfds].fd = srv->listen_http_fd;
        fds[nfds].events = POLLIN;
        fds[nfds].revents = 0;
        map_idx[nfds++] = -3;

        fds[nfds].fd = srv->listen_tcp_fd;
        fds[nfds].events = POLLIN;
        fds[nfds].revents = 0;
        map_idx[nfds++] = -4;

        fds[nfds].fd = srv->udp_fd;
        fds[nfds].events = POLLIN;
        fds[nfds].revents = 0;
        map_idx[nfds++] = -5;

        for (int i = 0; i < MAX_CLIENTS; i++) {
            ClientConn *c = srv->clients[i];
            if (!c) continue;
            short ev = POLLIN;
            if (c->tx_sent < c->tx_len || (c->ssl && SSL_want_write(c->ssl))) {
                ev |= POLLOUT;
            }
            fds[nfds].fd = c->fd;
            fds[nfds].events = ev;
            fds[nfds].revents = 0;
            map_idx[nfds++] = i;
        }

#ifdef _WIN32
        int ret = WSAPoll(fds, (ULONG)nfds, 500);
        if (ret < 0) {
            if (WSAGetLastError() == WSAEINTR) continue;
            break;
        }
#else
        int ret = poll(fds, (nfds_t)nfds, 500);
        if (ret < 0) {
            if (errno == EINTR) continue;
            break;
        }
#endif

        /* Auto-expire idle UDP/streaming status after 3 seconds of silence */
        uint64_t t = now_ms();
        pthread_mutex_lock(&srv->stats_lock);
        if (srv->client_connected && srv->last_rx_ms > 0 && (t - srv->last_rx_ms) > 3000) {
            srv->client_connected = false;
            srv->kbps = 0.0;
        }
        pthread_mutex_unlock(&srv->stats_lock);

        for (int i = 0; i < nfds; i++) {
            if (fds[i].revents == 0) continue;
            int id = map_idx[i];

            if (id == -1) {
#ifdef _WIN32
                char v[64];
                while (recv(srv->wake_fd, v, sizeof(v), 0) > 0) {}
#else
                uint64_t v;
                if (read(srv->wake_fd, &v, sizeof(v)) < 0) {}
#endif
                continue;
            }
            if (id == -2) {
                accept_on(srv, srv->listen_https_fd, CONN_HTTP_TLS);
                continue;
            }
            if (id == -3) {
                accept_on(srv, srv->listen_http_fd, CONN_HTTP_PLAIN);
                continue;
            }
            if (id == -4) {
                accept_on(srv, srv->listen_tcp_fd, CONN_NATIVE_TCP);
                continue;
            }
            if (id == -5) {
                handle_udp_packets(srv);
                continue;
            }

            ClientConn *c = srv->clients[id];
            if (!c) continue;

            bool alive = true;
            if (fds[i].revents & (POLLERR | POLLHUP | POLLNVAL)) {
                alive = false;
            }
            if (alive && (fds[i].revents & POLLIN)) {
                alive = process_client_read(srv, c);
            }
            if (alive && (fds[i].revents & POLLOUT)) {
                alive = process_client_write(c);
            }
            if (!alive) {
                if (c->state == STATE_WS_OPEN || c->state == STATE_NATIVE_TCP_OPEN) {
                    mark_client_disconnected(srv);
                }
                client_free(c);
                srv->clients[id] = NULL;
            }
        }
    }

    return NULL;
}

NetServer *net_server_new(AudioEngine *engine) {
    ensure_net_init();
    NetServer *srv = calloc(1, sizeof(NetServer));
    if (!srv) return NULL;
    srv->engine = engine;
    srv->wake_fd = INVALID_SOCK;
#ifdef _WIN32
    srv->wake_tx_fd = INVALID_SOCK;
#endif
    srv->listen_https_fd = INVALID_SOCK;
    srv->listen_http_fd = INVALID_SOCK;
    srv->listen_tcp_fd = INVALID_SOCK;
    srv->udp_fd = INVALID_SOCK;
    pthread_mutex_init(&srv->stats_lock, NULL);
    atomic_init(&srv->running, false);
    return srv;
}

void net_server_free(NetServer *srv) {
    if (!srv) return;
    net_server_stop(srv);
    pthread_mutex_destroy(&srv->stats_lock);
    free(srv);
}

bool net_server_start(NetServer *srv,
                      uint16_t https_port,
                      uint16_t http_port,
                      uint16_t native_port,
                      char *err_buf,
                      size_t err_len) {
    if (!srv) return false;
    if (atomic_load_explicit(&srv->running, memory_order_acquire)) return true;

    ensure_net_init();
    srv->https_port = https_port;
    srv->http_port = http_port;
    srv->native_port = native_port;

    srv->ssl_ctx = create_ssl_ctx(err_buf, err_len);
    if (!srv->ssl_ctx) return false;

#ifdef _WIN32
    srv->wake_fd = socket(AF_INET, SOCK_DGRAM, 0);
    srv->wake_tx_fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (srv->wake_fd != INVALID_SOCK) {
        struct sockaddr_in wa = {0};
        wa.sin_family = AF_INET;
        inet_pton(AF_INET, "127.0.0.1", &wa.sin_addr);
        wa.sin_port = 0;
        socklen_t wlen = sizeof(srv->wake_addr);
        if (bind(srv->wake_fd, (struct sockaddr *)&wa, sizeof(wa)) != 0 ||
            getsockname(srv->wake_fd, (struct sockaddr *)&srv->wake_addr, &wlen) != 0) {
            close_sock(srv->wake_fd);
            srv->wake_fd = INVALID_SOCK;
        } else {
            set_nonblocking(srv->wake_fd);
        }
    }
#else
    srv->wake_fd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
#endif
    srv->listen_https_fd = create_tcp_listener(https_port, err_buf, err_len);
    srv->listen_http_fd = create_tcp_listener(http_port, err_buf, err_len);
    srv->listen_tcp_fd = create_tcp_listener(native_port, err_buf, err_len);
    srv->udp_fd = create_udp_listener(native_port, err_buf, err_len);

    if (srv->wake_fd == INVALID_SOCK ||
#ifdef _WIN32
        srv->wake_tx_fd == INVALID_SOCK ||
#endif
        srv->listen_https_fd == INVALID_SOCK || srv->listen_http_fd == INVALID_SOCK ||
        srv->listen_tcp_fd == INVALID_SOCK || srv->udp_fd == INVALID_SOCK) {
        net_server_stop(srv);
        return false;
    }

    pthread_mutex_lock(&srv->stats_lock);
    srv->client_connected = false;
    srv->client_ip[0] = '\0';
    snprintf(srv->client_proto, sizeof(srv->client_proto), "Waiting");
    srv->bytes_rx = 0;
    srv->packets_rx = 0;
    srv->kbps = 0.0;
    pthread_mutex_unlock(&srv->stats_lock);

    atomic_store_explicit(&srv->running, true, memory_order_release);
    if (pthread_create(&srv->thread, NULL, server_thread_fn, srv) != 0) {
        atomic_store_explicit(&srv->running, false, memory_order_release);
        net_server_stop(srv);
        if (err_buf) snprintf(err_buf, err_len, "Failed to create network thread");
        return false;
    }

    return true;
}

void net_server_stop(NetServer *srv) {
    if (!srv) return;
    bool was_running = atomic_exchange_explicit(&srv->running, false, memory_order_acq_rel);
    if (was_running) {
        if (srv->wake_fd != INVALID_SOCK) {
#ifdef _WIN32
            if (srv->wake_tx_fd != INVALID_SOCK) {
                char v = 1;
                sendto(srv->wake_tx_fd, &v, 1, 0,
                       (struct sockaddr *)&srv->wake_addr, sizeof(srv->wake_addr));
            }
#else
            uint64_t v = 1;
            if (write(srv->wake_fd, &v, sizeof(v)) < 0) {}
#endif
        }
        pthread_join(srv->thread, NULL);
    }

    for (int i = 0; i < MAX_CLIENTS; i++) {
        if (srv->clients[i]) {
            client_free(srv->clients[i]);
            srv->clients[i] = NULL;
        }
    }
    if (srv->wake_fd != INVALID_SOCK) { close_sock(srv->wake_fd); srv->wake_fd = INVALID_SOCK; }
#ifdef _WIN32
    if (srv->wake_tx_fd != INVALID_SOCK) { close_sock(srv->wake_tx_fd); srv->wake_tx_fd = INVALID_SOCK; }
#endif
    if (srv->listen_https_fd != INVALID_SOCK) { close_sock(srv->listen_https_fd); srv->listen_https_fd = INVALID_SOCK; }
    if (srv->listen_http_fd != INVALID_SOCK) { close_sock(srv->listen_http_fd); srv->listen_http_fd = INVALID_SOCK; }
    if (srv->listen_tcp_fd != INVALID_SOCK) { close_sock(srv->listen_tcp_fd); srv->listen_tcp_fd = INVALID_SOCK; }
    if (srv->udp_fd != INVALID_SOCK) { close_sock(srv->udp_fd); srv->udp_fd = INVALID_SOCK; }
    if (srv->ssl_ctx) { SSL_CTX_free(srv->ssl_ctx); srv->ssl_ctx = NULL; }

    mark_client_disconnected(srv);
}

bool net_server_is_running(const NetServer *srv) {
    return srv && atomic_load_explicit(&srv->running, memory_order_acquire);
}

void net_server_get_stats(NetServer *srv, NetStats *out) {
    if (!srv || !out) return;
    memset(out, 0, sizeof(*out));
    out->running = net_server_is_running(srv);
    pthread_mutex_lock(&srv->stats_lock);
    out->client_connected = srv->client_connected;
    snprintf(out->client_ip, sizeof(out->client_ip), "%s", srv->client_ip);
    snprintf(out->client_proto, sizeof(out->client_proto), "%s", srv->client_proto);
    out->bytes_received = srv->bytes_rx;
    out->packets_received = srv->packets_rx;
    out->kbps = srv->kbps;
    pthread_mutex_unlock(&srv->stats_lock);
}
