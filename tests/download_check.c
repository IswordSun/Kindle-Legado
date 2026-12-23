/* Drive the real native queue. Separate invocations simulate closing and reopening the app. */
#define _POSIX_C_SOURCE 200809L
#include "downloads.h"
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

static void poll_until(kl_downloads *queue, kl_download_task *task, size_t stop) {
    const time_t deadline = time(NULL) + 40;
    while (task->state == KL_DOWNLOAD_QUEUED || task->state == KL_DOWNLOAD_ACTIVE) {
        assert(time(NULL) < deadline);
        kl_download_poll(queue, 1);
        if (queue->book.count && task->done == stop) return;
        nanosleep(&(struct timespec){.tv_nsec = 10000000}, NULL);
    }
}

int main(int argc, char **argv) {
    assert(argc >= 10);
    kl_downloads queue = {.program = argv[1], .state = argv[2], .progress = argv[3]};
    kl_download_ref ref = {
        .id = "11111111111111111111111111111111", .binding = "22222222222222222222222222222222",
        .source = argv[4], .url = argv[5], .toc = argv[6], .title = argv[7], .author = argv[8],
    };
    /* Older builds left a complete checkpoint alongside a plain task status. */
    int cancelled = !strcmp(argv[9], "legacy-cancelled");
    int failed = !strcmp(argv[9], "legacy-failed");
    if (cancelled || failed) {
        char position[1024], path[1040];
        assert(!kl_book_position_path(position, sizeof(position), queue.progress, ref.id, ref.binding));
        snprintf(path, sizeof(path), "%s.download-task", position);
        assert(!kl_storage_replace_text(path, cancelled ? "cancelled 2 \n" : "failed 2 TOC_FAILED\n"));
    }
    kl_download_task *task = kl_download_track(&queue, ref, 1);
    assert(task);
    if (cancelled || failed) {
        assert(task->state == (cancelled ? KL_DOWNLOAD_CANCELLED : KL_DOWNLOAD_FAILED));
        assert(task->verify && !task->done);
    }
    for (int i = cancelled || failed ? 10 : 9; i < argc; ++i) {
        const char *op = argv[i];
        if (!strcmp(op, "start")) {
            assert(!kl_download_start(&queue, task));
        } else if (!strcmp(op, "dispatch")) {
            assert(kl_download_poll(&queue, 1));
            assert(task->state == KL_DOWNLOAD_ACTIVE && queue.worker.pid);
        } else if (!strcmp(op, "cancel")) {
            kl_download_cancel(&queue, task);
            assert(task->state == KL_DOWNLOAD_CANCELLED);
        } else if (!strcmp(op, "suspend")) {
            kl_download_suspend(&queue);
            assert(task->state == KL_DOWNLOAD_QUEUED);
        } else if (!strcmp(op, "fail-toc")) {
            const char *program = queue.program;
            queue.program = "/nonexistent-worker";
            poll_until(&queue, task, SIZE_MAX);
            queue.program = program;
            assert(task->state == KL_DOWNLOAD_FAILED);
        } else if (!strcmp(op, "first")) {
            poll_until(&queue, task, 1);
            assert(task->done == 1 && task->state == KL_DOWNLOAD_ACTIVE);
        } else if (!strcmp(op, "resume-first")) {
            assert(!task->verify && task->done == 1);
            assert(!kl_download_start(&queue, task));
            do {
                kl_download_poll(&queue, 1);
                assert(task->state == KL_DOWNLOAD_ACTIVE);
                nanosleep(&(struct timespec){.tv_nsec = 10000000}, NULL);
            } while (!queue.book.count);
            assert(task->done == 1);
        } else if (!strcmp(op, "finish")) {
            poll_until(&queue, task, SIZE_MAX);
            assert(task->state == KL_DOWNLOAD_COMPLETE);
            assert(task->done == 2 && task->total == 2);
        } else if (!strcmp(op, "paused")) {
            assert(task->state == KL_DOWNLOAD_PAUSED && task->verify && !task->done);
        } else if (!strcmp(op, "completed")) {
            assert(task->state == KL_DOWNLOAD_COMPLETE);
        } else {
            return 2;
        }
    }
    kl_download_close(&queue);
    return 0;
}
