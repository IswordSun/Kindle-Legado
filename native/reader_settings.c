#include "reader_settings.h"
#include "reader_chrome.h"
#include "reader_controls.h"
#include "runtime.h"
#include "display.h"
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>

struct kl_bluetooth_task {
    pthread_t thread;
    atomic_int done, cancel;
    int target, status, readback;
};

enum {
    FONT, SIZE, WEIGHT, LINE_SPACE, PARAGRAPH_SPACE, TEXT_FLOW, INDENT, SKIP_BLANK_LINES,
    HORIZONTAL_MARGIN, TOP_MARGIN, BOTTOM_MARGIN,
    ROTATION, REFRESH_PAGES, PAGE_ANIMATION, LEFT_TAP_NEXT, LIGHT, WARMTH, WIFI, BLUETOOTH,
    THEMES, THEME_APPLY, THEME_SAVE, THEME_REPLACE, THEME_DELETE, THEME_CONFIRM, THEME_CANCEL,
    CLOSE, FONT_PREV, FONT_NEXT, FIRST_FONT
};
enum { BUILTINS = 3, FONT_ROWS = 6, INK = 22, SECONDARY = 88, BORDER = 170 };

typedef struct {
    int key, value, min, max;
    const char *label, *display;
} setting;

typedef struct {
    kl_core_ui_box panel, title, close, themes, card, rows, status;
    int height;
} settings_layout;

typedef struct { int key, direction, slider; } settings_hit;

static int contains(kl_core_ui_box b, int x, int y) {
    return x >= b.x && x < b.x+b.w && y >= b.y && y < b.y+b.h;
}

static int text_width(kl_core_font *font, const char *text) {
    size_t offset = 0, length = strlen(text);
    int width = 0;
    while (offset < length) {
        uint32_t codepoint;
        if (kl_core_utf8_next(text, length, &offset, &codepoint)) return -1;
        int advance = kl_core_font_advance(font, codepoint);
        if (advance < 0) return -1;
        width += advance;
    }
    return width;
}

static size_t row_count(const kl_settings_menu *menu) {
    if (menu->page == KL_SETTINGS_TYPE) return 9;
    if (menu->page == KL_SETTINGS_THEMES) return BUILTINS + KL_THEME_SLOTS;
    if (menu->page == KL_SETTINGS_DEVICE) return 6 + (menu->warmth.max > 0) + menu->bluetooth_known;
    return FONT_ROWS + 1;
}

static settings_layout arrange(const kl_settings_menu *menu, const kl_core_reader *reader) {
    int w = reader->width, h = reader->height;
    int margin = kl_core_ui_unit(w, 35), padding = kl_core_ui_unit(w, 25);
    int header = kl_core_ui_unit(w, 100), note = kl_core_ui_unit(w, 52);
    int row = kl_core_ui_unit(w, menu->page == KL_SETTINGS_THEMES ? 116 : 83), rows = (int)row_count(menu);
    int available = h - header - note - kl_core_ui_unit(w, 100);
    if (rows * row > available) row = available / rows;
    int y = h - header - rows*row - note;
    int back_width = kl_core_ui_unit(w, 156);
    return (settings_layout){
        .panel = {0,y,w,h-y},
        .title = {margin+padding,y,w-2*margin-back_width-padding,header},
        .close = {w-margin-back_width,y,back_width,header},
        .themes = {w-margin-back_width-kl_core_ui_unit(w,220),y,kl_core_ui_unit(w,200),header},
        .card = {margin,y+header,w-2*margin,rows*row},
        .rows = {margin+padding,y+header,w-2*(margin+padding),rows*row},
        .status = {margin+padding,h-note,w-2*(margin+padding),note},
        .height = row,
    };
}

int kl_settings_damage_top(const kl_settings_menu *menu, const kl_core_reader *reader) {
    return kl_reader_overlay_top(reader, arrange(menu, reader).panel.y);
}

static const char *font_name(const kl_settings_menu *menu, const char *path) {
    const char *name = kl_core_font_catalog_name(&menu->fonts, path);
    return !strcmp(name, "AlibabaPuHuiTi-3-55-Regular.ttf") ? "阿里巴巴普惠体" : name;
}

static void load_fonts(kl_settings_menu *menu, const char *font) {
    if (kl_core_font_catalog_load(&menu->fonts, KL_CORE_SHARED_FONT_ROOT, font)) {
        menu->fonts.count = 0;
        return;
    }
    size_t available = 0;
    for (size_t i = 0; i < menu->fonts.count; i++) {
        if (menu->fonts.items[i].available) menu->fonts.items[available++] = menu->fonts.items[i];
    }
    menu->fonts.count = available;
}

static int bluetooth_canceled(void *context) {
    kl_bluetooth_task *task = context;
    return atomic_load_explicit(&task->cancel, memory_order_relaxed);
}

static void *switch_bluetooth(void *context) {
    kl_bluetooth_task *task = context;
    task->status = kl_core_bluetooth_transition(&task->readback, task->target, bluetooth_canceled, task);
    atomic_store_explicit(&task->done, 1, memory_order_release);
    return NULL;
}

static kl_bluetooth_task *start_bluetooth(int target) {
    kl_bluetooth_task *task = calloc(1, sizeof(*task));
    if (!task) return NULL;
    task->target = target;
    atomic_init(&task->done, 0);
    atomic_init(&task->cancel, 0);
    if (pthread_create(&task->thread, NULL, switch_bluetooth, task)) {
        free(task);
        return NULL;
    }
    printf("reader bluetooth pending target=%d\n", target);
    return task;
}

static void release_bluetooth(kl_settings_menu *menu) {
    kl_bluetooth_task *task = menu->bluetooth_task;
    if (!task) return;
    pthread_join(task->thread, NULL);
    free(task);
    menu->bluetooth_task = NULL;
}

