// Exercise the theme UI without linking Kindle hardware controls on the host.
#include "reader_settings.c"
#include <assert.h>

// Opening the font picker must never query device controls.
int kl_core_frontlight_read(kl_core_frontlight *light) { (void)light; abort(); }
int kl_core_warmth_read(kl_core_warmth *warmth) { (void)warmth; abort(); }
int kl_core_bluetooth_read(int *enabled) { (void)enabled; abort(); }

static void test_font_picker(kl_core_reader *reader, kl_core_eink *screen, const char *font) {
    kl_settings_menu menu = {0};
    size_t anchor = reader->anchor;
    // Two paths to the same fixture exercise consecutive taps on page two.
    menu.fonts.count = FONT_ROWS + 2;
    kl_core_font_choice *choices = &menu.fonts.items[FONT_ROWS];
    snprintf(choices[0].path, sizeof(choices[0].path), "%s", font);
    snprintf(choices[1].path, sizeof(choices[1].path), "%s%s", *font == '/' ? "/" : "./", font);
    kl_settings_open(&menu, KL_SETTINGS_FONTS, font);
    assert(menu.font_page == 1);
    settings_layout g = arrange(&menu, reader);
    for (int i = 1; i >= 0; --i) {
        settings_hit pick = hit(&menu, reader, screen, g.rows.x + g.rows.w/2,
                                g.rows.y + i*g.height + g.height/2, 0);
        assert(pick.key == FIRST_FONT + FONT_ROWS + i);
        assert(type_action(&menu, reader, pick) == KL_SETTINGS_LAYOUT);
        assert(!strcmp(reader->style.font, choices[i].path) && reader->anchor == anchor);
        assert(menu.page == KL_SETTINGS_FONTS && menu.font_page == 1);
        assert(arrange(&menu, reader).panel.y == g.panel.y);
        assert(type_action(&menu, reader, pick) == KL_SETTINGS_NONE);
    }
}

static void test_left_tap(kl_core_reader *reader, kl_core_eink *screen, const char *path) {
    kl_settings_menu m = {.page = KL_SETTINGS_DEVICE, .style_path = path};
    unsigned w = reader->width, left = w / 3, right = 2 * w / 3;
    kl_settings_load_taps(&m);
    assert(!m.left_tap_next && kl_reader_tap_direction(w, 0, left-1, m.left_tap_next, 0) == -1);
    for (int i = 0; i < 4; ++i) {
        m.warmth.max = i & 1;
        m.bluetooth_known = i >> 1;
        settings_layout g = arrange(&m, reader);
        assert(g.height > 0 && g.panel.y >= 0 && !kl_settings_draw(&m, reader, screen));
        assert(menu_setting(&m, reader, screen, 2).key == PAGE_ANIMATION);
        assert(menu_setting(&m, reader, screen, 4).key == LIGHT);
        assert(menu_setting(&m, reader, screen, 5 + m.warmth.max).key == WIFI);
        assert(menu_setting(&m, reader, screen, (int)row_count(&m)-1).key == (m.bluetooth_known ? BLUETOOTH : WIFI));
        int y = g.rows.y + 3*g.height + g.height/2;
        assert(hit(&m, reader, screen, g.rows.x+1, y, 0).key == LEFT_TAP_NEXT);
        assert(hit(&m, reader, screen, g.rows.x+g.rows.w-1, y, 0).key == LEFT_TAP_NEXT);
    }
    assert(!toggle_left_tap(&m) && m.left_tap_next);
    m = (kl_settings_menu){.page = KL_SETTINGS_DEVICE, .style_path = path};
    kl_settings_load_taps(&m);
    assert(m.left_tap_next && menu_setting(&m, reader, screen, 3).value == 1);
    assert(kl_reader_tap_direction(w, left-1, left-1, m.left_tap_next, 0) == 1);
    for (int enabled = 0; enabled < 2; ++enabled) {
        assert(kl_reader_tap_direction(w, left-1, left, enabled, 0) == 0);
        assert(kl_reader_tap_direction(w, left, right-1, enabled, 0) == 0);
        assert(kl_reader_tap_direction(w, right, right-1, enabled, 0) == 0);
        assert(kl_reader_tap_direction(w, right, w-1, enabled, 0) == 1);
        assert(kl_reader_tap_direction(w, 1, 1, enabled, 1) == -1);
        assert(kl_reader_tap_direction(w, right, right, enabled, 1) == 1);
    }
    assert(!toggle_left_tap(&m) && !m.left_tap_next);
    kl_settings_load_taps(&m);
    assert(!m.left_tap_next);
    m.style_path = NULL;
    assert(toggle_left_tap(&m) && !m.left_tap_next);
}

