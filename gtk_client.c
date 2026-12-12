#include "net.h"
#include "files.h"
#include <gtk/gtk.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>

/* 창 하나가 연결 하나를 관리한다. 위젯은 GTK 메인 스레드에서만 만진다. */
static struct {
    GtkWidget *window, *address, *port, *name, *reg;
    GtkWidget *room, *join, *room_label, *view;
    GtkWidget *text, *send, *path, *file, *preview, *status;
    GtkTextBuffer *buffer;
} ui;

enum Request { IDLE, REGISTER, JOIN, CHAT, FILE_SEND };
static enum Request pending;
static const char *initial_name = "KJH";
static int initial_port = DEFAULT_PORT;
static char nickname[MAX_NAME + 1], current_room[MAX_ROOM + 1];
static char *folder;
static GThread *worker;
static GAsyncQueue *requests, *events;
static gint stopping;

static const char *input(GtkWidget *entry)
{
    return gtk_editable_get_text(GTK_EDITABLE(entry));
}

static void status(const char *text)
{
    gtk_label_set_text(GTK_LABEL(ui.status), text);
    gtk_widget_set_visible(ui.status, *text != '\0');
}

static void controls(void)
{
    gboolean idle = pending == IDLE;
    gboolean registered = nickname[0] != '\0';
    gboolean can_register = idle && !registered;
    gboolean can_join = idle && registered;
    gboolean can_send = can_join && current_room[0] != '\0';

    if (!idle || !worker)
        gtk_window_set_focus(GTK_WINDOW(ui.window), NULL);
    gtk_widget_set_sensitive(ui.address, !worker);
    gtk_widget_set_sensitive(ui.port, !worker);
    gtk_widget_set_sensitive(ui.name, can_register);
    gtk_widget_set_sensitive(ui.reg, can_register);
    gtk_widget_set_sensitive(ui.room, can_join);
    gtk_widget_set_sensitive(ui.join, can_join);
    gtk_widget_set_sensitive(ui.text, can_send);
    gtk_widget_set_sensitive(ui.send, can_send);
    gtk_widget_set_sensitive(ui.path, can_send);
    gtk_widget_set_sensitive(ui.file, can_send);
}

static void show_message(const char *from, const char *text)
{
    GtkTextIter end;
    gtk_text_buffer_get_end_iter(ui.buffer, &end);
    char *line = g_strdup_printf("[%s] %s\n", from, text);
    gtk_text_buffer_insert(ui.buffer, &end, line, -1);
    g_free(line);
    gtk_text_view_scroll_mark_onscreen(GTK_TEXT_VIEW(ui.view), gtk_text_buffer_get_mark(ui.buffer, "end"));
}

static void preview_file(GtkEditable *field, gpointer data)
{
    (void)data;
    const char *path = gtk_editable_get_text(field);
    gtk_widget_set_visible(ui.preview, *path != '\0');
    if (!*path)
        return;
    char *name = g_path_get_basename(path);
    char *label = g_strdup_printf("%s 방에 보낼 파일   %s", current_room, name);
    gtk_label_set_text(GTK_LABEL(ui.preview), label);
    g_free(name);
    g_free(label);
}

static void approved(const char *value)
{
    switch (pending) {
    case REGISTER: {
        g_strlcpy(nickname, input(ui.name), sizeof nickname);
        char *title = g_strdup_printf("GTK 메신저 - %s", nickname);
        gtk_window_set_title(GTK_WINDOW(ui.window), title);
        g_free(title);
        char *safe = g_uri_escape_string(nickname, NULL, TRUE);
        /* . 과 .. 이 실제 폴더를 가리키지 않도록 바꾼다. */
        const char *dir = safe;
        if (strcmp(safe, ".") == 0)
            dir = "%2E";
        else if (strcmp(safe, "..") == 0)
            dir = "%2E%2E";
        folder = g_build_filename("received", dir, NULL);
        g_free(safe);
        break;
    }
    case JOIN:
        if (!value || !valid_name(value, MAX_ROOM))
            break;
        if (strcmp(current_room, value) != 0) {
            gtk_text_buffer_set_text(ui.buffer, "", 0);
            gtk_editable_set_text(GTK_EDITABLE(ui.path), "");
            gtk_editable_set_text(GTK_EDITABLE(ui.text), "");
        }
        g_strlcpy(current_room, value, sizeof current_room);
        gtk_label_set_text(GTK_LABEL(ui.room_label), current_room);
        break;
    case CHAT:
        show_message(nickname, input(ui.text));
        gtk_editable_set_text(GTK_EDITABLE(ui.text), "");
        break;
    case FILE_SEND: {
        char *name = g_path_get_basename(input(ui.path));
        char *note = g_strdup_printf("파일 전송 요청 %s (%s명)", name, value);
        show_message(nickname, note);
        g_free(note);
        g_free(name);
        break;
    }
    case IDLE:
        break;
    }
}

