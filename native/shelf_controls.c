#define _POSIX_C_SOURCE 200809L
#include "shelf_controls.h"
#include "reader_controls.h"
#include "display.h"
#include "wifi_picker.h"
#include "device/lipc.h"
#include "device/network.h"
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>

enum control { WIFI, BLUETOOTH, LIGHT, SAMPLE, SCAN, JOIN, FLIGHT, PERIODIC };
typedef struct kl_shelf_job {
    pthread_t thread;
    atomic_int cancel, done;
    enum control action;
    int target, panel;
    kl_wifi_list *networks;
    kl_wifi_entry entry;
    char password[65];
    kl_shelf_snapshot result;
    const char *notice;
} job;

static kl_shelf_snapshot unknown(void) {
    kl_shelf_snapshot s = {.flight = -1};
    kl_core_device_status_init(&s.status);
    return s;
}

void kl_shelf_controls_init(kl_shelf_controls *c) {
    *c = (kl_shelf_controls){.current = unknown()};
}

static int canceled(void *context) {
    job *j = context;
    return atomic_load(&j->cancel);
}

static int radio_enabled(void) {
    int radio;
    if (kl_core_lipc_service_get_int(KL_CORE_LIPC_CONNECTION_MANAGER, "wirelessEnable", &radio)
        || radio > 1) return -1;
    return radio;
}

static void set_switch(job *j) {
    if (j->action == BLUETOOTH) {
        int actual;
        kl_core_bluetooth_transition(&actual, j->target, canceled, j);
    } else {
        /* Same serialized transition and hardware readiness checks as the reader. */
        kl_core_wifi_transition_result result;
        if (kl_core_wifi_transition(&result, j->target, canceled, j))
            j->notice = "Wi-Fi 切换未确认";
    }
}

static void sample(job *j) {
    kl_shelf_snapshot *s = &j->result;
    *s = unknown();
    int radio = radio_enabled(), v;
    if (radio >= 0) s->flight = !radio;
    kl_core_wifi wifi;
    if (radio == 0) s->status.wifi = KL_CORE_WIFI_OFF;
    else if (radio == 1 && !canceled(j) && !kl_core_wifi_read(&wifi)) s->status.wifi = wifi.status;
    if (j->panel && !canceled(j) && s->status.wifi == KL_CORE_WIFI_CONNECTED)
        kl_wifi_current(s->ssid, j->networks, canceled, j);
    if (!canceled(j) && !kl_core_bluetooth_read(&v)) s->status.bluetooth = v;
    if (!canceled(j) && !kl_core_lipc_get_int("battLevel", &v) && v <= 100) s->status.battery = v;
    if (!canceled(j) && !kl_core_lipc_get_int("isCharging", &v) && v <= 1) s->status.charging = v;
    if (j->panel && !canceled(j)) (void)kl_core_frontlight_read(&s->light);
}

static int state(const kl_shelf_snapshot *s, enum control action) {
    if (action == WIFI) return s->status.wifi < 0 ? -1 : s->status.wifi != KL_CORE_WIFI_OFF;
    return s->status.bluetooth;
}

