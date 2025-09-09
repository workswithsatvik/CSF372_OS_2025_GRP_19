#include <stdio.h>
#include <string.h>
#include <syscall.h>  // EXIT_SUCCESS in Pintos

// Print one arg, stripping matching quotes.
static void echo_word(const char *t) {
    size_t n = strlen(t);
    int quoted = (n >= 2) &&
                 ((t[0] == '"'  && t[n - 1] == '"') ||
                  (t[0] == '\'' && t[n - 1] == '\''));
    const char *start = quoted ? t + 1 : t;
    size_t len = quoted ? n - 2 : n;

    // Pintos has printf; use precision to limit characters.
    printf("%.*s", (int)len, start);
}

int main(int argc, char **argv) {
    int want_newline = 1;
    int first_arg = 1;

    // Handle -n option
    if (argc > 1 && strcmp(argv[1], "-n") == 0) {
        want_newline = 0;
        first_arg = 2;
    }

    // Handle --help option
    if (argc > 1 && strcmp(argv[first_arg], "--help") == 0) {
        printf("this is help functionality\n");
        return EXIT_SUCCESS;
    }

    // Handle --version option
    if (argc > 1 && strcmp(argv[first_arg], "--version") == 0) {
        printf("this is 1.0 version\n");
        return EXIT_SUCCESS;
    }

    // No args left → just exit
    if (argc <= first_arg) return EXIT_SUCCESS;

    // Print arguments (with spaces in between)
    for (int i = first_arg; i < argc; ++i) {
        if (i > first_arg) putchar(' ');
        echo_word(argv[i]);
    }
    putchar(' ');
    if (want_newline) putchar('\n');

    return EXIT_SUCCESS;
}
