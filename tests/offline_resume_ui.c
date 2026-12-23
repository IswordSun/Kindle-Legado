/* Build in place of native/reader.c for KL_DEVICE. See offline_resume_replay.py. */
#define main offline_reader_main
#define kl_power_wait scripted_input
#define kl_core_eink_present present_buffer
#define kl_core_eink_present_area present_buffer_area
#include "reader.c"
#undef main
#undef NDEBUG
#include <assert.h>
#include <poll.h>

/* Feed taps and hardware keys through the native event loop. Only the input
   queue and framebuffer presentation are simulated. */
static reading *active;
static kl_core_event input_events[16];
static size_t event_at, event_count;
static int reconnect_before_tap;

int present_buffer(kl_core_eink *display, int intent, uint32_t footer) {
    (void)intent;
    (void)footer;
    return !kl_core_eink_draw_page(display);
}

int present_buffer_area(kl_core_eink *display, int intent, uint32_t top, uint32_t footer) {
    (void)top;
    return present_buffer(display, intent, footer);
}

int scripted_input(const kl_power *power, kl_core_input *input, kl_core_event *event,
                   int timeout, int dragging, int worker_fd) {
    (void)power;
    (void)input;
    (void)timeout;
    (void)dragging;
    (void)worker_fd;
    if (active->cached.worker.pid || (active->worker.pid && active->job == READ_CHAPTER)) {
        nanosleep(&(struct timespec){.tv_nsec = 10000000}, NULL);
        return 0;
    }
    if (reconnect_before_tap) {
        assert(opening_failed(active) && event_at == 0);
        puts("retry-ready");
        fflush(stdout);
        assert(getchar() == '1');
        reconnect_before_tap = 0;
    }
    assert(event_at < event_count);
    *event = input_events[event_at++];
    return 1;
}

static void tap(kl_core_ui_box box) {
    assert(box.w && box.h && event_count + 2 <= sizeof(input_events) / sizeof(input_events[0]));
    kl_core_event event = {.type = KL_CORE_EV_TOUCH_DOWN, .x = box.x + box.w / 2, .y = box.y + box.h / 2};
    input_events[event_count++] = event;
    event.type = KL_CORE_EV_TOUCH_UP;
    input_events[event_count++] = event;
}

static void run_events(reading *app) {
    active = app;
    kl_core_eink display = {.xres = app->reader.width, .yres = app->reader.height,
                            .line_length = app->reader.width, .page_count = 1,
                            .render_buffer = calloc(app->reader.width, app->reader.height)};
    app->next_status_check = UINT64_MAX;
    kl_settings_menu settings = {0};
    app->settings = &settings;
    assert(display.render_buffer && !read_pages_loop(app, &display, &(kl_core_input){0}, -1, 1, &(kl_power){0}));
    assert(event_at == event_count);
    event_at = event_count = 0;
    app->settings = NULL;
    free(display.render_buffer);
}

static void interact(reading *app, failure_action action) {
    failure_layout l = arrange_failure(app);
    if (action == OPEN_PICK) {
        tap(l.directory);
        toc_layout toc = arrange_toc(app);
        tap(toc.offline);
        toc.rows.h = toc.row_height;
        tap(toc.rows);
    } else if (action == OPEN_RETRY) tap(l.retry);
    else tap(l.leave);
    if (action != OPEN_LEAVE)
        input_events[event_count++] = (kl_core_event){.type = KL_CORE_EV_KEY, .code = KEY_BACK, .value = 1};
    run_events(app);
}

static void settle(reading *app, int failed) {
    while (app->worker.pid) {
        int result = finish_request(app);
        assert(result >= 0 || failed);
        if (app->worker.pid) nanosleep(&(struct timespec){.tv_nsec = 10000000}, NULL);
    }
    assert(app->request_failed == failed);
    if (!failed) assert(app->current < app->book->count && app->content);
}

static void check_rows(reading *app, size_t page, size_t rows) {
    while (cached_directory_needs_more(app, page, rows)) {
        poll_cached_directory(app, page, rows);
        if (app->cached.worker.pid) nanosleep(&(struct timespec){.tv_nsec = 10000000}, NULL);
    }
    assert(!app->cached.failed && !app->cached.worker.pid);
}

