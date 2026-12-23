/* Build with the Linux device headers and --gc-sections. Include the
   native view to exercise its real layout, choices and touch rectangles. */
#include "library.c"
#undef NDEBUG
#include <assert.h>

static void check_conflict_panel(geometry g, library *ui) {
    static item book;
    ui->sync_book = &book;
    for (size_t total = 1; total <= SYNC_CHOICES; ++total) {
        ui->sync_count = total;
        for (size_t offset = 0; offset < total; offset += SYNC_PER_PAGE) {
            ui->sync_page = offset / SYNC_PER_PAGE;
            sync_panel panel = arrange_sync(g, ui);
            assert(panel.box.x >= 0 && panel.box.y >= 0);
            assert(panel.box.x + panel.box.w <= g.width && panel.box.y + panel.box.h <= g.height);
            assert(panel.prev.x + panel.prev.w <= panel.close.x);
            assert(panel.close.x + panel.close.w <= panel.next.x);
            assert(panel.close.y + panel.close.h <= panel.box.y + panel.box.h);
            int bottom = panel.title.y + panel.title.h;
            for (size_t i = 0; i < SYNC_PER_PAGE && offset + i < total; ++i) {
                kl_core_ui_box row = panel.rows[i];
                assert(bottom <= row.y && row.y + row.h < panel.close.y);
                assert(row.w >= kl_core_ui_unit(g.width, 700) && row.h >= kl_core_ui_unit(g.width, 154));
                assert(hit(row, g.width / 2, row.y + row.h / 2));
                bottom = row.y + row.h;
            }
        }
    }
    ui->sync_book = NULL;
    ui->sync_count = ui->sync_page = 0;
}

