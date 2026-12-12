CC = gcc
CFLAGS = -std=c11 -Wall -Wextra -Wpedantic -g
GLIB = $(shell pkg-config --cflags --libs glib-2.0)
# GTK 설치 헤더는 시스템 헤더로 분류하고 프로젝트 코드에 경고를 적용한다.
GTK = $(patsubst -I%,-isystem %,$(shell pkg-config --cflags --libs gtk4))
COMMON = net.c net.h files.c files.h

.PHONY: all clean
all: server client gtk_client

server: server.c $(COMMON)
	$(CC) $(CFLAGS) server.c net.c files.c -o $@ $(GLIB)

client: client.c net.c net.h
	$(CC) $(CFLAGS) client.c net.c -o $@ $(GLIB)

gtk_client: gtk_client.c $(COMMON)
	$(CC) $(CFLAGS) gtk_client.c net.c files.c -o $@ $(GTK)

clean:
	rm -f server client gtk_client
