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
#if defined(__linux__)
#include <sys/epoll.h>
#elif defined(__APPLE__) || defined(__FreeBSD__) || defined(__OpenBSD__) || defined(__NetBSD__)
#include <sys/event.h>
#include <sys/time.h>
#endif
typedef int megh_os_sock_t;
#define MEGH_OS_INVALID_SOCK (-1)
#define megh_os_close close
#endif

static megh_os_sock_t megh__to_os_sock(MeghSock s) {
    return s.valid ? (megh_os_sock_t)s.fd : MEGH_OS_INVALID_SOCK;
}

static void megh__disable_sigpipe(megh_os_sock_t fd) {
#if defined(SO_NOSIGPIPE)
    int on = 1;
    setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, (const char *)&on, sizeof(on));
#else
    (void)fd;
#endif
}

static MeghSock megh__from_os_sock(megh_os_sock_t s) {
    if (s == MEGH_OS_INVALID_SOCK) {
        return MEGH_SOCK_INVALID;
    }
    megh__disable_sigpipe(s);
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
#ifdef _WIN32
    setsockopt(fd, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, (const char *)&opt, sizeof(opt));
#else
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, (const char *)&opt, sizeof(opt));
#endif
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
#elif defined(MSG_NOSIGNAL)
    return (ptrdiff_t)send(fd, buf, len, MSG_NOSIGNAL);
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

typedef struct MeghLoopSlot {
    MeghSock sock;
    void *user_data;
    int events;
    bool active;
    ptrdiff_t next_free;
} MeghLoopSlot;

typedef struct MeghFdEntry {
    uintptr_t fd;
    size_t slot_idx;
    uint8_t state; /* 0 = empty, 1 = filled, 2 = tombstone */
} MeghFdEntry;

struct MeghEventLoop {
#if defined(__linux__) || defined(__APPLE__) || defined(__FreeBSD__) || defined(__OpenBSD__) || defined(__NetBSD__)
    int backend_fd;
#endif
    MeghLoopSlot *slots;
    size_t cap;
    ptrdiff_t free_head;
    MeghFdEntry *fd_tab;
    size_t fd_cap;
    size_t fd_count;
    size_t fd_tombs;
    int max_events;
};

static size_t megh__fd_hash(uintptr_t fd) {
    uint64_t x = (uint64_t)fd;
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
    return (size_t)(x ^ (x >> 31));
}

static bool megh__loop_rehash(MeghEventLoop *loop, size_t new_cap) {
    MeghFdEntry *nt = (MeghFdEntry *)calloc(new_cap, sizeof(MeghFdEntry));
    if (!nt) {
        return false;
    }
    size_t mask = new_cap - 1;
    for (size_t i = 0; i < loop->fd_cap; i++) {
        if (loop->fd_tab[i].state != 1) {
            continue;
        }
        size_t pos = megh__fd_hash(loop->fd_tab[i].fd) & mask;
        while (nt[pos].state == 1) {
            pos = (pos + 1) & mask;
        }
        nt[pos] = loop->fd_tab[i];
    }
    free(loop->fd_tab);
    loop->fd_tab = nt;
    loop->fd_cap = new_cap;
    loop->fd_tombs = 0;
    return true;
}

static ptrdiff_t megh__loop_find_slot(const MeghEventLoop *loop, MeghSock sock) {
    if (!loop->fd_tab || loop->fd_cap == 0) {
        return -1;
    }
    size_t mask = loop->fd_cap - 1;
    size_t pos = megh__fd_hash(sock.fd) & mask;
    for (;;) {
        const MeghFdEntry *e = &loop->fd_tab[pos];
        if (e->state == 0) {
            return -1;
        }
        if (e->state == 1 && e->fd == sock.fd) {
            return (ptrdiff_t)e->slot_idx;
        }
        pos = (pos + 1) & mask;
    }
}

static bool megh__loop_map_insert(MeghEventLoop *loop, uintptr_t fd,
                                  size_t slot_idx) {
    if ((loop->fd_count + loop->fd_tombs + 1) * 10 >= loop->fd_cap * 7) {
        size_t nc = (loop->fd_count * 2 >= loop->fd_cap) ? loop->fd_cap * 2
                                                         : loop->fd_cap;
        if (!megh__loop_rehash(loop, nc)) {
            return false;
        }
    }
    size_t mask = loop->fd_cap - 1;
    size_t pos = megh__fd_hash(fd) & mask;
    size_t first_tomb = (size_t)-1;
    for (;;) {
        MeghFdEntry *e = &loop->fd_tab[pos];
        if (e->state == 0) {
            size_t dst = (first_tomb != (size_t)-1) ? first_tomb : pos;
            if (loop->fd_tab[dst].state == 2) {
                loop->fd_tombs--;
            }
            loop->fd_tab[dst].fd = fd;
            loop->fd_tab[dst].slot_idx = slot_idx;
            loop->fd_tab[dst].state = 1;
            loop->fd_count++;
            return true;
        }
        if (e->state == 2 && first_tomb == (size_t)-1) {
            first_tomb = pos;
        }
        pos = (pos + 1) & mask;
    }
}

