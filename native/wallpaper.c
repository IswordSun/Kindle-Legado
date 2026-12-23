#define _DARWIN_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "wallpaper.h"
#include "book.h"
#include "vendor/stb_image.h"

#include <dirent.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

enum { IMAGE_BYTES = 8 * 1024 * 1024, IMAGE_PIXELS = 8 * 1024 * 1024,
       CONFIG_BYTES = KL_WALLPAPER_NAME + 32, OLD_CONFIG_BYTES = 17 * 1024 };
static const char system_directory[] = "/usr/share/blanket/screensaver";
static const char *const legacy_names[] = {"wallpaper.png", "wallpaper.jpg", "wallpaper.jpeg"};

static int path_for(char path[1024], const char *dir, const char *name) {
    int n = dir && *dir ? snprintf(path, 1024, "%s/%s", dir, name) : -1;
    return n > 0 && n < 1024 ? 0 : -1;
}

static int image_name(const char *name) {
    size_t length = strlen(name), at = 0;
    if (!length || length >= KL_WALLPAPER_NAME || name[0] == '.' || strpbrk(name, "/\\")) return 0;
    while (at < length) {
        uint32_t cp;
        if (kl_core_utf8_next(name, length, &at, &cp) || cp < 32 || (cp >= 127 && cp <= 159)) return 0;
    }
    const char *ext = strrchr(name, '.');
    return ext && (!strcasecmp(ext, ".png") || !strcasecmp(ext, ".jpg") || !strcasecmp(ext, ".jpeg"));
}

static int system_name(const char *name) {
    if (strncmp(name, "bg_ss", 5)) return 0;
    size_t digits = strspn(name + 5, "0123456789");
    return digits && name[5 + digits] == '.';
}

static char *read_line(char **next) {
    if (!*next) return NULL;
    char *line = *next, *end = strchr(line, '\n');
    if (!end) { *next = NULL; return NULL; }
    *end = '\0';
    *next = end + 1;
    return line;
}

void kl_wallpaper_load(const char *state, kl_wallpaper_settings *settings) {
    *settings = (kl_wallpaper_settings){0};
    char path[1024];
    size_t size;
    char *text = path_for(path, state, "sleep-wallpaper") ? NULL : kl_read_text(path, OLD_CONFIG_BYTES, &size);
    if (!text) return;
    char *next = text, *header = read_line(&next);
    int mode = KL_WALLPAPER_SYSTEM, rotate = 0, system, custom;
    char tail;
    if (header && !strcmp(header, "2")) mode = KL_WALLPAPER_CUSTOM;
    else if (header && sscanf(header, "v2 %d %d%c", &mode, &rotate, &tail) != 2) {
        if (sscanf(header, "v1 %d %d %d%c", &mode, &system, &custom, &tail) == 3) rotate = system || custom;
        else mode = KL_WALLPAPER_SYSTEM;
    }
    if (mode >= KL_WALLPAPER_SYSTEM && mode <= KL_WALLPAPER_CUSTOM && (rotate == 0 || rotate == 1)) {
        settings->mode = (kl_wallpaper_mode)mode;
        settings->rotate = rotate;
        char *line = read_line(&next);
        if (line && image_name(line)) strcpy(settings->fixed, line);
    }
    free(text);
}

int kl_wallpaper_save(const char *state, const kl_wallpaper_settings *settings) {
    char path[1024], text[CONFIG_BYTES];
    if (path_for(path, state, "sleep-wallpaper")) return -1;
    int written = snprintf(text, sizeof(text), "v2 %d %d\n%s\n", settings->mode, settings->rotate, settings->fixed);
    if (written < 0 || (size_t)written >= sizeof(text)) return -1;
    return kl_storage_replace_text(path, text);
}

static int usable_file(const struct stat *st) {
    return S_ISREG(st->st_mode) && st->st_size > 0 && st->st_size <= IMAGE_BYTES;
}

static int compare_files(const void *a, const void *b) {
    return strcmp(((const kl_wallpaper_file *)a)->name, ((const kl_wallpaper_file *)b)->name);
}

void kl_wallpaper_list_close(kl_wallpaper_list *list) {
    free(list->files);
    *list = (kl_wallpaper_list){0};
}

static int add_file(kl_wallpaper_list *list, const char *name, int legacy) {
    if (list->count == list->capacity) {
        if (list->capacity > SIZE_MAX / sizeof(*list->files) / 2) return -1;
        size_t capacity = list->capacity ? list->capacity * 2 : 16;
        kl_wallpaper_file *files = realloc(list->files, capacity * sizeof(*files));
        if (!files) return -1;
        list->files = files;
        list->capacity = capacity;
    }
    kl_wallpaper_file *file = &list->files[list->count++];
    strcpy(file->name, name);
    file->legacy = legacy;
    return 0;
}

