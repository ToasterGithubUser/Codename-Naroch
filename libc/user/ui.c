#include <errno.h>
#include <graphics.h>
#include <input.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <window.h>
#include <ui.h>

#define UI_DIALOG_WIDTH 440U
#define UI_DIALOG_HEIGHT 190U
#define UI_DOUBLE_CLICK_MS 600U
#define UI_TEXT_LINE_LENGTH 48U
#define UI_TEXT_MAX_LINES 5U

static int app_window_valid(const app_window_t* window) {
    if (!window || !window->id || !window->pixels || !window->length) {
        errno = EINVAL;
        return 0;
    }
    return 1;
}

int app_window_open(app_window_t* window, const char* title,
                    int32_t x, int32_t y,
                    uint32_t width, uint32_t height) {
    if (!window || !title || !width || !height) {
        errno = EINVAL;
        return -1;
    }
    memset(window, 0, sizeof(*window));

    struct framebuffer_info display;
    if (framebuffer_get_info(&display) < 0) {
        return -1;
    }
    if (display.bpp != 24 && display.bpp != 32) {
        errno = EINVAL;
        return -1;
    }

    uint64_t pitch = (uint64_t)width * (display.bpp / 8);
    if (pitch > UINT32_MAX) {
        errno = EINVAL;
        return -1;
    }
    uint64_t length = pitch * height;
    if (length > UINT32_MAX) {
        errno = EINVAL;
        return -1;
    }

    uint8_t* pixels = (uint8_t*)malloc((size_t)length);
    if (!pixels) {
        return -1;
    }
    memset(pixels, 0, (size_t)length);

    uint32_t window_id;
    if (window_create(title, x, y, width, height, &window_id) < 0) {
        free(pixels);
        return -1;
    }

    window->id = window_id;
    window->pixels = pixels;
    window->length = (size_t)length;
    window->surface = display;
    window->surface.width = width;
    window->surface.height = height;
    window->surface.pitch = (uint32_t)pitch;
    window->surface.buffer_size = (uint32_t)length;
    return 0;
}

int app_window_close(app_window_t* window) {
    if (!app_window_valid(window)) {
        return -1;
    }
    if (window_destroy(window->id) < 0) {
        return -1;
    }
    free(window->pixels);
    memset(window, 0, sizeof(*window));
    return 0;
}

int app_window_present(app_window_t* window) {
    if (!app_window_valid(window)) {
        return -1;
    }
    return window_present(window->id, window->pixels, window->length);
}

int app_window_present_rect(app_window_t* window, uint32_t x, uint32_t y,
                            uint32_t width, uint32_t height) {
    if (!app_window_valid(window)) {
        return -1;
    }
    return window_present_rect(window->id, window->pixels, window->length,
                               x, y, width, height);
}

int app_window_clear(app_window_t* window, graphics_color_t color) {
    if (!app_window_valid(window)) {
        return -1;
    }
    return graphics_clear(window->pixels, &window->surface, color);
}

int app_window_fill_rect(app_window_t* window, int32_t x, int32_t y,
                         uint32_t width, uint32_t height,
                         graphics_color_t color) {
    if (!app_window_valid(window)) {
        return -1;
    }
    return graphics_fill_rect(window->pixels, &window->surface,
                              x, y, width, height, color);
}

int app_window_draw_rect(app_window_t* window, int32_t x, int32_t y,
                         uint32_t width, uint32_t height,
                         graphics_color_t color) {
    if (!app_window_valid(window)) {
        return -1;
    }
    return graphics_draw_rect(window->pixels, &window->surface,
                              x, y, width, height, color);
}

int app_window_draw_line(app_window_t* window,
                         int32_t x0, int32_t y0, int32_t x1, int32_t y1,
                         graphics_color_t color) {
    if (!app_window_valid(window)) {
        return -1;
    }
    return graphics_draw_line(window->pixels, &window->surface,
                              x0, y0, x1, y1, color);
}

