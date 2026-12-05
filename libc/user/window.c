#include <errno.h>
#include <graphics.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <window.h>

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

/* Cache the system 8x16 font and raster text into a framebuffer. */
static uint8_t system_font[256 * 16];
static int system_font_loaded;

/* Draw NUL-terminated text, with newline and carriage-return handling. */
int window_draw_text(void* pixels, const struct framebuffer_info* info,
                     int32_t x, int32_t y, const char* text,
                     uint8_t red, uint8_t green, uint8_t blue) {
    if (!pixels || !info || !text || !info->width || !info->height ||
        (info->bpp != 24 && info->bpp != 32)) {
        errno = EINVAL;
        return -1;
    }
    if (!system_font_loaded) {
        if (framebuffer_get_font(system_font, sizeof(system_font)) < 0) {
            return -1;
        }
        system_font_loaded = 1;
    }

    int32_t origin_x = x;
    for (const uint8_t* character = (const uint8_t*)text; *character;
         character++) {
        if (*character == '\n') {
            x = origin_x;
            y += 16;
            continue;
        }
        if (*character == '\r') {
            continue;
        }
        const uint8_t* glyph = system_font + (uint32_t)*character * 16;
        for (uint32_t row = 0; row < 16; row++) {
            for (uint32_t column = 0; column < 8; column++) {
                if (!(glyph[row] & (0x80 >> column))) {
                    continue;
                }
                int32_t pixel_x = x + (int32_t)column;
                int32_t pixel_y = y + (int32_t)row;
                if (pixel_x >= 0 && pixel_y >= 0 &&
                    (uint32_t)pixel_x < info->width &&
                    (uint32_t)pixel_y < info->height &&
                    !framebuffer_put_pixel(pixels, info,
                        (uint32_t)pixel_x, (uint32_t)pixel_y,
                        red, green, blue)) {
                    errno = EINVAL;
                    return -1;
                }
            }
        }
        x += 8;
    }
    return 0;
}
