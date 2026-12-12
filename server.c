#include "net.h"
#include "files.h"
#include <arpa/inet.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

typedef struct {
    Connection net;
    char name[MAX_NAME + 1];
    char room[MAX_ROOM + 1];
} User;

static User *clients[FD_SETSIZE];
static int maxfd;

static void disconnect_client(int fd)
{
    User *user = clients[fd];
    printf("접속 종료 %s\n", user->name);
    net_close(&user->net);
    g_free(user);
    clients[fd] = NULL;
}

static gboolean name_taken(const char *name)
{
    for (int i = 0; i <= maxfd; i++)
        if (clients[i] && !strcmp(clients[i]->name, name))
            return TRUE;
    return FALSE;
}

/* 방은 각 사용자의 room으로 구분한다. 마지막 사람이 나가면 빈 방은 남지 않는다. */
static void broadcast(User *sender, const char *command, const char *content)
{
    /* 채팅과 파일 모두 서버에 등록된 방과 닉네임을 붙인다. */
    char *message = g_strdup_printf("%s\t%s\t%s\t%s", command, sender->room, sender->name, content);
    int count = 0;
    for (int i = 0; i <= maxfd; i++) {
        User *other = clients[i];
        if (!other || other == sender || strcmp(other->room, sender->room))
            continue;
        if (!net_failed(&other->net) && queue_line(&other->net, message))
            count++;
    }
    g_free(message);

    if (count == 0) {
        queue_line(&sender->net, "ERR\t같은 방에 받을 사람이 없습니다.");
        return;
    }
    char reply[32];
    snprintf(reply, sizeof reply, "OK\t%d", count);
    queue_line(&sender->net, reply);
}

/* 등록 → 입장 → 채팅 또는 파일 전송 순서로 요청을 확인한다. */
static void handle_line(char *line, void *data)
{
    User *user = data;
    Connection *c = &user->net;
    if (!*line || !g_utf8_validate(line, -1, NULL)) {
        queue_line(c, "ERR\t올바른 UTF-8 명령을 보내세요.");
        return;
    }
    char **part = g_strsplit(line, "\t", 5);
    int n = g_strv_length(part);
    const char *command = part[0];

    if (strcmp(command, "REGISTER") == 0) {
        if (user->name[0])
            queue_line(c, "ERR\t이미 등록했습니다.");
        else if (n != 2 || !valid_name(part[1], MAX_NAME))
            queue_line(c, "ERR\t닉네임은 공백만 쓰지 않고 1~16바이트로 입력하세요.");
        else if (name_taken(part[1]))
            queue_line(c, "ERR\t이미 사용 중인 닉네임입니다.");
        else {
            g_strlcpy(user->name, part[1], sizeof user->name);
            queue_line(c, "OK");
        }
    } else if (!user->name[0]) {
        queue_line(c, "ERR\t먼저 닉네임을 등록하세요.");
    } else if (strcmp(command, "JOIN") == 0) {
        if (n != 2 || !valid_name(part[1], MAX_ROOM)) {
            queue_line(c, "ERR\t방 이름은 공백만 쓰지 않고 1~32바이트로 입력하세요.");
        } else {
            g_strlcpy(user->room, part[1], sizeof user->room);
            char reply[MAX_ROOM + 4];
            snprintf(reply, sizeof reply, "OK\t%s", user->room);
            queue_line(c, reply);
            printf("%s 입장 [%s]\n", user->name, user->room);
        }
    } else if (!user->room[0]) {
        queue_line(c, "ERR\t먼저 방에 입장하세요.");
    } else if (strcmp(command, "CHAT") == 0 && n == 2 && *part[1] && strlen(part[1]) <= MAX_TEXT) {
        broadcast(user, command, part[1]);
    } else if (strcmp(command, "FILE") == 0 && n == 4) {
        guchar *bytes = decode_file(part[1], part[2], part[3], NULL);
        if (bytes) {
            g_free(bytes);
            /* FILE 뒤의 파일명, 크기, 본문을 그대로 전달한다. */
            broadcast(user, command, line + strlen("FILE\t"));
        } else {
            queue_line(c, "ERR\t파일명, 크기 또는 본문이 잘못되었습니다.");
        }
    } else {
        queue_line(c, "ERR\t명령 형식이나 메시지 길이를 확인하세요.");
    }
    g_strfreev(part);
}

static void accept_client(int server)
{
    int fd = accept(server, NULL, NULL);
    if (fd < 0)
        return;
    User *u = g_new0(User, 1);
    if (!net_init(&u->net, fd)) {
        close(fd);
        g_free(u);
        return;
    }
    clients[fd] = u;
    if (fd > maxfd)
        maxfd = fd;
    puts("접속");
}

int main(int argc, char *argv[])
{
    int port = argc > 1 ? parse_port(argv[1]) : DEFAULT_PORT;
    if (argc > 2 || port < 0) {
        fprintf(stderr, "사용법: ./server [포트]\n");
        return 1;
    }

    int server = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK, 0);
    if (server < 0 || server >= FD_SETSIZE) {
        fprintf(stderr, "서버 소켓을 열 수 없습니다.\n");
        return 1;
    }
    int on = 1;
    setsockopt(server, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));
    struct sockaddr_in addr = {0};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(port);
    if (bind(server, (struct sockaddr *)&addr, sizeof(addr)) < 0 ||
        listen(server, 10) < 0) {
        perror("bind/listen");
        close(server);
        return 1;
    }

    maxfd = server;
    setbuf(stdout, NULL);
    printf("서버 시작 127.0.0.1:%d\n", port);

    while (1) {
        fd_set ready, writable;
        FD_ZERO(&ready);
        FD_ZERO(&writable);
        FD_SET(server, &ready);
        for (int fd = 0; fd <= maxfd; fd++) {
            if (!clients[fd])
                continue;
            FD_SET(fd, &ready);
            if (clients[fd]->net.out->len)
                FD_SET(fd, &writable);
        }
        struct timeval wait = {0, 100000};
        if (select(maxfd + 1, &ready, &writable, NULL, &wait) < 0) {
            if (errno == EINTR)
                continue;
            perror("select");
            return 1;
        }
        if (FD_ISSET(server, &ready))
            accept_client(server);
        for (int fd = 0; fd <= maxfd; fd++) {
            User *u = clients[fd];
            if (!u)
                continue;
            if (!net_failed(&u->net) && FD_ISSET(fd, &writable))
                send_pending(&u->net);
            if (!net_failed(&u->net) && FD_ISSET(fd, &ready))
                receive_lines(&u->net, handle_line, u);
            if (net_failed(&u->net))
                disconnect_client(fd);
        }
    }
}

