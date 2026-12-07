#include <kernel/paging.h>
#include <kernel/video.h>
#include <string.h>

/* Multiboot framebuffer/text backend with font, palette, and damaged-region rendering. */

#define MULTIBOOT_INFO_FRAMEBUFFER (1U << 12)
#define VIDEO_FRAMEBUFFER_VIRTUAL 0x3E000000U
#define VIDEO_BACKBUFFER_VIRTUAL 0x3D000000U
#define VIDEO_MAX_FRAMEBUFFER_SIZE (16U * 1024U * 1024U)
#define VIDEO_GLYPH_WIDTH 8
#define VIDEO_GLYPH_HEIGHT 16

typedef struct __attribute__((packed)) {
    uint64_t address;
    uint32_t pitch;
    uint32_t width;
    uint32_t height;
    uint8_t bpp;
    uint8_t type;
    uint8_t red_position;
    uint8_t red_size;
    uint8_t green_position;
    uint8_t green_size;
    uint8_t blue_position;
    uint8_t blue_size;
} video_mode_t;

static volatile uint8_t* framebuffer;
static uint8_t* backbuffer;
static uint8_t font[256][VIDEO_GLYPH_HEIGHT];
static uint32_t framebuffer_pitch;
static uint32_t framebuffer_width;
static uint32_t framebuffer_height;
static uint8_t framebuffer_bpp;
static uint8_t red_position;
static uint8_t red_size;
static uint8_t green_position;
static uint8_t green_size;
static uint8_t blue_position;
static uint8_t blue_size;
static uint32_t frame_depth;
static uint32_t damage_x;
static uint32_t damage_y;
static uint32_t damage_right;
static uint32_t damage_bottom;
static int damage_valid;
static uint32_t clip_x;
static uint32_t clip_y;
static uint32_t clip_right;
static uint32_t clip_bottom;
static int clip_valid;
static uint32_t palette_pixels[16];
/* Scratch row (max width 4096 * 4 bytes) used to build one scanline once. */
static uint8_t line_buffer[4096 * 4];

static const uint8_t base_palette[16][3] = {
    {0, 0, 0}, {0, 0, 170}, {0, 170, 0}, {0, 170, 170},
    {170, 0, 0}, {170, 0, 170}, {170, 85, 0}, {170, 170, 170},
    {85, 85, 85}, {85, 85, 255}, {85, 255, 85}, {85, 255, 255},
    {255, 85, 85}, {255, 85, 255}, {255, 255, 85}, {255, 255, 255}
};

/*
 * Fast copy: align the destination to 4 bytes, then use rep movsl.
 * Aligned dword writes are what makes MMIO framebuffer flushes fast;
 * byte-wise volatile writes are ~4x slower on the bus. Forward only:
 * safe for overlap when dst <= src (writes never pass unread source).
 */
static void copy_bytes(void* dst, const void* src, size_t n) {
    size_t head = (size_t)(-(uint32_t)dst) & 3U;
    if (head > n) head = n;
    n -= head;
    asm volatile("rep movsb" : "+D"(dst), "+S"(src), "+c"(head) : : "memory");
    size_t dwords = n >> 2;
    asm volatile("rep movsl" : "+D"(dst), "+S"(src), "+c"(dwords) : : "memory");
    size_t tail = n & 3U;
    asm volatile("rep movsb" : "+D"(dst), "+S"(src), "+c"(tail) : : "memory");
}

typedef uint32_t __attribute__((may_alias, aligned(1))) unaligned_u32_t;

/* Backward copy for same-row overlap when dst > src. No DF games (IRQ-safe). */
static void copy_bytes_backward(uint8_t* dst, const uint8_t* src, size_t n) {
    while (n & 3U) {
        n--;
        dst[n] = src[n];
    }
    while (n) {
        n -= 4;
        *(unaligned_u32_t*)(dst + n) = *(const unaligned_u32_t*)(src + n);
    }
}

