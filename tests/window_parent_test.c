#include <graphics.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <window.h>

int main(void) {
    /* This parent deliberately exercises child focus and window presentation. */
    uint32_t parent_window = 0;
    if (window_create("Parent test", 40, 50, 300, 160,
                      &parent_window) < 0) {
        return 1;
    }

    struct framebuffer_info display;
    if (framebuffer_get_info(&display) < 0 ||
        (display.bpp != 24 && display.bpp != 32)) {
        window_destroy(parent_window);
        return 2;
    }
    struct framebuffer_info surface = display;
    surface.width = 300;
    surface.height = 160;
    surface.pitch = surface.width * (surface.bpp / 8);
    surface.buffer_size = surface.pitch * surface.height;
    uint8_t* pixels = malloc(surface.buffer_size);
    if (!pixels) {
        window_destroy(parent_window);
        return 3;
    }
    memset(pixels, 0xC0, surface.buffer_size);
    if (window_present(parent_window, pixels, surface.buffer_size) < 0) {
        free(pixels);
        window_destroy(parent_window);
        return 4;
    }
    if (!framebuffer_put_pixel(pixels, &surface, 8, 8, 255, 255, 255) ||
        window_present_rect(parent_window, pixels, surface.buffer_size,
                            8, 8, 1, 1) < 0 ||
        window_present_rect(parent_window, pixels, surface.buffer_size,
                            surface.width, 0, 1, 1) != -1 ||
        errno != EINVAL) {
        free(pixels);
        window_destroy(parent_window);
        return 7;
    }

    puts("WINDOW_PARENT_TEST_READY");
    char* arguments[] = {"client.elf", 0};
    pid_t child = spawn("./client.elf", arguments);
    int status = -1;
    if (child < 0 || waitpid(child, &status, 0) != child || status != 0) {
        free(pixels);
        window_destroy(parent_window);
        return 5;
    }
    puts("WINDOW_PARENT_READY");
    free(pixels);
    return window_destroy(parent_window) < 0 ? 6 : 0;
}