void kl_settings_close(kl_settings_menu *menu) {
    if (menu->bluetooth_task) atomic_store_explicit(&menu->bluetooth_task->cancel, 1, memory_order_relaxed);
    kl_core_wifi_task_drain(menu->wifi_task);
    menu->wifi_task = NULL;
    release_bluetooth(menu);
}

// Keep this device preference independent of WRSTYLE versions and saved themes.
static int tap_path(const kl_settings_menu *menu, char path[1024]) {
    if (!menu->style_path || !*menu->style_path) return -1;
    int n = snprintf(path, 1024, "%s.left-tap-next", menu->style_path);
    return n > 0 && n < 1024 ? 0 : -1;
}

void kl_settings_load_taps(kl_settings_menu *menu) {
    char path[1024];
    struct stat st;
    menu->left_tap_next = !tap_path(menu, path) && !lstat(path, &st) && S_ISREG(st.st_mode);
}

static int toggle_left_tap(kl_settings_menu *menu) {
    char path[1024];
    if (tap_path(menu, path)) return -1;
    if (menu->left_tap_next) {
        if (unlink(path) && errno != ENOENT) return -1;
    } else {
        int fd = open(path, O_WRONLY | O_CREAT | O_EXCL, 0600);
        if (fd < 0) return -1;
        if (close(fd)) {
            unlink(path);
            return -1;
        }
    }
    menu->left_tap_next = !menu->left_tap_next;
    return 0;
}

void kl_settings_open(kl_settings_menu *menu, kl_settings_page page, const char *font) {
    menu->page = page;
    menu->notice = NULL;
    if (page == KL_SETTINGS_TYPE) load_fonts(menu, font);
    if (page == KL_SETTINGS_FONTS) {
        menu->font_page = 0;
        for (size_t i = 0; font && i < menu->fonts.count; ++i) {
            if (!strcmp(font, menu->fonts.items[i].path)) {
                menu->font_page = i / FONT_ROWS;
                break;
            }
        }
    }
    if (page == KL_SETTINGS_DEVICE) {
        menu->light.max = 0;
        menu->warmth.max = 0;
        (void)kl_core_frontlight_read(&menu->light);
        (void)kl_core_warmth_read(&menu->warmth);
        if (!menu->bluetooth_task) {
            menu->bluetooth_known = !kl_core_bluetooth_read(&menu->bluetooth);
            if (!menu->bluetooth_known) menu->bluetooth = -1;
        }
        if (!menu->wifi_known) menu->wifi_misses = 0;
    }
}

enum { WIFI_FAST_RETRIES = 4 };

/* Only the status helper reads the radio while the menu is idle. On wake,
   wifid and the connection manager can become ready at different times. */
unsigned kl_settings_wifi_retry_ms(const kl_settings_menu *menu) {
    unsigned misses = menu->wifi_misses;
    return misses && misses <= WIFI_FAST_RETRIES ? 1000u << (misses - 1) : 0;
}

int kl_settings_wifi_sample(kl_settings_menu *menu, int status) {
    if (menu->wifi_task) return 0;
    if (status < 0) {
        int changed = menu->wifi_known || menu->wifi_misses == WIFI_FAST_RETRIES;
        menu->wifi_known = 0;
        if (menu->wifi_misses <= WIFI_FAST_RETRIES) menu->wifi_misses++;
        return changed;
    }
    // UNKNOWN is a verified enabled radio without a known connection state.
    int enabled = status != KL_CORE_WIFI_OFF;
    int changed = !menu->wifi_known || menu->wifi.enabled != enabled;
    menu->wifi = (kl_core_wifi){enabled, (kl_core_wifi_status)status};
    menu->wifi_known = 1;
    menu->wifi_misses = 0;
    return changed;
}

static int poll_wifi(kl_settings_menu *menu) {
    if (!menu->wifi_task) return 0;
    kl_core_wifi_transition_result result;
    if (kl_core_wifi_task_poll(menu->wifi_task,&result) != 1) return 0;
    if (kl_core_wifi_task_destroy(menu->wifi_task)) return 0;
    menu->wifi_task = NULL;
    menu->wifi_known = result.known;
    menu->wifi_misses = 0;
    if (result.known) menu->wifi = result.wifi;
    menu->notice = result.status ? "Wi-Fi 切换未确认" : NULL;
    printf("reader wifi status=%d target=%d known=%d reason=%s\n", result.status, result.target,
           menu->wifi_known, result.reason);
    return 1;
}

int kl_settings_poll(kl_settings_menu *menu) {
    int changed = poll_wifi(menu) ? KL_SETTINGS_WIFI_CHANGED : 0;
    kl_bluetooth_task *task = menu->bluetooth_task;
    if (!task || !atomic_load_explicit(&task->done, memory_order_acquire)) return changed;
    menu->bluetooth = task->readback;
    menu->notice = task->status ? "蓝牙切换未确认" : NULL;
    printf("reader bluetooth status=%d target=%d readback=%d\n",
           task->status, task->target, task->readback);
    release_bluetooth(menu);
    return changed | KL_SETTINGS_BLUETOOTH_CHANGED;
}