/* Write `count` pixels of one colour. */
static void store_pixels(uint8_t* destination, uint32_t pixel, uint32_t count) {
    if (framebuffer_bpp == 32) {
        asm volatile("rep stosl" : "+D"(destination), "+c"(count)
                     : "a"(pixel) : "memory");
        return;
    }
    uint8_t b0 = (uint8_t)pixel;
    uint8_t b1 = (uint8_t)(pixel >> 8);
    uint8_t b2 = (uint8_t)(pixel >> 16);
    while (count--) {
        destination[0] = b0;
        destination[1] = b1;
        destination[2] = b2;
        destination += 3;
    }
}

/* Unclipped fill of a pre-validated rect. */
static void fill_rect_raw(uint8_t* base, uint32_t x, uint32_t y,
                          uint32_t width, uint32_t height, uint32_t pixel) {
    uint32_t bytes_per_pixel = framebuffer_bpp / 8;
    uint32_t row_bytes = width * bytes_per_pixel;
    uint8_t* destination = base + y * framebuffer_pitch + x * bytes_per_pixel;
    if (framebuffer_bpp == 32) {
        for (uint32_t row = 0; row < height; row++) {
            store_pixels(destination, pixel, width);
            destination += framebuffer_pitch;
        }
        return;
    }
    store_pixels(line_buffer, pixel, width);
    for (uint32_t row = 0; row < height; row++) {
        copy_bytes(destination, line_buffer, row_bytes);
        destination += framebuffer_pitch;
    }
}

static void video_store_pixel(uint8_t* destination, uint32_t pixel);
static void video_flush_damage(void);
static void video_mark_damage(uint32_t x, uint32_t y,
                              uint32_t width, uint32_t height);

static uint8_t* video_draw_buffer(void) {
    return backbuffer ? backbuffer : (uint8_t*)framebuffer;
}

static int video_apply_clip(uint32_t* x, uint32_t* y,
                            uint32_t* width, uint32_t* height) {
    if (!framebuffer || !*width || !*height ||
        *x >= framebuffer_width || *y >= framebuffer_height) {
        return 0;
    }

    uint32_t right = *width > framebuffer_width - *x
        ? framebuffer_width : *x + *width;
    uint32_t bottom = *height > framebuffer_height - *y
        ? framebuffer_height : *y + *height;
    if (clip_valid) {
        if (*x < clip_x) *x = clip_x;
        if (*y < clip_y) *y = clip_y;
        if (right > clip_right) right = clip_right;
        if (bottom > clip_bottom) bottom = clip_bottom;
    }
    if (*x >= right || *y >= bottom) {
        return 0;
    }
    *width = right - *x;
    *height = bottom - *y;
    return 1;
}

static int video_load_bios_font(void) {
    uint32_t vector;
    asm volatile("movl 0x10c, %0" : "=r"(vector));
    uint16_t offset = (uint16_t)vector;
    uint16_t segment = (uint16_t)(vector >> 16);
    uint32_t address = (uint32_t)segment * 16 + offset;
    if (address < 0x10000 || address >= 0x100000) {
        return 0;
    }

    uint32_t nonzero_glyphs = 0;
    int space_is_blank = 1;
    int capital_a_is_visible = 0;
    for (uint32_t character = 0; character < 256; character++) {
        int nonzero = 0;
        for (uint32_t row = 0; row < VIDEO_GLYPH_HEIGHT; row++) {
            uint32_t font_address =
                (address + character * VIDEO_GLYPH_HEIGHT + row) & 0xFFFFFU;
            uint8_t bits = *(const volatile uint8_t*)font_address;
            font[character][row] = bits;
            nonzero |= bits != 0;
            if (character == ' ' && bits) {
                space_is_blank = 0;
            }
            if (character == 'A' && bits) {
                capital_a_is_visible = 1;
            }
        }
        if (character >= 33 && character <= 126) {
            nonzero_glyphs += nonzero;
        }
    }
    return space_is_blank && capital_a_is_visible && nonzero_glyphs > 80;
}

