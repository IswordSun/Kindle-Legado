/* Exercise the production native queue. Each invocation is a fresh process. */
#define _POSIX_C_SOURCE 200809L
#include "downloads.h"
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

int main(int argc, char **argv) {
    assert(argc == 10);
    kl_downloads queue = {.program = argv[1], .state = argv[2], .progress = argv[3]};
    kl_download_ref ref = {.id = argv[4], .binding = argv[4], .source = argv[5],
                           .url = argv[6], .toc = argv[7], .title = "潮汐", .author = "青禾"};
    const char *op = argv[8];
    int updates = !strcmp(argv[9], "updates");
    size_t count = strtoul(argv[9], NULL, 10);
    int inspect = !strcmp(op, "inspect") || !strcmp(op, "confirm") || !strcmp(op, "saved") || !strcmp(op, "invalidate");
    int resume = !strcmp(op, "resume");
    kl_download_task *task = kl_download_track(&queue, ref, !inspect && !resume);
    assert(task);
    if (!strcmp(op, "no-space")) {
        /* The fixture supplies an isolated full volume for progress files. */
        assert(kl_download_prepare(&queue, task, 10) == KL_DOWNLOAD_NO_SPACE);
        assert(kl_download_updates(&queue, task) == KL_DOWNLOAD_NO_SPACE);
        assert(kl_download_start(&queue, task) == KL_DOWNLOAD_NO_SPACE);
        assert(task->state == KL_DOWNLOAD_FAILED && !queue.active && !queue.worker.pid);
        char notice[KL_DOWNLOAD_NOTICE];
        assert(!strcmp(kl_download_problem(task, notice), KL_DOWNLOAD_SPACE_NOTICE));
        printf("NOTICE %s\n", KL_DOWNLOAD_SPACE_NOTICE);
        kl_download_close(&queue);
        return 0;
    }
    if (resume) {
        assert(task->window == count && task->updates == updates);
        assert(!kl_download_start(&queue, task));
    } else if (!inspect) {
        int rc = updates ? kl_download_updates(&queue, task) : kl_download_prepare(&queue, task, count);
        if (!strcmp(op, "reject")) {
            assert(rc && task->state != KL_DOWNLOAD_QUEUED);
            kl_download_close(&queue);
            return 0;
        }
        assert(!rc);
    }
    time_t deadline = time(NULL) + 60;
    int suspended = 0, catalogs = 0, batches = 0, fetches = 0;
    while (task->state == KL_DOWNLOAD_QUEUED || task->state == KL_DOWNLOAD_ACTIVE) {
        assert(time(NULL) < deadline);
        int idle = !queue.worker.pid;
        kl_download_poll(&queue, 1);
        if (idle && queue.worker.pid) {
            if (!queue.book.count) ++catalogs;
            else if (queue.checking) ++batches;
            else ++fetches;
        }
        if (!strcmp(op, "before-toc") && queue.worker.pid && !queue.book.count) {
            kl_download_cancel(&queue, task);
        } else if (!strcmp(op, "cancel-batch") && queue.checking) {
            kl_download_cancel(&queue, task);
            assert(!queue.checking && !queue.worker.pid && !queue.active);
        } else if (!strcmp(op, "cancel") && task->done && task->state == KL_DOWNLOAD_ACTIVE) {
            assert(kl_download_prepare(&queue, task, 0) != 0);
            kl_download_cancel(&queue, task);
        } else if (!strcmp(op, "pause") && task->done && task->state == KL_DOWNLOAD_ACTIVE) {
            break;
        } else if (!strcmp(op, "yield") && !suspended && queue.book.count && queue.worker.pid) {
            const kl_chapter *chapters = queue.book.chapters;
            size_t target = updates ? queue.update_index : task->first + task->done;
            assert(target != task->done);
            kl_download_yield_chapter(&queue, ref.id, ref.binding, chapters[task->done].url);
            assert(queue.active);
            kl_download_yield_chapter(&queue, ref.id, ref.binding, chapters[target].url);
            assert(!queue.active && task->state == KL_DOWNLOAD_QUEUED);
            suspended = 1;
        }
        nanosleep(&(struct timespec){.tv_nsec = 10000000}, NULL);
    }
    if (!strcmp(op, "yield")) assert(suspended);
    if (!strcmp(op, "confirm")) kl_download_confirm_coverage(&queue, task, 1);
    if (!strcmp(op, "invalidate")) {
        assert(kl_download_saved(task));
        kl_download_confirm_coverage(&queue, task, 0);
        assert(!kl_download_saved(task) && task->verify);
    }
    assert(task->updates == updates);
    assert(kl_download_saved(task) == (!strcmp(op, "confirm") || !strcmp(op, "saved") ||
           (!updates && !count && task->state == KL_DOWNLOAD_COMPLETE)));
    const char *states[] = {"paused", "queued", "active", "cancelled", "failed", "complete"};
    if (task->state == KL_DOWNLOAD_FAILED) {
        char notice[KL_DOWNLOAD_NOTICE];
        const char *reason = kl_download_problem(task, notice);
        if (reason) printf("NOTICE %s\n", reason);
    }
    printf("WORKERS %d %d %d\n", catalogs, batches, fetches);
    printf("RESULT %s %zu %zu %zu %zu %s\n", states[task->state], task->window, task->first,
           task->done, task->total, task->error[0] ? task->error : "-");
    kl_download_close(&queue);
    return 0;
}
