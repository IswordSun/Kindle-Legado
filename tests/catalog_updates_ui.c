/* Build in place of native/reader.c for KL_DEVICE. Use seed_volumes() from
 * catalog_updates_replay.py and pass FONT WORKER STATE BOOK POSITION WIDTH HEIGHT
 * [SHELF_ID [FULL_PROGRESS_DIR|partial PPI]]. The partial case uses
 * seed_partial_ui() from partial_response_replay.py. Use an isolated, already full volume for
 * the optional start-failure test. Never fill the device's own storage. */
#define main catalog_reader_main
#include "reader.c"
#undef main
#undef NDEBUG
#include <assert.h>

static void wait_for_chapter(reading *app) {
    while (app->worker.pid) {
        assert(finish_request(app) >= 0);
        if (app->worker.pid) nanosleep(&(struct timespec){.tv_nsec = 10000000}, NULL);
    }
    assert(!app->request_failed && app->current != SIZE_MAX);
}

static void render_directory(reading *app, int width, int height, const char *name) {
    app->reader.width = width;
    app->reader.height = height;
    toc_layout layout = arrange_toc(app);
    assert(layout.updates.w && layout.refresh.x + layout.refresh.w < layout.updates.x);
    assert(layout.rows.y > layout.updates.y + layout.updates.h);
    assert(layout.rows.y + layout.rows.h <= layout.notice.y);
    painter p = {calloc(width, height), width, height, width, app->reader.chrome};
    assert(p.c && !draw_toc(&p, app, 0, &layout));
    if (name) {
        FILE *out = fopen(name, "wb");
        assert(out);
        fprintf(out, "P5\n%d %d\n255\n", width, height);
        assert(fwrite(p.c, 1, (size_t)width * height, out) == (size_t)width * height);
        assert(!fclose(out));
    }
    free(p.c);
}

static void flat_catalog(kl_core_font *font) {
    kl_chapter chapters[161] = {0};
    kl_book book = {.source = "source", .chapters = chapters, .count = 161, .linear_count = 161};
    static reading flat;
    flat.book = &book;
    flat.reader.chrome = font;
    flat.current = 83;
    flat.download_next = SIZE_MAX;
    for (size_t i = 0; i < book.count; ++i) {
        chapters[i].name = "章节标题";
        chapters[i].new_chapter = i % 3 == 1;
        book.new_count += chapters[i].new_chapter;
    }
    render_directory(&flat, 600, 800, NULL);
    toc_layout layout = arrange_toc(&flat);
    assert(!toggle_updates(&flat, layout.row_count));
    size_t pages = toc_pages(&flat, layout.row_count);
    assert(pages > 1);
    painter p = {calloc(600, 800), 600, 800, 600, font};
    assert(p.c && !draw_toc(&p, &flat, pages - 1, &layout));
    free(p.c);
    for (size_t i = 0; i < book.new_count; ++i)
        assert(directory_entry(&flat, i) == i * 3 + 1);
    assert(directory_entry(&flat, book.new_count) == SIZE_MAX);
    assert(toggle_updates(&flat, layout.row_count) == 83 / layout.row_count);
}