static setting menu_setting(const kl_settings_menu *menu,const kl_core_reader *reader,const kl_core_eink *display,int row) {
    const kl_core_reader_style *s = &reader->style;
    if (menu->page == KL_SETTINGS_TYPE) {
        const setting values[] = {
            {FONT, 0, 0, 0, "正文字体", font_name(menu, s->font)},
            {SIZE, (int)s->px, KL_READER_MIN_SIZE, KL_READER_MAX_SIZE, "正文字号", NULL},
            {WEIGHT, (int)s->weight, 0, 6, "加粗程度", NULL},
            {LINE_SPACE, (int)s->line_spacing, 0, KL_CORE_READER_LINE_SPACING_MAX, "行间距", NULL},
            {PARAGRAPH_SPACE, s->paragraph_gap ? (int)s->paragraph_spacing : 0, 0,
             KL_CORE_READER_PARAGRAPH_SPACING_MAX, "段间距", NULL},
            {HORIZONTAL_MARGIN, (int)s->margin, KL_CORE_READER_MARGIN_MIN, KL_CORE_READER_MARGIN_MAX, "左右页边距", NULL},
            {TOP_MARGIN, (int)s->top_margin, KL_CORE_READER_MARGIN_MIN, KL_CORE_READER_MARGIN_MAX, "上页边距", NULL},
            {BOTTOM_MARGIN, (int)s->bottom_margin, KL_CORE_READER_MARGIN_MIN, KL_CORE_READER_MARGIN_MAX, "下页边距", NULL},
            {.key = TEXT_FLOW},
        };
        return values[row];
    }
    const setting values[] = {
        {ROTATION, (int)display->landscape, 0, 3, "屏幕方向", NULL},
        {REFRESH_PAGES, (int)kl_core_reader_refresh_pages(s), 1, KL_CORE_READER_REFRESH_MAX, "全刷频率", NULL},
        {PAGE_ANIMATION, s->page_animation, 0, 1, "翻页动画", s->page_animation ? "开" : "关"},
        {LEFT_TAP_NEXT, menu->left_tap_next, 0, 1, "左侧点击下一页", menu->left_tap_next ? "开" : "关"},
        {LIGHT, menu->light.level, 0, menu->light.max, "亮度", menu->light.max ? NULL : "不可用"},
        {WARMTH, menu->warmth.level, 0, menu->warmth.max, "色温", NULL},
        {WIFI, menu->wifi_known && !menu->wifi_task ? menu->wifi.enabled : -1, 0, 1, "Wi-Fi", menu->wifi_task ? "切换中…" :
         !menu->wifi_known ? (menu->wifi_misses > WIFI_FAST_RETRIES ? "点按重试" : "读取中…") :
         menu->wifi.enabled ? "开" : "关"},
        {BLUETOOTH, menu->bluetooth_task ? -1 : menu->bluetooth, 0, 1, "蓝牙",
         menu->bluetooth_task ? "切换中…" : menu->bluetooth < 0 ? "不可用" : menu->bluetooth ? "开" : "关"},
    };
    for (size_t i = 0; i < sizeof(values) / sizeof(values[0]); i++) {
        setting value = values[i];
        if ((value.key == WARMTH && !menu->warmth.max) || (value.key == BLUETOOTH && !menu->bluetooth_known))
            continue;
        if (!row--) return value;
    }
    return (setting){.key = -1};
}

static void control_boxes(kl_core_ui_box row,int w,kl_core_ui_box *less,kl_core_ui_box *value,kl_core_ui_box *more) {
    int button = kl_core_ui_unit(w, 96);
    int right = row.x + row.w, gap = kl_core_ui_unit(w, 12);
    *more = (kl_core_ui_box){right-button,row.y+gap,button,row.h-2*gap};
    *value = (kl_core_ui_box){right-2*button,row.y+gap,button,row.h-2*gap};
    *less = (kl_core_ui_box){right-3*button,row.y+gap,button,row.h-2*gap};
}

static int is_switch(int key) {
    return key == PAGE_ANIMATION || key == LEFT_TAP_NEXT || key == WIFI || key == BLUETOOTH;
}

static int has_slider(setting s) {
    return (s.key >= SIZE && s.key <= PARAGRAPH_SPACE) ||
           (s.key >= HORIZONTAL_MARGIN && s.key <= BOTTOM_MARGIN) || s.key == LIGHT || s.key == WARMTH;
}

static kl_core_ui_box inset_control(kl_core_ui_box row, int width, int w) {
    int gap = kl_core_ui_unit(w, 9);
    return (kl_core_ui_box){row.x + row.w - width, row.y + gap, width, row.h - 2 * gap};
}

static kl_core_ui_box direction_control(kl_core_ui_box row, int w) {
    return inset_control(row, kl_core_ui_unit(w, 482), w);
}

static kl_core_ui_box segment(kl_core_ui_box group, int index) {
    int left = group.x + group.w * index / 3;
    return (kl_core_ui_box){left, group.y, group.x + group.w * (index + 1) / 3 - left, group.h};
}

static kl_core_ui_box switch_control(kl_core_ui_box row, int w) {
    int height = row.h - 2 * kl_core_ui_unit(w, 15), max = kl_core_ui_unit(w, 52);
    if (height > max) height = max;
    return (kl_core_ui_box){row.x + row.w - 2 * height, row.y + (row.h - height) / 2, 2 * height, height};
}

static kl_core_ui_box slider_area(kl_core_ui_box row, int w) {
    int left = row.x + kl_core_ui_unit(w, 200);
    int right = row.x + row.w - kl_core_ui_unit(w, 324);
    return (kl_core_ui_box){left, row.y, right - left, row.h};
}

static kl_core_ui_box flow_control(kl_core_ui_box row, int w, int right) {
    int width = (row.w - kl_core_ui_unit(w, 52)) / 2;
    return (kl_core_ui_box){right ? row.x + row.w - width : row.x, row.y, width, row.h};
}

static void draw_switch(painter *p, kl_core_ui_box track, int value) {
    int inset = kl_core_ui_unit(p->w, 7), thumb = track.h - 2 * inset;
    if (value >= 0) {
        rounded(p, track, track.h / 2, value ? INK : 223);
        int x = track.x + (value ? track.w - thumb - inset : inset);
        kl_core_ui_box knob = {x, track.y + inset, thumb, thumb};
        if (value) rounded(p, knob, thumb / 2, 255);
        else outline(p, knob, thumb / 2, 188);
    } else {
        outline(p, track, track.h / 2, 218);
        int dot = kl_core_ui_unit(p->w, 9), center = track.x + track.w / 2;
        rounded(p, (kl_core_ui_box){center - dot / 2, track.y + (track.h - dot) / 2, dot, dot}, dot / 2, 169);
    }
}

