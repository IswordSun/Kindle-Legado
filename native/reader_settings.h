#ifndef KINDLE_LEGADO_READER_SETTINGS_H
#define KINDLE_LEGADO_READER_SETTINGS_H

#include "device/frontlight.h"
#include "device/network.h"
#include "device/warmth.h"
#include "device/wifi_task.h"
#include "eink/eink.h"
#include "input/input.h"
#include "reader/fontcatalog.h"
#include "reader/reader.h"

typedef enum { KL_SETTINGS_TYPE, KL_SETTINGS_FONTS, KL_SETTINGS_THEMES, KL_SETTINGS_DEVICE } kl_settings_page;
typedef enum {
    KL_SETTINGS_NONE, KL_SETTINGS_REDRAW, KL_SETTINGS_LAYOUT, KL_SETTINGS_ROTATED, KL_SETTINGS_BACK,
    KL_SETTINGS_FAILED, KL_SETTINGS_READER_OPTIONS, KL_SETTINGS_WIFI_RETRY
} kl_settings_result;

enum { KL_SETTINGS_WIFI_CHANGED = 1, KL_SETTINGS_BLUETOOTH_CHANGED = 2 };

enum { KL_THEME_SLOTS = 3 };

typedef struct kl_bluetooth_task kl_bluetooth_task;

typedef struct {
    kl_settings_page page;
    const char *notice, *style_path;
    kl_core_reader_style themes[KL_THEME_SLOTS];
    int left_tap_next;
    int saved[KL_THEME_SLOTS], slot, confirm, preferred_theme;
    kl_core_font_catalog fonts;
    size_t font_page;
    kl_core_frontlight light;
    kl_core_warmth warmth;
    kl_core_wifi wifi;
    int wifi_known, bluetooth_known, bluetooth;
    unsigned wifi_misses;
    kl_core_wifi_task *wifi_task;
    kl_bluetooth_task *bluetooth_task;
} kl_settings_menu;

void kl_settings_load_taps(kl_settings_menu *menu);
void kl_settings_open(kl_settings_menu *menu, kl_settings_page page, const char *font);
void kl_settings_close(kl_settings_menu *menu);
int kl_settings_poll(kl_settings_menu *menu);
int kl_settings_wifi_sample(kl_settings_menu *menu, int status);
unsigned kl_settings_wifi_retry_ms(const kl_settings_menu *menu);
int kl_settings_damage_top(const kl_settings_menu *menu, const kl_core_reader *reader);
int kl_settings_draw(const kl_settings_menu *menu, const kl_core_reader *reader, kl_core_eink *display);
kl_settings_result kl_settings_touch(kl_settings_menu *menu, kl_core_reader *reader, kl_core_eink *display,
                                     kl_core_input *input, int x, int y, int up_x, int up_y, int tapped);

#endif
