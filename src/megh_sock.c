#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include "megh.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET megh_os_sock_t;
#define MEGH_OS_INVALID_SOCK INVALID_SOCKET
#define megh_os_close closesocket
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>
typedef int megh_os_sock_t;
#define MEGH_OS_INVALID_SOCK (-1)
#define megh_os_close close
#endif

static megh_os_sock_t megh__to_os_sock(MeghSock s) {
    return s.valid ? (megh_os_sock_t)s.fd : MEGH_OS_INVALID_SOCK;
}

static MeghSock megh__from_os_sock(megh_os_sock_t s) {
    if (s == MEGH_OS_INVALID_SOCK) {
        return MEGH_SOCK_INVALID;
    }
    return (MeghSock){(uintptr_t)s, true};
}

bool megh_net_init(void) {
#ifdef _WIN32
    WSADATA wsa;
    return WSAStartup(MAKEWORD(2, 2), &wsa) == 0;
#else
    return true;
#endif
}

void megh_net_shutdown(void) {
#ifdef _WIN32
    WSACleanup();
#endif
}

static bool megh__resolve_addr(const char *host, uint16_t port, int socktype,
                               struct addrinfo **out_res) {
    char port_buf[16];
    snprintf(port_buf, sizeof(port_buf), "%u", (unsigned)port);
    struct addrinfo hints;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = socktype;
    hints.ai_flags = AI_PASSIVE;
    const char *node = (host && host[0] != '\0') ? host : "0.0.0.0";
    return getaddrinfo(node, port_buf, &hints, out_res) == 0 && *out_res != NULL;
}

MeghSock megh_tcp_listen(const char *host, uint16_t port, int backlog) {
    struct addrinfo *res = NULL;
    if (!megh__resolve_addr(host, port, SOCK_STREAM, &res)) {
        return MEGH_SOCK_INVALID;
    }
    megh_os_sock_t fd = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
    if (fd == MEGH_OS_INVALID_SOCK) {
        freeaddrinfo(res);
        return MEGH_SOCK_INVALID;
    }
    int opt = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, (const char *)&opt, sizeof(opt));
    if (bind(fd, res->ai_addr, (int)res->ai_addrlen) != 0 ||
        listen(fd, backlog > 0 ? backlog : 16) != 0) {
        megh_os_close(fd);
        freeaddrinfo(res);
        return MEGH_SOCK_INVALID;
    }
    freeaddrinfo(res);
    return megh__from_os_sock(fd);
}

MeghSock megh_tcp_accept(MeghSock listener) {
    megh_os_sock_t lfd = megh__to_os_sock(listener);
    if (lfd == MEGH_OS_INVALID_SOCK) {
        return MEGH_SOCK_INVALID;
    }
    megh_os_sock_t cfd = accept(lfd, NULL, NULL);
    return megh__from_os_sock(cfd);
}

MeghSock megh_tcp_connect(const char *host, uint16_t port) {
    if (!host) {
        return MEGH_SOCK_INVALID;
    }
    struct addrinfo *res = NULL;
    if (!megh__resolve_addr(host, port, SOCK_STREAM, &res)) {
        return MEGH_SOCK_INVALID;
    }
    megh_os_sock_t fd = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
    if (fd == MEGH_OS_INVALID_SOCK) {
        freeaddrinfo(res);
        return MEGH_SOCK_INVALID;
    }
    if (connect(fd, res->ai_addr, (int)res->ai_addrlen) != 0) {
        megh_os_close(fd);
        freeaddrinfo(res);
        return MEGH_SOCK_INVALID;
    }
    freeaddrinfo(res);
    return megh__from_os_sock(fd);
}

MeghSock megh_udp_open(const char *bind_host, uint16_t bind_port) {
    struct addrinfo *res = NULL;
    if (!megh__resolve_addr(bind_host, bind_port, SOCK_DGRAM, &res)) {
        return MEGH_SOCK_INVALID;
    }
    megh_os_sock_t fd = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
    if (fd == MEGH_OS_INVALID_SOCK) {
        freeaddrinfo(res);
        return MEGH_SOCK_INVALID;
    }
    if (bind_port != 0 || (bind_host && bind_host[0] != '\0')) {
        if (bind(fd, res->ai_addr, (int)res->ai_addrlen) != 0) {
            megh_os_close(fd);
            freeaddrinfo(res);
            return MEGH_SOCK_INVALID;
        }
    }
    freeaddrinfo(res);
    return megh__from_os_sock(fd);
}

ptrdiff_t megh_sock_read(MeghSock sock, void *buf, size_t len) {
    megh_os_sock_t fd = megh__to_os_sock(sock);
    if (fd == MEGH_OS_INVALID_SOCK || (!buf && len > 0)) {
        return -1;
    }
#ifdef _WIN32
    return (ptrdiff_t)recv(fd, (char *)buf, (int)len, 0);
#else
    return (ptrdiff_t)recv(fd, buf, len, 0);
#endif
}

