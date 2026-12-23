#ifndef KINDLE_LEGADO_COVER_H
#define KINDLE_LEGADO_COVER_H

#include <stdio.h>
#include <string.h>
#include <unistd.h>

enum { KL_COVER_FILE_CAP = 37 };

static inline int kl_cover_name_valid(const char *name) {
    return name && strlen(name) == KL_COVER_FILE_CAP - 1 && strspn(name, "0123456789abcdef") == 32 &&
           (!strcmp(name + 32, ".jpg") || !strcmp(name + 32, ".png") || !strcmp(name + 32, ".img"));
}

static inline int kl_cover_is_custom(const char *name) {
    return kl_cover_name_valid(name) && !strcmp(name + 32, ".img");
}

static inline int kl_cover_path(const char *state, const char *name, char *path, size_t capacity) {
    if (!state || !kl_cover_name_valid(name)) return -1;
    const char *directory = kl_cover_is_custom(name) ? "covers" : "reader/cache/covers";
    int length = snprintf(path, capacity, "%s/%s/%s", state, directory, name);
    return length < 0 || (size_t)length >= capacity ? -1 : 0;
}

static inline int kl_cover_closed(int fd) {
    char state[2];
    return fd >= 0 && pread(fd, state, sizeof(state), 0) == sizeof(state) &&
           state[0] == '1' && state[1] == '\n';
}

#endif