int app_window_draw_text(app_window_t* window, int32_t x, int32_t y,
                         const char* text, graphics_color_t color) {
    if (!app_window_valid(window)) {
        return -1;
    }
    return window_draw_text(window->pixels, &window->surface, x, y, text,
                            color.red, color.green, color.blue);
}

static int ui_desktop_valid(const ui_desktop_t* desktop) {
    if (!desktop || !desktop->window.id || !desktop->window.pixels) {
        errno = EINVAL;
        return 0;
    }
    return 1;
}

static int ui_draw_wrapped_message(app_window_t* window,
                                   const char* message,
                                   int32_t x, int32_t y,
                                   uint32_t max_columns,
                                   uint32_t max_lines,
                                   graphics_color_t color) {
    const char* cursor = message;
    char line[UI_TEXT_LINE_LENGTH + 1];
    if (max_columns > UI_TEXT_LINE_LENGTH) {
        max_columns = UI_TEXT_LINE_LENGTH;
    }

    for (uint32_t row = 0; row < max_lines && *cursor; row++) {
        uint32_t length = 0;
        while (*cursor == ' ' || *cursor == '\t') {
            cursor++;
        }
        while (*cursor && *cursor != '\n' && length < max_columns) {
            line[length++] = *cursor++;
        }
        if (length == max_columns && *cursor && *cursor != '\n') {
            uint32_t break_at = length;
            while (break_at && line[break_at - 1] != ' ') {
                break_at--;
            }
            if (break_at) {
                cursor -= length - break_at;
                length = break_at - 1;
            }
        }
        if (*cursor == '\n') {
            cursor++;
        }
        line[length] = '\0';
        if (app_window_draw_text(window, x, y + (int32_t)row * 18,
                                 line, color) < 0) {
            return -1;
        }
    }
    return 0;
}

static ui_dialog_result_t ui_close_dialog(app_window_t* window,
                                          ui_dialog_result_t result) {
    if (app_window_close(window) < 0) {
        return UI_DIALOG_ERROR;
    }
    return result;
}