static int draw_text_flow(painter *p, kl_core_ui_box row, const kl_core_reader_style *style) {
    kl_core_ui_box left = flow_control(row, p->w, 0), right = flow_control(row, p->w, 1);
    kl_core_ui_box indent = switch_control(left, p->w), blanks = switch_control(right, p->w);
    int line = kl_core_ui_unit(p->w, 2), inset = kl_core_ui_unit(p->w, 14);
    fill(p, (kl_core_ui_box){row.x + (row.w - line) / 2, row.y + inset, line, row.h - 2 * inset}, 212);
    draw_switch(p, indent, style->indent);
    draw_switch(p, blanks, style->skip_blank_lines);
    int gap = kl_core_ui_unit(p->w, 10);
    left.w = indent.x - left.x - gap;
    right.w = blanks.x - right.x - gap;
    return label(p, left, "首行缩进", 0, INK) || label(p, right, "去除空行", 0, INK);
}

static int draw_setting(painter *p, kl_core_ui_box row, setting s) {
    int radius = kl_core_ui_unit(p->w, 16);
    kl_core_ui_box name = {row.x, row.y, row.w / 3, row.h};
    if (s.key == LEFT_TAP_NEXT) name.w = row.w / 2;
    if (label(p, name, s.label, 0, INK)) return -1;
    if (s.key == ROTATION) {
        const char *labels[] = {"竖屏", "左横", "右横"};
        kl_core_ui_box group = direction_control(row, p->w);
        rounded(p, group, group.h / 2, 232);
        for (int i = 0; i < 3; i++) {
            kl_core_ui_box option = segment(group, i);
            int selected = s.value == (i == 2 ? 3 : i);
            if (selected) {
                int gap = kl_core_ui_unit(p->w, 4);
                rounded(p, (kl_core_ui_box){option.x + gap, option.y + gap, option.w - 2 * gap, option.h - 2 * gap},
                        option.h / 2, INK);
            }
            if (label(p, option, labels[i], 1, selected ? 255 : INK)) return -1;
        }
        return 0;
    }
    if (is_switch(s.key)) {
        kl_core_ui_box track = switch_control(row, p->w);
        draw_switch(p, track, s.value);
        kl_core_ui_box state = {track.x - kl_core_ui_unit(p->w, 192), row.y, kl_core_ui_unit(p->w, 173), row.h};
        return label(p, state, s.display, 1, SECONDARY);
    }
    if (s.display) {
        if (s.key == FONT) {
            int text = text_width(p->font, s.display);
            if (text < 0) return -1;
            int width = kl_core_ui_unit(p->w, 456), limit = row.w - name.w - radius;
            if (width < text + 5 * radius) width = text + 5 * radius;
            if (width > limit) width = limit;
            kl_core_ui_box field = inset_control(row, width, p->w);
            outline(p, field, radius, 190);
            kl_core_ui_box arrow = {field.x + field.w - radius * 4, field.y, radius * 4, field.h};
            field.x += radius;
            field.w -= radius * 5;
            return label(p, field, s.display, 0, INK) || label(p, arrow, "›", 1, SECONDARY);
        }
        kl_core_ui_box field = inset_control(row, kl_core_ui_unit(p->w, 456), p->w);
        field.x += field.w / 2;
        field.w /= 2;
        return label(p, field, s.display, 1, SECONDARY);
    }

    if (has_slider(s) && s.max > s.min) {
        kl_core_ui_box slider = slider_area(row, p->w);
        int value = s.value < s.min ? s.min : s.value > s.max ? s.max : s.value;
        int filled = (value - s.min) * (slider.w - 1) / (s.max - s.min);
        kl_draw_reader_slider(p, slider.x, row.y + row.h / 2, slider.w, filled);
    }
    char number[16];
    snprintf(number, sizeof(number), s.key == REFRESH_PAGES ? "%d 页" : "%d", s.value);
    kl_core_ui_box less, value, more;
    control_boxes(row, p->w, &less, &value, &more);
    return kl_draw_stepper(p, less, value, more, number, s.value > s.min, s.value < s.max);
}

static int draw_fonts(const kl_settings_menu *menu,const kl_core_reader *reader,painter *p,kl_core_ui_box row,int i) {
    size_t index = menu->font_page * FONT_ROWS + (size_t)i;
    if (i == FONT_ROWS) {
        kl_core_ui_box next = {row.x+row.w/2,row.y,row.w-row.w/2,row.h};
        row.w /= 2;
        return (menu->font_page && label(p,row,"上一页",1,INK)) ||
               (index < menu->fonts.count && label(p,next,"下一页",1,INK));
    }
    if (index >= menu->fonts.count) return 0;
    const kl_core_font_choice *font = &menu->fonts.items[index];
    int selected = !strcmp(font->path,reader->style.font);
    int inset = kl_core_ui_unit(p->w, 12);
    if (selected) {
        kl_core_ui_box highlight = {row.x, row.y + inset / 2, row.w, row.h - inset};
        rounded(p, highlight, kl_core_ui_unit(p->w, 14), 236);
        const char *status = "使用中";
        int text = text_width(p->font, status), width = kl_core_ui_unit(p->w, 118);
        if (text < 0) return -1;
        if (width < text) width = text;
        kl_core_ui_box current = {row.x + row.w - kl_core_ui_unit(p->w, 16) - width, row.y, width, row.h};
        if (label(p, current, status, 1, SECONDARY)) return -1;
        row.w = current.x - row.x - inset;
    }
    row.x += inset;
    row.w -= 2*inset;
    return label(p,row,font_name(menu,font->path),0,INK);
}

