/* Compile with -I native/core/input. */
#include <assert.h>
#include <dirent.h>
#include <errno.h>
#include <stddef.h>
#include <string.h>

static struct dirent entry;
static int enumeration_finished;
static int enumeration_error;

static struct dirent *fixture_readdir(DIR *dir) {
    (void)dir;
    if (!enumeration_finished) return &entry;
    errno = enumeration_error;
    return NULL;
}

#define readdir fixture_readdir
#define main framework_session_main
#include "framework_session.c"
#undef main
#undef readdir

static void test_mounts(void) {
    char path[] = "/tmp/kl-mounts-XXXXXX";
    int fd = mkstemp(path);
    assert(fd >= 0);
    FILE *file = fdopen(fd, "w");
    assert(file);
    char *targets[] = {"/KAF", "/BLANKET", "/USB_IN", "/USB_OUT"};
    fputs("/USB_OUT /USB_OUT-extra tmpfs rw 0 0\n", file);
    for (int i = 0; i < 3; ++i) fprintf(file, "dev %s tmpfs rw 0 0\n", targets[i]);
    assert(!fflush(file));
    assert(check_mounts(path, 1, targets) == 0);
    assert(check_mounts(path, 4, targets) == 1);
    fputs("dev\t/USB_OUT tmpfs rw 0 0\n", file);
    assert(!fclose(file));
    assert(check_mounts(path, 4, targets) == 0);
    assert(!unlink(path));
    assert(check_mounts(path, 4, targets) == 2);
}

int main(void) {
    test_mounts();
    int failed = 0;
    entry.d_reclen = offsetof(struct dirent, d_name) + 2;
    strcpy(entry.d_name, "1");
    assert(read_proc_entry(NULL, &failed) == &entry && !failed);

    /* A zero-length record leaves libc's directory cursor in place. */
    entry.d_reclen = 0;
    assert(!read_proc_entry(NULL, &failed) && failed);

    failed = 0;
    enumeration_finished = 1;
    errno = EIO;
    assert(!read_proc_entry(NULL, &failed) && !failed);

    enumeration_error = EIO;
    assert(!read_proc_entry(NULL, &failed) && failed);
}