int main(int argc, char **argv) {
    assert((argc >= 8 && argc <= 10) || (argc == 11 && !strcmp(argv[9], "partial")));
    static reading app;
    static kl_book book;
    app.font = app.menu_font = argv[1];
    app.program = argv[2];
    app.worker_state = argv[3];
    app.book = &book;
    app.position = argv[5];
    static kl_downloads queue;
    if (argc >= 9) {
        queue = (kl_downloads){.program = app.program, .state = app.worker_state, .progress = "."};
        app.downloads = &queue;
        app.shelf_title = "潮汐";
        app.shelf_id = app.shelf_binding = argv[8];
    }
    int w = atoi(argv[6]), h = atoi(argv[7]);
    if (argc == 11) {
        app.ppi = (unsigned)atoi(argv[10]);
        assert(app.ppi > 0);
    }
    assert(!kl_book_open(&book, argv[4]));
    assert(!open_reading(&app, NULL, 0, w, h));
    wait_for_chapter(&app);
    flat_catalog(app.reader.chrome);
    assert(!book.new_count && !arrange_toc(&app).updates.w && book.count == 7);
    assert(app.current == 0 && book.grouped_volumes);
    start_refresh(&app, REFRESH_TOC);
    wait_for_chapter(&app);
    assert(app.current == 0 && book.count == 12 && book.new_count == 5);
    assert(book.navigation_count == 15 && book.navigation[5].collapsed);
    uint64_t hash = book.toc_hash;
    size_t rows = arrange_toc(&app).row_count;
    render_directory(&app, w, h, "all.pgm");
    if (argc == 11) {
        assert(kl_core_reader_turn(&app.reader, 1) == 1 && !save_position(&app));
        size_t anchor = app.reader.anchor;
        uint64_t stamp = position_stamp(app.position);
        assert(anchor && stamp);
        for (int i = 0; i < 2; ++i) {
            start_refresh(&app, i ? REFRESH_CHAPTER : REFRESH_TOC);
            wait_for_chapter(&app);
            assert(app.toc_notice && !strcmp(app.toc_notice, "书源页面不完整，请重试"));
            assert(app.current == 0 && book.count == 12 && book.new_count == 5 && book.toc_hash == hash);
            assert(app.reader.page == 1 && app.reader.anchor == anchor && strstr(app.content, "原文结尾"));
            assert(stamp == position_stamp(app.position));
        }
        render_directory(&app, w, h, "partial.pgm");
        close_reading(&app);
        kl_download_close(&queue);
        kl_book_close(&book);
        puts("Partial catalog and chapter rejected, page 2 and progress preserved");
        return 0;
    }
    // Explicitly collapse a volume before filtering. New entries in its
    // children must still be selectable, even across filtered page breaks.
    kl_toc_toggle(&book, 5);
    kl_toc_toggle(&book, 5);
    assert(!toggle_updates(&app, rows) && app.only_new);
    const size_t expected[] = {2, 4, 6, 8, 11};
    assert(directory_count(&app) == 5 && toc_pages(&app, 2) == 3);
    for (size_t i = 0; i < 5; ++i)
        assert(directory_chapter(&book, directory_entry(&app, i)) == expected[i]);
    assert(directory_entry(&app, 5) == SIZE_MAX);
    render_directory(&app, w, h, "new.pgm");
    if (app.downloads) {
        if (argc == 10) {
            const char *progress = queue.progress;
            queue.progress = argv[9];
            toggle_download(&app, app.only_new);
            assert(app.download_problem && !strcmp(app.download_problem, KL_DOWNLOAD_SPACE_NOTICE));
            assert(!queue.active && !queue.worker.pid && app.current == 0 && book.new_count == 5);
            render_directory(&app, w, h, "full.pgm");
            queue.progress = progress;
        }
        toggle_download(&app, app.only_new);
        kl_download_task *task = reader_download(&app, 0);
        assert(task && task->updates && !app.download_problem);
        assert(!strcmp(toc_download_label(task, 1), "取消新章"));
        time_t deadline = time(NULL) + 90;
        while (task->state == KL_DOWNLOAD_ACTIVE || task->state == KL_DOWNLOAD_QUEUED) {
            assert(time(NULL) < deadline);
            kl_download_poll(&queue, 1);
            nanosleep(&(struct timespec){.tv_nsec = 10000000}, NULL);
        }
        assert(task->state == KL_DOWNLOAD_COMPLETE && task->done == 5 && task->total == 5);
        assert(!kl_download_saved(task) && app.current == 0 && book.new_count == 5);
        assert(!strcmp(toc_download_label(task, 1), "检查缓存"));
        assert(!strcmp(toc_download_label(task, 0), "下载整本"));
        render_directory(&app, w, h, "saved.pgm");
    }
    assert(!toggle_updates(&app, rows) && !app.only_new);
    assert(book.navigation[5].manual_fold && book.navigation[5].collapsed);
    assert(app.current == 0 && !app.reader.anchor);
    const int sizes[][2] = {{600,800},{758,1024},{1072,1448},{1236,1648},{1264,1680},
                            {1272,1696},{1404,1872},{1860,2480},{1986,2648}};
    for (size_t i = 0; i < sizeof(sizes) / sizeof(*sizes); ++i) {
        for (int j = 0; j < 2; ++j) {
            render_directory(&app, sizes[i][j], sizes[i][1-j], NULL);
            assert(!toggle_updates(&app, rows));
            render_directory(&app, sizes[i][j], sizes[i][1-j], NULL);
            assert(!toggle_updates(&app, rows));
        }
    }
    app.reader.width = w;
    app.reader.height = h;
    assert(!toggle_updates(&app, rows));
    assert(open_directory_entry(&app, directory_entry(&app, 2), 0));
    wait_for_chapter(&app);
    assert(app.current == 6 && book.new_count == 4 && !book.chapters[6].new_chapter);
    assert(strstr(app.content, "第七章的正文"));
    assert(directory_chapter(&book, directory_entry(&app, 2)) == 8);
    start_refresh(&app, REFRESH_TOC);
    wait_for_chapter(&app);
    assert(app.current == 6 && book.toc_hash == hash && book.new_count == 4);
    close_reading(&app);
    kl_download_close(&queue);
    kl_book_close(&book);
    puts("Grouped updates: 18 sizes/orientations, both views, folded target chapter 7, preserved hash");
    return 0;
}