static uint32_t channel_value(uint8_t value, uint8_t size) {
    if (!size) {
        return 0;
    }
    uint32_t maximum = (1U << size) - 1;
    return ((uint32_t)value * maximum + 127) / 255;
}

static uint32_t pack_rgb(uint8_t red, uint8_t green, uint8_t blue) {
    return (channel_value(red, red_size) << red_position) |
        (channel_value(green, green_size) << green_position) |
        (channel_value(blue, blue_size) << blue_position);
}

static void video_build_palette(void) {
    for (uint32_t i = 0; i < 16; i++) {
        palette_pixels[i] = pack_rgb(base_palette[i][0], base_palette[i][1],
                                     base_palette[i][2]);
    }
}

static uint32_t color_for_attribute(uint8_t attribute, int foreground) {
    uint8_t index = foreground ? attribute & 0x0F : (attribute >> 4) & 0x0F;
    return palette_pixels[index];
}

/* Initializes framebuffer or text mode and allocates a 16 MB virtual presentation area. */
void video_init(const multiboot_info_t* boot_info) {
    framebuffer = 0;
    backbuffer = 0;
    framebuffer_pitch = framebuffer_width = framebuffer_height = 0;
    frame_depth = 0;
    damage_valid = 0;
    clip_valid = 0;
    if (!boot_info || !(boot_info->flags & MULTIBOOT_INFO_FRAMEBUFFER) ||
        (uint32_t)(boot_info->framebuffer_addr >> 32) ||
        boot_info->framebuffer_type != 1) {
        return;
    }
    if (boot_info->framebuffer_bpp != 24 &&
        boot_info->framebuffer_bpp != 32) {
        return;
    }
    if (!boot_info->framebuffer_width || !boot_info->framebuffer_height ||
        boot_info->framebuffer_width > 4096 ||
        boot_info->framebuffer_height > 2160) {
        return;
    }

    uint32_t physical_address = (uint32_t)boot_info->framebuffer_addr;
    uint32_t physical_page = physical_address & ~0xFFFU;
    uint32_t page_offset = physical_address & 0xFFFU;
    uint32_t bytes_per_pixel = boot_info->framebuffer_bpp / 8;
    uint64_t size = (uint64_t)boot_info->framebuffer_pitch *
        boot_info->framebuffer_height;
    if (boot_info->framebuffer_pitch <
            boot_info->framebuffer_width * bytes_per_pixel ||
        !size || size > VIDEO_MAX_FRAMEBUFFER_SIZE ||
        size + page_offset > 0xFFFFFFFFULL ||
        (uint64_t)physical_address + size > 0x100000000ULL ||
        !paging_map_kernel_mmio(VIDEO_FRAMEBUFFER_VIRTUAL,
            physical_page, (uint32_t)size + page_offset)) {
        return;
    }
    //color is messed up when loading default RGB, do not change changed BRG
    blue_position = boot_info->framebuffer_color_info.rgb.red_field_position;
    blue_size = boot_info->framebuffer_color_info.rgb.red_mask_size;
    red_position = boot_info->framebuffer_color_info.rgb.green_field_position;
    red_size = boot_info->framebuffer_color_info.rgb.green_mask_size;
    green_position = boot_info->framebuffer_color_info.rgb.blue_field_position;
    green_size = boot_info->framebuffer_color_info.rgb.blue_mask_size;
    if (!red_size && red_position + 8 <= boot_info->framebuffer_bpp) {
        red_size = 8;
    }
    if (!green_size && green_position + 8 <= boot_info->framebuffer_bpp) {
        green_size = 8;
    }
    if (!blue_size && blue_position + 8 <= boot_info->framebuffer_bpp) {
        blue_size = 8;
    }
    if (red_position + red_size > boot_info->framebuffer_bpp ||
        green_position + green_size > boot_info->framebuffer_bpp ||
        blue_position + blue_size > boot_info->framebuffer_bpp) {
        red_position = 16;
        red_size = 8;
        green_position = 8;
        green_size = 8;
        blue_position = 0;
        blue_size = 8;
    }
    video_build_palette();
    if (!video_load_bios_font()) {
        return;
    }

    framebuffer = (volatile uint8_t*)(VIDEO_FRAMEBUFFER_VIRTUAL + page_offset);
    framebuffer_pitch = boot_info->framebuffer_pitch;
    framebuffer_width = boot_info->framebuffer_width;
    framebuffer_height = boot_info->framebuffer_height;
    framebuffer_bpp = boot_info->framebuffer_bpp;

    /*
     * The shadow image lets the compositor finish a scene in normal RAM
     * before touching scanout. Backing it with dedicated physical pages keeps
     * large display modes from consuming the small general-purpose kernel
     * heap. If the mapping cannot be created, direct drawing remains usable.
     */
    uint32_t framebuffer_size = framebuffer_pitch * framebuffer_height;
    backbuffer = (uint8_t*)paging_alloc_kernel_pages(
        VIDEO_BACKBUFFER_VIRTUAL, framebuffer_size);
    if (backbuffer) {
        copy_bytes(backbuffer, (const void*)framebuffer, framebuffer_size);
    }
}