static void render_cached(reading *app, const char *file, size_t page) {
    toc_layout toc = arrange_toc(app);
    assert(toc.offline.w && toc.offline.y + toc.offline.h < toc.rows.y);
    if (toc.updates.w) {
        assert(toc.refresh.x + toc.refresh.w < toc.updates.x);
        assert(toc.updates.x + toc.updates.w < toc.offline.x);
    }
    int w = app->reader.width, h = app->reader.height;
    assert(toc.offline.x + toc.offline.w <= w && toc.row_count);
    assert(toc.rows.y + toc.rows.h <= toc.notice.y && toc.next.y + toc.next.h < h);
    painter p = {calloc(w, h), w, h, w, app->reader.chrome};
    unsigned size = kl_core_font_current_size(p.font);
    assert(!kl_core_font_size(p.font, kl_core_ui_text_size(toc.scale, 30)));
    assert(kl_reader_text_width(p.font, "取消筛选") < toc.offline.w);
    assert(p.c && !draw_toc(&p, app, page, &toc));
    assert(!kl_core_font_size(p.font, size));
    if (!file) {
        free(p.c);
        return;
    }
    FILE *out = fopen(file, "wb");
    assert(out);
    fprintf(out, "P5\n%d %d\n255\n", w, h);
    assert(fwrite(p.c, 1, (size_t)w * h, out) == (size_t)w * h);
    assert(!fclose(out));
    free(p.c);
}

/* Exercise a sparse catalogue on the actual reader-to-worker path. Timings
   include drawing the native buffer, not presentation on an e-ink panel. */
static void long_directory(reading *app) {
    settle(app, 0);
    assert(app->book->count == 10000 && app->current == 9997);
    size_t rows = arrange_toc(app).row_count;
    uint64_t stamp = position_stamp(app->position);
    assert(stamp && !toggle_cached(app, 0, rows));
    poll_cached_directory(app, 0, rows);
    assert(app->cached.worker.pid);
    uint64_t cancel = animation_clock();
    assert(!toggle_cached(app, 0, rows));
    assert(!app->cached.worker.pid && !app->cached.active);
    cancel = animation_clock() - cancel;
    uint64_t start = animation_clock();
    assert(!toggle_cached(app, 0, rows));
    render_cached(app, NULL, 0);
    uint64_t shell = animation_clock() - start, first = 0;
    size_t started = 0;
    while (cached_directory_needs_more(app, 0, rows)) {
        pid_t pid = app->cached.worker.pid;
        if (poll_cached_directory(app, 0, rows)) {
            render_cached(app, NULL, 0);
            if (!first && app->cached.count) first = animation_clock() - start;
        }
        assert(!app->cached.failed);
        if (app->cached.worker.pid) {
            started += pid != app->cached.worker.pid;
            if (app->cached.worker.output >= 0) {
                struct pollfd fd = {.fd = app->cached.worker.output, .events = POLLIN};
                poll(&fd, 1, 100);
            } else nanosleep(&(struct timespec){.tv_nsec = 1000000}, NULL);
        }
    }
    assert(first && app->cached.checked == 10000 && app->cached.count == 3);
    for (size_t i = 0; i < 3; ++i) assert(directory_entry(app, i) == 9997 + i);
    printf("long-directory starts=%zu shell_ms=%llu first_ms=%llu complete_ms=%llu cancel_ms=%llu\n",
           started, (unsigned long long)shell, (unsigned long long)first,
           (unsigned long long)(animation_clock() - start), (unsigned long long)cancel);
    assert(stamp == position_stamp(app->position));
    close_cached_directory(&app->cached);
}

