/* Exercise the actual library loop with a real worker, including empty queues. */
#include "library.c"
#undef NDEBUG
#include <assert.h>

static void refresh(library *ui, size_t first, size_t second) {
    start_catalog_refresh(ui, NULL);
    size_t launched = 0;
    while (ui->catalog.worker.pid) {
        assert(ui->catalog.next == (launched ? second : first));
        while (!poll_catalog_refresh(ui)) nanosleep(&(struct timespec){0, 10000000}, NULL);
        ++launched;
    }
    assert(launched == (second ? 2 : 1));
    assert(ui->catalog.checked == launched && ui->catalog.total == launched);
    assert(ui->catalog.limited && ui->catalog.failed == launched - 1);
    assert(ui->catalog.skipped == ui->rows.count - launched);
}

int main(int argc, char **argv) {
    /* worker, state, then 3 triples of source file, book id and binding */
    assert(argc == 12);
    const char *idle = "{\"result\":{\"more\":false,\"nextCheckAt\":87400}}";
    const char *pending = "{\"result\":{\"more\":true}}";
    assert(next_update_check(idle, strlen(idle), 1000) == 87400);
    assert(next_update_check(idle, strlen(idle), 87401) == 87403);
    assert(next_update_check(pending, strlen(pending), 1000) == 1002);
    assert(next_update_check("{}", 2, 1000) == 1300);
    static library ui;
    kl_downloads queue = {.program = argv[1], .state = argv[2], .progress = argv[2]};
    ui.downloads = &queue;
    ui.program = argv[1];
    ui.state = argv[2];
    item books[4] = {0};
    ui.rows.items = books;
    ui.rows.count = 4;
    for (int i = 0; i < 3; ++i) {
        char **fields = &argv[3 + 3*i];
        books[i] = (item){.source = fields[0], .id = fields[1], .name = "样书", .toc = "", .url = ""};
        assert(strlen(fields[2]) == 32);
        strcpy(books[i].binding, fields[2]);
    }
    books[3] = books[2];
    books[3].skip_shelf_refresh = 1;
    /* A fails with HTTP 429, B is independent, C shares A's source. */
    refresh(&ui, 1, 2);
    assert(!queue.count && !books[2].skip_shelf_refresh);
    refresh(&ui, 2, 0);
    time_t now = time(NULL), until = kl_download_source_retry(&queue, books[0].source, now);
    assert(until > now && !kl_download_source_retry(&queue, books[1].source, now));
    kl_download_defer_source(&queue, books[0].source, until - 1);
    kl_download_task *task = kl_download_track(&queue, download_ref(&books[2]), 1);
    assert(task && !kl_download_start(&queue, task) && task->retry_at == until);
    assert(!kl_download_source_retry(&queue, books[0].source, until));
    kl_download_close(&queue);
    puts("Manual shelf refresh skipped limited siblings without launching workers");
    return 0;
}