/* Reports whether a linear framebuffer is active. */
int video_is_framebuffer(void) {
    return framebuffer != 0;
}

int video_is_buffered(void) {
    return backbuffer != 0;
}

int video_get_info(video_info_t* info) {
    if (!framebuffer || !info) {
        return 0;
    }

    info->width = framebuffer_width;
    info->height = framebuffer_height;
    info->pitch = framebuffer_pitch;
    info->bpp = framebuffer_bpp;
    info->buffer_size = framebuffer_pitch * framebuffer_height;
    info->red_position = red_position;
    info->red_size = red_size;
    info->green_position = green_position;
    info->green_size = green_size;
    info->blue_position = blue_position;
    info->blue_size = blue_size;
    return 1;
}

int video_get_font(uint8_t* destination, size_t length) {
    if (!framebuffer || !destination || length != sizeof(font)) {
        return 0;
    }
    memcpy(destination, font, sizeof(font));
    return 1;
}

int video_present(const void* pixels, size_t length) {
    uint32_t expected_size = framebuffer_pitch * framebuffer_height;
    if (!framebuffer || !pixels || !expected_size ||
        length != expected_size) {
        return 0;
    }

    const uint8_t* source = (const uint8_t*)pixels;
    if (backbuffer) {
        copy_bytes(backbuffer, source, expected_size);
        video_mark_damage(0, 0, framebuffer_width, framebuffer_height);
    } else {
        copy_bytes((void*)framebuffer, source, expected_size);
    }
    return 1;
}

int video_present_rect(const void* pixels, size_t length,
                       uint32_t x, uint32_t y,
                       uint32_t width, uint32_t height) {
    uint32_t expected_size = framebuffer_pitch * framebuffer_height;
    if (!framebuffer || !pixels || length != expected_size ||
        x > framebuffer_width || y > framebuffer_height ||
        width > framebuffer_width - x ||
        height > framebuffer_height - y) {
        return 0;
    }

    uint32_t bytes_per_pixel = framebuffer_bpp / 8;
    uint32_t row_bytes = width * bytes_per_pixel;
    const uint8_t* source = (const uint8_t*)pixels + y * framebuffer_pitch +
        x * bytes_per_pixel;
    if (backbuffer) {
        uint8_t* destination = backbuffer + y * framebuffer_pitch +
            x * bytes_per_pixel;
        for (uint32_t row = 0; row < height; row++) {
            copy_bytes(destination, source, row_bytes);
            source += framebuffer_pitch;
            destination += framebuffer_pitch;
        }
        video_mark_damage(x, y, width, height);
    } else {
        uint8_t* destination = (uint8_t*)framebuffer + y * framebuffer_pitch +
            x * bytes_per_pixel;
        for (uint32_t row = 0; row < height; row++) {
            copy_bytes(destination, source, row_bytes);
            source += framebuffer_pitch;
            destination += framebuffer_pitch;
        }
    }
    return 1;
}

