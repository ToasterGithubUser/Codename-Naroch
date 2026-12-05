#include <errno.h>
#include <graphics.h>
#include <stdint.h>
#include <string.h>

int errno;

static int pixel_is(const uint8_t* pixels,
                    const struct framebuffer_info* surface,
                    uint32_t x, uint32_t y,
                    uint8_t red, uint8_t green, uint8_t blue) {
    uint32_t bytes_per_pixel = surface->bpp / 8;
    uint32_t offset = y * surface->pitch + x * bytes_per_pixel;
    return pixels[offset] == blue &&
        pixels[offset + 1] == green &&
        pixels[offset + 2] == red &&
        (bytes_per_pixel == 3 || pixels[offset + 3] == 0);
}

int main(void) {
    uint8_t pixels[8 * 8 * 4];
    uint8_t rgb_pixels[8 * 8 * 3];
    struct framebuffer_info surface = {
        .width = 8,
        .height = 8,
        .pitch = 8 * 4,
        .bpp = 32,
        .buffer_size = sizeof(pixels),
        .red_position = 16,
        .red_size = 8,
        .green_position = 8,
        .green_size = 8,
        .blue_position = 0,
        .blue_size = 8
    };
    graphics_color_t black = GRAPHICS_BLACK;
    graphics_color_t red = GRAPHICS_RED;
    graphics_color_t green = GRAPHICS_GREEN;
    graphics_color_t blue = GRAPHICS_BLUE;

    memset(pixels, 0xFF, sizeof(pixels));
    if (graphics_clear(pixels, &surface, black) < 0 ||
        !pixel_is(pixels, &surface, 0, 0, 0, 0, 0) ||
        graphics_fill_rect(pixels, &surface, -1, 1, 3, 2, red) < 0 ||
        !pixel_is(pixels, &surface, 0, 1, 255, 0, 0) ||
        !pixel_is(pixels, &surface, 1, 2, 255, 0, 0) ||
        !pixel_is(pixels, &surface, 2, 1, 0, 0, 0)) {
        return 1;
    }

    if (graphics_draw_rect(pixels, &surface, 2, 2, 4, 4, blue) < 0 ||
        !pixel_is(pixels, &surface, 2, 2, 0, 0, 255) ||
        !pixel_is(pixels, &surface, 5, 3, 0, 0, 255) ||
        !pixel_is(pixels, &surface, 3, 3, 0, 0, 0)) {
        return 2;
    }

    if (graphics_draw_line(pixels, &surface, -1, -1, 7, 7, green) < 0 ||
        !pixel_is(pixels, &surface, 0, 0, 0, 255, 0) ||
        !pixel_is(pixels, &surface, 7, 7, 0, 255, 0) ||
        graphics_draw_line(pixels, &surface, INT32_MIN, 4, INT32_MAX, 4,
                           green) < 0 ||
        !pixel_is(pixels, &surface, 0, 4, 0, 255, 0) ||
        !pixel_is(pixels, &surface, 7, 4, 0, 255, 0)) {
        return 3;
    }

    if (graphics_fill_gradient(pixels, &surface, black,
                               graphics_rgb(255, 255, 255), 1) < 0 ||
        !pixel_is(pixels, &surface, 3, 0, 0, 0, 0) ||
        !pixel_is(pixels, &surface, 3, 7, 255, 255, 255)) {
        return 4;
    }

    struct framebuffer_info surface24 = surface;
    surface24.bpp = 24;
    surface24.pitch = 8 * 3;
    surface24.buffer_size = sizeof(rgb_pixels);
    if (graphics_clear(rgb_pixels, &surface24, black) < 0 ||
        graphics_fill_rect(rgb_pixels, &surface24, 7, 7, 1, 1, blue) < 0 ||
        !pixel_is(rgb_pixels, &surface24, 7, 7, 0, 0, 255)) {
        return 5;
    }

    errno = 0;
    if (graphics_fill_rect(pixels, 0, 0, 0, 1, 1, red) != -1 ||
        errno != EINVAL) {
        return 6;
    }
    return 0;
}
