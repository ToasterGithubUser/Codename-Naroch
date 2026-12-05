#include <errno.h>
#include <graphics.h>
#include <input.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <window.h>

/*
 * Naroch GUI Terminal is a small user-space shell window. It owns a bounded
 * transcript and editable command line, polls keyboard/window events, and
 * redraws only when content changes. Built-ins use the shared kernel shell;
 * executable commands use spawn()/waitpid() and collect captured output.
 */
#define TERMINAL_COLUMNS 96
#define TERMINAL_ROWS 256
#define COMMAND_LENGTH 256
/* Fixed storage keeps transcript and command editing independent of the heap. */
static char transcript[TERMINAL_COLUMNS * TERMINAL_ROWS];
static size_t transcript_length;
static char command[COMMAND_LENGTH];
static size_t command_length;

static void append_character(char character);

static void append_character(char character) {
    /* Keep a bounded, line-based transcript so rendering never grows indefinitely. */
    if (character == '\r') {
        return;
    }
    if (transcript_length == sizeof(transcript)) {
        size_t discard = 0;
        while (discard < transcript_length &&
               transcript[discard] != '\n') {
            discard++;
        }
        if (discard < transcript_length) {
            discard++;
        }
        memmove(transcript, transcript + discard,
                transcript_length - discard);
        transcript_length -= discard;
    }
    transcript[transcript_length++] = character;
}

static void append_unsigned(unsigned int value) {
    /* Convert decimal digits backward, then append them in display order. */
    char digits[10];
    size_t length = 0;
    do {
        digits[length++] = (char)('0' + value % 10);
        value /= 10;
    } while (value && length < sizeof(digits));
    while (length) {
        append_character(digits[--length]);
    }
}

static void append_text(const char* text) {
    /* Send all output through the same bounded transcript path. */
    while (*text) {
        append_character(*text++);
    }
}

static void append_status(int status) {
    /* Avoid signed overflow when formatting the most-negative int value. */
    unsigned int value = status < 0
        ? (unsigned int)(-(status + 1)) + 1U : (unsigned int)status;
    if (status < 0) {
        append_character('-');
    }
    append_unsigned(value);
}

static int split_arguments(char* line, char* arguments[]) {
    /* Split quoted or whitespace-separated words in place for spawn(). */
    /* The write cursor never advances beyond the read cursor. */
    int count = 0;
    char* cursor = line;
    while (*cursor) {
        while (*cursor == ' ' || *cursor == '\t') {
            cursor++;
        }
        if (!*cursor) {
            break;
        }
        if (count == 16) {
            return -1;
        }
        char quote = 0;
        if (*cursor == '"' || *cursor == '\'') {
            quote = *cursor++;
        }
        arguments[count++] = cursor;
        char* output = cursor;
        while (*cursor && (quote ? *cursor != quote
                                 : *cursor != ' ' && *cursor != '\t')) {
            *output++ = *cursor++;
        }
        if (quote && *cursor == quote) {
            cursor++;
        }
        if (*cursor) {
            cursor++;
        }
        *output = '\0';
    }
    arguments[count] = 0;
    return count;
}

static int has_prefix(const char* text, const char* prefix) {
    /* Used to recognize the optional "exec " command prefix. */
    while (*prefix) {
        if (*text++ != *prefix++) {
            return 0;
        }
    }
    return 1;
}

static int first_argument_is_elf(const char* text) {
    /* Allow launching a program when its first token ends in .elf. */
    while (*text == ' ' || *text == '\t') {
        text++;
    }
    char quote = 0;
    if (*text == '"' || *text == '\'') {
        quote = *text++;
    }
    const char* end = text;
    while (*end && (quote ? *end != quote
                          : *end != ' ' && *end != '\t')) {
        end++;
    }
    return end - text >= 4 && end[-4] == '.' &&
        end[-3] == 'e' && end[-2] == 'l' && end[-1] == 'f';
}

static void drain_program_output(uint8_t* output, size_t capacity) {
    /* Drain the kernel's captured-output queue until empty or on error. */
    int amount;
    while ((amount = window_terminal_output_read(output, capacity)) > 0) {
        for (int i = 0; i < amount; i++) {
            append_character((char)output[i]);
        }
    }
    if (amount < 0) {
        append_text("Could not read program output.\n");
    }
}