static void megh__loop_map_remove(MeghEventLoop *loop, uintptr_t fd) {
    size_t mask = loop->fd_cap - 1;
    size_t pos = megh__fd_hash(fd) & mask;
    for (;;) {
        MeghFdEntry *e = &loop->fd_tab[pos];
        if (e->state == 0) {
            return;
        }
        if (e->state == 1 && e->fd == fd) {
            e->state = 2;
            loop->fd_count--;
            loop->fd_tombs++;
            return;
        }
        pos = (pos + 1) & mask;
    }
}

static ptrdiff_t megh__loop_alloc_slot(MeghEventLoop *loop) {
    if (loop->free_head >= 0) {
        ptrdiff_t idx = loop->free_head;
        loop->free_head = loop->slots[idx].next_free;
        return idx;
    }
    size_t old_cap = loop->cap;
    size_t new_cap = old_cap ? old_cap * 2 : 64;
    MeghLoopSlot *grown =
        (MeghLoopSlot *)realloc(loop->slots, new_cap * sizeof(MeghLoopSlot));
    if (!grown) {
        return -1;
    }
    memset(grown + old_cap, 0, (new_cap - old_cap) * sizeof(MeghLoopSlot));
    for (size_t i = old_cap + 1; i + 1 < new_cap; i++) {
        grown[i].next_free = (ptrdiff_t)(i + 1);
    }
    grown[new_cap - 1].next_free = -1;
    loop->slots = grown;
    loop->cap = new_cap;
    loop->free_head = (old_cap + 1 < new_cap) ? (ptrdiff_t)(old_cap + 1) : -1;
    return (ptrdiff_t)old_cap;
}

static void megh__loop_free_slot(MeghEventLoop *loop, ptrdiff_t idx) {
    loop->slots[idx].active = false;
    loop->slots[idx].next_free = loop->free_head;
    loop->free_head = idx;
}

MeghEventLoop *megh_loop_create(int max_events) {
    if (max_events <= 0) {
        max_events = 64;
    }
    MeghEventLoop *loop = (MeghEventLoop *)calloc(1, sizeof(MeghEventLoop));
    if (!loop) {
        return NULL;
    }
    loop->max_events = max_events;
    loop->cap = 64;
    loop->slots = (MeghLoopSlot *)calloc(loop->cap, sizeof(MeghLoopSlot));
    loop->fd_cap = 128;
    loop->fd_tab = (MeghFdEntry *)calloc(loop->fd_cap, sizeof(MeghFdEntry));
    if (!loop->slots || !loop->fd_tab) {
        free(loop->slots);
        free(loop->fd_tab);
        free(loop);
        return NULL;
    }
    for (size_t i = 0; i + 1 < loop->cap; i++) {
        loop->slots[i].next_free = (ptrdiff_t)(i + 1);
    }
    loop->slots[loop->cap - 1].next_free = -1;
    loop->free_head = 0;
#if defined(__linux__)
    loop->backend_fd = epoll_create1(EPOLL_CLOEXEC);
    if (loop->backend_fd < 0) {
        free(loop->slots);
        free(loop->fd_tab);
        free(loop);
        return NULL;
    }
#elif defined(__APPLE__) || defined(__FreeBSD__) || defined(__OpenBSD__) || defined(__NetBSD__)
    loop->backend_fd = kqueue();
    if (loop->backend_fd < 0) {
        free(loop->slots);
        free(loop->fd_tab);
        free(loop);
        return NULL;
    }
#endif
    return loop;
}

void megh_loop_destroy(MeghEventLoop *loop) {
    if (!loop) {
        return;
    }
#if defined(__linux__) || defined(__APPLE__) || defined(__FreeBSD__) || defined(__OpenBSD__) || defined(__NetBSD__)
    if (loop->backend_fd >= 0) {
        close(loop->backend_fd);
    }
#endif
    free(loop->slots);
    free(loop->fd_tab);
    free(loop);
}

