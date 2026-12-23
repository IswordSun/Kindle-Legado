#ifndef KINDLE_LEGADO_WORKER_H
#define KINDLE_LEGADO_WORKER_H

#include <stddef.h>
#include <stdio.h>
#include <sys/types.h>

enum {
    KL_REQUEST_LIMIT = 1024 * 1024,
    KL_RESPONSE_LIMIT = 4 * 1024 * 1024 + 1, /* JSON and trailing newline */
};

typedef struct {
    pid_t pid;
    int output;
    char *reply;
    size_t length;
    size_t capacity;
    FILE *sidecar;
} kl_worker;

/* The worker owns at most one child. Initialize it to zero before first use. */
int kl_worker_start(kl_worker *worker, const char *program, const char *state,
                    const char *request, size_t length);
int kl_worker_start_background(kl_worker *worker, const char *program, const char *state,
                               const char *request, size_t length);
/* Give the worker a temporary binary output file on descriptor 3. */
int kl_worker_start_sidecar(kl_worker *worker, const char *program, const char *state,
                            const char *request, size_t length);
/* 0 while pending, 1 once the complete reply is available, -1 on error. */
int kl_worker_poll(kl_worker *worker);
/* A streaming child emits complete newline-delimited JSON frames. Each view
   is valid only during its callback. EOF must occur on a frame boundary. */
typedef int (*kl_worker_frame_fn)(const kl_worker *frame, void *context);
int kl_worker_poll_frames(kl_worker *worker, kl_worker_frame_fn receive, void *context);
/* Release the reply and stop and reap any outstanding child. */
void kl_worker_close(kl_worker *worker);

#endif