static int run_program_command(void) {
    /* Detect executable invocations, then wait and copy their terminal output back. */
    /* Return zero only when this line should be handled by the built-in shell. */
    const char* input = command;
    if (has_prefix(command, "exec ")) {
        input += 5;
    } else if ((command[0] != '.' || command[1] != '/') &&
               command[0] != '/' && !first_argument_is_elf(command)) {
        return 0;
    }

    char line[COMMAND_LENGTH];
    memcpy(line, input, strlen(input) + 1);
    char* arguments[17];
    int count = split_arguments(line, arguments);
    if (count < 0) {
        append_text("Too many arguments (maximum 16).\n");
        return 1;
    }
    if (!count) {
        append_text("Usage: ./program.elf [arguments]\n");
        return 1;
    }

    /*
     * Wait in user mode so scheduling never yields from inside a syscall.
     * The kernel routes this child's output to this window's capture queue.
     */
    pid_t child = spawn(arguments[0], arguments);
    if (child < 0) {
        append_text("Could not start program (");
        append_text(arguments[0]);
        append_text(").\n");
        return 1;
    }
    int status = -1;
    if (waitpid(child, &status, 0) != child) {
        append_text("Could not wait for program to finish.\n");
        return 1;
    }

    uint8_t output[256];
    drain_program_output(output, sizeof(output));
    append_text("\n[exit ");
    append_status(status);
    append_text("]\n");
    return 1;
}

static int render_terminal(uint32_t window_id, uint8_t* pixels,
                           const struct framebuffer_info* info) {
    /* Render the newest transcript lines and command prompt at 16-pixel line height. */
    uint32_t bytes_per_pixel = info->bpp / 8;
    uint32_t pitch = info->width * bytes_per_pixel;
    struct framebuffer_info surface = *info;
    surface.pitch = pitch;
    surface.buffer_size = pitch * info->height;
    memset(pixels, 0xD8, surface.buffer_size);

    uint32_t visible_rows = info->height > 56
        ? (info->height - 56) / 16 : 1;
    /* Find the transcript suffix that fits above the command prompt. */
    size_t start = transcript_length;
    uint32_t rows = 0;
    while (start && rows < visible_rows) {
        start--;
        if (transcript[start] == '\n') {
            rows++;
        }
    }
    if (start) {
        start++;
    }
    size_t end = start;
    int32_t y = 12;
    uint32_t drawn_rows = 0;
    while (end < transcript_length && drawn_rows < visible_rows) {
        size_t line_end = end;
        while (line_end < transcript_length &&
               transcript[line_end] != '\n' &&
               line_end - end < info->width / 8 - 2) {
            line_end++;
        }
        char line[TERMINAL_COLUMNS + 1];
        size_t length = line_end - end;
        if (length > TERMINAL_COLUMNS) {
            length = TERMINAL_COLUMNS;
        }
        memcpy(line, transcript + end, length);
        line[length] = '\0';
        window_draw_text(pixels, &surface, 8, y, line, 24, 24, 32);
        y += 16;
        drawn_rows++;
        end = line_end;
        if (end < transcript_length && transcript[end] == '\n') {
            end++;
        }
    }

    if (y + 22 < (int32_t)info->height) {
        window_draw_text(pixels, &surface, 8, y, "> ", 20, 40, 120);
        window_draw_text(pixels, &surface, 24, y, command, 20, 40, 120);
        window_draw_text(pixels, &surface,
                         24 + (int32_t)command_length * 8, y, "_",
                         20, 40, 120);
    }
    return window_present(window_id, pixels, surface.buffer_size);
}

