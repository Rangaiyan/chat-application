/*
 * C-CHAT server: single-threaded, poll()-based TCP chat server.
 *
 * Protocol (newline-terminated text lines):
 *   first line from a client  -> desired username
 *   subsequent lines          -> chat messages, broadcast to everyone else
 *   /quit                     -> disconnect
 */
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#define DEFAULT_PORT 5000
#define MAX_CLIENTS  64
#define BUF_SIZE     1024
#define NAME_SIZE    32

struct client {
    int  fd;
    char name[NAME_SIZE];
    char buf[BUF_SIZE];   /* partial-line accumulator */
    size_t len;
    int  named;
};

static struct client clients[MAX_CLIENTS];
static struct pollfd pfds[MAX_CLIENTS + 1];   /* [0] = listener */
static int nclients = 0;

static void send_all(int fd, const char *msg, size_t n)
{
    while (n > 0) {
        ssize_t w = send(fd, msg, n, MSG_NOSIGNAL);
        if (w < 0) {
            if (errno == EINTR) continue;
            return;           /* dead peer: its poll() will report it */
        }
        msg += w;
        n   -= (size_t)w;
    }
}

static void send_str(int fd, const char *s) { send_all(fd, s, strlen(s)); }

static void broadcast(int except_fd, const char *msg)
{
    for (int i = 0; i < nclients; i++)
        if (clients[i].fd != except_fd && clients[i].named)
            send_str(clients[i].fd, msg);
}

static void remove_client(int idx)
{
    struct client *c = &clients[idx];
    char msg[BUF_SIZE];

    if (c->named) {
        snprintf(msg, sizeof msg, "* %s left the chat\n", c->name);
        printf("[-] %s disconnected\n", c->name);
        close(c->fd);
        /* compact arrays */
        clients[idx] = clients[nclients - 1];
        pfds[idx + 1] = pfds[nclients];
        nclients--;
        broadcast(-1, msg);
    } else {
        close(c->fd);
        clients[idx] = clients[nclients - 1];
        pfds[idx + 1] = pfds[nclients];
        nclients--;
    }
}

static int name_taken(const char *name)
{
    for (int i = 0; i < nclients; i++)
        if (clients[i].named && strcmp(clients[i].name, name) == 0)
            return 1;
    return 0;
}

static int valid_name(const char *s)
{
    size_t n = strlen(s);
    if (n == 0 || n >= NAME_SIZE) return 0;
    for (; *s; s++)
        if (*s <= ' ' || *s == 127) return 0;
    return 1;
}

static void list_users(int fd)
{
    char msg[BUF_SIZE];
    size_t off = (size_t)snprintf(msg, sizeof msg, "* online:");
    for (int i = 0; i < nclients && off < sizeof msg - NAME_SIZE - 2; i++)
        if (clients[i].named)
            off += (size_t)snprintf(msg + off, sizeof msg - off, " %s", clients[i].name);
    snprintf(msg + off, sizeof msg - off, "\n");
    send_str(fd, msg);
}

/* Handle one complete line. Returns 1 if the client should be dropped. */
static int handle_line(int idx, char *line)
{
    struct client *c = &clients[idx];
    char msg[BUF_SIZE + NAME_SIZE + 8];

    if (!c->named) {
        if (!valid_name(line)) {
            send_str(c->fd, "ERR invalid name (no spaces, max 31 chars)\n");
            return 1;
        }
        if (name_taken(line)) {
            send_str(c->fd, "ERR name already taken\n");
            return 1;
        }
        strcpy(c->name, line);
        c->named = 1;
        send_str(c->fd, "OK welcome! commands: /who /me <text> /quit\n");
        snprintf(msg, sizeof msg, "* %s joined the chat\n", c->name);
        printf("[+] %s connected\n", c->name);
        broadcast(c->fd, msg);
        return 0;
    }

    if (line[0] == '\0') return 0;
    if (strcmp(line, "/quit") == 0) return 1;
    if (strcmp(line, "/who") == 0) { list_users(c->fd); return 0; }

    if (strncmp(line, "/me ", 4) == 0 || strcmp(line, "/me") == 0) {
        const char *act = line[3] ? line + 4 : "";
        if (*act == '\0') {
            send_str(c->fd, "ERR usage: /me <text>\n");
            return 0;
        }
        snprintf(msg, sizeof msg, "* %s %s\n", c->name, act);
        printf("%s", msg);
        broadcast(c->fd, msg);
        send_str(c->fd, msg);     /* echo to the sender too */
        return 0;
    }

    snprintf(msg, sizeof msg, "%s: %s\n", c->name, line);
    printf("%s", msg);
    broadcast(c->fd, msg);
    return 0;
}