static void *perform(void *context) {
    job *j = context;
    kl_core_lipc_cancel_on_thread(canceled, j);
    if (j->action == LIGHT) {
        if (kl_core_frontlight_set(&j->result.light, j->target) || j->result.light.level != j->target) {
            j->notice = "亮度未确认";
            if (kl_core_frontlight_read(&j->result.light)) j->result.light.max = 0;
        }
    } else {
        int switching = j->action == WIFI || j->action == BLUETOOTH;
        if (switching) set_switch(j);
        if (j->action == JOIN) {
            j->notice = kl_wifi_join(&j->entry, j->password, j->target, canceled, j);
            kl_wifi_clear(j->password, sizeof(j->password));
        }
        if (j->action == SCAN && !canceled(j)) {
            kl_core_wifi wifi;
            if (kl_core_wifi_read(&wifi) || !wifi.enabled) j->notice = "请先开启 Wi-Fi";
            else j->notice = kl_wifi_scan(j->networks, canceled, j);
        }
        if (switching && !canceled(j)) {
            /* Let the system publish dependent radio changes before reading. */
            for (int i = 0; i < 5 && !canceled(j); ++i)
                nanosleep(&(struct timespec){.tv_nsec = 80000000}, NULL);
        }
        if (!canceled(j)) sample(j);
        /* A timed-out command can still succeed. Trust the last actual
           reading, never repeat the write or poll after the job ends. */
        if (j->action == BLUETOOTH) {
            for (int n = 0; n < 3 && !canceled(j) && j->result.status.bluetooth != j->target; ++n) {
                for (int i = 0; i < 5 && !canceled(j); ++i)
                    nanosleep(&(struct timespec){.tv_nsec = 80000000}, NULL);
                int value;
                if (!canceled(j) && !kl_core_bluetooth_read(&value)) j->result.status.bluetooth = value;
            }
        }
        if (switching && !canceled(j)) {
            int actual = state(&j->result, j->action);
            if (j->action == WIFI && j->result.flight != !j->target)
                j->notice = "飞行模式未确认";
            else if (actual != j->target)
                j->notice = j->action != BLUETOOTH ? "切换未确认" :
                    actual < 0 ? "蓝牙状态未读到" : actual ? "蓝牙仍开启" : "蓝牙仍关闭";
            printf("library radio action=%s target=%d flight=%d wifi=%d bt=%d\n",
                   j->action == WIFI ? "wifi" : "bt",
                   j->target, j->result.flight, j->result.status.wifi, j->result.status.bluetooth);
        }
    }
    atomic_store(&j->done, 1);
    return NULL;
}

static void start(kl_shelf_controls *c, enum control action, int target) {
    if (c->job || !c->visible) return;
    if (action != PERIODIC) {
        if (action != SAMPLE) c->dirty = 1;
        c->notice = NULL;
    }
    job *j = calloc(1, sizeof(*j));
    if (j) {
        atomic_init(&j->done, 0);
        atomic_init(&j->cancel, 0);
        j->action = action;
        j->target = target;
        j->result = c->current;
        j->panel = c->open;
        if (action == SCAN) j->networks = calloc(1, sizeof(*j->networks));
        if (action == JOIN) {
            j->entry = c->picker->list.items[c->picker->selected];
            strcpy(j->password, c->picker->password);
            kl_picker_reset(c->picker);
        }
        if ((action != SCAN || j->networks) && !pthread_create(&j->thread, NULL, perform, j)) {
            c->job = j;
            return;
        }
        free(j->networks);
        kl_wifi_clear(j->password, sizeof(j->password));
        free(j);
    }
    if (action == PERIODIC) return;
    if (c->picker) c->picker->notice = "请重试";
    c->notice = "请重试";
    c->dirty = 1;
}

static void finish(kl_shelf_controls *c, int cancel) {
    job *j = c->job;
    if (!j) return;
    if (cancel) atomic_store(&j->cancel, 1);
    pthread_join(j->thread, NULL);
    if (!cancel) {
        int periodic = j->action == PERIODIC;
        int network_changed = strcmp(c->current.ssid, j->result.ssid) != 0;
        if (!periodic || network_changed || c->current.flight != j->result.flight ||
            c->current.light.level != j->result.light.level || c->current.light.max != j->result.light.max ||
            !kl_core_device_status_equal(&c->current.status, &j->result.status)) c->dirty = 1;
        c->current = j->result;
        if (c->current.status.bluetooth >= 0) c->has_bluetooth = 1;
        if (!periodic) c->notice = j->notice;
        kl_wifi_picker *p = c->picker;
        if (p && periodic && network_changed) p->list.current_row = 0;
        if (p && !periodic) {
            if (j->networks || j->action == WIFI) {
                p->list = j->networks ? *j->networks : (kl_wifi_list){0};
                p->page = p->retry = 0;
            }
            if (j->action == JOIN) {
                /* The scan's CURRENT marker belongs to the previous network. */
                p->list.current_row = 0;
                if (!strcmp(j->entry.ssid, c->current.ssid)) {
                    p->list.items[p->selected].saved = 1;
                    p->retry = 0;
                    c->notice = NULL;
                } else {
                    p->retry = p->selected + 1;
                    if (!c->notice) c->notice = "连接未确认，请刷新";
                }
            }
            p->notice = c->notice;
        }
    }
    free(j->networks);
    kl_wifi_clear(j->password, sizeof(j->password));
    free(j);
    c->job = NULL;
}