/* Selects the software backbuffer for an atomic frame update. */
void video_begin_frame(void) {
    if (backbuffer && frame_depth != UINT32_MAX) {
        frame_depth++;
    }
}

/* Copies damaged backbuffer regions to the hardware framebuffer and clears damage. */
void video_end_frame(void) {
    if (!backbuffer || !frame_depth) {
        return;
    }
    frame_depth--;
    if (!frame_depth) {
        video_flush_damage();
    }
}

void video_set_clip_rect(uint32_t x, uint32_t y,
                         uint32_t width, uint32_t height) {
    if (!width || !height || x >= framebuffer_width ||
        y >= framebuffer_height) {
        clip_valid = 1;
        clip_x = clip_y = clip_right = clip_bottom = 0;
        return;
    }
    clip_x = x;
    clip_y = y;
    clip_right = width > framebuffer_width - x
        ? framebuffer_width : x + width;
    clip_bottom = height > framebuffer_height - y
        ? framebuffer_height : y + height;
    clip_valid = 1;
}

void video_clear_clip_rect(void) {
    clip_valid = 0;
}

static void video_flush_damage(void) {
    if (!backbuffer || !damage_valid) {
        return;
    }

    uint32_t bytes_per_pixel = framebuffer_bpp / 8;
    uint32_t row_bytes = (damage_right - damage_x) * bytes_per_pixel;
    uint32_t offset = damage_y * framebuffer_pitch + damage_x * bytes_per_pixel;
    const uint8_t* source = backbuffer + offset;
    uint8_t* destination = (uint8_t*)framebuffer + offset;
    for (uint32_t y = damage_y; y < damage_bottom; y++) {
        copy_bytes(destination, source, row_bytes);
        source += framebuffer_pitch;
        destination += framebuffer_pitch;
    }
    damage_valid = 0;
}

static void video_mark_damage(uint32_t x, uint32_t y,
                              uint32_t width, uint32_t height) {
    if (!backbuffer || !width || !height) {
        return;
    }

    uint32_t right = x + width;
    uint32_t bottom = y + height;
    if (!damage_valid) {
        damage_x = x;
        damage_y = y;
        damage_right = right;
        damage_bottom = bottom;
        damage_valid = 1;
    } else {
        if (x < damage_x) damage_x = x;
        if (y < damage_y) damage_y = y;
        if (right > damage_right) damage_right = right;
        if (bottom > damage_bottom) damage_bottom = bottom;
    }

    if (!frame_depth) {
        video_flush_damage();
    }
}

void video_fill_rect(uint32_t x, uint32_t y, uint32_t width, uint32_t height,
                     uint8_t color) {
    if (!video_apply_clip(&x, &y, &width, &height)) {
        return;
    }

    fill_rect_raw(video_draw_buffer(), x, y, width, height,
                  color_for_attribute(color, 0));
    video_mark_damage(x, y, width, height);
}

