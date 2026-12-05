#include <graphics.h>
#include <input.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <window.h>

/*
 * Window Client is a minimal standalone GUI process: it allocates and draws
 * its own surface, presents it through the window API, then polls routed
 * keyboard and mouse events until Escape or a window-close event arrives.
 */
int main(void) {
    /* One call queries the display, creates the window, and allocates its surface. */
    app_window_t window = {0};
    if (app_window_open(&window, "Window Client", 180, 130, 300, 180) < 0) {
        return 2;
    }
    /* Use the managed drawing helpers; no manual pitch or pixel loops needed. */
    graphics_color_t background = graphics_rgb(238, 230, 205);
    graphics_color_t ink = graphics_rgb(32, 32, 32);
    graphics_color_t accent = graphics_rgb(40, 100, 180);
    if (app_window_clear(&window, background) < 0 ||
        app_window_draw_text(&window, 16, 20,
                             "Independent user process", ink) < 0 ||
        app_window_draw_text(&window, 16, 48,
                             "The kernel routes focus and input.", ink) < 0 ||
        app_window_draw_rect(&window, 8, 8, 284, 164, accent) < 0 ||
        app_window_draw_line(&window, 16, 80, 284, 80, accent) < 0 ||
        app_window_present(&window) < 0) {
        app_window_close(&window);
        return 4;
    }

    /* Readiness markers let tests synchronize with this event-driven program. */
    puts("WINDOW_CLIENT_READY");
    struct timespec delay = {0, 10000000};
    struct key_event key;
    window_event_t event;
    int closing = 0;
    int saw_mouse_move = 0;
    int saw_mouse_button = 0;
    /* Poll input and window events, yielding briefly between iterations. */
    while (!closing) {
        int key_result;
        while ((key_result = key_poll(&key)) == 1) {
            if (key.pressed && key.key == KEY_ESCAPE) {
                closing = 1;
            }
        }
        /* Key polling can fail independently of the window-event queue. */
        if (key_result < 0) {
            app_window_close(&window);
            return 5;
        }
        int event_result;
        while ((event_result = window_poll_event(&event)) == 1) {
            /* Emit each input marker once so automated checks stay deterministic. */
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
            app_window_close(&window);
            return 8;
        }
        if (nanosleep(&delay, 0) < 0) {
            app_window_close(&window);
            return 6;
        }
    }

    /* Destroy the kernel window before releasing the client-owned pixel buffer. */
    puts("WINDOW_CLIENT_CLOSED");
    if (app_window_close(&window) < 0) {
        return 7;
    }
    return 0;
}