static void close_picker(kl_shelf_controls *c) {
    if (!c->picker) return;
    if (c->job && (c->job->action == SCAN || c->job->action == JOIN)) {
        finish(c, 1);
        start(c, SAMPLE, 0);
    }
    kl_picker_reset(c->picker);
    free(c->picker);
    c->picker = NULL;
}

void kl_shelf_controls_back(kl_shelf_controls *c) {
    if (c->picker && c->picker->editing) kl_picker_reset(c->picker);
    else if (c->picker) close_picker(c);
    else c->open = c->refresh = 0;
    c->notice = NULL;
    c->dirty = 1;
}

void kl_shelf_controls_suspend(kl_shelf_controls *c) {
    finish(c, 1);
    close_picker(c);
    kl_shelf_controls_init(c);
}

void kl_shelf_controls_visible(kl_shelf_controls *c, int visible) {
    if (!visible) {
        if (c->visible) kl_shelf_controls_suspend(c);
    } else if (!c->visible) {
        c->visible = 1;
        c->sample_minute = time(NULL)/60;
        start(c, SAMPLE, 0);
    }
}

/* Called only by the awake loop. Drawing a page can update the clock before
   this tick, so keep the last sample independent of the displayed minute. */
void kl_shelf_controls_tick(kl_shelf_controls *c, time_t now) {
    if (!c->visible || c->job || now < 0 || c->sample_minute == now/60) return;
    c->sample_minute = now/60;
    start(c, PERIODIC, 0);
}

void kl_shelf_controls_poll(kl_shelf_controls *c) {
    if (!c->visible) return;
    if (c->job && atomic_load(&c->job->done)) {
        /* Back can dismiss the picker between the two radio writes. Only
           the follow-up scan belongs to the picker, not the switch. */
        int enabled = c->job->action == WIFI && c->job->target;
        finish(c, 0);
        if (enabled && c->picker && !c->notice) start(c, SCAN, 0);
    }
    if (!c->job && c->refresh) {
        c->refresh = 0;
        if (c->open) start(c, SAMPLE, 0);
    }
}

typedef kl_core_ui_box box;
enum { PANEL_HEIGHT = 476 };
typedef struct {
    box card, row[LIGHT+1], track[BLUETOOTH+1], slider, less, value, more;
    int bottom;
} panel;

/* Shelf boxes start below the status bar. Leave the complete action row
   visible on tall screens, otherwise end in the gap below the recent card. */
int kl_shelf_panel_bottom(int w, box recent, box action) {
    int bar = kl_shelf_bar_height(w), normal = kl_core_ui_unit(w, PANEL_HEIGHT);
    int bottom = bar + recent.y + recent.h + kl_core_ui_unit(w, 7);
    if (!recent.w || bar + action.y >= normal + kl_core_ui_unit(w, 20) ||
        bottom < kl_core_ui_unit(w, 400)) return normal;
    return bottom;
}

static panel layout(const kl_shelf_controls *c, int w) {
    int bar = kl_shelf_bar_height(w), inset = kl_core_ui_unit(w, 35);
    int top = bar + kl_core_ui_unit(w, 17), left = kl_core_ui_unit(w, 60);
    panel a = {.bottom = c->panel_bottom ? c->panel_bottom : kl_core_ui_unit(w, PANEL_HEIGHT)};
    a.card = (box){inset, top, w - 2*inset, a.bottom - bar - top};
    int radios = c->has_bluetooth ? 2 : 1;
    int split = top + a.card.h * radios / (radios + 1);
    int height = (split - top) / radios;
    for (int i = 0; i < radios; ++i) {
        a.row[i] = (box){left, top + i*height, w - 2*left, height};
        a.track[i] = kl_switch_box(a.row[i], w);
    }
    a.row[LIGHT] = (box){left, split, w - 2*left, a.bottom - bar - split};
    box controls = a.row[LIGHT];
    controls.y += controls.h/2 - kl_core_ui_unit(w, 42);
    controls.h = kl_core_ui_unit(w, 84);
    a.slider = kl_slider_box(controls, w);
    kl_stepper_boxes(controls, w, &a.less, &a.value, &a.more);
    return a;
}