static int32_t terminal_prompt_y(const struct framebuffer_info* info) {
    /* Keep prompt placement consistent with render_terminal()'s line wrapping. */
    uint32_t visible_rows = info->height > 56
        ? (info->height - 56) / 16 : 1;
    size_t start = transcript_length;
    uint32_t rows = 0;
    while (start && rows < visible_rows) {
        start--;
        if (transcript[start] == '\n') {
            rows++;
        }
    }
    if (start) {
        start++;
    }

    size_t end = start;
    int32_t y = 12;
    uint32_t drawn_rows = 0;
    while (end < transcript_length && drawn_rows < visible_rows) {
        size_t line_end = end;
        while (line_end < transcript_length &&
               transcript[line_end] != '\n' &&
               line_end - end < info->width / 8 - 2) {
            line_end++;
        }
        y += 16;
        drawn_rows++;
        end = line_end;
        if (end < transcript_length && transcript[end] == '\n') {
            end++;
        }
    }
    return y;
}

static int render_input_line(uint32_t window_id, uint8_t* pixels,
                             const struct framebuffer_info* info) {
    /* Update only the prompt row while editing instead of redrawing the window. */
    int32_t y = terminal_prompt_y(info);
    if (y + 22 >= (int32_t)info->height) {
        return 1;
    }
    for (uint32_t row = (uint32_t)y; row < (uint32_t)y + 16; row++) {
        for (uint32_t column = 0; column < info->width; column++) {
            if (!framebuffer_put_pixel(pixels, info, column, row,
                                       216, 216, 216)) {
                return 0;
            }
        }
    }
    window_draw_text(pixels, info, 8, y, "> ", 20, 40, 120);
    window_draw_text(pixels, info, 24, y, command, 20, 40, 120);
    window_draw_text(pixels, info,
                     24 + (int32_t)command_length * 8, y, "_",
                     20, 40, 120);
    return window_present_rect(window_id, pixels, info->buffer_size,
                               0, (uint32_t)y, info->width, 16) == 0;
}

static void run_graphics_test(uint32_t window_id, uint8_t* pixels,
                              const struct framebuffer_info* info) {
    /* Fill the surface with eight vertical color bars to verify pixel output. */
    static const uint8_t colors[8][3] = {
        {255, 0, 0}, {0, 255, 0}, {0, 0, 255}, {255, 255, 0},
        {0, 255, 255}, {255, 0, 255}, {255, 255, 255}, {0, 0, 0}
    };
    for (uint32_t y = 0; y < info->height; y++) {
        for (uint32_t x = 0; x < info->width; x++) {
            uint32_t index = (uint32_t)(
                (uint64_t)x * 8 / info->width);
            if (!framebuffer_put_pixel(pixels, info, x, y,
                                       colors[index][0],
                                       colors[index][1],
                                       colors[index][2])) {
                append_text("Graphics test failed: invalid framebuffer.\n");
                return;
            }
        }
    }
    if (window_present(window_id, pixels, info->buffer_size) < 0) {
        append_text("Graphics test failed: could not present pattern.\n");
        return;
    }

    struct timespec delay = {1, 500000000};
    if (nanosleep(&delay, 0) < 0) {
        append_text("Graphics test failed: timer wait failed.\n");
        return;
    }
    append_text("Graphics test passed: pattern displayed in terminal window.\n");
    puts("GUI_GFX_TEST_PASSED");
}

static void run_command(uint32_t window_id, uint8_t* pixels,
                        const struct framebuffer_info* info) {
    /*
     * Handle local commands first; send executable lines to spawn(), and pass
     * everything else to the shared kernel shell while capturing its output.
     */
    command[command_length] = '\0';
    append_text(command);
    append_character('\n');
    if (!command_length) {
        return;
    }

    /* "clear" and "gfx-test" are local; other commands use kernel interfaces. */
    if (!strcmp(command, "clear")) {
        transcript_length = 0;
    } else if (!strcmp(command, "gfx-test")) {
        run_graphics_test(window_id, pixels, info);
    } else {
        if (!run_program_command()) {
            uint8_t output[256];
            int result = window_shell_execute(command);
            if (result < 0) {
                append_text("Shell command failed (errno ");
                append_unsigned((unsigned int)errno);
                append_text(").\n");
            }

            int amount;
            while ((amount = window_terminal_output_read(
                        output, sizeof(output))) > 0) {
                for (int i = 0; i < amount; i++) {
                    append_character((char)output[i]);
                }
            }
            if (amount < 0) {
                append_text("Could not read shell output.\n");
            }
        }
    }
    command_length = 0;
    command[0] = '\0';
}

