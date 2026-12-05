#ifndef _WINDOW_H
#define _WINDOW_H 1

#include <stddef.h>
#include <stdint.h>
#include <graphics.h>

/* Window requests, event records, and user-window operations. */
#define WINDOW_TITLE_LENGTH 32

typedef struct {
    int32_t x;
    int32_t y;
    uint32_t width;
    uint32_t height;
    char title[WINDOW_TITLE_LENGTH];
} window_create_request_t;

typedef enum {
    WINDOW_EVENT_MOUSE_MOVE = 1,
    WINDOW_EVENT_MOUSE_BUTTON = 2,
    WINDOW_EVENT_CLOSE = 3,
    WINDOW_EVENT_FOCUS_IN = 4,
    WINDOW_EVENT_FOCUS_OUT = 5
} window_event_type_t;

typedef struct {
    uint32_t type;
    uint32_t window_id;
    int32_t x;
    int32_t y;
    uint8_t buttons;
    uint8_t button;
    uint8_t pressed;
    uint8_t reserved;
    uint16_t dropped;
} window_event_t;

/*
 * Managed application window. Its pixel buffer is owned by the app and its
 * framebuffer_info describes that buffer, not the physical display dimensions.
 */
typedef struct {
    uint32_t id;
    uint8_t* pixels;
    size_t length;
    struct framebuffer_info surface;
} app_window_t;

#ifdef __cplusplus
extern "C" {
#endif

int window_create(const char* title, int32_t x, int32_t y,
                  uint32_t width, uint32_t height, uint32_t* window_id);
int window_destroy(uint32_t window_id);
int window_present(uint32_t window_id, const void* pixels, size_t length);
int window_present_rect(uint32_t window_id, const void* pixels, size_t length,
                        uint32_t x, uint32_t y,
                        uint32_t width, uint32_t height);
int window_poll_event(window_event_t* event);
/* These calls are available to the registered "Naroch Terminal" window. */
int window_terminal_output_read(void* buffer, size_t length);
int window_shell_execute(const char* command);
int window_draw_text(void* pixels, const struct framebuffer_info* info,
                     int32_t x, int32_t y, const char* text,
                     uint8_t red, uint8_t green, uint8_t blue);

/*
 * Managed helpers allocate, draw into, present, and release a window surface.
 * Initialize the structure to zero before its first open. After a successful
 * open, use its pixels/surface for optional custom drawing, then close it once.
 */
int app_window_open(app_window_t* window, const char* title,
                    int32_t x, int32_t y,
                    uint32_t width, uint32_t height);
int app_window_close(app_window_t* window);
int app_window_present(app_window_t* window);
int app_window_present_rect(app_window_t* window, uint32_t x, uint32_t y,
                            uint32_t width, uint32_t height);
int app_window_clear(app_window_t* window, graphics_color_t color);
int app_window_fill_rect(app_window_t* window, int32_t x, int32_t y,
                         uint32_t width, uint32_t height,
                         graphics_color_t color);
int app_window_draw_rect(app_window_t* window, int32_t x, int32_t y,
                         uint32_t width, uint32_t height,
                         graphics_color_t color);
int app_window_draw_line(app_window_t* window,
                         int32_t x0, int32_t y0, int32_t x1, int32_t y1,
                         graphics_color_t color);
int app_window_draw_text(app_window_t* window, int32_t x, int32_t y,
                         const char* text, graphics_color_t color);

#ifdef __cplusplus
}
#endif

#endif
