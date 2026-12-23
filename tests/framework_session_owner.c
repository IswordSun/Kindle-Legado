/* Exercise the real watchdog probe without touching a live session. */
#define _POSIX_C_SOURCE 200809L
#define _DARWIN_C_SOURCE 1
#include <assert.h>
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static int boot_errors, stat_errors, waits, reads;
static const char *stat_line;
static const char *record = "WROWNER1 test-boot 42 9000 42 42\n";
static const char *boot = "test-boot\n";
static int missing;

static FILE *mock_proc(const char *path, const char *mode) {
    assert(!strcmp(mode, "r"));
    int is_boot = !strcmp(path, "/proc/sys/kernel/random/boot_id");
    assert(is_boot || !strcmp(path, "/proc/42/stat"));
    ++reads;
    if (!is_boot && missing) { errno = ENOENT; return NULL; }
    int *failures = is_boot ? &boot_errors : &stat_errors;
    if (*failures) { --*failures; errno = EIO; return NULL; }
    FILE *f = tmpfile();
    assert(f && fputs(is_boot ? boot : stat_line, f) >= 0);
    rewind(f);
    return f;
}

static int mock_wait(const struct timespec *delay, struct timespec *remaining) {
    assert(!remaining && delay->tv_sec == 0 && delay->tv_nsec == 50000000);
    ++waits;
    return 0;
}

static int unexpected_signal(pid_t pid, int signal) {
    (void)pid;
    (void)signal;
    assert(0 && "an unverified process must never receive a signal");
    return -1;
}

#define main framework_main
#define fopen mock_proc
#define nanosleep mock_wait
#define kill unexpected_signal
#include "framework_session.c"
#undef main
#undef fopen
#undef nanosleep
#undef kill

static void check(char *path, char *pid, int result, int retries, int samples) {
    char *args[] = {"framework-session", "owner-watch", path, pid, NULL};
    waits = reads = 0;
    assert(framework_main(4, args) == result);
    assert(waits == retries && reads == samples);
}

int main(void) {
    char path[] = "/tmp/kl-watch-XXXXXX";
    int fd = mkstemp(path);
    assert(fd >= 0);
    FILE *file = fdopen(fd, "w");
    assert(file && fputs(record, file) >= 0 && !fclose(file));
    /* Fields 5, 6 and 22 are process group, session and kernel start time. */
    stat_line = "42 (process) S 1 42 42 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 9000\n";
    check(path, "42", 0, 0, 2);
    boot_errors = 1;
    check(path, "42", 0, 1, 3);
    stat_errors = 1;
    check(path, "42", 0, 1, 4);
    boot_errors = 2;
    check(path, "42", 2, 1, 2);
    stat_errors = 2;
    check(path, "42", 2, 1, 4);
    boot = "another-boot\n";
    check(path, "42", 2, 0, 1);
    boot = "test-boot\n";
    missing = 1;
    check(path, "42", 1, 0, 2);
    missing = 0;
    check(path, "43", 2, 0, 0);
    assert(owner_command("kill", path, 43) == 2);
    assert(owner_command("pause", path, 43) == 2);
    stat_line = "42 (process) Z 1 42 42 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 9000\n";
    check(path, "42", 1, 0, 2);
    stat_line = "42 (process) S 1 42 42 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 9001\n";
    check(path, "42", 2, 0, 2);
    assert(owner_command("kill", path, 42) == 2);
    assert(owner_command("pause", path, 42) == 2);
    stat_line = "truncated";
    check(path, "42", 2, 1, 4);
    assert(!unlink(path));
    check(path, "42", 2, 1, 0);
    puts("Watchdog owner checks passed");
}