// A theme changes only typography. Panel density, refresh and animation follow the current device.
static int theme_path(const kl_settings_menu *menu, int slot, char path[1024]) {
    if (!menu->style_path || !*menu->style_path || slot < 0 || slot >= KL_THEME_SLOTS) return -1;
    int n = snprintf(path, 1024, "%s.theme-%d", menu->style_path, slot + 1);
    return n > 0 && n < 1024 ? 0 : -1;
}

static void open_themes(kl_settings_menu *menu) {
    menu->page = KL_SETTINGS_THEMES;
    menu->confirm = 0;
    for (int i = 0; i < KL_THEME_SLOTS; i++) {
        char path[1024];
        menu->saved[i] = !theme_path(menu, i, path) && !kl_core_reader_style_load(path, &menu->themes[i]);
    }
}

static kl_core_reader_style theme_style(const kl_settings_menu *menu, const kl_core_reader_style *current, int row) {
    kl_core_reader_style s;
    if (row < BUILTINS) {
        static const unsigned sizes[] = {42, 36, 58};
        kl_core_reader_style_default(&s, current->font, sizes[row]);
        if (row == 1) {
            s.line_spacing = 6;
            s.paragraph_spacing = 6;
            s.margin = s.top_margin = s.bottom_margin = 32;
            s.skip_blank_lines = 1;
        } else if (row == 2) {
            s.line_spacing = 16;
            s.paragraph_spacing = 20;
            s.weight = 2;
        }
    } else s = menu->themes[row - BUILTINS];
    s.ppi = current->ppi;
    s.refresh_mode = current->refresh_mode;
    s.refresh_pages = current->refresh_pages;
    s.page_animation = current->page_animation;
    return s;
}

static int same_type(const kl_core_reader_style *s, const kl_core_reader_style *t) {
    return !strcmp(s->font, t->font) && s->px == t->px && s->weight == t->weight &&
        s->line_spacing == t->line_spacing && s->paragraph_gap == t->paragraph_gap &&
        s->paragraph_spacing == t->paragraph_spacing && s->margin == t->margin &&
        s->top_margin == t->top_margin && s->bottom_margin == t->bottom_margin &&
        s->indent == t->indent && s->skip_blank_lines == t->skip_blank_lines;
}

// Two slots can contain identical settings. Mark only the last selection.
static int active_theme(const kl_settings_menu *menu, const kl_core_reader_style *current) {
    int match = -1;
    for (int row = 0; row < BUILTINS + KL_THEME_SLOTS; ++row) {
        if (row >= BUILTINS && !menu->saved[row - BUILTINS]) continue;
        kl_core_reader_style s = theme_style(menu, current, row);
        if (!same_type(&s, current)) continue;
        if (row + 1 == menu->preferred_theme) return row;
        if (match < 0 || (row >= BUILTINS && match < BUILTINS)) match = row;
    }
    return match;
}

static kl_core_ui_box theme_box(kl_core_ui_box row, int width, int column) {
    int size = kl_core_ui_unit(width, 142), gap = kl_core_ui_unit(width, 13);
    int height = kl_core_ui_unit(width, 64);
    if (height > row.h - 6) height = row.h - 6;
    return (kl_core_ui_box){row.x + row.w - size - column * (size + gap), row.y + (row.h-height)/2, size, height};
}

static int theme_button(painter *p, kl_core_ui_box box, const char *name, int dark) {
    rounded(p, box, box.h / 3, dark ? INK : 235);
    return label(p, box, name, 1, dark ? 255 : INK);
}

static int draw_theme(const kl_settings_menu *menu, const kl_core_reader *reader, painter *p, kl_core_ui_box row, int i, int current) {
    const char *names[] = {"经典", "紧凑", "大字"};
    int slot = i - BUILTINS, exists = slot < 0 || menu->saved[slot];
    kl_core_ui_box last = theme_box(row, p->w, 0), middle = theme_box(row, p->w, 1), first = theme_box(row, p->w, 2);
    kl_core_ui_box text = row;
    text.w = first.x - row.x - kl_core_ui_unit(p->w, 12);
    char name[560], summary[128];
    if (slot < 0) snprintf(name, sizeof(name), "%s", names[i]);
    else snprintf(name, sizeof(name), "自定义 %d", slot + 1);
    if (exists) {
        kl_core_reader_style s = theme_style(menu, &reader->style, i);
        if (slot >= 0) snprintf(name, sizeof(name), "自定义 %d · %s", slot + 1, font_name(menu, s.font));
        snprintf(summary, sizeof(summary), "%u 号 · 行距 %u · 段距 %u", s.px, s.line_spacing,
                 s.paragraph_gap ? s.paragraph_spacing : 0);
    } else snprintf(summary, sizeof(summary), "保存当前字体、间距与边距");
    if (menu->confirm && menu->slot == slot) {
        snprintf(summary, sizeof(summary), "%s", menu->confirm == THEME_DELETE ? "删除已保存的主题？" : "用当前排版覆盖？");
        if (theme_button(p, middle, "取消", 0) || theme_button(p, last, "确认", 1)) return -1;
    } else if (slot < 0) {
        if (theme_button(p, last, current ? "使用中" : "应用", current)) return -1;
    } else if (!exists) {
        middle.w = last.x + last.w - middle.x;
        if (theme_button(p, middle, "保存当前排版", 0)) return -1;
    } else if (theme_button(p, first, current ? "使用中" : "应用", current) ||
               theme_button(p, middle, "覆盖", 0) || theme_button(p, last, "删除", 0)) return -1;
    text.h /= 2;
    if (kl_ellipsized_label(p, text, name, 0, INK)) return -1;
    text.y += text.h;
    unsigned font_size = kl_core_font_current_size(p->font);
    unsigned small = kl_core_ui_text_size(p->w < p->h ? p->w : p->h, 28);
    int failed = kl_core_font_size(p->font, small) || kl_ellipsized_label(p, text, summary, 0, SECONDARY);
    return kl_core_font_size(p->font, font_size) || failed;
}

