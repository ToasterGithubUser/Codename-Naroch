#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <window.h>

static int contains(const char* text, const char* needle) {
    /* Small substring check avoids depending on a libc regular-expression API. */
    size_t needle_length = strlen(needle);
    for (; *text; text++) {
        size_t matched = 0;
        while (matched < needle_length &&
               text[matched] == needle[matched]) {
            matched++;
        }
        if (matched == needle_length) {
            return 1;
        }
    }
    return 0;
}

int main(void) {
    /* Verify window registration, shared shell output, and child-process redirection. */
    uint32_t window_id;
    if (window_create("Naroch Terminal", 24, 40, 320, 180,
                      &window_id) < 0) {
        puts("GUI shell test could not register terminal window.");
        return 1;
    }
    puts("GUI_SHELL_WINDOW_READY");
    if (window_shell_execute("help") < 0) {
        window_destroy(window_id);
        puts("GUI shell test could not execute the shared shell.");
        return 2;
    }
    puts("GUI_SHELL_EXECUTED");

    char* output = malloc(2048);
    if (!output) {
        window_destroy(window_id);
        puts("GUI shell test could not allocate output buffer.");
        return 3;
    }
    size_t used = 0;
    while (used < 2047) {
        int amount = window_terminal_output_read(
            output + used,
            2047 - used < 256 ? 2047 - used : 256);
        if (amount < 0) {
            free(output);
            window_destroy(window_id);
            puts("GUI shell test could not read shell output.");
            return 4;
        }
        if (!amount) {
            break;
        }
        used += (size_t)amount;
    }
    output[used] = '\0';
    puts("GUI_SHELL_OUTPUT_READ");

    int passed = contains(output, "Available commands:") &&
        contains(output, "startup desktop|shell");
    char* arguments[] = {"guichild.elf", 0};
    int status = -1;
    pid_t child = passed ? spawn("./guichild.elf", arguments) : -1;
    if (child >= 0 && waitpid(child, &status, 0) == child && status == 37) {
        while (used < 2047) {
            int amount = window_terminal_output_read(
                output + used,
                2047 - used < 256 ? 2047 - used : 256);
            if (amount <= 0) {
                break;
            }
            used += (size_t)amount;
        }
        output[used] = '\0';
        passed = contains(output, "GUI_CHILD_OUTPUT");
    } else {
        passed = 0;
    }
    free(output);
    window_destroy(window_id);
    if (!passed) {
        puts("GUI shell test received incomplete shell output.");
        return 5;
    }
    puts("GUI_SHELL_COMMAND_PASSED");
    return 0;
}