static int inside(box b, int x, int y) {
    return x >= b.x && x < b.x+b.w && y >= b.y && y < b.y+b.h;
}

int kl_shelf_controls_touch(kl_shelf_controls *c, int w, int x, int y, int ex, int ey) {
    if (!c->visible) return 0;
    /* A background read must never consume a key press or switch tap. */
    if (c->open && c->job && c->job->action == PERIODIC) finish(c, 1);
    int bar = kl_shelf_bar_height(w), dx = abs(ex-x), dy = ey-y;
    int tap = dx < 30 && abs(dy) < 30;
    if (!c->open) {
        if (y >= bar) return 0;
        if (tap || (dy >= bar && dy > dx)) {
            c->open = c->dirty = 1;
            if (c->job) c->refresh = 1;
            else start(c, SAMPLE, 0);
        }
        return 1;
    }
    if (c->picker) {
        if (!tap) return 1;
        int on = state(&c->current, WIFI);
        enum kl_picker_action choice = kl_picker_tap(c->picker, w, bar, x, y, c->current.ssid, on==1, !!c->job);
        c->dirty = 1;
        if (choice == PICK_BACK) kl_shelf_controls_back(c);
        else if (choice == PICK_ENABLE) {
            if (on < 0) start(c, SAMPLE, 0);
            else if (!on) start(c, WIFI, 1);
        } else if (choice == PICK_SCAN) start(c, SCAN, 0);
        else if (choice == PICK_CONNECT || choice == PICK_CREATE) start(c, JOIN, choice == PICK_CREATE);
        return 1;
    }
    panel a = layout(c, w);
    if ((dy <= -bar && -dy > dx) || (tap && (y < bar || y >= a.bottom-bar))) {
        kl_shelf_controls_back(c);
        return 1;
    }
    if (c->job) return 1;
    if (tap && inside(c->network_button, x, y) && inside(c->network_button, ex, ey)) {
        c->picker = calloc(1, sizeof(*c->picker));
        if (!c->picker) c->notice = "可用内存不足";
        else if (state(&c->current, WIFI) == 1) start(c, SCAN, 0);
        c->dirty = 1;
        return 1;
    }
    /* Only the switch changes radio power. Leave a gap to the network button. */
    for (int i = WIFI; tap && i <= BLUETOOTH; ++i) {
        if (!a.track[i].w) continue;
        box hit = a.row[i];
        int pad = kl_core_ui_unit(w, 16);
        hit.x = a.track[i].x - pad;
        hit.w = a.track[i].w + 2*pad;
        if (!inside(hit, x, y) || !inside(hit, ex, ey)) continue;
        int on = state(&c->current, i);
        if (on < 0) start(c, SAMPLE, 0);
        else start(c, i, !on);
        return 1;
    }
    if (inside(a.row[LIGHT], x, y) && abs(dy) < bar) {
        kl_core_frontlight f = c->current.light;
        int target = f.level, pad = kl_core_ui_unit(w, 29)/2;
        if (!f.max) {
            if (tap) start(c, SAMPLE, 0);
        } else if (tap && inside(a.less, x, y) && inside(a.less, ex, ey)) --target;
        else if (tap && inside(a.more, x, y) && inside(a.more, ex, ey)) ++target;
        else if (x >= a.slider.x-pad && x < a.slider.x+a.slider.w+pad) {
            int span = a.slider.w-1, pos = ex-a.slider.x;
            target = pos <= 0 ? 0 : pos >= span ? f.max : (pos*f.max+span/2)/span;
        }
        if (target >= 0 && target <= f.max && target != f.level) start(c, LIGHT, target);
    }
    return 1;
}

static void chevron(painter *p, int y, int direction) {
    int x = p->w/2, half = kl_core_ui_unit(p->w, 19);
    int rise = kl_core_ui_unit(p->w, 5), t = kl_core_ui_unit(p->w, 3);
    if (t < 2) t = 2;
    stroke(p, x-half, y-direction*rise, x, y+direction*rise, 24, t);
    stroke(p, x, y+direction*rise, x+half, y-direction*rise, 24, t);
}

