/* Exercise the native scheduler with two books from one source and a third from another. */
#define _POSIX_C_SOURCE 200809L
#include "downloads.h"
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

static void run_next(kl_downloads *queue, size_t expected, int wait) {
    time_t end = time(NULL) + 40;
    while (!kl_download_poll(queue, 1)) {
        assert(wait && !queue->worker.pid && time(NULL) < end);
        nanosleep(&(struct timespec){.tv_nsec = 50000000}, NULL);
    }
    printf("started task %zu, expected %zu\n", queue->active, expected);
    fflush(stdout);
    assert(queue->active == expected);
    while (queue->active) {
        assert(time(NULL) < end);
        kl_download_poll(queue, 1);
        nanosleep(&(struct timespec){.tv_nsec = 10000000}, NULL);
    }
}

int main(int argc, char **argv) {
    assert(argc == 8);
    kl_downloads queue = {.program = argv[1], .state = argv[2], .progress = argv[3]};
    kl_download_ref books[3];
    char addresses[3][512];
    const char *ids[] = {"11111111111111111111111111111111", "22222222222222222222222222222222",
                         "33333333333333333333333333333333"};
    for (size_t i = 0; i < 3; ++i) {
        snprintf(addresses[i], sizeof(addresses[i]), "%s/%zu/toc", argv[6], i);
        books[i] = (kl_download_ref){.id = ids[i], .binding = ids[i], .source = argv[i == 2 ? 5 : 4],
                                    .url = addresses[i], .toc = addresses[i], .title = ids[i]};
        kl_download_task *task = kl_download_track(&queue, books[i], 1);
        assert(task && !kl_download_start(&queue, task));
    }
    run_next(&queue, 1, 0);
    kl_download_task *failed = &queue.tasks[0];
    assert(failed->state == KL_DOWNLOAD_FAILED && !strcmp(failed->error, "RATE_LIMITED"));
    assert(failed->done == (size_t)(!strcmp(argv[7], "chapter")));
    run_next(&queue, 3, 0);
    assert(queue.tasks[2].state == KL_DOWNLOAD_COMPLETE);
    assert(queue.tasks[1].state == KL_DOWNLOAD_QUEUED);
    for (int i = 0; i < 10; ++i) assert(!kl_download_poll(&queue, 1) && !queue.worker.pid);
    char notice[KL_DOWNLOAD_NOTICE];
    assert(failed->retry_at == queue.tasks[1].retry_at && failed->retry_at > time(NULL));
    assert(strstr(kl_download_problem(failed, notice), "限流至"));
    assert(strstr(kl_download_problem(&queue.tasks[1], notice), "后继续"));
    if (!strcmp(argv[7], "toc")) {
        /* Leave the failed book alone. Only the queued sibling should start. */
        run_next(&queue, 2, 1);
        assert(failed->state == KL_DOWNLOAD_FAILED && !kl_download_poll(&queue, 1));
        assert(!kl_download_start(&queue, failed));
        run_next(&queue, 1, 0);
    } else {
        time_t retry = failed->retry_at;
        kl_download_cancel(&queue, &queue.tasks[1]);
        assert(!kl_download_poll(&queue, 1));
        kl_download_reset_all(&queue);
        failed = kl_download_track(&queue, books[0], 0);
        assert(failed && failed->state == KL_DOWNLOAD_FAILED && failed->retry_at == retry);
        assert(!kl_download_start(&queue, failed));
        assert(!kl_download_poll(&queue, 1) && !queue.worker.pid);
        kl_download_task *sibling = kl_download_track(&queue, books[1], 0);
        assert(sibling && sibling->state == KL_DOWNLOAD_CANCELLED && sibling->retry_at == retry);
        assert(!kl_download_start(&queue, sibling));
        assert(!kl_download_poll(&queue, 1) && !queue.worker.pid);
        run_next(&queue, 1, 1);
        run_next(&queue, 2, 0);
    }
    assert(queue.tasks[0].state == KL_DOWNLOAD_COMPLETE && queue.tasks[1].state == KL_DOWNLOAD_COMPLETE);
    kl_download_close(&queue);
    return 0;
}