int main(void) {
    /*
     * Create a display-sized terminal window, then poll input and output until
     * Escape or the window manager's close event requests termination.
     */
    struct framebuffer_info display;
    /* The renderer assumes 8-pixel glyphs and a minimum size for its prompt. */
    if (framebuffer_get_info(&display) < 0 ||
        (display.bpp != 24 && display.bpp != 32) ||
        display.width < 420 || display.height < 320) {
        puts("Naroch Terminal needs a framebuffer of at least 420x320.");
        return 1;
    }

    uint32_t width = display.width - 48;
    uint32_t height = display.height - 96;
    if (width > 720) {
        width = 720;
    }
    if (height > 440) {
        height = 440;
    }
    uint32_t window_id = 0;
    /* Leave room for the desktop borders, but cap the window's maximum size. */
    if (window_create("Naroch Terminal", 24, 38, width, height,
                      &window_id) < 0) {
        return 2;
    }

    struct framebuffer_info surface = display;
    surface.width = width;
    surface.height = height;
    surface.pitch = width * (display.bpp / 8);
    surface.buffer_size = surface.pitch * height;
    uint8_t* pixels = malloc(surface.buffer_size);
    if (!pixels) {
        window_destroy(window_id);
        return 3;
    }
    append_text("Naroch GUI Terminal. Type help for commands.\n");
    puts("GUI_TERMINAL_READY");

    struct key_event key;
    window_event_t event;
    uint8_t output[256];
    int open_window = 1;
    int dirty = 1;
    int input_dirty = 0;
    /*
     * `dirty` means transcript/output changed; `input_dirty` permits a cheaper
     * partial update when only the editable command line changed.
     */
    while (open_window) {
        int key_result;
        while ((key_result = key_poll(&key)) == 1) {
            if (!key.pressed) {
                continue;
            }
            if (key.key == KEY_ESCAPE) {
                open_window = 0;
                break;
            }
            if (key.key == KEY_BACKSPACE) {
                if (command_length) {
                    command[--command_length] = '\0';
                    input_dirty = 1;
                }
            } else if (key.character == '\n') {
                run_command(window_id, pixels, &surface);
                dirty = 1;
                input_dirty = 0;
            } else if (key.character >= 32 && key.character <= 126 &&
                       command_length < sizeof(command) - 1) {
                command[command_length++] = (char)key.character;
                command[command_length] = '\0';
                input_dirty = 1;
            }
        }
        /* EACCES means this process is not focused; it is not fatal. */
        if (key_result < 0 && errno != EACCES) {
            free(pixels);
            window_destroy(window_id);
            return 4;
        }
        int event_result;
        while ((event_result = window_poll_event(&event)) == 1) {
            if (event.type == WINDOW_EVENT_CLOSE) {
                open_window = 0;
            }
        }
        if (event_result < 0) {
            free(pixels);
            window_destroy(window_id);
            return 5;
        }

        /* Asynchronous output (for example a shell command) also dirties the UI. */
        int amount;
        while ((amount = window_terminal_output_read(
                    output, sizeof(output))) > 0) {
            for (int i = 0; i < amount; i++) {
                append_character((char)output[i]);
            }
            dirty = 1;
        }
        if (amount < 0) {
            free(pixels);
            window_destroy(window_id);
            return 6;
        }
        if (dirty) {
            if (render_terminal(window_id, pixels, &surface) < 0) {
                free(pixels);
                window_destroy(window_id);
                return 7;
            }
            dirty = 0;
            input_dirty = 0;
        } else if (input_dirty) {
            if (!render_input_line(window_id, pixels, &surface)) {
                free(pixels);
                window_destroy(window_id);
                return 9;
            }
            input_dirty = 0;
        }
        struct timespec delay = {0, 10000000};
        if (nanosleep(&delay, 0) < 0) {
            free(pixels);
            window_destroy(window_id);
            return 8;
        }
    }
    free(pixels);
    if (window_destroy(window_id) < 0) {
        return 9;
    }
    return 0;
}
