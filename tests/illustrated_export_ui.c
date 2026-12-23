/* Like the device reader, with library.c replaced by this entry point and
 * reader.c's main renamed. Run against the shelf from illustrated_export_replay.py.
 * Arguments: font, worker, state, inbox, shelf id, binding, screenshot dir, width, height. */
#include "library.c"
#undef NDEBUG
#include <assert.h>

static void snapshot(const char *directory, const char *name, painter *p, geometry g, library *ui) {
    memset(p->c, 255, (size_t)p->w * p->h);
    assert(!draw_book_actions(p, g, ui));
    char path[512];
    int length = snprintf(path, sizeof(path), "%s/%s.pgm", directory, name);
    assert(length > 0 && (size_t)length < sizeof(path));
    FILE *f = fopen(path, "wb");
    assert(f);
    fprintf(f, "P5\n%d %d\n255\n", p->w, p->h);
    assert(fwrite(p->c, 1, (size_t)p->w * p->h, f) == (size_t)p->w * p->h);
    assert(!fclose(f));
}

static void press(library *ui, kl_core_eink *display, kl_core_font *font, geometry g, kl_core_ui_box box) {
    assert(box.w > 0 && box.h > 0);
    assert(tap(ui, display, font, g, box.x + box.w / 2, box.y + box.h / 2));
}

int main(int argc, char **argv) {
    assert(argc == 10);
    static library ui;
    static kl_downloads queue;
    ui.downloads = &queue;
    ui.program = argv[2];
    ui.state = argv[3];
    ui.inbox = argv[4];
    ui.dav_field = -1;
    item book = {.name = "灯塔来信", .source = "sample", .id = argv[5]};
    assert(strlen(argv[6]) + 1 == sizeof(book.binding));
    strcpy(book.binding, argv[6]);
    ui.managed_book = &book;
    kl_core_font *font = kl_core_font_open(argv[1], 32);
    assert(font);
    int w = atoi(argv[8]), h = atoi(argv[9]);
    kl_core_eink display = {.xres = w, .yres = h};
    geometry g = layout(&display);
    book_action_panel panel = arrange_book_actions(g, &ui);
    press(&ui, &display, font, g, panel.export);
    assert(ui.exporting_cache);
    painter p = {calloc(w, h), w, h, w, font};
    assert(p.c);
    snapshot(argv[7], "formats", &p, g, &ui);
    press(&ui, &display, font, g, panel.remove);
    assert(ui.pending == EXPORT_CACHED_BOOK);
    for (int n = 0; n < 3000 && ui.pending != IDLE; ++n) {
        receipt(&ui);
        poll(NULL, 0, 10);
    }
    printf("export file=%s message=%s\n", ui.cache_export_file, ui.cache_export_message);
    assert(ui.pending == IDLE && strstr(ui.cache_export_file, ".epub"));
    assert(strstr(ui.cache_export_message, "2 / 2 章") && strstr(ui.cache_export_message, "缺图 1 处"));
    snapshot(argv[7], "receipt", &p, g, &ui);
    free(p.c);
    const int sizes[][2] = {{600,800},{758,1024},{1072,1448},{1236,1648},{1264,1680},
                            {1272,1696},{1404,1872},{1860,2480},{1986,2648}};
    for (size_t i = 0; i < sizeof(sizes) / sizeof(*sizes); ++i) {
        for (int j = 0; j < 2; ++j) {
            int width = sizes[i][j], height = sizes[i][1-j];
            geometry screen = layout(&(kl_core_eink){.xres = width, .yres = height});
            book_action_panel menu = arrange_book_actions(screen, &ui);
            assert(menu.box.y >= 0 && menu.box.y + menu.box.h <= height);
            assert(menu.cancel.x + menu.cancel.w < menu.clear.x && menu.clear.x + menu.clear.w < menu.remove.x);
            assert(menu.box.y + kl_core_ui_unit(width, 250) < menu.cancel.y);
            painter frame = {calloc(width, height), width, height, width, font};
            assert(frame.c && !draw_book_actions(&frame, screen, &ui));
            free(frame.c);
        }
    }
    press(&ui, &display, font, g, panel.cancel);
    assert(!ui.managed_book && !ui.exporting_cache);
    kl_core_font_close(font);
    puts("EPUB export, receipt and close passed, 18 portrait and landscape layouts");
    return 0;
}