/* 승인 전에는 방과 내 대화 기록을 바꾸지 않는다. */
static void handle_event(const char *line)
{
    if (!g_utf8_validate(line, -1, NULL) || !*line)
        return;
    char **part = g_strsplit(line, "\t", 7);
    int n = g_strv_length(part);
    const char *command = part[0];
    gboolean ok = strcmp(command, "OK") == 0;

    if (ok || strcmp(command, "ERR") == 0) {
        if (ok)
            approved(part[1]);
        else
            status(part[1] ? part[1] : "요청에 실패했습니다.");

        pending = IDLE;
        controls();
        if (!nickname[0])
            gtk_widget_grab_focus(ui.name);
        else if (!current_room[0])
            gtk_widget_grab_focus(ui.room);
        else
            gtk_widget_grab_focus(ui.text);
    } else if (n >= 4 && current_room[0] && strcmp(current_room, part[1]) == 0
               && valid_name(part[2], MAX_NAME)) {
        const char *sender = part[2];
        if (strcmp(command, "CHAT") == 0 && n == 4 && strlen(part[3]) <= MAX_TEXT) {
            show_message(sender, part[3]);
        } else if (strcmp(command, "FILE") == 0 && n == 6) {
            const char *name = part[3];
            const char *error = save_file(folder, name, part[4], part[5]);
            char *note = error ? g_strdup_printf("%s - %s", name, error)
                               : g_strdup_printf("파일 저장 %s/%s", folder, name);
            show_message(sender, note);
            if (error)
                status(note);
            g_free(note);
        }
    }
    g_strfreev(part);
}

static gboolean deliver(gpointer data)
{
    char *line = g_async_queue_try_pop(data);
    if (!line)
        return G_SOURCE_REMOVE;
    if (*line) {
        handle_event(line);
    } else {
        g_thread_join(worker);
        worker = NULL;
        g_free(g_async_queue_try_pop(requests));
        nickname[0] = current_room[0] = '\0';
        g_clear_pointer(&folder, g_free);
        pending = IDLE;
        gtk_label_set_text(GTK_LABEL(ui.room_label), "입장 전");
        gtk_window_set_title(GTK_WINDOW(ui.window), "GTK 메신저");
        gtk_text_buffer_set_text(ui.buffer, "", 0);
        gtk_editable_set_text(GTK_EDITABLE(ui.path), "");
        gtk_editable_set_text(GTK_EDITABLE(ui.text), "");
        status("연결이 끊겼습니다. 서버와 포트를 확인하고 다시 등록하세요.");
        controls();
    }
    g_free(line);
    return G_SOURCE_REMOVE;
}

static void post_line(char *line, void *data)
{
    (void)data;
    if (*line) {
        g_async_queue_push(events, g_strdup(line));
        g_idle_add(deliver, events);
    }
}

/* 보낼 내용과 받을 내용을 큐로 주고받는다. 빈 이벤트는 연결 종료를 뜻한다. */
static gpointer communicate(gpointer data)
{
    Connection c = {0};
    int sock = connect_server(&c, GPOINTER_TO_INT(data));
    if (sock >= 0) {
        while (!g_atomic_int_get(&stopping) && !net_failed(&c)) {
            char *line = g_async_queue_try_pop(requests);
            if (line) {
                queue_line(&c, line);
                g_free(line);
            }
            fd_set read_set, write_set;
            FD_ZERO(&read_set);
            FD_ZERO(&write_set);
            FD_SET(sock, &read_set);
            if (c.out->len)
                FD_SET(sock, &write_set);
            struct timeval wait = {0, 30000};
            if (select(sock + 1, &read_set, &write_set, NULL, &wait) < 0) {
                if (errno == EINTR)
                    continue;
                break;
            }
            if (FD_ISSET(sock, &write_set))
                send_pending(&c);
            if (FD_ISSET(sock, &read_set))
                receive_lines(&c, post_line, NULL);
        }
        net_close(&c);
    }
    g_async_queue_push(events, g_strdup(""));
    g_idle_add(deliver, events);
    return NULL;
}