static void test_wifi_resume(kl_core_reader *reader, kl_core_eink *screen) {
    kl_settings_menu m = {.page = KL_SETTINGS_DEVICE};
    const unsigned delays[] = {1000, 2000, 4000, 8000};
    const int row = 5;  // No warmth control on this device.
    assert(kl_settings_wifi_sample(&m, KL_CORE_WIFI_OFF));
    for (unsigned i = 0; i < sizeof(delays)/sizeof(delays[0]); ++i) {
        assert(kl_settings_wifi_sample(&m, -1) == (i == 0));
        assert(kl_settings_wifi_retry_ms(&m) == delays[i]);
        setting s = menu_setting(&m, reader, screen, row);
        assert(s.key == WIFI && s.value < 0 && !strcmp(s.display, "读取中…"));
    }
    assert(kl_settings_wifi_sample(&m, -1));
    assert(!kl_settings_wifi_sample(&m, -1) && !kl_settings_wifi_retry_ms(&m));
    setting s = menu_setting(&m, reader, screen, row);
    assert(s.value < 0 && !strcmp(s.display, "点按重试"));
    settings_layout g = arrange(&m, reader);
    assert(hit(&m, reader, screen, g.rows.x + g.rows.w/2,
               g.rows.y + row*g.height + g.height/2, 0).key == WIFI);
    assert(kl_settings_wifi_sample(&m, KL_CORE_WIFI_OFF));
    assert(m.wifi_known && !m.wifi.enabled && !m.wifi_misses);
    // Ignore a late read while a switch is in flight.
    m.wifi_task = (kl_core_wifi_task *)(void *)&m;
    assert(!kl_settings_wifi_sample(&m, KL_CORE_WIFI_CONNECTED) && !m.wifi.enabled);
    m.wifi_task = NULL;
    assert(kl_settings_wifi_sample(&m, -1));
    assert(!kl_settings_wifi_sample(&m, -1));
    assert(kl_settings_wifi_sample(&m, KL_CORE_WIFI_UNKNOWN));
    assert(m.wifi_known && m.wifi.enabled && !kl_settings_wifi_retry_ms(&m));
    assert(!kl_settings_wifi_sample(&m, KL_CORE_WIFI_CONNECTED));
    assert(m.wifi.status == KL_CORE_WIFI_CONNECTED);
}

static kl_settings_result choose(kl_settings_menu *menu, kl_core_reader *reader, int index, int column) {
    settings_layout g = arrange(menu, reader);
    kl_core_ui_box row = {g.rows.x, g.rows.y + g.height * index, g.rows.w, g.height};
    kl_core_ui_box box = theme_box(row, reader->width, column);
    assert(box.h > 0 && box.x >= row.x && box.x+box.w <= row.x+row.w && box.y+box.h <= row.y+row.h);
    settings_hit action = hit(menu, reader, NULL, box.x + box.w/2, box.y + box.h/2, 0);
    assert(action.key >= 0 && action.direction == index);
    return theme_action(menu, reader, action);
}

void test_themes(const char *font, const char *path, int w, int h, unsigned ppi) {
    char text[16384] = "";
    for (int i = 0; i < 160; ++i) strcat(text, "夜色中的海岸，远处的船灯。\n");
    kl_core_reader r = {0};
    kl_core_reader_style style;
    kl_core_reader_style_default(&style, font, 48);
    style.ppi = ppi;
    style.bottom_margin = 42;
    style.top_margin = 62;
    assert(!kl_core_reader_open_style(&r, text, strlen(text), &style, w, h));
    assert(kl_core_reader_turn(&r, 1) == 1);
    size_t anchor = r.anchor;
    kl_settings_menu m = {.style_path = path};
    kl_core_eink screen = {.line_length = w, .page_count = 1, .render_buffer = calloc(w, h)};
    assert(screen.render_buffer);
    test_left_tap(&r, &screen, path);
    test_wifi_resume(&r, &screen);
    test_font_picker(&r, &screen, font);
    settings_layout g = arrange(&m, &r);
    assert(hit(&m, &r, &screen, g.themes.x+1, g.themes.y+1, 0).key == THEMES);
    open_themes(&m);
    assert(!m.saved[0] && !kl_settings_draw(&m, &r, &screen));
    int slot = BUILTINS;
    assert(choose(&m, &r, slot, 1) == KL_SETTINGS_REDRAW && m.saved[0]);
    m = (kl_settings_menu){.style_path = path};
    open_themes(&m);
    assert(active_theme(&m, &r.style) == slot);
    r.style.refresh_pages = 9;
    r.style.page_animation = 1;
    for (int i = 0; i < BUILTINS; i++) {
        assert(choose(&m, &r, i, 0) == KL_SETTINGS_LAYOUT && r.anchor == anchor);
        assert(active_theme(&m, &r.style) == i && r.style.ppi == ppi && !strcmp(r.style.font, font));
        assert(!kl_settings_draw(&m, &r, &screen));
    }
    assert(choose(&m, &r, slot, 2) == KL_SETTINGS_LAYOUT && same_type(&style, &r.style));
    assert(r.style.refresh_pages == 9 && r.style.page_animation && r.style.ppi == ppi && r.anchor == anchor);
    assert(choose(&m, &r, 0, 0) == KL_SETTINGS_LAYOUT);
    assert(choose(&m, &r, slot, 1) == KL_SETTINGS_REDRAW && m.confirm);
    assert(choose(&m, &r, slot, 0) == KL_SETTINGS_REDRAW && active_theme(&m, &r.style) == slot);
    assert(choose(&m, &r, 0, 0) == KL_SETTINGS_REDRAW && active_theme(&m, &r.style) == 0);
    assert(choose(&m, &r, slot, 0) == KL_SETTINGS_REDRAW && m.confirm);
    assert(!kl_settings_draw(&m, &r, &screen));
    assert(choose(&m, &r, slot, 1) == KL_SETTINGS_REDRAW && !m.confirm && m.saved[0]);
    assert(choose(&m, &r, slot, 0) == KL_SETTINGS_REDRAW && m.confirm);
    assert(choose(&m, &r, slot, 0) == KL_SETTINGS_REDRAW && !m.saved[0]);
    assert(r.anchor == anchor && active_theme(&m, &r.style) == 0);
    free(screen.render_buffer);
    kl_core_reader_close(&r);
}
