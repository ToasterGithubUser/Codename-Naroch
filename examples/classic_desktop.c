#include <errno.h>
#include <graphics.h>
#include <input.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <window.h>

int main(void) {
    struct framebuffer_info display;
    if (framebuffer_get_info(&display) < 0 ||
        (display.bpp != 24 && display.bpp != 32)) {
        return 1;
    }

    uint32_t window_id = 0;
    if (window_create("bad", 10, 40, 0, 100, &window_id) != -1 ||
        errno != EINVAL ||
        window_create("About Naroch", 80, 60, 400, 240,
                      &window_id) != 0) {
        return 2;
    }

    uint32_t pitch = 400 * (display.bpp / 8);
    uint32_t length = pitch * 240;
    uint8_t* pixels = malloc(length);
    if (!pixels) {
        window_destroy(window_id);
        return 3;
    }

    struct framebuffer_info surface = display;
    surface.width = 400;
    surface.height = 240;
    surface.pitch = pitch;
    surface.buffer_size = length;
    for (uint32_t y = 0; y < surface.height; y++) {
        for (uint32_t x = 0; x < surface.width; x++) {
            uint8_t red = (uint8_t)(32 + x / 2);
            uint8_t green = (uint8_t)(64 + y / 2);
            if (!framebuffer_put_pixel(pixels, &surface, x, y,
                                       red, green, 220)) {
                free(pixels);
                window_destroy(window_id);
                return 4;
            }
        }
    }
    if (window_draw_text(pixels, &surface, 18, 24,
                         "Welcome to Naroch", 255, 255, 255) < 0 ||
        window_draw_text(pixels, &surface, 18, 52,
                         "Drag the title bar; press Escape to quit.",
                         255, 255, 255) < 0 ||
        window_present(window_id, pixels, length) < 0 ||
        window_present(window_id, pixels, length - 1) != -1 ||
        errno != EINVAL) {
        free(pixels);
        window_destroy(window_id);
        return 5;
    }

    puts("CLASSIC_DESKTOP_READY");
    char* terminal_arguments[] = {"terminal.elf", 0};
    pid_t terminal = spawn("./terminal.elf", terminal_arguments);
    int terminal_status = -1;
    if (terminal < 0 ||
        waitpid(terminal, &terminal_status, 0) != terminal ||
        terminal_status != 0) {
        free(pixels);
        window_destroy(window_id);
        return 10;
    }
    puts("Classic desktop window closed.");
    if (window_destroy(window_id) < 0) {
        free(pixels);
        return 8;
    }
    free(pixels);
    return 0;
}
