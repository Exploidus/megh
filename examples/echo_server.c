#include "megh.h"

#include <stdio.h>
#include <string.h>

/* Minimal HTTP/echo poll server demonstrating MeghSock + megh_poll. */
int main(void) {
    if (!megh_net_init()) {
        fprintf(stderr, "megh_net_init failed\n");
        return 1;
    }

    MeghSock listener = megh_tcp_listen("127.0.0.1", 8090, 16);
    if (!listener.valid) {
        fprintf(stderr, "failed to bind 127.0.0.1:8090\n");
        megh_net_shutdown();
        return 1;
    }

    printf("megh echo/http server listening on http://127.0.0.1:%u\n",
           (unsigned)megh_sock_local_port(listener));

    const char *http_ok =
        "HTTP/1.1 200 OK\r\nContent-Length: 14\r\nConnection: close\r\n\r\nhello from megh";

    for (;;) {
        MeghPollFd pfd = {listener, MEGH_POLL_IN, 0};
        if (megh_poll(&pfd, 1, 1000) > 0 && (pfd.revents & MEGH_POLL_IN)) {
            MeghSock client = megh_tcp_accept(listener);
            if (client.valid) {
                char buf[1024];
                ptrdiff_t n = megh_sock_read(client, buf, sizeof(buf) - 1);
                if (n > 0) {
                    buf[n] = '\0';
                    if (strncmp(buf, "GET ", 4) == 0) {
                        megh_sock_write(client, http_ok, strlen(http_ok));
                    } else {
                        megh_sock_write(client, buf, (size_t)n);
                    }
                }
                megh_sock_close(client);
            }
        }
    }

    megh_sock_close(listener);
    megh_net_shutdown();
    return 0;
}