/* Supersampled monochrome glyphs in a common -32..32 box. */
static int segment(double x, double y, double ax, double ay, double bx, double by, double radius) {
    double u = bx-ax, v = by-ay;
    double t = ((x-ax)*u+(y-ay)*v)/(u*u+v*v);
    t = t < 0 ? 0 : t > 1 ? 1 : t;
    x -= ax + t*u; y -= ay + t*v;
    return x*x+y*y <= radius*radius;
}

static int glyph(enum control icon, double x, double y) {
    if (icon == FLIGHT) {
        double u = (x-y)*0.7071, v = fabs((x+y)*0.7071);
        return (v < 4 && u >= -30 && u < 27) || ((u-27)*(u-27)+v*v < 16) ||
            (v < 28 && u > -4-v*.25 && u < 14-v*.67) ||
            (v < 12 && u > -30-v*.12 && u < -18-v*.6);
    }
    if (icon == WIFI) {
        y -= 20;
        double r = sqrt(x*x+y*y);
        return r < 4.6 || (-y >= fabs(x)*0.88 &&
            (fabs(r-15) < 3 || fabs(r-27) < 3 || fabs(r-39) < 3));
    }
    if (icon == BLUETOOTH) {
        return segment(x,y,0,-27,0,27,2.6) ||
            segment(x,fabs(y),0,27,15,14,2.6) ||
            segment(x,y,-15,14,15,-14,2.6) || segment(x,y,-15,-14,15,14,2.6);
    }
    double r = sqrt(x*x+y*y);
    return fabs(r-15) < 2 || (r >= 22 && r < 31 &&
        (fabs(x)<2 || fabs(y)<2 || fabs(fabs(x)-fabs(y))<2.8));
}

static void icon(painter *p, enum control id, int cx, int cy, int size, int gray) {
    int l = cx-size/2, t = cy-size/2;
    for (int y = 0; y < size; ++y) for (int x = 0; x < size; ++x) {
        int px = x+l, py = y+t;
        if (px < 0 || px >= p->w || py < 0 || py >= p->h) continue;
        int n = 0;
        for (int j = 0; j < 3; ++j) for (int i = 0; i < 3; ++i)
            n += glyph(id, (x*3+i+0.5)*64/(3*size)-32, (y*3+j+0.5)*64/(3*size)-32);
        uint8_t *pixel = p->c + (size_t)py*p->s+px;
        *pixel = (uint8_t)((*pixel*(9-n)+gray*n+4)/9);
    }
}

static int draw_network_button(kl_shelf_controls *c, painter *p, box row, box track) {
    int w = p->w;
    const char *name = *c->current.ssid ? c->current.ssid : "选择网络";
    if (c->job && c->job->action == WIFI) name = "切换中…";
    int width = kl_reader_text_width(p->font, name);
    if (width < 0) return -1;
    width += kl_core_ui_unit(w, 84);
    int right = track.x - kl_core_ui_unit(w, 55);
    int limit = right - row.x - kl_core_ui_unit(w, 233);
    if (width > limit) width = limit;
    int height = kl_core_ui_unit(w, 62);
    box button = {right-width, row.y + row.h/2 - height/2, width, height};
    c->network_button = button;
    rounded(p, button, kl_core_ui_unit(w, 14), 237);
    box text = button, arrow = button;
    text.x += kl_core_ui_unit(w, 22);
    text.w -= kl_core_ui_unit(w, 72);
    arrow.x = right - kl_core_ui_unit(w, 47);
    arrow.w = kl_core_ui_unit(w, 38);
    kl_draw_toc_disclosure(p, arrow, w, 1);
    return kl_ellipsized_label(p, text, name, 1, 22);
}

