#include "power.h"
#include "cover.h"
#include "wallpaper.h"
#include "ui/painter.h"
#include "vendor/stb_image.h"

#include <fcntl.h>
#include <linux/input.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

enum { STOCK_IDLE_SECONDS = 10 * 60, IDLE_WAIT_MS = 1000 };

int kl_power_open(kl_power *power, const char *state, const char *inbox) {
    power->state = state;
    power->inbox = inbox;
    const char *native = getenv("KL_CORE_NATIVE_SLEEP");
    struct timespec tick;
    if (!clock_gettime(CLOCK_MONOTONIC, &tick)) power->last_activity = tick.tv_sec;
    return native && !strcmp(native, "1") ? kl_core_power_open(&power->system) : 0;
}

int kl_power_wait(const kl_power *power, kl_core_input *input, kl_core_event *event, int timeout, int dragging, int worker_fd) {
    int wake = -1;
    if (power->system.opened) {
        int delay = kl_core_power_suspend_timeout(&power->system);
        if (delay < timeout) timeout = delay;
        if (!power->system.poll_saturated) wake = power->system.fd;
    } else if (timeout > IDLE_WAIT_MS) timeout = IDLE_WAIT_MS;
    if (timeout > 0) {
        int ready = kl_core_input_wait(power->sleeping ? NULL : input, wake,
                                       power->sleeping ? -1 : worker_fd, timeout);
        if (ready <= 0) return ready;
    }
    if (power->sleeping) return 0;
    return dragging ? kl_core_input_poll_drag(input, event, 0) : kl_core_input_poll(input, event, 0);
}

static void sleep_after_restore(void) {
    const char *session = getenv("KL_CORE_SESSION_STATE");
    char path[1024];
    int count = session ? snprintf(path, sizeof(path), "%s/power-button.sleep", session) : -1;
    if (count <= 0 || (size_t)count >= sizeof(path)) return;
    int fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
    if (fd >= 0) close(fd);
}

int kl_power_poll(kl_power *power, int received, const kl_core_event *input) {
    int sleeping = power->sleeping;
    int power_key = received > 0 && input->type == KL_CORE_EV_KEY && input->code == KEY_POWER;
    if (power->system.opened) {
        kl_core_power_event event;
        if (kl_core_power_poll(&power->system, &event) < 0) return -1;
        sleeping = power->system.sleeping;
        if (!sleeping && received > 0 && !power_key) {
            struct timespec tick;
            if (!clock_gettime(CLOCK_MONOTONIC, &tick))
                (void)kl_core_power_activity(&power->system, (uint64_t)tick.tv_sec * 1000 + tick.tv_nsec / 1000000);
        }
    } else {
        struct timespec tick;
        time_t idle = 0;
        if (!clock_gettime(CLOCK_MONOTONIC, &tick)) {
            if (received > 0 || !power->last_activity) power->last_activity = tick.tv_sec;
            idle = tick.tv_sec - power->last_activity;
        }
        if ((power_key && input->value == 1) || idle >= STOCK_IDLE_SECONDS) {
            sleep_after_restore();
            printf("power=sleep route=stock reason=%s\n", power_key ? "button" : "idle");
            return 3;
        }
    }
    if (sleeping == power->sleeping) return 0;
    power->sleeping = sleeping;
    printf("power=%s route=native\n", sleeping ? "sleep" : "wake");
    return sleeping ? 1 : 2;
}

static void draw_wallpaper(painter *canvas, const uint8_t *pixels, int width, int height, int crop) {
    int w = canvas->w, h = canvas->h;
    int crop_w = width, crop_h = height;
    if (crop) {
        if ((int64_t)width * h > (int64_t)height * w)
            crop_w = (int)((int64_t)height * w / h);
        else
            crop_h = (int)((int64_t)width * h / w);
        if (crop_w < 1) crop_w = 1;
        if (crop_h < 1) crop_h = 1;
    } else {
        int64_t fitted_height = (int64_t)w * height / width;
        if (fitted_height > h) {
            w = (int)((int64_t)h * width / height);
        } else h = (int)fitted_height;
        if (w < 1) w = 1;
        if (h < 1) h = 1;
    }
    int left = (canvas->w - w) / 2, top = (canvas->h - h) / 2;
    int source_left = (width - crop_w) / 2, source_top = (height - crop_h) / 2;
    for (int y = 0; y < h; y++) {
        uint8_t *row = canvas->c + (size_t)(top + y) * canvas->s + left;
        int source_y = source_top + (int)((int64_t)y * crop_h / h);
        const uint8_t *source = pixels + 2 * ((size_t)source_y * width + source_left);
        for (int x = 0; x < w; x++) {
            const uint8_t *sample = source + 2 * (size_t)((int64_t)x * crop_w / w);
            row[x] = (uint8_t)((sample[0] * sample[1] + row[x] * (255 - sample[1]) + 127) / 255);
        }
    }
}