bool megh_loop_add(MeghEventLoop *loop, MeghSock sock, int events,
                   void *user_data) {
    if (!loop || !sock.valid || megh__loop_find_slot(loop, sock) >= 0) {
        return false;
    }
    ptrdiff_t idx = megh__loop_alloc_slot(loop);
    if (idx < 0) {
        return false;
    }
    if (!megh__loop_map_insert(loop, sock.fd, (size_t)idx)) {
        megh__loop_free_slot(loop, idx);
        return false;
    }
#if defined(__linux__)
    struct epoll_event ev;
    memset(&ev, 0, sizeof(ev));
    if (events & MEGH_POLL_IN) {
        ev.events |= EPOLLIN;
    }
    if (events & MEGH_POLL_OUT) {
        ev.events |= EPOLLOUT;
    }
    ev.data.u32 = (uint32_t)idx;
    if (epoll_ctl(loop->backend_fd, EPOLL_CTL_ADD, (int)sock.fd, &ev) != 0) {
        megh__loop_map_remove(loop, sock.fd);
        megh__loop_free_slot(loop, idx);
        return false;
    }
#elif defined(__APPLE__) || defined(__FreeBSD__) || defined(__OpenBSD__) || defined(__NetBSD__)
    struct kevent kev[2];
    int n = 0;
    if (events & MEGH_POLL_IN) {
        EV_SET(&kev[n++], (uintptr_t)sock.fd, EVFILT_READ, EV_ADD | EV_ENABLE,
               0, 0, (void *)(uintptr_t)idx);
    }
    if (events & MEGH_POLL_OUT) {
        EV_SET(&kev[n++], (uintptr_t)sock.fd, EVFILT_WRITE, EV_ADD | EV_ENABLE,
               0, 0, (void *)(uintptr_t)idx);
    }
    if (n > 0 && kevent(loop->backend_fd, kev, n, NULL, 0, NULL) != 0) {
        megh__loop_map_remove(loop, sock.fd);
        megh__loop_free_slot(loop, idx);
        return false;
    }
#endif
    loop->slots[idx].sock = sock;
    loop->slots[idx].events = events;
    loop->slots[idx].user_data = user_data;
    loop->slots[idx].active = true;
    return true;
}

bool megh_loop_mod(MeghEventLoop *loop, MeghSock sock, int events,
                   void *user_data) {
    if (!loop || !sock.valid) {
        return false;
    }
    ptrdiff_t idx = megh__loop_find_slot(loop, sock);
    if (idx < 0) {
        return false;
    }
#if defined(__linux__)
    struct epoll_event ev;
    memset(&ev, 0, sizeof(ev));
    if (events & MEGH_POLL_IN) {
        ev.events |= EPOLLIN;
    }
    if (events & MEGH_POLL_OUT) {
        ev.events |= EPOLLOUT;
    }
    ev.data.u32 = (uint32_t)idx;
    if (epoll_ctl(loop->backend_fd, EPOLL_CTL_MOD, (int)sock.fd, &ev) != 0) {
        return false;
    }
#elif defined(__APPLE__) || defined(__FreeBSD__) || defined(__OpenBSD__) || defined(__NetBSD__)
    struct kevent kev[2];
    EV_SET(&kev[0], (uintptr_t)sock.fd, EVFILT_READ,
           (events & MEGH_POLL_IN) ? (EV_ADD | EV_ENABLE) : EV_DELETE, 0, 0,
           (void *)(uintptr_t)idx);
    EV_SET(&kev[1], (uintptr_t)sock.fd, EVFILT_WRITE,
           (events & MEGH_POLL_OUT) ? (EV_ADD | EV_ENABLE) : EV_DELETE, 0, 0,
           (void *)(uintptr_t)idx);
    for (int i = 0; i < 2; i++) {
        (void)kevent(loop->backend_fd, &kev[i], 1, NULL, 0, NULL);
    }
#endif
    loop->slots[idx].events = events;
    loop->slots[idx].user_data = user_data;
    return true;
}

bool megh_loop_del(MeghEventLoop *loop, MeghSock sock) {
    if (!loop || !sock.valid) {
        return false;
    }
    ptrdiff_t idx = megh__loop_find_slot(loop, sock);
    if (idx < 0) {
        return false;
    }
#if defined(__linux__)
    epoll_ctl(loop->backend_fd, EPOLL_CTL_DEL, (int)sock.fd, NULL);
#elif defined(__APPLE__) || defined(__FreeBSD__) || defined(__OpenBSD__) || defined(__NetBSD__)
    struct kevent kev[2];
    EV_SET(&kev[0], (uintptr_t)sock.fd, EVFILT_READ, EV_DELETE, 0, 0, NULL);
    EV_SET(&kev[1], (uintptr_t)sock.fd, EVFILT_WRITE, EV_DELETE, 0, 0, NULL);
    for (int i = 0; i < 2; i++) {
        (void)kevent(loop->backend_fd, &kev[i], 1, NULL, 0, NULL);
    }
#endif
    megh__loop_map_remove(loop, sock.fd);
    megh__loop_free_slot(loop, idx);
    return true;
}