/* Read from a client. Returns 1 if the client should be dropped. */
static int handle_read(int idx)
{
    struct client *c = &clients[idx];
    ssize_t n = recv(c->fd, c->buf + c->len, sizeof c->buf - c->len - 1, 0);

    if (n == 0) return 1;
    if (n < 0) return !(errno == EINTR || errno == EAGAIN);
    c->len += (size_t)n;

    char *start = c->buf, *nl;
    c->buf[c->len] = '\0';
    while ((nl = memchr(start, '\n', c->len - (size_t)(start - c->buf))) != NULL) {
        *nl = '\0';
        if (nl > start && nl[-1] == '\r') nl[-1] = '\0';
        if (handle_line(idx, start)) return 1;
        start = nl + 1;
    }
    c->len -= (size_t)(start - c->buf);
    memmove(c->buf, start, c->len);

    if (c->len >= sizeof c->buf - 1) {    /* line too long */
        send_str(c->fd, "ERR line too long\n");
        return 1;
    }
    return 0;
}

static void accept_client(int lfd)
{
    struct sockaddr_in addr;
    socklen_t alen = sizeof addr;
    int fd = accept(lfd, (struct sockaddr *)&addr, &alen);
    if (fd < 0) { perror("accept"); return; }

    if (nclients >= MAX_CLIENTS) {
        send_str(fd, "ERR server full\n");
        close(fd);
        return;
    }
    memset(&clients[nclients], 0, sizeof clients[nclients]);
    clients[nclients].fd = fd;
    pfds[nclients + 1] = (struct pollfd){ .fd = fd, .events = POLLIN };
    nclients++;

    send_str(fd, "NAME?\n");
    printf("connection from %s:%d\n", inet_ntoa(addr.sin_addr), ntohs(addr.sin_port));
}

int main(int argc, char **argv)
{
    int port = argc > 1 ? atoi(argv[1]) : DEFAULT_PORT;
    if (port <= 0 || port > 65535) {
        fprintf(stderr, "usage: %s [port]\n", argv[0]);
        return 1;
    }
    signal(SIGPIPE, SIG_IGN);
    setvbuf(stdout, NULL, _IOLBF, 0);

    int lfd = socket(AF_INET, SOCK_STREAM, 0);
    if (lfd < 0) { perror("socket"); return 1; }

    int on = 1;
    setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);

    struct sockaddr_in addr = {
        .sin_family = AF_INET,
        .sin_addr.s_addr = htonl(INADDR_ANY),
        .sin_port = htons((uint16_t)port),
    };
    if (bind(lfd, (struct sockaddr *)&addr, sizeof addr) < 0) { perror("bind"); return 1; }
    if (listen(lfd, 16) < 0) { perror("listen"); return 1; }

    pfds[0] = (struct pollfd){ .fd = lfd, .events = POLLIN };
    printf("chat server listening on port %d\n", port);

    for (;;) {
        if (poll(pfds, (nfds_t)nclients + 1, -1) < 0) {
            if (errno == EINTR) continue;
            perror("poll");
            break;
        }
        if (pfds[0].revents & POLLIN) accept_client(lfd);

        /* iterate backwards: remove_client swaps the last element into idx */
        for (int i = nclients - 1; i >= 0; i--) {
            short re = pfds[i + 1].revents;
            if (!re) continue;
            if ((re & (POLLERR | POLLNVAL)) ||
                ((re & (POLLIN | POLLHUP)) && handle_read(i)))
                remove_client(i);
        }
    }
    close(lfd);
    return 0;
}
