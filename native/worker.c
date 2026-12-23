#define _POSIX_C_SOURCE 200809L
#include "worker.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>
#ifdef __linux__
#include <sys/prctl.h>
#endif

static int cloexec(int fd) {
    return fcntl(fd, F_SETFD, FD_CLOEXEC);
}

static int start_worker(kl_worker *worker, const char *program, const char *state,
                        const char *request, size_t length, FILE *sidecar, int background) {
    if (worker->pid || worker->reply || worker->sidecar || !request || !length || length > KL_REQUEST_LIMIT) {
        errno = EINVAL;
        return -1;
    }
    /* Feed a complete request without blocking the UI on a full stdin pipe. */
    FILE *input = tmpfile();
    if (!input) return -1;
    int fds[2] = {-1, -1};
    int fd = fileno(input);
    int sidecar_fd = sidecar ? fileno(sidecar) : -1;
    if (cloexec(fd) || fwrite(request, 1, length, input) != length ||
        fflush(input) || fseek(input, 0, SEEK_SET) || pipe(fds) ||
        cloexec(fds[0]) || cloexec(fds[1]) || fcntl(fds[0], F_SETFL, O_NONBLOCK) ||
        (sidecar && cloexec(sidecar_fd))) {
        int error = errno;
        if (fds[0] >= 0) close(fds[0]);
        if (fds[1] >= 0) close(fds[1]);
        fclose(input);
        errno = error;
        return -1;
    }
#ifdef __linux__
    pid_t parent = getpid();
#endif
    pid_t pid = fork();
    if (pid == 0) {
#ifdef __linux__
        /* Stop in-flight requests if the reader dies, including before this child runs. */
        if (prctl(PR_SET_PDEATHSIG, (unsigned long)SIGKILL, 0UL, 0UL, 0UL) < 0 ||
            getppid() != parent)
            _exit(126);
#endif
        if (dup2(fd, STDIN_FILENO) < 0 || dup2(fds[1], STDOUT_FILENO) < 0 ||
            fcntl(STDIN_FILENO, F_SETFD, 0) < 0 || fcntl(STDOUT_FILENO, F_SETFD, 0) < 0)
            _exit(126);
        if (sidecar && (dup2(sidecar_fd, 3) < 0 || fcntl(3, F_SETFD, 0) < 0)) _exit(126);
        if (background) (void)setpriority(PRIO_PROCESS, 0, 10);
        execl(program, program, state, (char *)NULL);
        _exit(127);
    }
    int error = errno;
    fclose(input);
    close(fds[1]);
    if (pid < 0) {
        close(fds[0]);
        errno = error;
        return -1;
    }
    worker->pid = pid;
    worker->output = fds[0];
    worker->sidecar = sidecar;
    return 0;
}

int kl_worker_start(kl_worker *worker, const char *program, const char *state,
                    const char *request, size_t length) {
    return start_worker(worker, program, state, request, length, NULL, 0);
}

int kl_worker_start_background(kl_worker *worker, const char *program, const char *state,
                               const char *request, size_t length) {
    return start_worker(worker, program, state, request, length, NULL, 1);
}

static FILE *sidecar_file(void) {
#ifdef __linux__
    /* Classic Kindle firmware shares /tmp with the staged native runtime. */
    char path[] = "/dev/shm/kl-sidecar.XXXXXX";
    int fd = mkstemp(path);
    if (fd >= 0) {
        if (!unlink(path)) {
            FILE *file = fdopen(fd, "r+b");
            if (file) return file;
        }
        close(fd);
    }
#endif
    return tmpfile();
}

int kl_worker_start_sidecar(kl_worker *worker, const char *program, const char *state,
                           const char *request, size_t length) {
    FILE *sidecar = sidecar_file();
    if (!sidecar) return -1;
    if (!start_worker(worker, program, state, request, length, sidecar, 0)) return 0;
    int error = errno;
    fclose(sidecar);
    errno = error;
    return -1;
}

int kl_worker_poll(kl_worker *worker) {
    return kl_worker_poll_frames(worker, NULL, NULL);
}

int kl_worker_poll_frames(kl_worker *worker, kl_worker_frame_fn receive, void *context) {
    if (!worker->pid) {
        errno = EINVAL;
        return -1;
    }
    /* Bound the work in one poll so a large TOC won't delay input processing. */
    for (unsigned i = 0; worker->output >= 0 && i < 4; i++) {
        if (!worker->capacity || worker->length == worker->capacity) {
            size_t capacity = worker->capacity ? worker->capacity * 2 : 4096;
            if (capacity > KL_RESPONSE_LIMIT + 1) capacity = KL_RESPONSE_LIMIT + 1;
            char *reply = realloc(worker->reply, capacity + 1);
            if (!reply) return -1;
            worker->reply = reply;
            worker->capacity = capacity;
        }
        size_t space = worker->capacity - worker->length;
        if (receive && space > 16384) space = 16384;
        ssize_t count = read(worker->output, worker->reply + worker->length, space);
        if (count > 0) {
            char *start = worker->reply, *cursor = start + worker->length;
            worker->length += (size_t)count;
            if (receive) {
                char *end = start + worker->length, *newline;
                while ((newline = memchr(cursor, '\n', (size_t)(end - cursor)))) {
                    *newline = 0;
                    kl_worker frame = {.reply = start, .length = (size_t)(newline - start)};
                    if (!frame.length || frame.length >= KL_RESPONSE_LIMIT || receive(&frame, context)) return -1;
                    start = cursor = newline + 1;
                }
                if (start != worker->reply) {
                    worker->length = (size_t)(end - start);
                    memmove(worker->reply, start, worker->length);
                }
            }
            if (worker->length > KL_RESPONSE_LIMIT) {
                errno = EOVERFLOW;
                return -1;
            }
            continue;
        }
        if (count < 0) {
            if (errno == EAGAIN || errno == EINTR) return 0;
            return -1;
        }
        close(worker->output);
        worker->output = -1;
    }
    if (worker->output >= 0) return 0;
    int status;
    pid_t result = waitpid(worker->pid, &status, WNOHANG);
    if (result == 0 || (result < 0 && errno == EINTR)) return 0;
    worker->pid = 0;
    if (result < 0) return -1;
    if (receive) return WIFEXITED(status) && !WEXITSTATUS(status) && !worker->length ? 1 : -1;
    if (!WIFEXITED(status) || WEXITSTATUS(status) || !worker->length ||
        worker->reply[worker->length - 1] != '\n') {
        errno = EPROTO;
        return -1;
    }
    worker->reply[worker->length] = '\0';
    return 1;
}

void kl_worker_close(kl_worker *worker) {
    if (worker->pid) {
        if (worker->output >= 0) close(worker->output);
        kill(worker->pid, SIGKILL);
        while (waitpid(worker->pid, NULL, 0) < 0 && errno == EINTR) {}
    }
    if (worker->sidecar) fclose(worker->sidecar);
    free(worker->reply);
    *worker = (kl_worker){0};
}