ui_dialog_result_t ui_message_box(const char* title, const char* message,
                                  ui_message_type_t type) {
    if (!title || !message ||
        type < UI_MESSAGE_INFORMATION || type > UI_MESSAGE_CONFIRMATION) {
        errno = EINVAL;
        return UI_DIALOG_ERROR;
    }

    struct framebuffer_info display;
    if (framebuffer_get_info(&display) < 0) {
        return UI_DIALOG_ERROR;
    }
    uint32_t width = display.width < UI_DIALOG_WIDTH + 32
        ? display.width - 32 : UI_DIALOG_WIDTH;
    if (display.width <= 32 || width < 280 ||
        display.height < UI_DIALOG_HEIGHT + 48) {
        errno = EINVAL;
        return UI_DIALOG_ERROR;
    }

    uint32_t height = UI_DIALOG_HEIGHT;
    int32_t x = (int32_t)((display.width - width) / 2);
    int32_t y = (int32_t)((display.height - height) / 2);
    app_window_t window = {0};
    if (app_window_open(&window, title, x, y, width, height) < 0) {
        return UI_DIALOG_ERROR;
    }

    graphics_color_t background = graphics_rgb(246, 246, 242);
    graphics_color_t text = graphics_rgb(32, 34, 38);
    graphics_color_t accent = type == UI_MESSAGE_ERROR
        ? graphics_rgb(190, 48, 48)
        : type == UI_MESSAGE_WARNING
            ? graphics_rgb(196, 128, 24)
            : graphics_rgb(48, 105, 174);
    graphics_color_t button = graphics_rgb(58, 102, 160);
    graphics_color_t white = GRAPHICS_WHITE;
    if (app_window_clear(&window, background) < 0 ||
        app_window_fill_rect(&window, 0, 0, width, 6, accent) < 0 ||
        app_window_fill_rect(&window, 20, 32, 42, 42, accent) < 0 ||
        app_window_draw_text(&window, 36, 44,
            type == UI_MESSAGE_INFORMATION ? "i" :
            type == UI_MESSAGE_CONFIRMATION ? "?" : "!",
            white) < 0 ||
        ui_draw_wrapped_message(&window, message, 82, 34,
                                (width - 100) / 8, 5, text) < 0) {
        app_window_close(&window);
        return UI_DIALOG_ERROR;
    }

    uint32_t button_y = height - 42;
    uint32_t ok_x = width - 104;
    if (app_window_fill_rect(&window, (int32_t)ok_x, (int32_t)button_y,
                             84, 28, button) < 0 ||
        app_window_draw_text(&window, (int32_t)ok_x + 28,
                             (int32_t)button_y + 7, "OK", white) < 0) {
        app_window_close(&window);
        return UI_DIALOG_ERROR;
    }
    uint32_t cancel_x = width - 198;
    if (type == UI_MESSAGE_CONFIRMATION &&
        (app_window_draw_rect(&window, (int32_t)cancel_x,
                              (int32_t)button_y, 84, 28, accent) < 0 ||
         app_window_draw_text(&window, (int32_t)cancel_x + 20,
                              (int32_t)button_y + 7, "Cancel", text) < 0)) {
        app_window_close(&window);
        return UI_DIALOG_ERROR;
    }
    if (app_window_present(&window) < 0) {
        app_window_close(&window);
        return UI_DIALOG_ERROR;
    }

    struct timespec delay = {0, 10000000};
    for (;;) {
        struct key_event key;
        int key_result;
        while ((key_result = key_poll(&key)) == 1) {
            if (key.pressed && key.key == KEY_ESCAPE) {
                return ui_close_dialog(&window, UI_DIALOG_CANCEL);
            }
            if (key.pressed && (key.key == KEY_ENTER || key.key == KEY_SPACE)) {
                return ui_close_dialog(&window, UI_DIALOG_OK);
            }
        }
        if (key_result < 0) {
            app_window_close(&window);
            return UI_DIALOG_ERROR;
        }

        window_event_t event;
        int event_result;
        while ((event_result = window_poll_event(&event)) == 1) {
            if (event.type == WINDOW_EVENT_CLOSE) {
                return ui_close_dialog(&window, UI_DIALOG_CANCEL);
            }
            if (event.type != WINDOW_EVENT_MOUSE_BUTTON || event.pressed) {
                continue;
            }
            if (event.y >= (int32_t)button_y &&
                event.y < (int32_t)button_y + 28 &&
                event.x >= (int32_t)ok_x &&
                event.x < (int32_t)ok_x + 84) {
                return ui_close_dialog(&window, UI_DIALOG_OK);
            }
            if (type == UI_MESSAGE_CONFIRMATION &&
                event.y >= (int32_t)button_y &&
                event.y < (int32_t)button_y + 28 &&
                event.x >= (int32_t)cancel_x &&
                event.x < (int32_t)cancel_x + 84) {
                return ui_close_dialog(&window, UI_DIALOG_CANCEL);
            }
        }
        if (event_result < 0) {
            app_window_close(&window);
            return UI_DIALOG_ERROR;
        }
        if (nanosleep(&delay, 0) < 0) {
            app_window_close(&window);
            return UI_DIALOG_ERROR;
        }
    }
}

ui_dialog_result_t ui_error_window(const char* title, const char* message) {
    return ui_message_box(title, message, UI_MESSAGE_ERROR);
}