static settings_hit theme_hit(const kl_settings_menu *menu, kl_core_ui_box row, int width, int i, int x, int y) {
    int slot = i - BUILTINS;
    kl_core_ui_box first = theme_box(row, width, 2), middle = theme_box(row, width, 1), last = theme_box(row, width, 0);
    int action = -1;
    if (menu->confirm) {
        if (slot == menu->slot && contains(last, x, y)) action = THEME_CONFIRM;
        else action = THEME_CANCEL;
    } else if (slot < 0) action = THEME_APPLY;
    else if (!menu->saved[slot]) {
        if (x >= middle.x) action = THEME_SAVE;
    } else if (contains(last, x, y)) action = THEME_DELETE;
    else if (contains(middle, x, y)) action = THEME_REPLACE;
    else if (x < first.x + first.w) action = THEME_APPLY;
    return (settings_hit){.key = action, .direction = i};
}

static kl_settings_result theme_action(kl_settings_menu *menu, kl_core_reader *reader, settings_hit hit) {
    if (hit.key == THEME_APPLY) {
        kl_core_reader_style style = theme_style(menu, &reader->style, hit.direction);
        if (same_type(&style, &reader->style)) {
            menu->preferred_theme = hit.direction + 1;
            return KL_SETTINGS_REDRAW;
        }
        if (kl_core_reader_apply_style(reader, &style)) {
            menu->notice = "无法应用主题，请检查字体";
            return KL_SETTINGS_REDRAW;
        }
        menu->preferred_theme = hit.direction + 1;
        menu->notice = "主题已应用";
        return KL_SETTINGS_LAYOUT;
    }
    int slot = hit.direction - BUILTINS;
    if (hit.key == THEME_REPLACE || hit.key == THEME_DELETE) {
        menu->confirm = hit.key;
        menu->slot = slot;
        return KL_SETTINGS_REDRAW;
    }
    int action = hit.key == THEME_CONFIRM ? menu->confirm : hit.key;
    menu->confirm = 0;
    if (action == THEME_CANCEL) return KL_SETTINGS_REDRAW;
    char path[1024];
    if (theme_path(menu, slot, path)) {
        menu->notice = "主题目录不可用";
    } else if (action == THEME_DELETE) {
        if (unlink(path)) menu->notice = "删除失败";
        else {
            menu->saved[slot] = 0;
            menu->notice = "已删除主题，当前排版不变";
        }
    } else if (kl_core_reader_style_save(path, &reader->style)) {
        menu->notice = "主题保存失败，请检查存储空间";
    } else {
        menu->themes[slot] = reader->style;
        menu->saved[slot] = 1;
        menu->preferred_theme = BUILTINS + slot + 1;
        menu->notice = "已保存当前排版";
    }
    return KL_SETTINGS_REDRAW;
}

int kl_settings_draw(const kl_settings_menu *menu,const kl_core_reader *reader,kl_core_eink *display) {
    painter p = {kl_core_eink_draw_page(display),reader->width,reader->height,(int)display->line_length,reader->chrome};
    settings_layout g = arrange(menu,reader);
    int top = kl_settings_damage_top(menu,reader);
    fill(&p,(kl_core_ui_box){0,top,p.w,p.h-top},255);
    fill(&p, g.panel, 247);
    fill(&p, (kl_core_ui_box){0, g.panel.y, p.w, 2}, 212);
    rounded(&p, g.card, kl_core_ui_unit(p.w, 23), 255);
    kl_core_ui_box back = g.close;
    back.y += g.close.h / 5;
    back.h -= 2 * (g.close.h / 5);
    rounded(&p, back, back.h / 2, 234);
    if (menu->page == KL_SETTINGS_TYPE) {
        kl_core_ui_box themes = g.themes;
        themes.h = back.h;
        themes.y = back.y;
        if (theme_button(&p, themes, "阅读主题", 1)) return -1;
    }
    const char *title = menu->page == KL_SETTINGS_THEMES ? "阅读主题" :
                        menu->page == KL_SETTINGS_TYPE ? "排版设置" :
                        menu->page == KL_SETTINGS_FONTS ? "正文字体" : "设备设置";
    if (label(&p,g.title,title,0,INK) || label(&p,back,"‹ 返回",1,INK)) return -1;
    int active = menu->page == KL_SETTINGS_THEMES ? active_theme(menu, &reader->style) : -1;
    for (int i = 0; i < (int)row_count(menu); i++) {
        kl_core_ui_box row = {g.rows.x,g.rows.y+i*g.height,g.rows.w,g.height};
        if (i) fill(&p,(kl_core_ui_box){row.x,row.y,row.w,1},229);
        if (menu->page == KL_SETTINGS_THEMES) {
            if (draw_theme(menu, reader, &p, row, i, active == i)) return -1;
        } else if (menu->page == KL_SETTINGS_FONTS) {
            if (draw_fonts(menu,reader,&p,row,i)) return -1;
        } else {
            setting s = menu_setting(menu,reader,display,i);
            if (s.key == TEXT_FLOW ? draw_text_flow(&p,row,&reader->style) : draw_setting(&p,row,s)) return -1;
        }
    }
    return label(&p,g.status,menu->notice,0,SECONDARY);
}

