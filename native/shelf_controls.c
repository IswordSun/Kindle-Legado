#define _POSIX_C_SOURCE 200809L
#include "shelf_controls.h"
#include "reader_chrome.h"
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

typedef struct {
    int bottom, separator, middle, left, right, minus, plus, inset;
} panel;

static panel layout(int w) {
    int inset = kl_core_ui_unit(w, 48);
    return (panel){kl_core_ui_unit(w, 476), kl_core_ui_unit(w, 310), kl_core_ui_unit(w, 375),
        kl_core_ui_unit(w, 340), w - kl_core_ui_unit(w, 242), kl_core_ui_unit(w, 275),
        w - kl_core_ui_unit(w, 176), inset};
}

static int switch_center(int w, panel a, int count, int index) {
    return a.inset + (2*index+1)*((w-2*a.inset)/count)/2;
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
    panel a = layout(w);
    if ((dy <= -bar && -dy > dx) || (tap && (y < bar || y >= a.bottom-bar))) {
        kl_shelf_controls_back(c);
        return 1;
    }
    if (c->job) return 1;
    if (tap && y >= bar && y < a.separator && x >= a.inset && x < w-a.inset) {
        int count = c->has_bluetooth ? 2 : 1;
        enum control action = (x-a.inset)*count/(w-2*a.inset);
        int cx = switch_center(w, a, count, action);
        if (action == WIFI && y >= kl_core_ui_unit(w, 232)) {
            c->picker = calloc(1, sizeof(*c->picker));
            if (!c->picker) c->notice = "可用内存不足";
            else if (state(&c->current, WIFI) == 1) start(c, SCAN, 0);
            c->dirty = 1;
            return 1;
        }
        /* Keep the gaps inert. A misplaced tap must not cut the connection. */
        if (abs(cx-x) > kl_core_ui_unit(w,112) || y < kl_core_ui_unit(w,82)) return 1;
        int on = state(&c->current, action);
        if (on < 0) start(c, SAMPLE, 0);
        else start(c, action, !on);
    } else if (y >= a.separator && y < a.bottom-bar && abs(dy) < bar) {
        kl_core_frontlight light = c->current.light;
        int target = light.level, radius = kl_core_ui_unit(w, 44);
        if (!light.max) start(c, SAMPLE, 0);
        else {
            if (tap && abs(x-a.minus) <= radius) --target;
            else if (tap && abs(x-a.plus) <= radius) ++target;
            else if (x > a.minus+radius && x < a.plus-radius) {
                int range = a.right-a.left, pos = ex-a.left;
                target = pos <= 0 ? 0 : pos >= range ? light.max : (pos*light.max+range/2)/range;
            }
            if (target >= 0 && target <= light.max && target != light.level) start(c, LIGHT, target);
        }
    }
    return 1;
}

