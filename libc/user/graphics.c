#include <errno.h>
#include <graphics.h>
#include <stdint.h>

static int graphics_surface_valid(
    const void* pixels, const struct framebuffer_info* info) {
    if (!pixels || !info || !info->width || !info->height ||
        (info->bpp != 24 && info->bpp != 32)) {
        errno = EINVAL;
        return 0;
    }

    uint64_t row_size = (uint64_t)info->width * (info->bpp / 8);
    uint64_t required_size = (uint64_t)info->pitch * info->height;
    if (row_size > info->pitch || required_size > info->buffer_size) {
        errno = EINVAL;
        return 0;
    }
    return 1;
}

int graphics_clear(void* pixels, const struct framebuffer_info* info,
                   graphics_color_t color) {
    return graphics_fill_rect(pixels, info, 0, 0, info ? info->width : 0,
                              info ? info->height : 0, color);
}

int graphics_fill_rect(void* pixels, const struct framebuffer_info* info,
                       int32_t x, int32_t y, uint32_t width, uint32_t height,
                       graphics_color_t color) {
    if (!graphics_surface_valid(pixels, info)) {
        return -1;
    }
    if (!width || !height) {
        return 0;
    }

    int64_t left = x;
    int64_t top = y;
    int64_t right = left + width;
    int64_t bottom = top + height;
    if (left < 0) {
        left = 0;
    }
    if (top < 0) {
        top = 0;
    }
    if (right > info->width) {
        right = info->width;
    }
    if (bottom > info->height) {
        bottom = info->height;
    }
    if (left >= right || top >= bottom) {
        return 0;
    }

    for (int64_t row = top; row < bottom; row++) {
        for (int64_t column = left; column < right; column++) {
            if (!framebuffer_put_pixel(
                    pixels, info, (uint32_t)column, (uint32_t)row,
                    color.red, color.green, color.blue)) {
                errno = EINVAL;
                return -1;
            }
        }
    }
    return 0;
}

int graphics_draw_rect(void* pixels, const struct framebuffer_info* info,
                       int32_t x, int32_t y, uint32_t width, uint32_t height,
                       graphics_color_t color) {
    if (!graphics_surface_valid(pixels, info)) {
        return -1;
    }
    if (info->width > INT32_MAX || info->height > INT32_MAX) {
        errno = EINVAL;
        return -1;
    }
    if (!width || !height) {
        return 0;
    }
    if (graphics_fill_rect(pixels, info, x, y, width, 1, color) < 0) {
        return -1;
    }
    int64_t bottom = (int64_t)y + height - 1;
    if (height > 1 && bottom <= INT32_MAX &&
        graphics_fill_rect(pixels, info, x, (int32_t)bottom,
                           width, 1, color) < 0) {
        return -1;
    }
    if (height > 2) {
        uint32_t inner_height = height - 2;
        int64_t inner_y = (int64_t)y + 1;
        if (inner_y <= INT32_MAX) {
            if (graphics_fill_rect(pixels, info, x, (int32_t)inner_y, 1,
                                   inner_height, color) < 0) {
                return -1;
            }
            int64_t right = (int64_t)x + width - 1;
            if (width > 1 && right <= INT32_MAX &&
                graphics_fill_rect(pixels, info, (int32_t)right,
                                   (int32_t)inner_y, 1,
                                   inner_height, color) < 0) {
                return -1;
            }
        }
    }
    return 0;
}

static uint32_t line_outcode(int64_t x, int64_t y,
                             int64_t right, int64_t bottom) {
    uint32_t code = 0;
    if (x < 0) {
        code |= 1;
    } else if (x > right) {
        code |= 2;
    }
    if (y < 0) {
        code |= 4;
    } else if (y > bottom) {
        code |= 8;
    }
    return code;
}

static uint64_t unsigned_mul_div(uint64_t value, uint64_t numerator,
                                uint64_t denominator) {
    uint64_t quotient = 0;
    uint64_t remainder = 0;
    for (int bit = 63; bit >= 0; bit--) {
        uint64_t partial = remainder * 2 +
            (((value >> bit) & 1) ? numerator : 0);
        uint64_t digit = 0;
        while (partial >= denominator) {
            partial -= denominator;
            digit++;
        }
        quotient = quotient * 2 + digit;
        remainder = partial;
    }
    return quotient;
}

