/*
 * C-CHAT client: plain stdin/stdout. poll() on the keyboard and the socket.
 * usage: client <host> <port> <username>
 */
#include <errno.h>
#include <netdb.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#define BUF_SIZE 1024

static int connect_to(const char *host, const char *port)
{
    struct addrinfo hints = { .ai_family = AF_UNSPEC, .ai_socktype = SOCK_STREAM }, *res, *p;
    int fd = -1, rc = getaddrinfo(host, port, &hints, &res);
    if (rc) { fprintf(stderr, "getaddrinfo: %s\n", gai_strerror(rc)); return -1; }
    for (p = res; p; p = p->ai_next) {
        fd = socket(p->ai_family, p->ai_socktype, p->ai_protocol);
        if (fd < 0) continue;
        if (connect(fd, p->ai_addr, p->ai_addrlen) == 0) break;
        close(fd);
        fd = -1;
    }
    freeaddrinfo(res);
    if (fd < 0) perror("connect");
    return fd;
}

static int send_all(int fd, const char *s, size_t n)
{
    while (n > 0) {
        ssize_t w = send(fd, s, n, MSG_NOSIGNAL);
        if (w < 0) { if (errno == EINTR) continue; return -1; }
        s += w;
        n -= (size_t)w;
    }
    return 0;
}

int main(int argc, char **argv)
{
    if (argc != 4) {
        fprintf(stderr, "usage: %s <host> <port> <username>\n", argv[0]);
        return 1;
    }
    signal(SIGPIPE, SIG_IGN);

    int fd = connect_to(argv[1], argv[2]);
    if (fd < 0) return 1;

    /* register username (server sends "NAME?" first; we just send ours) */
    char line[BUF_SIZE];
    snprintf(line, sizeof line, "%s\n", argv[3]);
    if (send_all(fd, line, strlen(line)) < 0) { perror("send"); return 1; }

    struct pollfd pfds[2] = {
        { .fd = STDIN_FILENO, .events = POLLIN },
        { .fd = fd,           .events = POLLIN },
    };
    int stdin_open = 1;

    for (;;) {
        /* after stdin EOF pfds[0].fd is -1, which poll() ignores */
        if (poll(pfds, 2, -1) < 0 && errno != EINTR) {
            perror("poll");
            break;
        }
        struct pollfd *sock = &pfds[1];

        if (stdin_open && (pfds[0].revents & (POLLIN | POLLHUP))) {
            if (!fgets(line, sizeof line, stdin)) {
                send_all(fd, "/quit\n", 6);
                shutdown(fd, SHUT_WR);
                stdin_open = 0;
                pfds[0].fd = -1;
            } else {
                size_t n = strlen(line);
                if (n && line[n - 1] != '\n' && n < sizeof line - 1) line[n++] = '\n';
                if (send_all(fd, line, n) < 0) { perror("send"); break; }
                if (strcmp(line, "/quit\n") == 0) break;
            }
        }

        if (sock->revents & (POLLIN | POLLHUP | POLLERR)) {
            char buf[BUF_SIZE];
            ssize_t n = recv(fd, buf, sizeof buf, 0);
            if (n <= 0) {
                if (n < 0 && errno == EINTR) continue;
                printf("-- disconnected from server --\n");
                break;
            }
            fwrite(buf, 1, (size_t)n, stdout);
            fflush(stdout);
        }
    }
    close(fd);
    return 0;
}
