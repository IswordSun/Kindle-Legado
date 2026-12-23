/* KL_DEVICE build, replace library.c with this file and rename reader.c's
   main. Seed preview_sources() from search_replay.py. Hold /late/search
   until "release-source", except for fast/legacy. For large and recover use
   search_resume_replay.py with [left,right] and [html,retry] respectively.
   In recover, release /retry/search on its second attempt. */
#define kl_core_eink_present present_search
#include "library.c"
#undef main
#undef NDEBUG
#include <assert.h>

int present_search(kl_core_eink *display, int intent, uint32_t footer) {
    (void)intent;
    (void)footer;
    return !kl_core_eink_draw_page(display);
}

static long long now_ms(void) {
    struct timespec t;
    assert(!clock_gettime(CLOCK_MONOTONIC, &t));
    return (long long)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static void wait_search(library *ui, int first) {
    long long until = now_ms() + 32000;
    while (ui->pending != IDLE && now_ms() < until) {
        if (receipt(ui) && first && ui->rows.count) return;
        poll(NULL, 0, 10);
    }
    assert(ui->pending == IDLE);
}

static void render_results(library *ui, kl_core_font *font, int w, int h, const char *path) {
    kl_core_eink display = {.xres=w, .yres=h, .line_length=w, .page_count=1,
                            .render_buffer=calloc(w, h)};
    geometry g = layout(&display);
    assert(g.top + ROWS_PER_PAGE * g.row <= g.back.y && g.retry.x > w/2);
    assert(display.render_buffer && !draw(ui, font, &display, g, 1));
    if (path) {
        FILE *f = fopen(path, "wb");
        assert(f);
        fprintf(f, "P5\n%d %d\n255\n", w, h);
        assert(fwrite(display.render_buffer, 1, (size_t)w*h, f) == (size_t)w*h);
        assert(!fclose(f));
    }
    free(display.render_buffer);
}

static void send_books(library *ui, int preview, int start, int n) {
    char reply[4096];
    size_t used = snprintf(reply, sizeof(reply),
        "{\"ok\":true,\"result\":{\"total\":2,\"successful\":2,\"preview\":%s,\"books\":[",
        preview ? "true" : "false");
    for (int i = 0; i < n; i++)
        used += snprintf(reply + used, sizeof(reply) - used,
            "%s{\"name\":\"灯塔\",\"bookUrl\":\"/book/%d\",\"source\":\"test\",\"sourceName\":\"回放\"}",
            i ? "," : "", start + i);
    used += snprintf(reply + used, sizeof(reply) - used, "]}}");
    assert(used < sizeof(reply));
    kl_worker frame = {.reply=reply, .length=used};
    assert(!receive_search(&frame, ui));
}

static void paging(void) {
    static library ui = {.view=RESULTS, .pending=FIND, .search_requested=1};
    send_books(&ui, 0, 1, 8);
    assert(ui.rows.count == 8 && !ui.search_end);
    ui.search_final = 0;
    ui.search_page_start = 8;
    ui.search_requested++;
    send_books(&ui, 1, 9, 8);
    assert(ui.page == 1 && ui.rows.count == 16);
    page(&ui, (geometry){0}, -1);
    send_books(&ui, 0, 9, 8);
    assert(!ui.page && ui.rows.count == 16 && !ui.search_end && ui.search_page == 2);
    ui.search_preview = ui.search_final = 0;
    ui.search_page_start = 16;
    ui.search_requested++;
    send_books(&ui, 1, 9, 8);
    send_books(&ui, 0, 9, 8);
    assert(ui.search_end && ui.rows.count == 16);
    free_list(&ui.rows);
}

int main(int argc, char **argv) {
    assert(argc == 7);
    paging();
    static library ui;
    static kl_shelf_cache cache;
    static kl_selection selection;
    static kl_downloads queue;
    ui.shelf_cache = &cache;
    ui.selection = &selection;
    ui.downloads = &queue;
    ui.program = argv[2];
    ui.state = argv[3];
    ui.view = SEARCH;
    ui.dav_field = -1;
    kl_core_font *font = kl_core_font_open(argv[1], 32);
    assert(font);
    kl_core_eink display = {.xres=atoi(argv[4]), .yres=atoi(argv[5])};
    geometry g = layout(&display);
    const char *mode = argv[6];
    assert(!kl_core_text_input_init(&ui.entry, "灯塔"));
    long long start = now_ms();
    search(&ui);
    if (!strcmp(mode, "cancel")) {
        assert(ui.pending == FIND && ui.worker.pid > 0);
        tap(&ui, &display, font, g, g.width/2, g.back.y + g.back.h/2);
        assert(ui.pending == IDLE && ui.view == SEARCH && !ui.worker.pid);
        assert(!receipt(&ui) && !ui.rows.count && !selection.id[0]);
        kl_core_font_close(font);
        puts("search-ui cancel passed");
        return 0;
    }
    int large = !strcmp(mode, "large"), recover = !strcmp(mode, "recover");
    wait_search(&ui, !(large || recover));
    printf("search-first=%lldms rows=%zu active=%d\n", now_ms()-start, ui.rows.count, ui.pending == FIND);
    if (large || recover) {
        assert(ui.pending == IDLE && ui.search_resume[0] && can_retry_batch(&ui));
        assert(ui.rows.count == (large ? 600 : 1) && ui.search_remaining == large);
        assert(can_search_more(&ui) == recover);
        render_results(&ui, font, g.width, g.height, "retry.pgm");
        tap(&ui, &display, font, g, g.retry.x+g.retry.w/2, g.retry.y+g.retry.h/2);
        assert(ui.pending == FIND && ui.search_requested == 1);
        wait_search(&ui, 0);
        assert(!ui.search_resume[0] && !can_retry_batch(&ui) && can_search_more(&ui));
        assert(ui.rows.count == (large ? 1200 : 2) && ui.search_page == 1);
        if (large) {
            assert(strcmp(ui.rows.items[0].source, ui.rows.items[600].source));
            for (int i = 0; i < 149; i++) page(&ui, g, 1);
            assert(ui.page == 149 && ui.pending == IDLE);
        }
        render_results(&ui, font, g.width, g.height, "complete.pgm");
        back(&ui);
        assert(!ui.search_resume[0] && ui.view == SEARCH);
    } else if (!strcmp(mode, "legacy") || !strcmp(mode, "fast")) {
        assert(ui.search_legacy == !strcmp(mode, "legacy"));
        assert(!ui.search_preview && ui.pending == IDLE && ui.rows.count == 3);
    } else {
        assert(ui.pending == FIND && ui.search_preview && ui.search_resume[0] && ui.rows.count == 2);
        assert(!strcmp(ui.rows.items[0].source_name, "HTML 回放"));
        assert(!strcmp(ui.rows.items[1].source_name, "JSON 回放"));
        render_results(&ui, font, g.width, g.height, "preview.pgm");
        if (!strcmp(mode, "detail")) {
            long long selected = now_ms();
            tap(&ui, &display, font, g, g.width/2, g.top + g.row + g.row/2);
            assert(ui.view == DETAIL && ui.pending == GET_DETAIL);
            wait_search(&ui, 0);
            assert(strstr(ui.book_toc, "/json/toc"));
            printf("detail-ready=%lldms\n", now_ms()-selected);
            back(&ui);
        } else if (!strcmp(mode, "stop")) {
            tap(&ui, &display, font, g, g.width/2, g.back.y + g.back.h/2);
        } else if (!strcmp(mode, "sleep")) {
            suspend_search(&ui);
        } else if (!strcmp(mode, "broken")) {
            assert(ui.worker.pid > 0 && !kill(ui.worker.pid, SIGKILL));
            wait_search(&ui, 0);
        } else assert(!strcmp(mode, "finish"));
        if (strcmp(mode, "finish")) {
            assert(ui.view == RESULTS && ui.pending == IDLE && !ui.worker.pid);
            assert(ui.rows.count == 2 && can_search_more(&ui) && ui.search_retry == 1);
            render_results(&ui, font, g.width, g.height, "stopped.pgm");
        }
        puts("release-source");
        fflush(stdout);
        if (!strcmp(mode, "finish")) {
            wait_search(&ui, 0);
            assert(ui.rows.count == 3 && !strcmp(ui.rows.items[2].source_name, "A 稍后返回"));
            assert(strstr(ui.notice, "限流") && strstr(ui.notice, "登录"));
            const int sizes[][2] = {{600,800},{758,1024},{1072,1448},{1236,1648},{1264,1680},
                                    {1272,1696},{1404,1872},{1860,2480},{1986,2648}};
            for (size_t i = 0; i < sizeof(sizes)/sizeof(*sizes); i++)
                for (int j = 0; j < 2; j++)
                    render_results(&ui, font, sizes[i][j], sizes[i][1-j], NULL);
            render_results(&ui, font, g.width, g.height, "final.pgm");
        } else if (!strcmp(mode, "detail")) {
            back(&ui);
            assert(ui.view == SEARCH && ui.pending == IDLE && !ui.rows.count);
        } else {
            tap(&ui, &display, font, g, g.next.x+g.next.w/2, g.next.y+g.next.h/2);
            assert(ui.pending == FIND && ui.search_requested == 1);
            wait_search(&ui, 0);
            assert(ui.rows.count == 3 && ui.search_page == 1 && !ui.search_end);
            assert(ui.search_resume[0] && can_retry_batch(&ui));
            assert(strstr(ui.notice, "限流") && strstr(ui.notice, "登录"));
        }
        if (ui.rows.count) assert(!strcmp(ui.rows.items[0].source_name, "HTML 回放"));
    }
    assert(!selection.id[0] && !ui.worker.pid);
    free_list(&ui.rows);
    kl_core_font_close(font);
    printf("search-ui %s passed\n", mode);
    return 0;
}