static void directory(reading *app, int volumes) {
    settle(app, 0);
    kl_book *book = app->book;
    toc_layout layout = arrange_toc(app);
    size_t rows = layout.row_count;
    assert(!app->cached.active && !app->cached.worker.pid && app->current == 0);
    assert(!save_position(app));
    uint64_t stamp = position_stamp(app->position);
    assert(stamp);
    size_t last = toc_pages(app, rows) - 1;
    assert(!toggle_cached(app, last, rows));
    assert(!poll_cached_directory(app, 0, rows) && app->cached.worker.pid);
    suspend_layout_workers(app);
    assert(app->cached.active && !app->cached.worker.pid && !app->cached.checked);
    poll_cached_directory(app, 0, rows);
    assert(app->cached.worker.pid && toggle_cached(app, 0, rows) == last);
    assert(!app->cached.active && !app->cached.worker.pid);
    assert(!toggle_cached(app, last, rows));
    check_rows(app, 0, rows);
    if (volumes) {
        assert(book->navigation_count == 15 && book->new_count == 5);
        assert(kl_toc_focus(book, 1) == 1 && book->navigation[10].collapsed);
        size_t indices[] = {0, 2, 8, 10};
        assert(directory_count(app) == 4 && directory_entry(app, 4) == SIZE_MAX);
        for (size_t i = 0; i < 4; ++i)
            assert(directory_chapter(book, directory_entry(app, i)) == indices[i]);
        render_cached(app, "volumes.pgm", 0);
        int w = app->reader.width, h = app->reader.height;
        app->reader.width = 800;
        app->reader.height = 600;
        render_cached(app, NULL, 0);
        app->reader.width = 1986;
        app->reader.height = 2648;
        render_cached(app, NULL, 0);
        app->reader.width = w;
        app->reader.height = h;
        assert(toggle_updates(app, rows) == 0 && app->only_new && !app->cached.active);
        assert(directory_count(app) == 5 && book->navigation[10].collapsed);
        assert(!toggle_updates(app, rows));
        assert(stamp == position_stamp(app->position));
        /* Read a new chapter inside a closed volume via the real controls. */
        int y = (kl_reader_menu_top(&app->reader) + h) / 2;
        assert(kl_reader_menu_hit(&app->reader, w / 6, y, 1, KL_OFFLINE_NONE) == KL_MENU_DIRECTORY);
        tap((kl_core_ui_box){w / 2, h / 2, 1, 1});
        tap((kl_core_ui_box){w / 6, y, 1, 1});
        tap(layout.offline);
        layout.rows.y += 2 * layout.row_height;
        layout.rows.h = layout.row_height;
        tap(layout.rows);
        input_events[event_count++] = (kl_core_event){.type = KL_CORE_EV_KEY, .code = KEY_BACK, .value = 1};
        run_events(app);
        assert(app->current == 8 && app->read_mode == KL_CONTENT_OFFLINE_OPEN && book->new_count == 4);
        assert(!app->cached.active && !app->worker.pid);
    } else {
        assert(book->count == 241 && rows + 1 < 24);
        assert(app->cached.checked == rows + 1 && app->cached.count == rows + 1);
        assert(!poll_cached_directory(app, 0, rows) && !app->cached.worker.pid);
        render_cached(app, "first.pgm", 0);
        check_rows(app, 26 / rows, rows);
        assert(app->cached.checked == 241 && app->cached.count == 27);
        assert(directory_entry(app, 24) == 100 && directory_entry(app, 25) == 211);
        assert(directory_entry(app, 26) == 240 && directory_entry(app, 27) == SIZE_MAX);
        render_cached(app, "last.pgm", 26 / rows);
        assert(stamp == position_stamp(app->position));
        assert(toggle_cached(app, 0, rows) == last);

        /* Limit this view to the uncached chapters in the middle. */
        kl_book empty = *book;
        empty.chapters += 24;
        empty.count = empty.linear_count = 76;
        app->book = &empty;
        assert(!toggle_cached(app, 0, rows));
        check_rows(app, 0, rows);
        assert(!directory_count(app) && toc_pages(app, rows) == 1);
        assert(directory_entry(app, 0) == SIZE_MAX);
        render_cached(app, "empty.pgm", 0);
        close_cached_directory(&app->cached);

        /* The byte limit, not the URL-count limit, splits this request.
           The final chapter must still be included after cancellation. */
        char url[KL_URL_CAP] = "https://example.invalid/";
        memset(url + strlen(url), 'x', sizeof(url) - strlen(url) - 1);
        kl_chapter links[76] = {0};
        for (int i = 0; i < 75; ++i) links[i].url = url;
        links[75] = book->chapters[0];
        empty.chapters = links;
        assert(!toggle_cached(app, 0, rows));
        poll_cached_directory(app, 0, rows);
        assert(app->cached.pending && app->cached.pending < empty.count);
        suspend_layout_workers(app);
        check_rows(app, 0, rows);
        assert(app->cached.checked == 76 && directory_count(app) == 1 && directory_entry(app, 0) == 75);
        close_cached_directory(&app->cached);
        char partial[] = "{\"ok\":true,\"result\":{\"ready\":\"01\"}}";
        kl_worker reply = {.reply = partial, .length = sizeof(partial) - 1};
        assert(kl_book_take_checked(&empty, &reply, 0, 3, 0) < 0);
        assert(kl_book_take_cached_page(&empty, &reply, 0, 1) < 0);
        assert(kl_book_take_cached_page(&empty, &reply, 0, 3) == 2);
        strcpy(empty.source, KL_LOCAL_SOURCE);
        assert(!arrange_toc(app).offline.w);
        app->book = book;

        /* A cache miss after selection must preserve the current text. */
        assert(!request_chapter_as(app, 24, 0, KL_CONTENT_OFFLINE_OPEN));
        settle(app, 1);
        assert(app->current == 0 && app->content && app->reader.status_message);
        assert(strstr(app->reader.status_message, "缓存已失效"));
        assert(stamp == position_stamp(app->position));
        stay_in_chapter(app);

        /* A newly inserted chapter invalidates the previous batch indices. */
        start_refresh(app, REFRESH_TOC);
        assert(app->job == REFRESH_TOC && app->worker.pid);
        assert(!toggle_cached(app, 0, rows));
        assert(!poll_cached_directory(app, 0, rows) && app->cached.worker.pid);
        settle(app, 0);
        assert(!app->cached.active && !app->cached.worker.pid);
        assert(book->count == 242 && app->current == 1);
        assert(!toggle_cached(app, 0, rows));
        check_rows(app, 0, rows);
        assert(app->cached.checked == rows + 2 && app->cached.count == rows + 1);
        assert(directory_entry(app, 0) == 1 && directory_entry(app, rows) == rows + 1);
        close_cached_directory(&app->cached);
    }
    printf("offline directory: %zu chapters, %zu rows per page, suspend/cancel/selection OK\n",
           book->count, rows);
}

