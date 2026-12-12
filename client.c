#include "net.h"
#include <errno.h>
#include <stdio.h>
#include <unistd.h>

static void print_line(char *line, void *user)
{
    (void)user;
    puts(line);
}

int main(int argc, char *argv[])
{
    int port = argc > 1 ? parse_port(argv[1]) : DEFAULT_PORT;
    if (argc > 2 || port < 1) {
        fprintf(stderr, "사용법: ./client [포트]\n");
        return 1;
    }

    Connection c = {0};
    int sock = connect_server(&c, port);
    if (sock < 0)
        return 1;

    setbuf(stdout, NULL);
    int result = 0;
    while (!net_failed(&c)) {
        fd_set ready, writable;
        FD_ZERO(&ready);
        FD_ZERO(&writable);
        FD_SET(sock, &ready);
        /* 먼저 보낼 데이터를 비운 뒤 다음 입력이나 EOF를 받는다. */
        if (c.out->len)
            FD_SET(sock, &writable);
        else
            FD_SET(STDIN_FILENO, &ready);

        struct timeval timeout = {0, 100000};
        if (select(sock + 1, &ready, &writable, NULL, &timeout) < 0) {
            if (errno == EINTR)
                continue;
            perror("select");
            result = 1;
            break;
        }
        if (FD_ISSET(sock, &ready))
            receive_lines(&c, print_line, NULL);
        if (FD_ISSET(sock, &writable))
            send_pending(&c);
        if (FD_ISSET(STDIN_FILENO, &ready)) {
            /* 중간에 끊긴 FILE도 시험하도록 줄바꿈을 기다리지 않는다. */
            char buf[4096];
            ssize_t n = read(STDIN_FILENO, buf, sizeof buf);
            if (n < 0 && errno == EINTR)
                continue;
            if (n < 0) {
                perror("read");
                result = 1;
                break;
            }
            if (n == 0)
                break;
            queue_bytes(&c, buf, n);
        }
    }
    if (c.out->len)
        result = 1;
    net_close(&c);
    return result;
}
