#define _POSIX_C_SOURCE 200809L
#include "../native/worker.h"

#include <assert.h>
#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static int child(const char *mode) {
    unsigned char buffer[32768];
    size_t total = 0, count;
    while ((count = fread(buffer, 1, sizeof(buffer), stdin)) > 0) total += count;
    if (total != 1 || ferror(stdin)) return 2;
    if (!strcmp(mode, "oversize")) {
        memset(buffer, 'A', sizeof(buffer));
        for (unsigned written = 0; written <= KL_RESPONSE_LIMIT; written += sizeof(buffer))
            if (fwrite(buffer, 1, sizeof(buffer), stdout) != sizeof(buffer)) return 3;
        return 0;
    }
    if (!strcmp(mode, "suspend")) {
        for (;;) pause();
    }
    if (!strcmp(mode, "truncated")) return fputs("{}", stdout) < 0;
    return puts("{}") < 0;
}

static int done(kl_worker *worker) {
    for (unsigned i = 0; i < 5000; i++) {
        int status = kl_worker_poll(worker);
        if (status) return status;
        nanosleep(&(struct timespec){.tv_nsec = 1000000}, NULL);
    }
    assert(0 && "worker did not finish");
    return -1;
}

#ifdef __linux__
static void worker_dies_with_parent(const char *program) {
    int liveness[2], ready[2];
    assert(!pipe(liveness) && !pipe(ready));
    pid_t parent = fork();
    assert(parent >= 0);
    if (parent == 0) {
        close(liveness[0]);
        close(ready[0]);
        kl_worker worker = {0};
        if (kl_worker_start(&worker, program, "suspend", "q", 1)) _exit(2);
        close(liveness[1]);
        if (write(ready[1], &worker.pid, sizeof(worker.pid)) != (ssize_t)sizeof(worker.pid)) _exit(3);
        close(ready[1]);
        for (;;) pause();
    }
    close(liveness[1]);
    close(ready[1]);
    pid_t child_pid;
    assert(read(ready[0], &child_pid, sizeof(child_pid)) == (ssize_t)sizeof(child_pid) && child_pid > 1);
    close(ready[0]);
    assert(!kill(parent, SIGKILL) && waitpid(parent, NULL, 0) == parent);

    /* Only the worker holds the writing end after its parent has been reaped. */
    struct pollfd worker_pipe = {.fd = liveness[0], .events = POLLIN};
    int closed = poll(&worker_pipe, 1, 2000) == 1 && (worker_pipe.revents & POLLHUP);
    if (!closed) (void)kill(child_pid, SIGKILL);
    close(liveness[0]);
    assert(closed && "worker survived its reader");
}
#endif

int main(int argc, char **argv) {
    if (argc == 2 && argv[1][0] != '/') return child(argv[1]);
    assert(argc == 1);
    kl_worker worker = {0};
    assert(!kl_worker_start(&worker, argv[0], "valid", "q", 1));
    assert(done(&worker) == 1 && worker.length == 3 && !strcmp(worker.reply, "{}\n"));
    kl_worker_close(&worker);
    assert(!kl_worker_start(&worker, argv[0], "truncated", "q", 1));
    assert(done(&worker) == -1 && errno == EPROTO);
    kl_worker_close(&worker);
    assert(!kl_worker_start(&worker, argv[0], "oversize", "q", 1));
    assert(done(&worker) == -1 && errno == EOVERFLOW);
    kl_worker_close(&worker);
    assert(!kl_worker_start(&worker, argv[0], "suspend", "q", 1));
    assert(kl_worker_poll(&worker) == 0);
    pid_t child_pid = worker.pid;
    kl_worker_close(&worker);
    assert(waitpid(child_pid, NULL, WNOHANG) == -1 && errno == ECHILD);
#ifdef __linux__
    worker_dies_with_parent(argv[0]);
#endif
    return 0;
}