static void submit(GtkWidget *widget, gpointer data)
{
    (void)widget;
    if (pending != IDLE)
        return;
    enum Request kind = GPOINTER_TO_INT(data);
    char *line;
    int port = parse_port(input(ui.port));

    if (kind == REGISTER) {
        if (strcmp(input(ui.address), "127.0.0.1") || port < 0) {
            status("주소는 127.0.0.1, 포트는 1~65535로 입력하세요.");
            return;
        }
        if (!valid_name(input(ui.name), MAX_NAME)) {
            status("닉네임을 1~16바이트로 입력하세요. 공백만 쓸 수 없습니다.");
            return;
        }
        line = g_strdup_printf("REGISTER\t%s", input(ui.name));
    } else if (kind == JOIN) {
        if (!valid_name(input(ui.room), MAX_ROOM)) {
            status("방 이름을 1~32바이트로 입력하세요. 공백만 쓸 수 없습니다.");
            return;
        }
        line = g_strdup_printf("JOIN\t%s", input(ui.room));
    } else if (kind == CHAT) {
        const char *text = input(ui.text);
        if (!*text || strlen(text) > MAX_TEXT || strpbrk(text, "\t\r\n")) {
            status("메시지는 탭과 줄바꿈 없이 1~1,024바이트로 입력하세요.");
            return;
        }
        line = g_strdup_printf("CHAT\t%s", text);
    } else {
        const char *error;
        line = file_request(input(ui.path), &error);
        if (!line) {
            status(error);
            return;
        }
    }
    pending = kind;
    g_async_queue_push(requests, line);
    if (!worker)
        worker = g_thread_new("chat", communicate, GINT_TO_POINTER(port));
    controls();
    status("");
}

static GtkWidget *row(GtkWidget *page)
{
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    gtk_box_append(GTK_BOX(page), box);
    return box;
}

static GtkWidget *entry(GtkWidget *box, const char *hint, int width, enum Request kind)
{
    GtkWidget *e = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(e), hint);
    gtk_widget_set_tooltip_text(e, hint);
    gtk_editable_set_width_chars(GTK_EDITABLE(e), width);
    if (width > 0)
        gtk_editable_set_max_width_chars(GTK_EDITABLE(e), width);
    gtk_widget_set_hexpand(e, width == 0);
    gtk_box_append(GTK_BOX(box), e);
    g_signal_connect(e, "activate", G_CALLBACK(submit), GINT_TO_POINTER(kind));
    return e;
}

static GtkWidget *button(GtkWidget *box, const char *label, enum Request kind)
{
    GtkWidget *b = gtk_button_new_with_label(label);
    gtk_box_append(GTK_BOX(box), b);
    g_signal_connect(b, "clicked", G_CALLBACK(submit), GINT_TO_POINTER(kind));
    return b;
}

static GtkWidget *label(GtkWidget *box, const char *text)
{
    GtkWidget *l = gtk_label_new(text);
    gtk_label_set_xalign(GTK_LABEL(l), 0);
    gtk_box_append(GTK_BOX(box), l);
    return l;
}

