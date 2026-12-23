#ifndef KL_SHELF_CONTROLS_H
#define KL_SHELF_CONTROLS_H
#include "device/status.h"
#include "device/frontlight.h"
#include "ui/painter.h"
#include <time.h>
#include "wifi_networks.h"

typedef struct {
    kl_core_device_status status;
    kl_core_frontlight light;
    int flight;
    char ssid[KL_SSID_SIZE];
} kl_shelf_snapshot;

typedef struct {
    kl_shelf_snapshot current;
    struct kl_shelf_job *job;
    struct kl_wifi_picker *picker;
    time_t minute, sample_minute;
    const char *notice;
    int open, visible, dirty, refresh, has_bluetooth;
    int panel_bottom;
    kl_core_ui_box network_button;
} kl_shelf_controls;

int kl_shelf_panel_bottom(int width, kl_core_ui_box recent, kl_core_ui_box action);
void kl_shelf_controls_init(kl_shelf_controls *c);
void kl_shelf_controls_back(kl_shelf_controls *c);
void kl_shelf_controls_suspend(kl_shelf_controls *c);
void kl_shelf_controls_visible(kl_shelf_controls *c, int visible);
void kl_shelf_controls_poll(kl_shelf_controls *c);
void kl_shelf_controls_tick(kl_shelf_controls *c, time_t now);
int kl_shelf_controls_touch(kl_shelf_controls *c, int w, int x, int y, int end_x, int end_y);
int kl_shelf_controls_draw(kl_shelf_controls *c, painter *p, time_t now);
static inline int kl_shelf_bar_height(int w) { return kl_core_ui_unit(w, 64); }
#endif
