#ifndef KINDLE_LEGADO_WALLPAPER_H
#define KINDLE_LEGADO_WALLPAPER_H

#include <stddef.h>
#include <stdint.h>

enum { KL_WALLPAPER_NAME = 256 };
typedef enum { KL_WALLPAPER_SYSTEM, KL_WALLPAPER_COVER, KL_WALLPAPER_CUSTOM } kl_wallpaper_mode;

typedef struct {
    kl_wallpaper_mode mode;
    int rotate;
    char fixed[KL_WALLPAPER_NAME];
} kl_wallpaper_settings;

typedef struct { char name[KL_WALLPAPER_NAME]; int legacy; } kl_wallpaper_file;
typedef struct { kl_wallpaper_file *files; size_t count, capacity; } kl_wallpaper_list;

void kl_wallpaper_load(const char *state, kl_wallpaper_settings *settings);
int kl_wallpaper_save(const char *state, const kl_wallpaper_settings *settings);
void kl_wallpaper_scan(const char *inbox, int system, kl_wallpaper_list *list);
void kl_cover_scan(const char *inbox, kl_wallpaper_list *list);
void kl_wallpaper_list_close(kl_wallpaper_list *list);
uint8_t *kl_wallpaper_decode(const char *path, int *width, int *height);
uint8_t *kl_wallpaper_pick_image(const char *state, const char *inbox, const kl_wallpaper_settings *settings,
                                 int system, int *width, int *height, char rotation[KL_WALLPAPER_NAME]);
void kl_wallpaper_advance(const char *state, int system, const char *name);

#endif
