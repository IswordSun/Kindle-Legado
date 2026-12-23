/* Build like the device reader, replacing library.c with this entry point and
 * renaming reader.c's main. Use seed_full_chapter in title_art_repair_replay.py.
 * Arguments: font, worker, state, progress, shelf id, binding, width, height. */
#include "library.c"
#undef NDEBUG
#include <assert.h>

static void wait_for_reply(library *ui) {
    for (int i = 0; i < 3000 && ui->pending != IDLE; ++i) {
        receipt(ui);
        poll(NULL, 0, 10);
    }
    assert(ui->pending == IDLE);
}

static void render(library *ui, kl_core_font *font, geometry g, const char *name, int missing) {
    int w = g.width, h = g.height;
    shelf_detail_geometry panel = detail_panel(g, 1, ui);
    assert(panel.art.h && panel.art.y + panel.art.h <= h);
    assert((panel.art_action.w > 0) == missing);
    painter p = {calloc(w, h), w, h, w, font};
    assert(p.c);
    memset(p.c, 255, (size_t)w * h);
    assert(!draw_shelf_details(ui, &p, g));
    if (name) {
        FILE *file = fopen(name, "wb");
        assert(file);
        fprintf(file, "P5\n%d %d\n255\n", w, h);
        assert(fwrite(p.c, 1, (size_t)w * h, file) == (size_t)w * h);
        assert(!fclose(file));
    }
    free(p.c);
}

int main(int argc, char **argv) {
    assert(argc == 9);
    static library ui;
    static kl_downloads queue;
    ui.downloads = &queue;
    ui.program = argv[2];
    ui.state = argv[3];
    ui.progress = argv[4];
    ui.dav_field = -1;
    item book = {.name = "灯塔来信", .author = "青禾", .source = "sample", .id = argv[5],
                 .url = "sample", .toc = "sample", .cover_checked = 1};
    assert(strlen(argv[6]) + 1 == sizeof(book.binding));
    strcpy(book.binding, argv[6]);
    ui.detail_book = &book;
    ui.detail_intro_checked = 1;
    request_shelf_details(&ui);
    wait_for_reply(&ui);
    assert(ui.art.count == 1 && ui.art.missing == 9);
    kl_core_font *font = kl_core_font_open(argv[1], 32);
    assert(font);
    kl_core_eink display = {.xres = atoi(argv[7]), .yres = atoi(argv[8])};
    geometry g = layout(&display);
    const int sizes[][2] = {{600,800},{758,1024},{1072,1448},{1236,1648},{1264,1680},
                            {1272,1696},{1404,1872},{1860,2480},{1986,2648}};
    for (size_t i = 0; i < sizeof(sizes) / sizeof(*sizes); ++i) {
        for (int j = 0; j < 2; ++j) {
            kl_core_eink screen = {.xres = sizes[i][j], .yres = sizes[i][1-j]};
            render(&ui, font, layout(&screen), NULL, 1);
        }
    }
    render(&ui, font, g, "missing.pgm", 1);
    kl_core_ui_box box = detail_panel(g, 1, &ui).art_action;
    tap_shelf_details(&ui, g, box.x + box.w / 2, box.y + box.h / 2);
    assert(ui.pending == REPAIR_ART);
    wait_for_reply(&ui);
    assert(!ui.art.count && ui.art.notice && !strcmp(ui.art.notice, "已补齐"));
    render(&ui, font, g, "repaired.pgm", 0);
    kl_core_font_close(font);
    puts("All nine positions repaired from details, 18 portrait and landscape layouts");
    return 0;
}