static void chevron(painter *p, int y, int direction) {
    int x = p->w/2, half = kl_core_ui_unit(p->w, 26);
    int rise = kl_core_ui_unit(p->w, 6), t = kl_core_ui_unit(p->w, 4);
    stroke(p, x-half, y-direction*rise, x, y+direction*rise, 0, t);
    stroke(p, x, y+direction*rise, x+half, y-direction*rise, 0, t);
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

/* Reserve the arrow before truncating, then center the complete caption. */
static int wifi_caption(painter *p, kl_core_ui_box box, const char *name) {
    int gap=kl_core_ui_unit(p->w,16), r=kl_core_ui_unit(p->w,10);
    int limit=box.w-3*gap-r, used=0, clipped=0;
    int ellipsis=kl_core_font_advance(p->font,0x2026);
    size_t len=strlen(name), at=0, end=0;
    while (at<len) {
        uint32_t cp;
        if (kl_core_utf8_next(name,len,&at,&cp)) return -1;
        int width=kl_core_font_advance(p->font,cp);
        if (width<0) return -1;
        used+=width;
        if (used>limit) break;
        if (used+ellipsis<=limit) { end=at; clipped=used+ellipsis; }
    }
    char shortened[KL_SSID_SIZE+sizeof("…")];
    if (used>limit) {
        if (end+sizeof("…")>sizeof(shortened)) return -1;
        memcpy(shortened,name,end);
        memcpy(shortened+end,"…",sizeof("…"));
        name=shortened;
        used=clipped;
    }
    box.x+=(box.w-used-gap-r)/2;
    box.w=used;
    int x=box.x+used+gap, y=box.y+box.h/2, t=kl_core_ui_unit(p->w,4);
    stroke(p,x,y-r,x+r,y,0,t);
    stroke(p,x+r,y,x,y+r,0,t);
    return label(p,box,name,0,0);
}

static int draw_panel(kl_shelf_controls *c, painter *p) {
    static const char *const names[] = {"Wi-Fi", "蓝牙"};
    int w = p->w, bar = kl_shelf_bar_height(w);
    panel a = layout(w);
    fill(p, (kl_core_ui_box){0,bar,w,a.bottom-bar}, 255);
    int count = c->has_bluetooth ? 2 : 1;
    int diameter = kl_core_ui_unit(w, 132), top = kl_core_ui_unit(w, 100);
    int cy = top+diameter/2;
    if (kl_core_font_size(p->font, kl_core_ui_text_size(w, 35))) return -1;
    for (int i = 0; i < count; ++i) {
        int span = (w-2*a.inset)/count, left = a.inset+i*span, cx = switch_center(w, a, count, i);
        int on = state(&c->current, i);
        rounded(p, (kl_core_ui_box){cx-diameter/2,top,diameter,diameter}, diameter/2, on==1?0:224);
        icon(p, i, cx, cy, kl_core_ui_unit(w, 68), on==1?255:on<0?136:0);
        const char *name = c->job && c->job->action == (enum control)i ? "切换中…" : names[i];
        kl_core_ui_box caption = {left,top+diameter,span,a.separator-top-diameter};
        if (i == WIFI) {
            if (*c->current.ssid && (!c->job || c->job->action != WIFI)) name = c->current.ssid;
            if (wifi_caption(p, caption, name)) return -1;
        } else if (label(p, caption, name, 1, 0)) return -1;
    }
    fill(p, (kl_core_ui_box){a.inset,a.separator,w-2*a.inset,kl_core_ui_unit(w,2)}, 200);
    int y = a.middle, r = kl_core_ui_unit(w, 15), t = kl_core_ui_unit(w, 4);
    icon(p, LIGHT, a.inset+kl_core_ui_unit(w,44), y, kl_core_ui_unit(w,56), 0);
    if (label(p, (kl_core_ui_box){a.inset+kl_core_ui_unit(w,88),y-bar/2,kl_core_ui_unit(w,100),bar},
              "亮度", 1, 0)) return -1;
    kl_core_frontlight f = c->current.light;
    if (f.max > 0) {
        stroke(p, a.minus-r, y, a.minus+r, y, 0, t);
        stroke(p, a.plus-r, y, a.plus+r, y, 0, t);
        stroke(p, a.plus, y-r, a.plus, y+r, 0, t);
        int thumb = a.left+(a.right-a.left)*f.level/f.max;
        rounded(p, (kl_core_ui_box){a.left,y-t,a.right-a.left,2*t}, t, 207);
        rounded(p, (kl_core_ui_box){a.left,y-t,thumb-a.left,2*t}, t, 0);
        rounded(p, (kl_core_ui_box){thumb-r,y-r,2*r,2*r}, r, 0);
        char value[8];
        snprintf(value, sizeof(value), "%d", f.level);
        if (label(p, (kl_core_ui_box){a.plus+3*r,y-bar/2,w-a.inset-a.plus-3*r,bar}, value, 1, 0)) return -1;
    } else if (label(p, (kl_core_ui_box){a.left,y-bar/2,a.right-a.left,bar},
                     c->job && c->job->action != PERIODIC ? "读取中…" : "不可用", 1, 0)) return -1;
    if (kl_core_font_size(p->font, kl_core_ui_text_size(w, 28)) ||
        label(p, (kl_core_ui_box){a.inset,a.bottom-bar,w/2-a.inset*2,bar}, c->notice, 0, 0)) return -1;
    chevron(p, a.bottom-bar/2, -1);
    fill(p, (kl_core_ui_box){0,a.bottom-2,w,2}, 0);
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
