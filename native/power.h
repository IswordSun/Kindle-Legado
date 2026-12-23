#ifndef KINDLE_LEGADO_POWER_H
#define KINDLE_LEGADO_POWER_H

#include "device/power.h"
#include "eink/eink.h"
#include "input/input.h"
#include "reader/font.h"
#include <time.h>

typedef struct {
    kl_core_power system;
    const char *state, *inbox;
    time_t last_activity;
    int sleeping;
} kl_power;

int kl_power_open(kl_power *power, const char *state, const char *inbox);
int kl_power_wait(const kl_power *power, kl_core_input *input, kl_core_event *event, int timeout, int dragging, int worker_fd);
/* 1 entering sleep, 2 waking, 3 handing off to stock, 0 idle, -1 service failed. */
int kl_power_poll(kl_power *power, int received, const kl_core_event *input);
typedef enum { KL_SLEEP_PLAIN, KL_SLEEP_READING, KL_SLEEP_SHELF } kl_sleep_background;
int kl_power_wallpaper(const kl_power *power, kl_core_eink *display, kl_core_font *font, const char *cover_file,
                       kl_sleep_background visible);

#endif