int megh_loop_wait(MeghEventLoop *loop, MeghLoopEvent *out_events, int max_out,
                   int timeout_ms) {
    if (!loop || !out_events || max_out <= 0) {
        return -1;
    }
#if defined(__linux__)
    int cap = max_out < loop->max_events ? max_out : loop->max_events;
    struct epoll_event *evs =
        (struct epoll_event *)calloc((size_t)cap, sizeof(struct epoll_event));
    if (!evs) {
        return -1;
    }
    int n = epoll_wait(loop->backend_fd, evs, cap, timeout_ms);
    int out_n = 0;
    for (int i = 0; i < n; i++) {
        uint32_t idx = evs[i].data.u32;
        if (idx >= loop->cap || !loop->slots[idx].active) {
            continue;
        }
        int rev = 0;
        if (evs[i].events & EPOLLIN) {
            rev |= MEGH_POLL_IN;
        }
        if (evs[i].events & EPOLLOUT) {
            rev |= MEGH_POLL_OUT;
        }
        if (evs[i].events & (EPOLLERR | EPOLLHUP)) {
            rev |= MEGH_POLL_ERR;
        }
        out_events[out_n].sock = loop->slots[idx].sock;
        out_events[out_n].user_data = loop->slots[idx].user_data;
        out_events[out_n].revents = rev;
        out_n++;
    }
    free(evs);
    return n < 0 ? -1 : out_n;
#elif defined(__APPLE__) || defined(__FreeBSD__) || defined(__OpenBSD__) || defined(__NetBSD__)
    int cap = max_out < loop->max_events ? max_out : loop->max_events;
    struct kevent *kevs =
        (struct kevent *)calloc((size_t)cap, sizeof(struct kevent));
    if (!kevs) {
        return -1;
    }
    struct timespec ts;
    struct timespec *tsp = NULL;
    if (timeout_ms >= 0) {
        ts.tv_sec = timeout_ms / 1000;
        ts.tv_nsec = (long)(timeout_ms % 1000) * 1000000L;
        tsp = &ts;
    }
    int n = kevent(loop->backend_fd, NULL, 0, kevs, cap, tsp);
    int out_n = 0;
    for (int i = 0; i < n; i++) {
        size_t idx = (size_t)(uintptr_t)kevs[i].udata;
        if (idx >= loop->cap || !loop->slots[idx].active) {
            continue;
        }
        int rev = 0;
        if (kevs[i].filter == EVFILT_READ) {
            rev |= MEGH_POLL_IN;
        }
        if (kevs[i].filter == EVFILT_WRITE) {
            rev |= MEGH_POLL_OUT;
        }
        if (kevs[i].flags & (EV_EOF | EV_ERROR)) {
            rev |= MEGH_POLL_ERR;
        }
        out_events[out_n].sock = loop->slots[idx].sock;
        out_events[out_n].user_data = loop->slots[idx].user_data;
        out_events[out_n].revents = rev;
        out_n++;
    }
    free(kevs);
    return n < 0 ? -1 : out_n;
#else
    size_t active_n = 0;
    for (size_t i = 0; i < loop->cap; i++) {
        if (loop->slots[i].active) {
            active_n++;
        }
    }
    if (active_n == 0) {
        return 0;
    }
    WSAPOLLFD *pfds = (WSAPOLLFD *)calloc(active_n, sizeof(WSAPOLLFD));
    size_t *slot_map = (size_t *)calloc(active_n, sizeof(size_t));
    if (!pfds || !slot_map) {
        free(pfds);
        free(slot_map);
        return -1;
    }
    size_t k = 0;
    for (size_t i = 0; i < loop->cap; i++) {
        if (!loop->slots[i].active) {
            continue;
        }
        pfds[k].fd = megh__to_os_sock(loop->slots[i].sock);
        if (loop->slots[i].events & MEGH_POLL_IN) {
            pfds[k].events |= POLLIN;
        }
        if (loop->slots[i].events & MEGH_POLL_OUT) {
            pfds[k].events |= POLLOUT;
        }
        slot_map[k] = i;
        k++;
    }
    int rc = WSAPoll(pfds, (ULONG)active_n, timeout_ms);
    int out_n = 0;
    if (rc > 0) {
        for (size_t i = 0; i < active_n && out_n < max_out; i++) {
            if (!pfds[i].revents) {
                continue;
            }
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
            size_t idx = slot_map[i];
            out_events[out_n].sock = loop->slots[idx].sock;
            out_events[out_n].user_data = loop->slots[idx].user_data;
            out_events[out_n].revents = rev;
            out_n++;
        }
    }
    free(pfds);
    free(slot_map);
    return rc < 0 ? -1 : out_n;
#endif
}
