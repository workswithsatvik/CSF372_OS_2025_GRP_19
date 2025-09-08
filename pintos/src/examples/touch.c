#include <stdio.h>
#include <stdbool.h>
#include <syscall.h>

// Create file if missing; treat "already exists" as success.
// Returns true on success, false on real error.
static bool do_touch(const char *path) {
    if (create(path, 0)) {
        printf("%s: created\n", path);
        return true;
    }

    // If create() failed, check if it already exists.
    int fd = open(path);
    if (fd != -1) {
        close(fd); // exists -> that's fine for touch
        return true;
    }

    // Neither created nor opened: genuine error.
    printf("%s: error touching file\n", path);
    return false;
}

int main(int argc, char *argv[]) {
    if (argc <= 1) {
        printf("Usage: touch <file1> [file2] ...\n");
        return EXIT_FAILURE;
    }

    int failures = 0;
    for (char **p = argv + 1; p < argv + argc; ++p) {
        if (!do_touch(*p)) {
            failures = 1;
        }
    }

    return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
