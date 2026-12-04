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
    if (framebuffer_get_info(&display) < 0) {
        return 1;
    }

    uint32_t window_id;
    if (window_create("Window Client", 180, 130, 300, 180,
                      &window_id) < 0) {
        return 2;
    }
    uint32_t pitch = 300 * (display.bpp / 8);
    uint32_t length = pitch * 180;
    uint8_t* pixels = malloc(length);
    if (!pixels) {
        window_destroy(window_id);
        return 3;
    }

    struct framebuffer_info surface = display;
    surface.width = 300;
    surface.height = 180;
    surface.pitch = pitch;
    surface.buffer_size = length;
    memset(pixels, 0, length);
    for (uint32_t y = 0; y < surface.height; y++) {
        for (uint32_t x = 0; x < surface.width; x++) {
            framebuffer_put_pixel(pixels, &surface, x, y,
                                  238, 230, 205);
        }
    }
    if (window_draw_text(pixels, &surface, 16, 20,
                         "Independent user process", 32, 32, 32) < 0 ||
        window_draw_text(pixels, &surface, 16, 48,
                         "The kernel routes focus and input.", 32, 32, 32) < 0 ||
        window_present(window_id, pixels, length) < 0) {
        free(pixels);
        window_destroy(window_id);
        return 4;
    }

    puts("WINDOW_CLIENT_READY");
    struct timespec delay = {0, 10000000};
    struct key_event key;
    window_event_t event;
    int closing = 0;
    int saw_mouse_move = 0;
    int saw_mouse_button = 0;
    while (!closing) {
        int key_result;
        while ((key_result = key_poll(&key)) == 1) {
            if (key.pressed && key.key == KEY_ESCAPE) {
                closing = 1;
            }
        }
        if (key_result < 0) {
            free(pixels);
            window_destroy(window_id);
            return 5;
        }
        int event_result;
        while ((event_result = window_poll_event(&event)) == 1) {
            if (event.type == WINDOW_EVENT_CLOSE) {
                closing = 1;
            } else if (event.type == WINDOW_EVENT_MOUSE_MOVE &&
                       !saw_mouse_move) {
                saw_mouse_move = 1;
                puts("WINDOW_MOUSE_MOVE_EVENT");
            } else if (event.type == WINDOW_EVENT_MOUSE_BUTTON &&
                       event.pressed && !saw_mouse_button) {
                saw_mouse_button = 1;
                puts("WINDOW_MOUSE_BUTTON_EVENT");
            }
        }
        if (event_result < 0) {
            free(pixels);
            window_destroy(window_id);
            return 8;
        }
        if (nanosleep(&delay, 0) < 0) {
            free(pixels);
            window_destroy(window_id);
            return 6;
        }
    }

    puts("WINDOW_CLIENT_CLOSED");
    if (window_destroy(window_id) < 0) {
        free(pixels);
        return 7;
    }
    free(pixels);
    return 0;
}
