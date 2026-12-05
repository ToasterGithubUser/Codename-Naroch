#ifndef _GRAPHICS_H
#define _GRAPHICS_H 1

#include <stddef.h>
#include <stdint.h>

/* Framebuffer geometry, packed-pixel metadata, and drawing API. */
struct framebuffer_info {
    uint32_t width;
    uint32_t height;
    uint32_t pitch;
    uint32_t bpp;
    uint32_t buffer_size;
    uint32_t red_position;
    uint32_t red_size;
    uint32_t green_position;
    uint32_t green_size;
    uint32_t blue_position;
    uint32_t blue_size;
};

struct framebuffer_rect {
    uint32_t x;
    uint32_t y;
    uint32_t width;
    uint32_t height;
};

/* Portable 8-bit RGB color used by the user-space raster helpers. */
typedef struct {
    uint8_t red;
    uint8_t green;
    uint8_t blue;
} graphics_color_t;

static inline graphics_color_t graphics_rgb(uint8_t red, uint8_t green,
                                             uint8_t blue) {
    graphics_color_t color = {red, green, blue};
    return color;
}

#define GRAPHICS_BLACK   graphics_rgb(0, 0, 0)
#define GRAPHICS_WHITE   graphics_rgb(255, 255, 255)
#define GRAPHICS_RED     graphics_rgb(255, 0, 0)
#define GRAPHICS_GREEN   graphics_rgb(0, 255, 0)
#define GRAPHICS_BLUE    graphics_rgb(0, 0, 255)
#define GRAPHICS_YELLOW  graphics_rgb(255, 255, 0)
#define GRAPHICS_CYAN    graphics_rgb(0, 255, 255)
#define GRAPHICS_MAGENTA graphics_rgb(255, 0, 255)

#ifdef __cplusplus
extern "C" {
#endif

int framebuffer_get_info(struct framebuffer_info* info);
int framebuffer_get_font(uint8_t* font, size_t length);
int framebuffer_present(const void* pixels, size_t length);
int framebuffer_present_rect(const void* pixels, size_t length,
                             uint32_t x, uint32_t y,
                             uint32_t width, uint32_t height);

/*
 * Draw into a caller-owned packed-pixel buffer. The drawing helpers clip
 * shapes to the surface and return 0 on success or -1 with errno on failure.
 * A gradient is horizontal when vertical is zero, otherwise vertical.
 */
int graphics_clear(void* pixels, const struct framebuffer_info* info,
                   graphics_color_t color);
int graphics_fill_rect(void* pixels, const struct framebuffer_info* info,
                       int32_t x, int32_t y, uint32_t width, uint32_t height,
                       graphics_color_t color);
int graphics_draw_rect(void* pixels, const struct framebuffer_info* info,
                       int32_t x, int32_t y, uint32_t width, uint32_t height,
                       graphics_color_t color);
int graphics_draw_line(void* pixels, const struct framebuffer_info* info,
                       int32_t x0, int32_t y0, int32_t x1, int32_t y1,
                       graphics_color_t color);
int graphics_fill_gradient(void* pixels,
                           const struct framebuffer_info* info,
                           graphics_color_t start, graphics_color_t end,
                           int vertical);

#ifdef __cplusplus
}
#endif

static inline uint32_t framebuffer_channel(uint8_t value, uint32_t size) {
    if (!size || size > 32) {
        return 0;
    }
    uint64_t maximum = size == 32 ? 0xFFFFFFFFULL : (1ULL << size) - 1;
    return (uint32_t)(((uint64_t)value * maximum + 127) / 255);
}

/* Scale 8-bit channels and pack RGB values according to framebuffer layout. */
static inline int framebuffer_put_pixel(
    void* buffer, const struct framebuffer_info* info,
    uint32_t x, uint32_t y, uint8_t red, uint8_t green, uint8_t blue) {
    if (!buffer || !info || x >= info->width || y >= info->height ||
        (info->bpp != 24 && info->bpp != 32) ||
        info->red_position >= 32 || info->green_position >= 32 ||
        info->blue_position >= 32 ||
        info->red_position >= info->bpp ||
        info->green_position >= info->bpp ||
        info->blue_position >= info->bpp ||
        info->red_size > info->bpp - info->red_position ||
        info->green_size > info->bpp - info->green_position ||
        info->blue_size > info->bpp - info->blue_position) {
        return 0;
    }

    uint32_t bytes_per_pixel = info->bpp / 8;
    uint64_t offset = (uint64_t)y * info->pitch +
        (uint64_t)x * bytes_per_pixel;
    if (offset + bytes_per_pixel > info->buffer_size) {
        return 0;
    }

    uint32_t pixel =
        (framebuffer_channel(red, info->red_size) << info->red_position) |
        (framebuffer_channel(green, info->green_size) << info->green_position) |
        (framebuffer_channel(blue, info->blue_size) << info->blue_position);
    uint8_t* destination = (uint8_t*)buffer + (size_t)offset;
    for (uint32_t byte = 0; byte < bytes_per_pixel; byte++) {
        destination[byte] = (uint8_t)(pixel >> (byte * 8));
    }
    return 1;
}

#endif