static int draw_panel(kl_shelf_controls *c, painter *p) {
    static const char *const names[] = {"Wi-Fi", "蓝牙", "亮度"};
    int w = p->w, bar = kl_shelf_bar_height(w);
    panel a = layout(c, w);
    fill(p, (box){0,bar,w,a.bottom-bar}, 247);
    fill(p, (box){0,bar,w,1}, 214);
    rounded(p, a.card, kl_core_ui_unit(w, 23), 255);
    if (kl_core_font_size(p->font, kl_core_ui_text_size(w, 32))) return -1;
    for (int i = WIFI; i <= LIGHT; ++i) {
        box row = a.row[i];
        if (!row.w) continue;
        int y = row.y + row.h/2;
        if (i != WIFI) fill(p, (box){row.x,row.y,row.w,1}, 220);
        icon(p, i, row.x+kl_core_ui_unit(w,25), y, kl_core_ui_unit(w,i==LIGHT ? 45 : 43), 22);
        box title = {row.x+kl_core_ui_unit(w,67),row.y,kl_core_ui_unit(w,150),row.h};
        if (label(p, title, names[i], 0, 22)) return -1;
        if (i == LIGHT) break;
        int busy = c->job && c->job->action == (enum control)i;
        kl_draw_switch(p, a.track[i], busy ? -1 : state(&c->current, i));
        if (i == WIFI && draw_network_button(c, p, row, a.track[i])) return -1;
        if (i == BLUETOOTH && busy) {
            box status = {a.track[i].x-kl_core_ui_unit(w,210),row.y,kl_core_ui_unit(w,180),row.h};
            if (label(p, status, "切换中…", 1, 22)) return -1;
        }
    }
    kl_core_frontlight f = c->current.light;
    if (f.max > 0) {
        int filled = f.level * (a.slider.w-1) / f.max;
        kl_draw_reader_slider(p, a.slider.x, a.row[LIGHT].y+a.row[LIGHT].h/2, a.slider.w, filled);
        char value[8];
        snprintf(value, sizeof(value), "%d", f.level);
        if (kl_draw_stepper(p, a.less, a.value, a.more, value, f.level>0, f.level<f.max)) return -1;
    } else {
        box status = a.row[LIGHT];
        int width = kl_core_ui_unit(w, 200);
        status.x += status.w - width;
        status.w = width;
        if (label(p, status, c->job && c->job->action != PERIODIC ? "读取中…" : "不可用", 1, 22)) return -1;
    }
    int inset = kl_core_ui_unit(w, 48);
    if (kl_core_font_size(p->font, kl_core_ui_text_size(w, 28)) ||
        label(p, (box){inset,a.bottom-bar,w/2-inset*2,bar}, c->notice, 0, 0)) return -1;
    chevron(p, a.bottom-bar/2, -1);
    fill(p, (box){0,a.bottom-2,w,2}, 182);
    return 0;
}

int kl_shelf_controls_draw(kl_shelf_controls *c, painter *p, time_t now) {
    int w = p->w, bar = kl_shelf_bar_height(w), inset = kl_core_ui_unit(w, 44);
    unsigned previous = kl_core_font_current_size(p->font);
    char text[8] = "--:--";
    struct tm local;
    if (localtime_r(&now, &local)) strftime(text, sizeof(text), "%H:%M", &local);
    fill(p, (kl_core_ui_box){0,0,w,bar}, 255);
    if (kl_core_font_size(p->font, kl_core_ui_text_size(w,31)) ||
        label(p, (kl_core_ui_box){inset,0,w/3,bar}, text, 0, 0)) return -1;
    kl_core_device_status s = c->current.status;
    if (c->current.flight == 1) s.wifi = 0;
    if (s.bluetooth == 0) s.bluetooth = -1; /* Hide only in the bar, keep the panel switch. */
    int used = kl_reader_status_draw(&s, p->font, p->c, w, p->h, p->s, bar/2, inset);
    if (used < 0) return -1;
    if (c->current.flight == 1)
        icon(p, FLIGHT, w-inset-used+kl_core_ui_unit(w,27), bar/2, kl_core_ui_unit(w,34), 0);
    if (!c->open) chevron(p, bar/2, 1);
    else if (c->picker) {
        const char *busy = !c->job || c->job->action == PERIODIC ? NULL : c->job->action == JOIN ? "正在连接…" :
            c->job->action == SCAN ? "正在扫描…" : "正在切换…";
        if (kl_picker_draw(c->picker,p,bar,c->current.ssid,state(&c->current,WIFI)==1,busy)) return -1;
    } else if (draw_panel(c,p)) return -1;
    c->minute = now/60;
    c->dirty = 0;
    return kl_core_font_size(p->font, previous);
}