static settings_hit hit(const kl_settings_menu *menu,const kl_core_reader *reader,const kl_core_eink *display,int x,int y,
                        int slide) {
    settings_layout g = arrange(menu,reader);
    if (slide && (y < g.rows.y || y >= g.rows.y + g.rows.h || menu->page == KL_SETTINGS_FONTS))
        return (settings_hit){.key = -1};
    if (y < g.panel.y || contains(g.close,x,y)) return (settings_hit){.key = CLOSE};
    if (menu->page == KL_SETTINGS_TYPE && contains(g.themes,x,y)) return (settings_hit){.key = THEMES};
    if (!slide && !contains(g.rows,x,y)) return (settings_hit){.key = -1};
    int i = (y-g.rows.y)/g.height;
    if (menu->page == KL_SETTINGS_THEMES) {
        kl_core_ui_box row = {g.rows.x, g.rows.y + i*g.height, g.rows.w, g.height};
        return theme_hit(menu, row, reader->width, i, x, y);
    }
    if (menu->page == KL_SETTINGS_FONTS) {
        if (i == FONT_ROWS) return (settings_hit){.key = x < reader->width/2 ? FONT_PREV : FONT_NEXT};
        size_t index = menu->font_page*FONT_ROWS+(size_t)i;
        return (settings_hit){.key = index < menu->fonts.count ? FIRST_FONT+(int)index : -1};
    }
    setting s = menu_setting(menu,reader,display,i);
    kl_core_ui_box row = {g.rows.x, g.rows.y + i * g.height, g.rows.w, g.height};
    if (!s.display && has_slider(s) && s.max > s.min) {
        kl_core_ui_box slider = slider_area(row, reader->width);
        int pad = kl_core_ui_unit(reader->width, 29) / 2;
        if (slide || (x >= slider.x - pad && x < slider.x + slider.w + pad)) {
            int span = slider.w - 1, dx = x - slider.x;
            if (dx < 0) dx = 0;
            if (dx > span) dx = span;
            int level = s.min + (dx * (s.max - s.min) + span / 2) / span;
            return (settings_hit){.key = s.key, .direction = level - s.value, .slider = 1};
        }
    }
    if (slide) return (settings_hit){.key = -1};
    if (s.key == TEXT_FLOW) {
        if (contains(flow_control(row, reader->width, 0), x, y)) return (settings_hit){.key = INDENT};
        if (contains(flow_control(row, reader->width, 1), x, y)) return (settings_hit){.key = SKIP_BLANK_LINES};
        return (settings_hit){.key = -1};
    }
    if (s.key == ROTATION) {
        kl_core_ui_box group = direction_control(row, reader->width);
        for (int index = 0; index < 3; index++) {
            int rotation = index == 2 ? 3 : index;
            if (rotation != s.value && contains(segment(group, index), x, y))
                return (settings_hit){.key = ROTATION, .direction = rotation};
        }
        return (settings_hit){.key = -1};
    }
    if (s.key == WIFI && !menu->wifi_task && menu->wifi_misses > WIFI_FAST_RETRIES)
        return (settings_hit){.key = WIFI};
    if (s.key == FONT || (is_switch(s.key) && s.value >= 0)) return (settings_hit){.key = s.key};
    if (s.display) return (settings_hit){.key = -1};
    kl_core_ui_box less, value, more;
    control_boxes(row, reader->width, &less, &value, &more);
    if (s.value > s.min && contains(less,x,y)) return (settings_hit){.key = s.key, .direction = -1};
    if (s.value < s.max && contains(more,x,y)) return (settings_hit){.key = s.key, .direction = 1};
    return (settings_hit){.key = -1};
}

static unsigned step(unsigned value,int direction,unsigned min,unsigned max) {
    int next = (int)value + direction;
    return next < (int)min ? min : next > (int)max ? max : (unsigned)next;
}

static kl_settings_result type_action(kl_settings_menu *menu,kl_core_reader *reader,settings_hit action) {
    kl_core_reader_style style = reader->style;
    switch (action.key) {
    case FONT:
        kl_settings_open(menu,KL_SETTINGS_FONTS,style.font);
        return KL_SETTINGS_REDRAW;
    case SIZE:
        style.px = step(style.px,action.direction,KL_READER_MIN_SIZE,KL_READER_MAX_SIZE);
        break;
    case WEIGHT: style.weight = step(style.weight,action.direction,0,6); break;
    case INDENT: style.indent = !style.indent; break;
    case SKIP_BLANK_LINES: style.skip_blank_lines = !style.skip_blank_lines; break;
    case LINE_SPACE:
        style.line_spacing = step(style.line_spacing,action.direction,0,KL_CORE_READER_LINE_SPACING_MAX);
        break;
    case PARAGRAPH_SPACE:
        style.paragraph_spacing = step(style.paragraph_gap ? style.paragraph_spacing : 0,action.direction,0,
                                       KL_CORE_READER_PARAGRAPH_SPACING_MAX);
        style.paragraph_gap = style.paragraph_spacing != 0;
        break;
    case HORIZONTAL_MARGIN:
        style.margin = step(style.margin,action.direction,KL_CORE_READER_MARGIN_MIN,KL_CORE_READER_MARGIN_MAX);
        break;
    case TOP_MARGIN:
        style.top_margin = step(style.top_margin,action.direction,KL_CORE_READER_MARGIN_MIN,KL_CORE_READER_MARGIN_MAX);
        break;
    case BOTTOM_MARGIN:
        style.bottom_margin = step(style.bottom_margin,action.direction,KL_CORE_READER_MARGIN_MIN,KL_CORE_READER_MARGIN_MAX);
        break;
    default:
        if (action.key < FIRST_FONT) return KL_SETTINGS_NONE;
        if (!strcmp(style.font, menu->fonts.items[action.key-FIRST_FONT].path)) return KL_SETTINGS_NONE;
        snprintf(style.font,sizeof(style.font),"%s",menu->fonts.items[action.key-FIRST_FONT].path);
        break;
    }
    if (kl_core_reader_apply_style(reader,&style)) {
        menu->notice = "排版设置无法应用";
        return KL_SETTINGS_REDRAW;
    }
    printf("reader style size=%u weight=%u line=%u paragraph=%u indent=%d margin=%u,%u,%u skip_blank_lines=%d\n",
           style.px,style.weight,style.line_spacing,style.paragraph_spacing,style.indent,style.margin,
           style.top_margin,style.bottom_margin,style.skip_blank_lines);
    return KL_SETTINGS_LAYOUT;
}

