#ifndef _GRAPHICS_H
#define _GRAPHICS_H 1

#include <stddef.h>
#include <stdint.h>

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

#ifdef __cplusplus
extern "C" {
#endif

int framebuffer_get_info(struct framebuffer_info* info);
int framebuffer_get_font(uint8_t* font, size_t length);
int framebuffer_present(const void* pixels, size_t length);
int framebuffer_present_rect(const void* pixels, size_t length,
                             uint32_t x, uint32_t y,
                             uint32_t width, uint32_t height);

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