static void render_failure(reading *app, int width, int height, const char *name) {
    int w = app->reader.width, h = app->reader.height;
    app->reader.width = width;
    app->reader.height = height;
    failure_layout l = arrange_failure(app);
    assert(l.title.y > l.leave.h && l.retry.y + l.retry.h < height);
    assert(l.retry.x + l.retry.w < width && l.retry.h >= 44);
    assert(failure_hit(&l, l.retry.x + 1, l.retry.y + 1) == OPEN_RETRY);
    assert(failure_hit(&l, l.leave.x + 1, l.leave.y + 1) == OPEN_LEAVE);
    assert(failure_hit(&l, width / 2, height - 1) == OPEN_IGNORE);
    if (app->book->count) {
        assert(l.directory.x + l.directory.w < l.retry.x);
        assert(failure_hit(&l, l.directory.x + 1, l.directory.y + 1) == OPEN_PICK);
    } else assert(!l.directory.w);
    painter p = {calloc(width, height), width, height, width, app->reader.chrome};
    unsigned original = kl_core_font_current_size(p.font);
    assert(p.c && !draw_open_failure(&p, app, 1));
    assert(kl_core_font_current_size(p.font) == original);
    if (name) {
        FILE *out = fopen(name, "wb");
        assert(out);
        fprintf(out, "P5\n%d %d\n255\n", width, height);
        assert(fwrite(p.c, 1, (size_t)width * height, out) == (size_t)width * height);
        assert(!fclose(out));
    }
    free(p.c);
    app->reader.width = w;
    app->reader.height = h;
}

