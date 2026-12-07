#ifndef _KERNEL_WINDOW_H
#define _KERNEL_WINDOW_H

#include <stddef.h>
#include <stdint.h>

/* Kernel window-manager API for creating, presenting, and polling GUI windows. */
#define WINDOW_TITLE_LENGTH 32
#define WINDOW_EVENT_CAPACITY 16

/* Pixel dimensions and NUL-terminated title supplied when creating a window. */
typedef struct {
    int32_t x;
    int32_t y;
    uint32_t width;
    uint32_t height;
    uint32_t flags;
    char title[WINDOW_TITLE_LENGTH];
} window_create_request_t;

/* Event kinds for mouse, close, and focus notifications. */
typedef enum {
    WINDOW_EVENT_MOUSE_MOVE = 1,
    WINDOW_EVENT_MOUSE_BUTTON = 2,
    WINDOW_EVENT_CLOSE = 3,
    WINDOW_EVENT_FOCUS_IN = 4,
    WINDOW_EVENT_FOCUS_OUT = 5
} window_event_type_t;

/* Queued window event; dropped counts events discarded due to queue pressure. */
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

void window_manager_init(void);
void window_manager_poll_mouse(void);
int window_manager_create(int owner_pid, const window_create_request_t* request,
                          uint32_t* window_id);
int window_manager_destroy(int owner_pid, uint32_t window_id);
int window_manager_present(int owner_pid, uint32_t window_id,
                           uint32_t user_pixels, uint32_t length);
int window_manager_present_rect(int owner_pid, uint32_t window_id,
                                uint32_t user_pixels, uint32_t length,
                                uint32_t x, uint32_t y,
                                uint32_t width, uint32_t height);
int window_manager_poll_event(int owner_pid, uint32_t user_event);
int window_manager_input_pid(void);
int window_manager_has_window(int owner_pid);
void window_manager_process_exit(int owner_pid);
int window_manager_terminal_output(int writer_pid, const void* data,
                                   uint32_t length);
int window_manager_terminal_read(int owner_pid, uint32_t user_buffer,
                                 uint32_t length);

#endif