int video_blit_rect(const void* pixels, size_t length, uint32_t source_pitch,
                    uint32_t x, uint32_t y,
                    uint32_t width, uint32_t height) {
    uint32_t bytes_per_pixel = framebuffer_bpp / 8;
    uint64_t required_size = (uint64_t)source_pitch * height;
    if (!framebuffer || !pixels || !width || !height ||
        source_pitch < (uint64_t)width * bytes_per_pixel ||
        required_size > length ||
        x > framebuffer_width || y > framebuffer_height ||
        width > framebuffer_width - x || height > framebuffer_height - y) {
        return 0;
    }

    uint32_t original_x = x;
    uint32_t original_y = y;
    if (!video_apply_clip(&x, &y, &width, &height)) {
        return 1;
    }
    const uint8_t* source = (const uint8_t*)pixels +
        (y - original_y) * source_pitch +
        (x - original_x) * bytes_per_pixel;
    uint32_t row_bytes = width * bytes_per_pixel;
    uint8_t* destination = video_draw_buffer() + y * framebuffer_pitch +
        x * bytes_per_pixel;
    for (uint32_t row = 0; row < height; row++) {
        copy_bytes(destination, source, row_bytes);
        source += source_pitch;
        destination += framebuffer_pitch;
    }
    video_mark_damage(x, y, width, height);
    return 1;
}

/*
 * Move a rectangle inside the draw buffer (overlap-safe). Used to drag a
 * window without recomposing it: only the exposed strips need repainting.
 * Ignores the clip rect; marks the destination as damaged.
 */
int video_copy_rect(uint32_t src_x, uint32_t src_y,
                    uint32_t dst_x, uint32_t dst_y,
                    uint32_t width, uint32_t height) {
    if (!framebuffer || !width || !height ||
        src_x > framebuffer_width || src_y > framebuffer_height ||
        dst_x > framebuffer_width || dst_y > framebuffer_height ||
        width > framebuffer_width - src_x || width > framebuffer_width - dst_x ||
        height > framebuffer_height - src_y ||
        height > framebuffer_height - dst_y) {
        return 0;
    }
    if (src_x == dst_x && src_y == dst_y) {
        return 1;
    }
    uint32_t bytes_per_pixel = framebuffer_bpp / 8;
    uint32_t row_bytes = width * bytes_per_pixel;
    uint8_t* base = video_draw_buffer();
    for (uint32_t i = 0; i < height; i++) {
        /* Moving down: go bottom-up so unread source rows survive. */
        uint32_t row = dst_y > src_y ? height - 1 - i : i;
        uint8_t* source = base + (src_y + row) * framebuffer_pitch +
            src_x * bytes_per_pixel;
        uint8_t* destination = base + (dst_y + row) * framebuffer_pitch +
            dst_x * bytes_per_pixel;
        if (dst_y == src_y && dst_x > src_x) {
            copy_bytes_backward(destination, source, row_bytes);
        } else {
            copy_bytes(destination, source, row_bytes);
        }
    }
    video_mark_damage(dst_x, dst_y, width, height);
    return 1;
}

int video_read_rect(void* pixels, size_t length, uint32_t destination_pitch,
                    uint32_t x, uint32_t y,
                    uint32_t width, uint32_t height) {
    uint32_t bytes_per_pixel = framebuffer_bpp / 8;
    uint64_t row_bytes = (uint64_t)width * bytes_per_pixel;
    uint64_t required_size = (uint64_t)destination_pitch * height;
    if (!framebuffer || !pixels || !width || !height ||
        destination_pitch < row_bytes || required_size > length ||
        x > framebuffer_width || y > framebuffer_height ||
        width > framebuffer_width - x || height > framebuffer_height - y) {
        return 0;
    }

    uint8_t* destination = (uint8_t*)pixels;
    const uint8_t* source = video_draw_buffer() +
        y * framebuffer_pitch +
        x * bytes_per_pixel;
    for (uint32_t row = 0; row < height; row++) {
        copy_bytes(destination, source, (size_t)row_bytes);
        source += framebuffer_pitch;
        destination += destination_pitch;
    }
    return 1;
}

