#define _POSIX_C_SOURCE 200809L
#include "downloads.h"

#include <time.h>

int main(int argc, char **argv) {
    if (argc != 9) return 2;
    kl_downloads queue = {.program = argv[1], .state = argv[2], .progress = argv[3]};
    kl_download_ref book = {
        .id = "11111111111111111111111111111111", .binding = "22222222222222222222222222222222",
        .source = argv[4], .url = argv[5], .toc = argv[6], .title = argv[7], .author = argv[8],
    };
    kl_download_task *task = kl_download_track(&queue, book, 1);
    if (!task || kl_download_start(&queue, task)) {
        kl_download_close(&queue);
        return 3;
    }
    while (task->state == KL_DOWNLOAD_QUEUED || task->state == KL_DOWNLOAD_ACTIVE) {
        kl_download_poll(&queue, 1);
        nanosleep(&(struct timespec){.tv_nsec = 10000000}, NULL);
    }
    int complete = task->state == KL_DOWNLOAD_COMPLETE && task->done == 2;
    kl_download_close(&queue);
    return complete ? 0 : 4;
}