static void activate(GtkApplication *app, gpointer data)
{
    (void)data;
    ui.window = gtk_application_window_new(app);
    gtk_window_set_title(GTK_WINDOW(ui.window), "GTK 메신저");
    gtk_window_set_default_size(GTK_WINDOW(ui.window), 550, 440);

    GtkWidget *page = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
    gtk_window_set_child(GTK_WINDOW(ui.window), page);
    gtk_widget_set_margin_top(page, 5);
    gtk_widget_set_margin_bottom(page, 5);
    gtk_widget_set_margin_start(page, 5);
    gtk_widget_set_margin_end(page, 5);

    GtkWidget *connect_box = row(page);
    label(connect_box, "IP");
    ui.address = entry(connect_box, "서버 주소", 10, REGISTER);
    label(connect_box, "포트");
    ui.port = entry(connect_box, "포트", 5, REGISTER);
    label(connect_box, "닉네임");
    ui.name = entry(connect_box, "닉네임", 0, REGISTER);
    ui.reg = button(connect_box, "등록", REGISTER);
    char port[8];
    snprintf(port, sizeof port, "%d", initial_port);
    gtk_editable_set_text(GTK_EDITABLE(ui.address), "127.0.0.1");
    gtk_editable_set_text(GTK_EDITABLE(ui.port), port);
    gtk_editable_set_text(GTK_EDITABLE(ui.name), initial_name);

    GtkWidget *rooms = row(page);
    label(rooms, "방 이름");
    ui.room = entry(rooms, "방 이름 입력", 0, JOIN);
    gtk_editable_set_text(GTK_EDITABLE(ui.room), "오픈소스 프로젝트");
    ui.join = button(rooms, "입장", JOIN);
    label(rooms, "  현재 방");
    ui.room_label = label(rooms, "입장 전");

    GtkWidget *scroll = gtk_scrolled_window_new();
    gtk_scrolled_window_set_has_frame(GTK_SCROLLED_WINDOW(scroll), TRUE);
    gtk_widget_set_vexpand(scroll, TRUE);
    gtk_box_append(GTK_BOX(page), scroll);
    ui.view = gtk_text_view_new();
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), ui.view);
    GtkTextView *view = GTK_TEXT_VIEW(ui.view);
    gtk_text_view_set_editable(view, FALSE);
    gtk_text_view_set_cursor_visible(view, FALSE);
    gtk_text_view_set_wrap_mode(view, GTK_WRAP_WORD_CHAR);
    gtk_text_view_set_monospace(view, TRUE);
    gtk_text_view_set_left_margin(view, 4);
    gtk_text_view_set_top_margin(view, 4);
    ui.buffer = gtk_text_view_get_buffer(view);
    GtkTextIter end;
    gtk_text_buffer_get_end_iter(ui.buffer, &end);
    gtk_text_buffer_create_mark(ui.buffer, "end", &end, FALSE);

    GtkWidget *chat = row(page);
    ui.text = entry(chat, "메시지 입력", 0, CHAT);
    ui.send = button(chat, "전송", CHAT);

    GtkWidget *files = row(page);
    ui.path = entry(files, "파일 경로 입력", 0, FILE_SEND);
    ui.file = button(files, "파일 전송", FILE_SEND);
    ui.preview = label(page, "");
    gtk_widget_set_visible(ui.preview, FALSE);
    gtk_label_set_ellipsize(GTK_LABEL(ui.preview), PANGO_ELLIPSIZE_MIDDLE);
    g_signal_connect(ui.path, "changed", G_CALLBACK(preview_file), NULL);
    ui.status = label(page, "");
    gtk_widget_set_visible(ui.status, FALSE);
    gtk_label_set_wrap(GTK_LABEL(ui.status), TRUE);
    gtk_label_set_wrap_mode(GTK_LABEL(ui.status), PANGO_WRAP_WORD_CHAR);
    controls();
    gtk_window_present(GTK_WINDOW(ui.window));
    gtk_widget_grab_focus(ui.name);
}

int main(int argc, char **argv)
{
    if (argc > 1)
        initial_name = argv[1];
    if (argc > 2)
        initial_port = parse_port(argv[2]);
    if (argc > 3 || initial_port < 0 || !g_utf8_validate(initial_name, -1, NULL)) {
        fprintf(stderr, "사용법: ./gtk_client [닉네임] [포트]\n");
        return 1;
    }
    requests = g_async_queue_new_full(g_free);
    events = g_async_queue_new_full(g_free);
    GtkApplication *app = gtk_application_new("org.lab3.Messenger", G_APPLICATION_NON_UNIQUE);
    g_signal_connect(app, "activate", G_CALLBACK(activate), NULL);
    int result = g_application_run(G_APPLICATION(app), 1, argv);
    g_atomic_int_set(&stopping, 1);
    if (worker)
        g_thread_join(worker);
    while (g_source_remove_by_user_data(events))
        ;
    g_async_queue_unref(requests);
    g_async_queue_unref(events);
    g_free(folder);
    g_object_unref(app);
    return result;
}