int video_test_pattern(void) {
    static const uint8_t colors[8][3] = {
        {255, 0, 0}, {0, 255, 0}, {0, 0, 255}, {255, 255, 0},
        {0, 255, 255}, {255, 0, 255}, {255, 255, 255}, {0, 0, 0}
    };
    if (!framebuffer) {
        return 0;
    }

    uint32_t bytes_per_pixel = framebuffer_bpp / 8;
    uint8_t* draw_buffer = video_draw_buffer();
    /* Every row is identical: build one, copy it. */
    for (uint32_t x = 0; x < framebuffer_width; x++) {
        uint32_t color_index =
            (uint32_t)(((uint64_t)x * 8) / framebuffer_width);
        uint32_t pixel = pack_rgb(colors[color_index][0],
                                  colors[color_index][1],
                                  colors[color_index][2]);
        video_store_pixel(line_buffer + x * bytes_per_pixel, pixel);
    }
    for (uint32_t y = 0; y < framebuffer_height; y++) {
        copy_bytes(draw_buffer + y * framebuffer_pitch, line_buffer,
                   framebuffer_width * bytes_per_pixel);
    }
    video_mark_damage(0, 0, framebuffer_width, framebuffer_height);
    return 1;
}

uint32_t video_width(void) {
    return framebuffer_width;
}

uint32_t video_height(void) {
    return framebuffer_height;
}

uint32_t video_bpp(void) {
    return framebuffer_bpp;
}

uint32_t video_pitch(void) {
    return framebuffer_pitch;
}

static void video_store_pixel(uint8_t* destination, uint32_t pixel) {
    uint32_t bytes_per_pixel = framebuffer_bpp / 8;
    for (uint32_t byte = 0; byte < bytes_per_pixel; byte++) {
        destination[byte] = (uint8_t)(pixel >> (byte * 8));
    }
}

void video_clear(uint32_t rgb_color) {
    if (!framebuffer) {
        return;
    }
    uint32_t native_color = pack_rgb(
        (rgb_color >> 16) & 0xFF,
        (rgb_color >> 8) & 0xFF,
        rgb_color & 0xFF
    );
    
    fill_rect_raw(video_draw_buffer(), 0, 0, framebuffer_width,
                  framebuffer_height, native_color);
    video_mark_damage(0, 0, framebuffer_width, framebuffer_height);
}



void video_draw_cell(uint32_t column, uint32_t row, uint8_t character,
                     uint8_t color) {
    if (!framebuffer || column >= framebuffer_width / VIDEO_GLYPH_WIDTH ||
        row >= framebuffer_height / VIDEO_GLYPH_HEIGHT) {
        return;
    }

    uint32_t foreground = color_for_attribute(color, 1);
    uint32_t background = color_for_attribute(color, 0);
    uint32_t x_start = column * VIDEO_GLYPH_WIDTH;
    uint32_t y_start = row * VIDEO_GLYPH_HEIGHT;
    uint32_t draw_x = x_start;
    uint32_t draw_y = y_start;
    uint32_t draw_width = VIDEO_GLYPH_WIDTH;
    uint32_t draw_height = VIDEO_GLYPH_HEIGHT;
    if (!video_apply_clip(&draw_x, &draw_y, &draw_width, &draw_height)) {
        return;
    }
    uint32_t bytes_per_pixel = framebuffer_bpp / 8;
    uint8_t* draw_buffer = video_draw_buffer();
    for (uint32_t y = draw_y; y < draw_y + draw_height; y++) {
        uint8_t bits = font[character][y - y_start];
        uint8_t* out = line_buffer;
        for (uint32_t x = draw_x; x < draw_x + draw_width; x++) {
            video_store_pixel(out, bits & (0x80 >> (x - x_start))
                                  ? foreground : background);
            out += bytes_per_pixel;
        }
        copy_bytes(draw_buffer + y * framebuffer_pitch +
                   draw_x * bytes_per_pixel,
                   line_buffer, draw_width * bytes_per_pixel);
    }
    video_mark_damage(draw_x, draw_y, draw_width, draw_height);
}