static void scan_images(const char *directory, int system, kl_wallpaper_list *list) {
    int fd = open(directory, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    DIR *dir = fd >= 0 ? fdopendir(fd) : NULL;
    if (dir) {
        struct dirent *entry;
        while ((entry = readdir(dir))) {
            struct stat st;
            if (!image_name(entry->d_name) || (system && !system_name(entry->d_name)) ||
                fstatat(fd, entry->d_name, &st, AT_SYMLINK_NOFOLLOW) || !usable_file(&st)) continue;
            if (add_file(list, entry->d_name, 0)) break;
        }
        closedir(dir);
    } else if (fd >= 0) close(fd);
}

void kl_cover_scan(const char *inbox, kl_wallpaper_list *list) {
    list->count = 0;
    char path[1024];
    if (path_for(path, inbox, "covers")) return;
    scan_images(path, 0, list);
    if (list->count > 1) qsort(list->files, list->count, sizeof(*list->files), compare_files);
}

void kl_wallpaper_scan(const char *inbox, int system, kl_wallpaper_list *list) {
    list->count = 0;
    char path[1024];
    if (!system && path_for(path, inbox, "wallpapers")) return;
    scan_images(system ? system_directory : path, system, list);
    if (!system) {
        for (size_t i = 0; i < sizeof(legacy_names) / sizeof(*legacy_names); i++) {
            const char *name = legacy_names[i];
            struct stat st;
            if (path_for(path, inbox, name) || lstat(path, &st) || !usable_file(&st)) continue;
            size_t at = 0;
            while (at < list->count && strcmp(list->files[at].name, name)) at++;
            if (at < list->count) continue;
            if (add_file(list, name, 1)) break;
        }
    }
    if (list->count > 1) qsort(list->files, list->count, sizeof(*list->files), compare_files);
}

uint8_t *kl_wallpaper_decode(const char *path, int *width, int *height) {
    int fd = open(path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return NULL;
    struct stat st;
    if (fstat(fd, &st) || !usable_file(&st)) { close(fd); return NULL; }
    size_t length = (size_t)st.st_size;
    FILE *file = fdopen(fd, "rb");
    if (!file) { close(fd); return NULL; }
    uint8_t *bytes = malloc(length);
    int read = bytes && fread(bytes, 1, length, file) == length;
    fclose(file);
    int channels;
    uint8_t *pixels = NULL;
    if (read && stbi_info_from_memory(bytes, (int)length, width, height, &channels) &&
        *width > 0 && *height > 0 && *width <= IMAGE_PIXELS / *height)
        pixels = stbi_load_from_memory(bytes, (int)length, width, height, &channels, 2);
    free(bytes);
    return pixels;
}

static const char *cursor_name(int system) {
    return system ? "sleep-wallpaper-last-system" : "sleep-wallpaper-last-custom";
}

uint8_t *kl_wallpaper_pick_image(const char *state, const char *inbox, const kl_wallpaper_settings *settings,
                                 int system, int *width, int *height, char rotation[KL_WALLPAPER_NAME]) {
    rotation[0] = '\0';
    int rotate = settings->rotate;
    char path[1024], folder[1024];
    if (!system && path_for(folder, inbox, "wallpapers")) return NULL;
    if (!system && !rotate && !settings->fixed[0]) {
        for (size_t i = 0; i < sizeof(legacy_names) / sizeof(*legacy_names); i++) {
            if (path_for(path, inbox, legacy_names[i])) continue;
            uint8_t *pixels = kl_wallpaper_decode(path, width, height);
            if (pixels) return pixels;
        }
        return NULL;
    }
    kl_wallpaper_list list = {0};
    kl_wallpaper_scan(inbox, system, &list);
    size_t first = 0;
    if (rotate && !path_for(path, state, cursor_name(system))) {
        size_t length;
        char *last = kl_read_text(path, KL_WALLPAPER_NAME, &length);
        if (last && length && last[length - 1] == '\n') {
            last[length - 1] = '\0';
            for (size_t i = 0; i < list.count; i++)
                if (!strcmp(list.files[i].name, last)) { first = i + 1; break; }
        }
        free(last);
    }
    uint8_t *pixels = NULL;
    for (size_t n = 0; n < list.count; n++) {
        const kl_wallpaper_file *file = &list.files[(first + n) % list.count];
        if (!system) {
            if (rotate ? file->legacy : strcmp(settings->fixed, file->name)) continue;
        }
        const char *dir = system ? system_directory : file->legacy ? inbox : folder;
        if (path_for(path, dir, file->name)) continue;
        pixels = kl_wallpaper_decode(path, width, height);
        if (pixels) {
            if (rotate) strcpy(rotation, file->name);
            break;
        }
    }
    kl_wallpaper_list_close(&list);
    return pixels;
}

void kl_wallpaper_advance(const char *state, int system, const char *name) {
    char path[1024], text[KL_WALLPAPER_NAME + 1];
    if (!*name || path_for(path, state, cursor_name(system))) return;
    snprintf(text, sizeof(text), "%s\n", name);
    (void)kl_storage_replace_text(path, text);
}