ptrdiff_t megh_sock_write(MeghSock sock, const void *buf, size_t len) {
    megh_os_sock_t fd = megh__to_os_sock(sock);
    if (fd == MEGH_OS_INVALID_SOCK || (!buf && len > 0)) {
        return -1;
    }
#ifdef _WIN32
    return (ptrdiff_t)send(fd, (const char *)buf, (int)len, 0);
#else
    return (ptrdiff_t)send(fd, buf, len, 0);
#endif
}

ptrdiff_t megh_udp_sendto(MeghSock sock, const char *host, uint16_t port,
                          const void *buf, size_t len) {
    megh_os_sock_t fd = megh__to_os_sock(sock);
    if (fd == MEGH_OS_INVALID_SOCK || !host) {
        return -1;
    }
    struct addrinfo *res = NULL;
    if (!megh__resolve_addr(host, port, SOCK_DGRAM, &res)) {
        return -1;
    }
#ifdef _WIN32
    ptrdiff_t n = (ptrdiff_t)sendto(fd, (const char *)buf, (int)len, 0,
                                    res->ai_addr, (int)res->ai_addrlen);
#else
    ptrdiff_t n = (ptrdiff_t)sendto(fd, buf, len, 0,
                                    res->ai_addr, res->ai_addrlen);
#endif
    freeaddrinfo(res);
    return n;
}

ptrdiff_t megh_udp_recvfrom(MeghSock sock, void *buf, size_t len) {
    megh_os_sock_t fd = megh__to_os_sock(sock);
    if (fd == MEGH_OS_INVALID_SOCK) {
        return -1;
    }
#ifdef _WIN32
    return (ptrdiff_t)recvfrom(fd, (char *)buf, (int)len, 0, NULL, NULL);
#else
    return (ptrdiff_t)recvfrom(fd, buf, len, 0, NULL, NULL);
#endif
}

bool megh_sock_set_nonblocking(MeghSock sock, bool nonblocking) {
    megh_os_sock_t fd = megh__to_os_sock(sock);
    if (fd == MEGH_OS_INVALID_SOCK) {
        return false;
    }
#ifdef _WIN32
    u_long mode = nonblocking ? 1UL : 0UL;
    return ioctlsocket(fd, FIONBIO, &mode) == 0;
#else
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0) {
        return false;
    }
    if (nonblocking) {
        flags |= O_NONBLOCK;
    } else {
        flags &= ~O_NONBLOCK;
    }
    return fcntl(fd, F_SETFL, flags) == 0;
#endif
}

uint16_t megh_sock_local_port(MeghSock sock) {
    megh_os_sock_t fd = megh__to_os_sock(sock);
    if (fd == MEGH_OS_INVALID_SOCK) {
        return 0;
    }
    struct sockaddr_in addr;
    socklen_t addrlen = sizeof(addr);
    if (getsockname(fd, (struct sockaddr *)&addr, &addrlen) != 0) {
        return 0;
    }
    return ntohs(addr.sin_port);
}

void megh_sock_close(MeghSock sock) {
    megh_os_sock_t fd = megh__to_os_sock(sock);
    if (fd != MEGH_OS_INVALID_SOCK) {
        megh_os_close(fd);
    }
}

int megh_poll(MeghPollFd *fds, size_t count, int timeout_ms) {
    if (!fds || count == 0) {
        return 0;
    }
#ifdef _WIN32
    WSAPOLLFD *pfds = (WSAPOLLFD *)calloc(count, sizeof(WSAPOLLFD));
#else
    struct pollfd *pfds = (struct pollfd *)calloc(count, sizeof(struct pollfd));
#endif
    if (!pfds) {
        return -1;
    }
    for (size_t i = 0; i < count; i++) {
        pfds[i].fd = megh__to_os_sock(fds[i].sock);
        pfds[i].events = 0;
        if (fds[i].events & MEGH_POLL_IN) {
            pfds[i].events |= POLLIN;
        }
        if (fds[i].events & MEGH_POLL_OUT) {
            pfds[i].events |= POLLOUT;
        }
        fds[i].revents = 0;
    }
#ifdef _WIN32
    int rc = WSAPoll(pfds, (ULONG)count, timeout_ms);
#else
    int rc = poll(pfds, (nfds_t)count, timeout_ms);
#endif
    if (rc > 0) {
        for (size_t i = 0; i < count; i++) {
            int rev = 0;
            if (pfds[i].revents & POLLIN) {
                rev |= MEGH_POLL_IN;
            }
            if (pfds[i].revents & POLLOUT) {
                rev |= MEGH_POLL_OUT;
            }
            if (pfds[i].revents & (POLLERR | POLLHUP | POLLNVAL)) {
                rev |= MEGH_POLL_ERR;
            }
            fds[i].revents = rev;
        }
    }
    free(pfds);
    return rc;
}
