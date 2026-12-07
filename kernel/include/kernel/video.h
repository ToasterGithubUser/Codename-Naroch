#ifndef _KERNEL_VIDEO_H
#define _KERNEL_VIDEO_H

#include <kernel/multiboot.h>
#include <stddef.h>
#include <stdint.h>

/* Framebuffer discovery and the kernel's pixel, text-cell, and clip drawing API. */
typedef struct {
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
} video_info_t;

typedef struct {
    uint32_t x;
    uint32_t y;
    uint32_t width;
    uint32_t height;
} video_rect_t;

void video_init(const multiboot_info_t* boot_info);
int video_is_framebuffer(void);
int video_is_buffered(void);
int video_get_info(video_info_t* info);
int video_get_font(uint8_t* font, size_t length);
int video_present(const void* pixels, size_t length);
int video_present_rect(const void* pixels, size_t length,
                       uint32_t x, uint32_t y,
                       uint32_t width, uint32_t height);
/*
 * Batch drawing operations so a composed frame is copied to scanout only
 * after all its primitives are complete. Calls may be nested.
 */
void video_begin_frame(void);
void video_end_frame(void);
int video_copy_rect(uint32_t src_x, uint32_t src_y,
                    uint32_t dst_x, uint32_t dst_y,
                    uint32_t width, uint32_t height);
/* Restrict drawing primitives to a screen-space rectangle until cleared. */
void video_set_clip_rect(uint32_t x, uint32_t y,
                         uint32_t width, uint32_t height);
void video_clear_clip_rect(void);
void video_fill_rect(uint32_t x, uint32_t y, uint32_t width, uint32_t height,
                     uint8_t color);
int video_blit_rect(const void* pixels, size_t length, uint32_t source_pitch,
                    uint32_t x, uint32_t y,
                    uint32_t width, uint32_t height);
int video_read_rect(void* pixels, size_t length, uint32_t destination_pitch,
                    uint32_t x, uint32_t y,
                    uint32_t width, uint32_t height);
int video_test_pattern(void);
uint32_t video_width(void);
uint32_t video_height(void);
uint32_t video_bpp(void);
uint32_t video_pitch(void);
void video_clear(uint32_t color);
void video_draw_cell(uint32_t column, uint32_t row, uint8_t character,
                     uint8_t color);

#endif
