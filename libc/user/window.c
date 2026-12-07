#include <errno.h>
#include <graphics.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <window.h>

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