static int has_transparent_pixels(const uint8_t *pixels, size_t count) {
    for (size_t i = 0; i < count; i++)
        if (pixels[2 * i + 1] != 255) return 1;
    return 0;
}

int kl_power_wallpaper(const kl_power *power, kl_core_eink *display, kl_core_font *font, const char *cover_file,
                       kl_sleep_background visible) {
    kl_wallpaper_settings settings;
    kl_wallpaper_load(power->state, &settings);
    int width, height;
    char rotation[KL_WALLPAPER_NAME] = "", path[1024];
    uint8_t *image = NULL;
    int system = settings.mode == KL_WALLPAPER_SYSTEM;
    if (settings.mode == KL_WALLPAPER_CUSTOM)
        image = kl_wallpaper_pick_image(power->state, power->inbox, &settings, 0, &width, &height, rotation);
    if (settings.mode == KL_WALLPAPER_COVER && !kl_cover_path(power->state, cover_file, path, sizeof(path)))
        image = kl_wallpaper_decode(path, &width, &height);
    if (!image) {
        system = 1;
        image = kl_wallpaper_pick_image(power->state, power->inbox, &settings, 1, &width, &height, rotation);
    }
    const char *kind = !image ? "default" : system ? "system" :
                       settings.mode == KL_WALLPAPER_CUSTOM ? "custom" : "cover";
    const uint8_t *background = NULL;
    if (visible != KL_SLEEP_PLAIN && image && !system && settings.mode == KL_WALLPAPER_CUSTOM &&
        has_transparent_pixels(image, (size_t)width * height)) {
        if (kl_core_eink_animation_finish(display) || kl_core_eink_flush(display)) {
            stbi_image_free(image);
            return -1;
        }
        background = kl_core_eink_show_page(display);
    }
    painter canvas = {kl_core_eink_draw_page(display), (int)display->xres, (int)display->yres,
                      (int)display->line_length, font};
    if (!canvas.c) {
        stbi_image_free(image);
        return -1;
    }
    if (background) {
        if (background != canvas.c)
            for (int y = 0; y < canvas.h; y++) {
                size_t offset = (size_t)y * canvas.s;
                memcpy(canvas.c + offset, background + offset, (size_t)canvas.w);
            }
    } else fill(&canvas, (kl_core_ui_box){0, 0, canvas.w, canvas.h}, 255);
    if (image) {
        draw_wallpaper(&canvas, image, width, height, !system && settings.mode == KL_WALLPAPER_COVER);
        stbi_image_free(image);
    } else {
        int row = kl_core_ui_unit(canvas.w, 76), y = canvas.h / 2 - row;
        if (kl_core_font_size(font, kl_core_ui_text_size(canvas.w, 48)) ||
            label(&canvas, (kl_core_ui_box){0, y, canvas.w, row}, "开源阅读", 1, 24) ||
            kl_core_font_size(font, kl_core_ui_text_size(canvas.w, 27)) ||
            label(&canvas, (kl_core_ui_box){0, y + row, canvas.w, row}, "按电源键继续", 1, 88)) return -1;
    }
    if (kl_core_eink_present(display, KL_CORE_EINK_UI | KL_CORE_EINK_FLASH_UI, 0) || kl_core_eink_flush(display)) return -1;
    kl_wallpaper_advance(power->state, system, rotation);
    printf("sleep_wallpaper=%s%s\n", kind, !background ? "" :
           visible == KL_SLEEP_SHELF ? " background=shelf" : " background=reading");
    return 0;
}
