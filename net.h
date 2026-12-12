#ifndef NET_H
#define NET_H

#include <glib.h>
#include <sys/select.h>

#define DEFAULT_PORT 9010
#define MAX_NAME 16
#define MAX_ROOM 32
#define MAX_TEXT 1024
#define LINE_SIZE (90 * 1024)

typedef struct {
    int fd;
    char line[LINE_SIZE + 1];
    int used;
    GString *out;
    gint64 last_sent;
    gboolean failed;
} Connection;

int parse_port(const char *text);
gboolean valid_name(const char *name, size_t max_bytes);
int connect_server(Connection *c, int port);
gboolean net_init(Connection *c, int fd);
void net_close(Connection *c);
int collect_char(Connection *c, char ch);
void receive_lines(Connection *c, void (*on_line)(char *, void *), void *user);
gboolean queue_bytes(Connection *c, const char *data, size_t length);
gboolean queue_line(Connection *c, const char *text);
void send_pending(Connection *c);
gboolean net_failed(Connection *c);

#endif