static void boundary(reading *app, int limited) {
    while (kl_core_reader_turn(&app->reader, 1) > 0) {}
    assert(app->current == 0 && app->reader.page > 1 && !save_position(app));
    size_t page = app->reader.page, anchor = app->reader.anchor;
    assert(turn_page(app, 1) == 1);
    settle(app, 1);
    assert(app->current == 0 && app->requested == 1 && app->reader.page == page);
    assert(app->reader.anchor == anchor && app->reader.status_message);
    assert(!opening_failed(app));
    assert(!!failed_read_waiting(app, 1) == limited);
    int progress = kl_reader_whole_progress();
    input_events[event_count++] = (kl_core_event){.type = KL_CORE_EV_KEY, .code = KEY_PAGEUP, .value = 1};
    tap((kl_core_ui_box){app->reader.width - 18, app->reader.height - 18, 12, 12});
    input_events[event_count++] = (kl_core_event){.type = KL_CORE_EV_KEY, .code = KEY_BACK, .value = 1};
    run_events(app);
    assert(app->reader.page == page - 1 && kl_reader_whole_progress() != progress);
    assert(!app->request_failed && app->requested == app->current && !app->reader.status_message);
    prefetch_next(app);
    assert(!app->worker.pid);
    assert(turn_page(app, 1) == 1 && app->reader.page == page);
    assert(turn_page(app, 1) == 1);
    if (limited) {
        assert(!app->worker.pid && failed_read_waiting(app, 1));
        assert(turn_page(app, 1) == 0 && !app->worker.pid);
        assert(app->source_retry_at <= time(NULL) + 10);
        while (source_retry_waiting(app)) sleep(1);
        assert(turn_page(app, 1) == 1);
        settle(app, 0);
        assert(app->current == 1 && !app->reader.page);
    } else {
        settle(app, 1);
        assert(open_directory_entry(app, 0, 0));
        assert(!app->request_failed && app->requested == 0 && !app->reader.status_message);
    }
}

int main(int argc, char **argv) {
    assert(argc == 10);
    static reading app;
    static kl_book book;
    app.font = app.menu_font = argv[1];
    app.program = argv[2];
    app.worker_state = argv[3];
    app.book = &book;
    app.position = argv[5];
    app.ppi = (unsigned)atoi(argv[8]);
    const char *mode = argv[9];
    uint64_t stamp = position_stamp(app.position);
    assert(!kl_book_open(&book, argv[4]));
    assert(!open_reading(&app, NULL, 0, atoi(argv[6]), atoi(argv[7])));
    if (!strcmp(mode, "long")) {
        long_directory(&app);
    } else if (!strcmp(mode, "volumes") || !strcmp(mode, "pages")) {
        directory(&app, !strcmp(mode, "volumes"));
    } else if (!strcmp(mode, "prime")) {
        settle(&app, 0);
        assert(!begin_chapter(&app, 1, 0));
        settle(&app, 0);
        assert(app.current == 1 && turn_page(&app, 1) == 1);
        assert(app.reader.page == 1 && app.reader.anchor && !save_position(&app));
    } else if (!strcmp(mode, "cached")) {
        settle(&app, 0);
        assert(app.current == 1 && app.reader.page == 1 && app.reader.anchor);
    } else {
        settle(&app, 1);
        assert(opening_failed(&app) && stamp);
        assert(!save_position(&app) && position_stamp(app.position) == stamp);
        if (!strcmp(mode, "no-toc")) {
            assert(!book.count && app.requested == SIZE_MAX);
            render_failure(&app, app.reader.width, app.reader.height, "no-toc.pgm");
            interact(&app, OPEN_LEAVE);
            assert(position_stamp(app.position) == stamp);
        } else {
            assert(book.count == 2 && app.requested == 1);
            if (!strcmp(mode, "back") || !strcmp(mode, "limit")) {
                interact(&app, OPEN_PICK);
                settle(&app, 0);
                boundary(&app, !strcmp(mode, "limit"));
            } else if (!strcmp(mode, "retry")) {
                reconnect_before_tap = 1;
                interact(&app, OPEN_RETRY);
                settle(&app, 0);
                assert(app.current == 1 && app.reader.page == 1 && app.reader.anchor);
            } else {
                assert(!strcmp(mode, "offline"));
                render_failure(&app, app.reader.width, app.reader.height, "offline.pgm");
                render_failure(&app, 600, 800, "compact.pgm");
                render_failure(&app, 800, 600, "landscape.pgm");
                render_failure(&app, 1986, 2648, NULL);
                interact(&app, OPEN_LEAVE);
                assert(position_stamp(app.position) == stamp);
            }
        }
    }
    printf("offline-resume %s ppi=%u chapter=%zu page=%zu anchor=%zu\n", mode, app.ppi,
           app.current + 1, app.reader.page + 1, app.reader.anchor);
    close_reading(&app);
    kl_book_close(&book);
    return 0;
}
