#ifndef FILES_H
#define FILES_H

#include <glib.h>

#define MAX_FILE 65536

char *file_request(const char *path, const char **error);
guchar *decode_file(const char *name, const char *size, const char *body, gsize *length);
const char *save_file(const char *dir, const char *name, const char *size, const char *body);

#endif