static int ui_draw_shortcut(ui_desktop_t* desktop, size_t index) {
    const ui_desktop_shortcut_t* shortcut = &desktop->shortcuts[index];
    graphics_color_t selection = graphics_rgb(95, 137, 190);
    graphics_color_t white = GRAPHICS_WHITE;
    if (desktop->has_selection && desktop->selected_shortcut == index) {
        if (app_window_fill_rect(&desktop->window, shortcut->x, shortcut->y,
                                 UI_SHORTCUT_WIDTH, UI_SHORTCUT_HEIGHT,
                                 selection) < 0) {
            return -1;
        }
    }
    if (app_window_fill_rect(&desktop->window, shortcut->x + 12,
                             shortcut->y + 4, 48, 48, shortcut->color) < 0 ||
        app_window_draw_rect(&desktop->window, shortcut->x + 12,
                             shortcut->y + 4, 48, 48, white) < 0) {
        return -1;
    }
    char icon[2] = {shortcut->label[0], '\0'};
    if (app_window_draw_text(&desktop->window, shortcut->x + 31,
                             shortcut->y + 20, icon, white) < 0) {
        return -1;
    }

    size_t label_length = strlen(shortcut->label);
    if (label_length <= 9) {
        return app_window_draw_text(
            &desktop->window,
            shortcut->x + (int32_t)(UI_SHORTCUT_WIDTH - label_length * 8) / 2,
            shortcut->y + 61, shortcut->label, white);
    }

    char line[10];
    for (size_t row = 0; row < 3; row++) {
        size_t start = row * 9;
        if (start >= label_length) {
            break;
        }
        size_t length = label_length - start;
        if (length > 9) length = 9;
        memcpy(line, shortcut->label + start, length);
        line[length] = '\0';
        if (app_window_draw_text(&desktop->window, shortcut->x + 2,
                                 shortcut->y + 60 + (int32_t)row * 14,
                                 line, white) < 0) {
            return -1;
        }
    }
    return 0;
}

int ui_desktop_open_ex(ui_desktop_t* desktop, const char* title,
                       int32_t x, int32_t y,
                       uint32_t width, uint32_t height,
                       int title_hide) {
    if (!desktop || !title || width < UI_SHORTCUT_WIDTH + 24 ||
        height < UI_SHORTCUT_HEIGHT + 50) {
        errno = EINVAL;
        return -1;
    }
    memset(desktop, 0, sizeof(*desktop));
    desktop->title_hide = title_hide ? 1 : 0;
    if (app_window_open(&desktop->window, title, x, y, width, height) < 0) {
        return -1;
    }
    if (ui_desktop_render(desktop) < 0) {
        app_window_close(&desktop->window);
        return -1;
    }
    return 0;
}


int ui_desktop_add_shortcut(ui_desktop_t* desktop, const char* label,
                            const char* executable, int32_t x, int32_t y,
                            graphics_color_t color, size_t* shortcut_index) {
    if (!ui_desktop_valid(desktop) || !label || !executable ||
        !shortcut_index || x < 0 || y < 0 ||
        (uint32_t)x > desktop->window.surface.width - UI_SHORTCUT_WIDTH ||
        (uint32_t)y > desktop->window.surface.height - UI_SHORTCUT_HEIGHT) {
        errno = EINVAL;
        return -1;
    }
    size_t label_length = strlen(label);
    size_t executable_length = strlen(executable);
    if (!label_length || label_length >= UI_SHORTCUT_LABEL_LENGTH ||
        !executable_length || executable_length >= UI_SHORTCUT_PATH_LENGTH ||
        desktop->shortcut_count == UI_DESKTOP_MAX_SHORTCUTS) {
        errno = EINVAL;
        return -1;
    }

    size_t index = desktop->shortcut_count++;
    ui_desktop_shortcut_t* shortcut = &desktop->shortcuts[index];
    shortcut->x = x;
    shortcut->y = y;
    shortcut->color = color;
    memcpy(shortcut->label, label, label_length + 1);
    memcpy(shortcut->executable, executable, executable_length + 1);
    *shortcut_index = index;
    return ui_desktop_render(desktop);
}

int ui_desktop_render(ui_desktop_t* desktop) {
    if (!ui_desktop_valid(desktop)) {
        return -1;
    }
    graphics_color_t upper = graphics_rgb(70, 105, 154);
    graphics_color_t lower = graphics_rgb(31, 54, 91);
    graphics_color_t white = GRAPHICS_WHITE;
    if (graphics_fill_gradient(desktop->window.pixels,
                               &desktop->window.surface,
                               upper, lower, 1) < 0) {
        return -1;
    }
    if (!desktop->title_hide) {
        if (app_window_draw_text(&desktop->window, 16, 12,
                                 "Naroch desktop", white) < 0 ||
            app_window_draw_text(&desktop->window, 16, 32,
                                 "Double-click an icon to open it.", white) < 0) {
            return -1;
        }
    }
    for (size_t i = 0; i < desktop->shortcut_count; i++) {
        if (ui_draw_shortcut(desktop, i) < 0) {
            return -1;
        }
    }
    return app_window_present(&desktop->window);
}



