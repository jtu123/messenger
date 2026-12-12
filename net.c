#include "net.h"
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int parse_port(const char *text)
{
    char *end;
    long port = strtol(text, &end, 10);
    return (*end || port < 1 || port > 65535) ? -1 : (int)port;
}

gboolean valid_name(const char *name, size_t max_bytes)
{
    if (!*name || strlen(name) > max_bytes || !g_utf8_validate(name, -1, NULL)
        || strpbrk(name, "\t\r\n"))
        return FALSE;
    for (const char *p = name; *p; p = g_utf8_next_char(p))
        if (!g_unichar_isspace(g_utf8_get_char(p)))
            return TRUE;
    return FALSE;
}

/* 터미널과 GTK 모두 이 컴퓨터의 서버에 연결하고 송수신 버퍼를 준비한다. */
int connect_server(Connection *c, int port)
{
    int sock = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK, 0);
    if (sock < 0)
        return -1;
    struct sockaddr_in addr = {0};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(port);

    gboolean connected = connect(sock, (struct sockaddr *)&addr, sizeof addr) == 0;
    /* 연결이 진행 중이면 최대 2초 기다렸다가 결과를 확인한다. */
    if (!connected && errno == EINPROGRESS && sock < FD_SETSIZE) {
        fd_set write_set;
        FD_ZERO(&write_set);
        FD_SET(sock, &write_set);
        struct timeval wait = {2, 0};
        int error;
        socklen_t len = sizeof(error);
        if (select(sock + 1, NULL, &write_set, NULL, &wait) > 0)
            connected = getsockopt(sock, SOL_SOCKET, SO_ERROR, &error, &len) == 0 && error == 0;
    }
    if (connected && net_init(c, sock))
        return sock;

    close(sock);
    return -1;
}

gboolean net_init(Connection *c, int fd)
{
    if (fd < 0 || fd >= FD_SETSIZE || fcntl(fd, F_SETFL, O_NONBLOCK) < 0)
        return FALSE;
    c->fd = fd;
    c->out = g_string_new(NULL);
    c->failed = FALSE;
    c->used = 0;
    return TRUE;
}

void net_close(Connection *c)
{
    close(c->fd);
    g_string_free(c->out, TRUE);
}

/* 6번처럼 TCP 조각을 모은다. LF까지 포함해서 90 KiB를 넘길 수 없다. */
int collect_char(Connection *c, char ch)
{
    if (ch == '\0' || ch == '\r')
        return -1;
    if (ch == '\n') {
        c->line[c->used] = '\0';
        c->used = 0;
        return 1;
    }
    if (c->used == LINE_SIZE - 1)
        return -1;
    c->line[c->used++] = ch;
    return 0;
}

void receive_lines(Connection *c, void (*on_line)(char *, void *), void *user)
{
    char buf[4096];
    int n = recv(c->fd, buf, sizeof buf, 0);
    if (n < 0 && (errno == EINTR || errno == EAGAIN))
        return;
    if (n <= 0) {
        c->failed = TRUE;
        return;
    }
    if (g_getenv("CHAT_TRACE"))
        fprintf(stderr, "recv fd=%d bytes=%d\n", c->fd, n);
    for (int i = 0; i < n && !c->failed; i++) {
        int done = collect_char(c, buf[i]);
        if (done < 0)
            c->failed = TRUE;
        if (done == 1)
            on_line(c->line, user);
    }
}

gboolean queue_bytes(Connection *c, const char *data, size_t length)
{
    if (c->failed || length > 2 * LINE_SIZE - c->out->len) {
        c->failed = TRUE;
        return FALSE;
    }
    if (!c->out->len)
        c->last_sent = g_get_monotonic_time();
    g_string_append_len(c->out, data, length);
    return TRUE;
}

gboolean queue_line(Connection *c, const char *text)
{
    return queue_bytes(c, text, strlen(text)) && queue_bytes(c, "\n", 1);
}

/* 6번의 send_all에서 즉시 보내지 못한 부분을 다음 select까지 남겨 둔다. */
void send_pending(Connection *c)
{
    if (!c->out->len)
        return;
    int n = send(c->fd, c->out->str, c->out->len, MSG_NOSIGNAL);
    if (n < 0 && (errno == EINTR || errno == EAGAIN))
        return;
    if (n <= 0) {
        c->failed = TRUE;
        return;
    }
    g_string_erase(c->out, 0, n);
    c->last_sent = g_get_monotonic_time();
}

gboolean net_failed(Connection *c)
{
    return c->failed || (c->out->len &&
        g_get_monotonic_time() - c->last_sent >= 2 * G_USEC_PER_SEC);
}