static kl_settings_result device_action(kl_settings_menu *menu,kl_core_reader *reader,kl_core_eink *display,kl_core_input *input,
                                         settings_hit action) {
    int failed = 0;
    switch (action.key) {
    case ROTATION: {
        unsigned prior = display->landscape, next = (unsigned)action.direction;
        int rotated = kl_core_eink_buffered(display) ? -1 : kl_core_eink_landscape(display,next);
        if (rotated < 0 || kl_core_reader_resize(reader,(int)display->xres,(int)display->yres)) {
            if (rotated > 0 && kl_core_eink_landscape(display,prior) < 0) return KL_SETTINGS_FAILED;
            menu->notice = "屏幕方向切换失败";
            return KL_SETTINGS_REDRAW;
        }
        input->landscape = display->landscape;
        kl_core_input_discard(input);
        printf("reader direction=%u viewport=%ux%u\n",display->landscape,display->xres,display->yres);
        return KL_SETTINGS_ROTATED;
    }
    case REFRESH_PAGES: {
        unsigned pages = step(kl_core_reader_refresh_pages(&reader->style), action.direction, 1, KL_CORE_READER_REFRESH_MAX);
        if (kl_core_eink_clean_interval(display, pages)) return KL_SETTINGS_FAILED;
        reader->style.refresh_pages = pages;
        printf("reader refresh_pages=%u\n", pages);
        return KL_SETTINGS_READER_OPTIONS;
    }
    case PAGE_ANIMATION:
        if (!reader->style.page_animation && kl_core_eink_buffered(display)) {
            menu->notice = "无法开启翻页动画，请重试";
            return KL_SETTINGS_REDRAW;
        }
        reader->style.page_animation = !reader->style.page_animation;
        printf("reader page_animation=%d\n", reader->style.page_animation);
        return KL_SETTINGS_READER_OPTIONS;
    case LEFT_TAP_NEXT:
        if (toggle_left_tap(menu)) menu->notice = "设置保存失败，请检查可用空间";
        return KL_SETTINGS_REDRAW;
    case LIGHT:
        if (!menu->light.max) return KL_SETTINGS_NONE;
        failed = kl_core_frontlight_set(&menu->light,menu->light.level+action.direction);
        if (!failed) printf("reader light=%d/%d\n",menu->light.level,menu->light.max);
        break;
    case WARMTH:
        if (!menu->warmth.max) return KL_SETTINGS_NONE;
        failed = kl_core_warmth_set(&menu->warmth,menu->warmth.level+action.direction);
        if (!failed) printf("reader warmth=%d/%d\n",menu->warmth.level,menu->warmth.max);
        break;
    case WIFI:
        if (menu->wifi_task) return KL_SETTINGS_NONE;
        if (!menu->wifi_known) {
            menu->wifi_misses = 0;
            return KL_SETTINGS_WIFI_RETRY;
        }
        menu->wifi_task = kl_core_wifi_task_start(!menu->wifi.enabled);
        failed = !menu->wifi_task;
        break;
    case BLUETOOTH:
        if (menu->bluetooth < 0 || menu->bluetooth_task) return KL_SETTINGS_NONE;
        menu->bluetooth_task = start_bluetooth(!menu->bluetooth);
        failed = !menu->bluetooth_task;
        break;
    default: return KL_SETTINGS_NONE;
    }
    menu->notice = failed ? "设备设置未确认，请重试" : NULL;
    return KL_SETTINGS_REDRAW;
}

kl_settings_result kl_settings_touch(kl_settings_menu *menu,kl_core_reader *reader,kl_core_eink *display,
                                     kl_core_input *input,int x,int y,int up_x,int up_y,int tapped) {
    settings_hit action = hit(menu,reader,display,x,y,0);
    if (!tapped && !action.slider) return KL_SETTINGS_NONE;
    settings_hit up = hit(menu,reader,display,up_x,up_y,!tapped);
    if (action.key < 0 || action.key != up.key || action.slider != up.slider ||
        (!action.slider && action.direction != up.direction)) return KL_SETTINGS_NONE;
    if (up.slider && !up.direction) return KL_SETTINGS_NONE;
    action = up;
    menu->notice = NULL;
    if (action.key == CLOSE) {
        if (menu->page == KL_SETTINGS_THEMES && menu->confirm) {
            menu->confirm = 0;
            return KL_SETTINGS_REDRAW;
        }
        if (menu->page != KL_SETTINGS_FONTS && menu->page != KL_SETTINGS_THEMES) return KL_SETTINGS_BACK;
        menu->page = KL_SETTINGS_TYPE;
        return KL_SETTINGS_REDRAW;
    }
    if (action.key == THEMES) {
        open_themes(menu);
        return KL_SETTINGS_REDRAW;
    }
    if (menu->page == KL_SETTINGS_THEMES) return theme_action(menu, reader, action);
    if (action.key == FONT_PREV || action.key == FONT_NEXT) {
        if (action.key == FONT_PREV && menu->font_page) menu->font_page--;
        else if (action.key == FONT_NEXT && (menu->font_page+1)*FONT_ROWS < menu->fonts.count) menu->font_page++;
        else return KL_SETTINGS_NONE;
        return KL_SETTINGS_REDRAW;
    }
    return menu->page == KL_SETTINGS_DEVICE ? device_action(menu,reader,display,input,action) :
           type_action(menu,reader,action);
}