static void check_screen(int w, int h) {
    geometry g = layout(&(kl_core_eink){.xres = w, .yres = h});
    static library ui;
    static kl_shelf_cache cache;
    static item book;
    ui.shelf_cache = &cache;
    ui.detail_book = &book;
    book.source = "sample";
    check_conflict_panel(g, &ui);
    for (int complete = 0; complete <= 1; ++complete) {
        ui.detail_complete = complete;
        ui.art.count = 2;
        shelf_detail_geometry view = detail_panel(g, 1, &ui);
        assert(view.cover.y >= g.header && view.cover.x + view.cover.w < view.name.x);
        assert(view.read.h >= kl_core_ui_unit(w, 64));
        assert(view.read.y + view.read.h <= view.section.y || view.read.x + view.read.w < view.section.x);
        assert(view.download.y + view.download.h <= view.art.y);
        assert(view.art_action.x == view.download_action.x && view.art_action.w == view.download_action.w);
        assert(view.art_action.h >= kl_core_ui_unit(w, 64));
        assert(view.art_action.x + view.art_action.w <= w);
        assert(view.art.y + view.art.h <= view.intro.y);
        assert(complete == !view.offline.h);
        if (!complete) {
            assert(view.art.y + view.art.h <= view.offline.y);
            assert(view.offline.y + view.offline.h <= view.intro.y);
        }
        assert(view.body.h >= kl_core_ui_unit(w, 54) && view.body.y + view.body.h <= g.previous.y);
        detail_tabs tabs = arrange_detail_tabs(view.intro, w);
        assert(tabs.resume.x + tabs.resume.w < tabs.intro.x);
        assert(tabs.intro.x + tabs.intro.w < tabs.action.x);
        assert(tabs.action.w >= 6 * (int)kl_core_ui_text_size(w, 30));
        assert(tabs.action.x + tabs.action.w <= w && tabs.action.y + tabs.action.h <= view.body.y);
        assert(tabs.action.h >= kl_core_ui_unit(w, 48));
        int x = view.art_action.x + view.art_action.w / 2, y = view.art_action.y + view.art_action.h / 2;
        assert(hit(view.art_action, x, y) && !hit(view.download_action, x, y) && !hit(view.read, x, y));
        ui.pending = REPAIR_ART;
        shelf_detail_geometry running = detail_panel(g, 1, &ui);
        assert(hit(running.art_action, x, y) && !running.download_action.w && !running.offline.h);
        ui.pending = IDLE;
        assert(!detail_panel(g, 0, &ui).art.w && !detail_panel(g, 0, &ui).offline.h);
        ui.art.count = 0;
        assert(!detail_panel(g, 1, &ui).art.w);
        ui.art.partial = 1;
        assert(hit(detail_panel(g, 1, &ui).art_action, x, y));
        ui.art.partial = 0;
        ui.art.notice = "已补齐";
        assert(!detail_panel(g, 1, &ui).art_action.w);
        ui.art.notice = NULL;
    }
    ui.group_count = 1;
    strcpy(ui.groups[0].id, "group");
    strcpy(cache.group_filter, "group");
    book.group_mask = 1;
    detail_management menu = arrange_detail_management(g, &ui);
    int bottom = menu.name.y + menu.name.h;
    for (int i = 0; i < DETAIL_COUNT; ++i) {
        kl_core_ui_box row = menu.rows[i];
        if (!row.h) continue;
        assert(row.y >= bottom && row.h >= kl_core_ui_unit(w, 64));
        bottom = row.y + row.h;
    }
    assert(bottom <= h && menu.rows[DETAIL_BATCH].h && menu.rows[DETAIL_EXPORT].h && menu.rows[DETAIL_UNGROUP].h);
    cache.group_filter[0] = 0;
    ui.group_count = book.group_mask = 0;
    book.remote_file = 1;
    menu = arrange_detail_management(g, &ui);
    assert(menu.rows[DETAIL_COVER].w && !menu.rows[DETAIL_CLEAR].w && !menu.rows[DETAIL_BATCH].w);
    assert(!menu.rows[DETAIL_REMOVE].w && !menu.rows[DETAIL_UNGROUP].w);
    book.cloud_only = 1;
    assert(arrange_detail_management(g, &ui).rows[DETAIL_REMOVE].w);
    book.cloud_only = 0;
    book.remote_file = 0;
    book.source = KL_LOCAL_SOURCE;
    ui.manual_original_upload = 1;
    menu = arrange_detail_management(g, &ui);
    assert(menu.rows[DETAIL_UPLOAD].w && menu.rows[DETAIL_CLEAR].w && !menu.rows[DETAIL_SOURCE].w);
    ui.manual_original_upload = 0;
    book.source = "sample";
    ui.detail_complete = 0;
    shelf_detail_geometry p = detail_panel(g, 1, &ui);
    for (size_t remaining = 1; remaining <= 140; ++remaining) {
        for (size_t cached = 0; cached <= remaining; ++cached) {
            ui.detail_first = 15000;
            ui.detail_total = ui.detail_first + remaining - 1;
            ui.detail_continuous = cached;
            offline_choices c = arrange_offline(&ui, g, p.offline, NULL);
            assert(c.count <= 3 && c.label.w >= (int)kl_core_ui_text_size(w, 30) * 9);
            assert((c.count == 0) == (cached >= 100 || remaining == cached));
            if (c.count) {
                assert(c.counts[c.count - 1] == (remaining < 100 ? remaining : 100));
                assert(c.to_end == (remaining <= 100));
            }
            for (size_t j = 0; j < c.count; ++j) {
                kl_core_ui_box b = c.buttons[j];
                assert(c.counts[j] > cached && c.counts[j] <= remaining);
                assert(!j || c.counts[j] > c.counts[j - 1]);
                assert(b.x >= c.label.x + c.label.w && b.x + b.w <= p.offline.x + p.offline.w && b.h >= 25);
                assert(!j || c.buttons[j - 1].x + c.buttons[j - 1].w < b.x);
                assert(hit(b, b.x + b.w / 2, b.y + b.h / 2));
            }
        }
    }
    ui.detail_first = 0;
    assert(!arrange_offline(&ui, g, p.offline, NULL).count);
    ui.detail_total = ui.detail_continuous = 0;
    assert(arrange_offline(&ui, g, p.offline, NULL).count == 3);
    kl_download_task busy = {.state = KL_DOWNLOAD_ACTIVE};
    assert(!arrange_offline(&ui, g, p.offline, &busy).count);
    printf("%d x %d passed, body height %d\n", w, h, p.body.h);
}

int main(void) {
    const int sizes[][2] = {
        {600, 800}, {758, 1024}, {1072, 1448}, {1264, 1680},
        {1236, 1648}, {1272, 1696}, {1404, 1872}, {1986, 2648}, {1860, 2480}
    };
    for (size_t n = 0; n < sizeof(sizes) / sizeof(sizes[0]); ++n) {
        check_screen(sizes[n][0], sizes[n][1]);
        check_screen(sizes[n][1], sizes[n][0]);
    }
    return 0;
}
