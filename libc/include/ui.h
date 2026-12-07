#ifndef _UI_H
#define _UI_H 1

#include <stddef.h>
#include <stdint.h>
#include <graphics.h>
#include <sys/types.h>
#include <window.h>

/* Message-box styles share one small, blocking, keyboard/mouse-driven API. */
typedef enum {
    UI_MESSAGE_INFORMATION = 0,
    UI_MESSAGE_WARNING = 1,
    UI_MESSAGE_ERROR = 2,
    UI_MESSAGE_CONFIRMATION = 3
} ui_message_type_t;

typedef enum {
    UI_DIALOG_ERROR = -1,
    UI_DIALOG_CANCEL = 0,
    UI_DIALOG_OK = 1
} ui_dialog_result_t;

/*
 * A desktop shortcut is a clickable icon in a ui_desktop_t surface. Coordinates
 * are relative to the window's client area; executable is passed to spawn().
 */
#define UI_DESKTOP_MAX_SHORTCUTS 12
#define UI_SHORTCUT_LABEL_LENGTH 28
#define UI_SHORTCUT_PATH_LENGTH 96
#define UI_SHORTCUT_WIDTH 76
#define UI_SHORTCUT_HEIGHT 108

typedef struct {
    int32_t x;
    int32_t y;
    graphics_color_t color;
    char label[UI_SHORTCUT_LABEL_LENGTH];
    char executable[UI_SHORTCUT_PATH_LENGTH];
} ui_desktop_shortcut_t;

/* Caller-owned desktop state; initialize it with {0} before opening. */
typedef struct {
    app_window_t window;
    ui_desktop_shortcut_t shortcuts[UI_DESKTOP_MAX_SHORTCUTS];
    size_t shortcut_count;
    size_t selected_shortcut;
    size_t previous_click_shortcut;
    uint32_t previous_click_ms;
    int has_selection;
    int has_previous_click;
    int title_hide;
} ui_desktop_t;

typedef enum {
    UI_DESKTOP_ERROR = -1,
    UI_DESKTOP_IDLE = 0,
    UI_DESKTOP_SHORTCUT_SELECTED = 1,
    UI_DESKTOP_SHORTCUT_ACTIVATED = 2,
    UI_DESKTOP_CLOSED = 3
} ui_desktop_result_t;

#ifdef __cplusplus
extern "C" {
#endif

/* Show a standard message window; Enter/OK accepts, Escape/window-close cancels. */
ui_dialog_result_t ui_message_box(const char* title, const char* message,
                                  ui_message_type_t type);
/* Convenience wrapper for the common error-dialog style. */
ui_dialog_result_t ui_error_window(const char* title, const char* message);

/*
 * Open and draw a reusable desktop surface. Adding an icon redraws the desktop;
 * a first click selects it and a second click within 600 ms activates it.
 */
int ui_desktop_open_ex(ui_desktop_t* desktop, const char* title,
                       int32_t x, int32_t y,
                       uint32_t width, uint32_t height,
                       int title_hide);

#define _UI_DESKTOP_OPEN_6(desktop, title, x, y, width, height) \
    ui_desktop_open_ex((desktop), (title), (x), (y), (width), (height), 0)

#define _UI_DESKTOP_OPEN_7(desktop, title, x, y, width, height, title_hide) \
    ui_desktop_open_ex((desktop), (title), (x), (y), (width), (height), (title_hide))

#define _GET_UI_DESKTOP_OPEN_MACRO(_1, _2, _3, _4, _5, _6, _7, NAME, ...) NAME

#define ui_desktop_open(...) \
    _GET_UI_DESKTOP_OPEN_MACRO(__VA_ARGS__, _UI_DESKTOP_OPEN_7, _UI_DESKTOP_OPEN_6)(__VA_ARGS__)


int ui_desktop_add_shortcut(ui_desktop_t* desktop, const char* label,
                            const char* executable, int32_t x, int32_t y,
                            graphics_color_t color, size_t* shortcut_index);
int ui_desktop_render(ui_desktop_t* desktop);
/* Polls keyboard/window events and returns one of ui_desktop_result_t. */
ui_desktop_result_t ui_desktop_poll(ui_desktop_t* desktop,
                                    size_t* shortcut_index);
/* Spawn the selected shortcut; its parent should waitpid() to reap the child. */
pid_t ui_desktop_launch_shortcut(const ui_desktop_t* desktop,
                                 size_t shortcut_index);
int ui_desktop_close(ui_desktop_t* desktop);

#ifdef __cplusplus
}
#endif

#endif