static int ui_desktop_shortcut_at(const ui_desktop_t* desktop,
                                  int32_t x, int32_t y) {
    for (size_t i = 0; i < desktop->shortcut_count; i++) {
        const ui_desktop_shortcut_t* shortcut = &desktop->shortcuts[i];
        if (x >= shortcut->x && y >= shortcut->y &&
            x - shortcut->x < (int32_t)UI_SHORTCUT_WIDTH &&
            y - shortcut->y < (int32_t)UI_SHORTCUT_HEIGHT) {
            return (int)i;
        }
    }
    return -1;
}

static int ui_monotonic_milliseconds(uint32_t* milliseconds) {
    struct timespec now;
    if (!milliseconds || clock_gettime(CLOCK_MONOTONIC, &now) < 0) {
        return 0;
    }
    *milliseconds = (uint32_t)now.tv_sec * 1000U +
        (uint32_t)now.tv_nsec / 1000000U;
    return 1;
}

ui_desktop_result_t ui_desktop_poll(ui_desktop_t* desktop,
                                    size_t* shortcut_index) {
    if (!ui_desktop_valid(desktop) || !shortcut_index) {
        errno = EINVAL;
        return UI_DESKTOP_ERROR;
    }

    struct key_event key;
    int key_result;
    while ((key_result = key_poll(&key)) == 1) {
        if (key.pressed && key.key == KEY_ESCAPE) {
            return UI_DESKTOP_CLOSED;
        }
    }
    if (key_result < 0) {
        return UI_DESKTOP_ERROR;
    }

    window_event_t event;
    int event_result;
    while ((event_result = window_poll_event(&event)) == 1) {
        if (event.type == WINDOW_EVENT_CLOSE) {
            return UI_DESKTOP_CLOSED;
        }
        if (event.type != WINDOW_EVENT_MOUSE_BUTTON || event.pressed) {
            continue;
        }

        int hit = ui_desktop_shortcut_at(desktop, event.x, event.y);
        if (hit < 0) {
            continue;
        }
        size_t index = (size_t)hit;
        uint32_t now;
        if (!ui_monotonic_milliseconds(&now)) {
            return UI_DESKTOP_ERROR;
        }
        if (desktop->has_previous_click &&
            desktop->previous_click_shortcut == index &&
            now - desktop->previous_click_ms <= UI_DOUBLE_CLICK_MS) {
            desktop->has_previous_click = 0;
            *shortcut_index = index;
            return UI_DESKTOP_SHORTCUT_ACTIVATED;
        }

        desktop->selected_shortcut = index;
        desktop->has_selection = 1;
        desktop->previous_click_shortcut = index;
        desktop->previous_click_ms = now;
        desktop->has_previous_click = 1;
        if (ui_desktop_render(desktop) < 0) {
            return UI_DESKTOP_ERROR;
        }
        *shortcut_index = index;
        return UI_DESKTOP_SHORTCUT_SELECTED;
    }
    if (event_result < 0) {
        return UI_DESKTOP_ERROR;
    }
    return UI_DESKTOP_IDLE;
}

pid_t ui_desktop_launch_shortcut(const ui_desktop_t* desktop,
                                 size_t shortcut_index) {
    if (!ui_desktop_valid(desktop) ||
        shortcut_index >= desktop->shortcut_count) {
        errno = EINVAL;
        return -1;
    }
    char* arguments[] = {
        (char*)desktop->shortcuts[shortcut_index].executable,
        0
    };
    return spawn(desktop->shortcuts[shortcut_index].executable, arguments);
}

int ui_desktop_close(ui_desktop_t* desktop) {
    if (!ui_desktop_valid(desktop)) {
        return -1;
    }
    if (app_window_close(&desktop->window) < 0) {
        return -1;
    }
    memset(desktop, 0, sizeof(*desktop));
    return 0;
}
