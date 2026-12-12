#define _POSIX_C_SOURCE 200809L
#include "files.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static gboolean valid_filename(const char *name)
{
    return *name && strlen(name) <= 96 && g_utf8_validate(name, -1, NULL)
        && !strpbrk(name, "/\\\t\r\n") && strcmp(name, ".") && strcmp(name, "..");
}

/* 파일을 한 번에 읽되 제한보다 한 바이트만 더 읽어서 초과 여부를 확인한다. */
char *file_request(const char *path, const char **error)
{
    *error = "일반 파일의 경로를 확인하세요.";
    struct stat st;
    if (stat(path, &st) < 0 || !S_ISREG(st.st_mode))
        return NULL;

    const char *name = strrchr(path, '/');
    name = name ? name + 1 : path;
    if (!valid_filename(name)) {
        *error = "파일명은 1~96바이트로 입력하세요. 경로 구분자는 사용할 수 없습니다.";
        return NULL;
    }
    FILE *fp = fopen(path, "rb");
    if (!fp)
        return NULL;
    guchar data[MAX_FILE + 1];
    size_t n = fread(data, 1, sizeof data, fp);
    int failed = ferror(fp);
    fclose(fp);
    if (failed)
        return NULL;
    if (n == 0 || n > MAX_FILE) {
        *error = "파일은 1바이트부터 64 KiB까지 보낼 수 있습니다.";
        return NULL;
    }
    char *body = g_base64_encode(data, n);
    char *line = g_strdup_printf("FILE\t%s\t%zu\t%s", name, n, body);
    g_free(body);
    return line;
}

/* GLib이 잘못된 문자를 건너뛸 수 있어 복원 후 다시 인코딩해 원문과 대조한다. */
guchar *decode_file(const char *name, const char *size, const char *body, gsize *length)
{
    if (!valid_filename(name) || !*size || strlen(size) > 5 ||
        strspn(size, "0123456789") != strlen(size))
        return NULL;
    gsize expected = g_ascii_strtoull(size, NULL, 10);
    if (expected < 1 || expected > MAX_FILE || strlen(body) != 4 * ((expected + 2) / 3))
        return NULL;

    gsize n;
    guchar *data = g_base64_decode(body, &n);
    char *encoded = g_base64_encode(data, n);
    gboolean valid = n == expected && !strcmp(encoded, body);
    g_free(encoded);
    if (!valid) {
        g_free(data);
        return NULL;
    }
    if (length)
        *length = n;
    return data;
}

/* 성공하면 NULL, 실패하면 화면에 표시할 이유를 돌려준다. */
const char *save_file(const char *dir, const char *name, const char *size, const char *body)
{
    gsize n;
    guchar *data = decode_file(name, size, body, &n);
    if (!data)
        return "파일명, 길이 또는 본문이 올바르지 않습니다.";

    int folder = -1;
    if (g_mkdir_with_parents(dir, 0700) == 0)
        folder = open(dir, O_DIRECTORY | O_NOFOLLOW | O_RDONLY);
    if (folder < 0) {
        g_free(data);
        return "수신 폴더를 열 수 없습니다.";
    }

    /* 같은 이름의 파일이 있으면 덮어쓰지 않는다. */
    const char *error = NULL;
    int fd = openat(folder, name, O_CREAT | O_EXCL | O_WRONLY, 0600);
    if (fd < 0) {
        error = errno == EEXIST ? "같은 이름의 파일이 있습니다." : "저장할 수 없습니다.";
    } else {
        ssize_t written = write(fd, data, n);
        int result = close(fd);
        if (written != (ssize_t)n || result < 0) {
            unlinkat(folder, name, 0);
            error = "기록에 실패해 부분 파일을 지웠습니다.";
        }
    }
    close(folder);
    g_free(data);
    return error;
}