static int64_t multiply_divide(int64_t value, int64_t numerator,
                               int64_t denominator) {
    int negative = (value < 0) ^ (numerator < 0) ^ (denominator < 0);
    uint64_t value_magnitude = value < 0
        ? (uint64_t)(-(value + 1)) + 1 : (uint64_t)value;
    uint64_t numerator_magnitude = numerator < 0
        ? (uint64_t)(-(numerator + 1)) + 1 : (uint64_t)numerator;
    uint64_t denominator_magnitude = denominator < 0
        ? (uint64_t)(-(denominator + 1)) + 1 : (uint64_t)denominator;
    uint64_t result = unsigned_mul_div(
        value_magnitude, numerator_magnitude, denominator_magnitude);
    return negative ? -(int64_t)result : (int64_t)result;
}

static int clip_line(int64_t* x0, int64_t* y0, int64_t* x1, int64_t* y1,
                     int64_t right, int64_t bottom) {
    uint32_t code0 = line_outcode(*x0, *y0, right, bottom);
    uint32_t code1 = line_outcode(*x1, *y1, right, bottom);

    for (;;) {
        if (!(code0 | code1)) {
            return 1;
        }
        if (code0 & code1) {
            return 0;
        }

        uint32_t outside = code0 ? code0 : code1;
        int64_t x;
        int64_t y;
        if (outside & 4) {
            y = 0;
            x = *x0 + multiply_divide(*x1 - *x0, y - *y0, *y1 - *y0);
        } else if (outside & 8) {
            y = bottom;
            x = *x0 + multiply_divide(*x1 - *x0, y - *y0, *y1 - *y0);
        } else if (outside & 2) {
            x = right;
            y = *y0 + multiply_divide(*y1 - *y0, x - *x0, *x1 - *x0);
        } else {
            x = 0;
            y = *y0 + multiply_divide(*y1 - *y0, x - *x0, *x1 - *x0);
        }

        if (outside == code0) {
            *x0 = x;
            *y0 = y;
            code0 = line_outcode(x, y, right, bottom);
        } else {
            *x1 = x;
            *y1 = y;
            code1 = line_outcode(x, y, right, bottom);
        }
    }
}

int graphics_draw_line(void* pixels, const struct framebuffer_info* info,
                       int32_t x0, int32_t y0, int32_t x1, int32_t y1,
                       graphics_color_t color) {
    if (!graphics_surface_valid(pixels, info) ||
        info->width > INT32_MAX || info->height > INT32_MAX) {
        errno = EINVAL;
        return -1;
    }

    int64_t start_x = x0;
    int64_t start_y = y0;
    int64_t end_x = x1;
    int64_t end_y = y1;
    int64_t right = info->width - 1;
    int64_t bottom = info->height - 1;
    if (!clip_line(&start_x, &start_y, &end_x, &end_y, right, bottom)) {
        return 0;
    }

    int64_t delta_x = end_x >= start_x ? end_x - start_x : start_x - end_x;
    int64_t step_x = start_x < end_x ? 1 : -1;
    int64_t delta_y = end_y >= start_y ? end_y - start_y : start_y - end_y;
    int64_t step_y = start_y < end_y ? 1 : -1;
    int64_t error = delta_x - delta_y;

    for (;;) {
        if (!framebuffer_put_pixel(pixels, info, (uint32_t)start_x,
                                   (uint32_t)start_y,
                                   color.red, color.green, color.blue)) {
            errno = EINVAL;
            return -1;
        }
        if (start_x == end_x && start_y == end_y) {
            break;
        }
        int64_t doubled_error = error * 2;
        if (doubled_error > -delta_y) {
            error -= delta_y;
            start_x += step_x;
        }
        if (doubled_error < delta_x) {
            error += delta_x;
            start_y += step_y;
        }
    }
    return 0;
}

static uint8_t interpolate_channel(uint8_t start, uint8_t end,
                                   uint32_t position, uint32_t last) {
    if (!last) {
        return start;
    }
    int32_t difference = (int32_t)end - start;
    int64_t value = (int64_t)start +
        ((int64_t)difference * position + (difference >= 0 ? last / 2 : -(int64_t)last / 2)) /
            last;
    return (uint8_t)value;
}

int graphics_fill_gradient(void* pixels,
                           const struct framebuffer_info* info,
                           graphics_color_t start, graphics_color_t end,
                           int vertical) {
    if (!graphics_surface_valid(pixels, info)) {
        return -1;
    }

    uint32_t last = vertical ? info->height - 1 : info->width - 1;
    for (uint32_t y = 0; y < info->height; y++) {
        for (uint32_t x = 0; x < info->width; x++) {
            uint32_t position = vertical ? y : x;
            graphics_color_t color = {
                interpolate_channel(start.red, end.red, position, last),
                interpolate_channel(start.green, end.green, position, last),
                interpolate_channel(start.blue, end.blue, position, last)
            };
            if (!framebuffer_put_pixel(pixels, info, x, y,
                                       color.red, color.green, color.blue)) {
                errno = EINVAL;
                return -1;
            }
        }
    }
    return 0;
}
