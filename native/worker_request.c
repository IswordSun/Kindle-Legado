#define _POSIX_C_SOURCE 200809L
#include "worker.h"

#include <stdio.h>
#include <stdlib.h>
#include <time.h>

int main(int argc, char **argv) {
    const char *program = getenv("LEGADO_WORKER");
    if (argc != 2 || !program || program[0] != '/') {
        fputs("usage: LEGADO_WORKER=/absolute/path/kindle-worker worker-request STATE_DIR\n", stderr);
        return 2;
    }
    char *request = malloc(KL_REQUEST_LIMIT + 1);
    if (!request) return 1;
    size_t length = fread(request, 1, KL_REQUEST_LIMIT + 1, stdin);
    kl_worker worker = {0};
    if (ferror(stdin) || kl_worker_start(&worker, program, argv[1], request, length)) {
        perror("start worker");
        free(request);
        return 1;
    }
    free(request);
    int status = 0;
    for (unsigned i = 0; status == 0 && i < 3000; i++) {
        status = kl_worker_poll(&worker);
        if (status == 0) nanosleep(&(struct timespec){.tv_nsec = 10000000}, NULL);
    }
    int result = 1;
    if (status == 1) {
        result = fwrite(worker.reply, 1, worker.length, stdout) != worker.length;
    } else if (status < 0) {
        perror("read worker reply");
    } else {
        fputs("worker timed out\n", stderr);
    }
    kl_worker_close(&worker);
    return result;
}
