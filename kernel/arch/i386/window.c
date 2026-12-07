#include <kernel/heap.h>
#include <kernel/paging.h>
#include <kernel/ps2_mouse.h>
#include <kernel/task.h>
#include <kernel/video.h>
#include <kernel/window.h>
#include <string.h>

/* In-memory window manager: surface allocation, compositing, focus, input, and drag state. */

#define WINDOW_LIMIT 8
#define WINDOW_MAX_SURFACE_BYTES (1024U * 1024U)
#define WINDOW_TOTAL_SURFACE_BYTES (3U * 1024U * 1024U)
#define WINDOW_FRAME 4
#define window_titlebar_height(window) 24
#define WINDOW_TOPBAR 24
#define WINDOW_DOCK 24
#define TERMINAL_OUTPUT_CAPACITY 16384

typedef struct {
    int used;
    int owner_pid;
    int no_titlebar;
    uint32_t id;
    uint32_t order;
    int32_t x;
    int32_t y;
    uint32_t width;
    uint32_t height;
    uint32_t surface_size;
    uint8_t* pixels;
    char title[WINDOW_TITLE_LENGTH];
    window_event_t events[WINDOW_EVENT_CAPACITY];
    uint32_t event_sequences[WINDOW_EVENT_CAPACITY];
    uint8_t event_head;
    uint8_t event_count;
    uint16_t dropped;
} managed_window_t;
static inline uint32_t window_titlebar_height(window)_height(const managed_window_t* window) {
    return window->no_titlebar ? 0 : window_titlebar_height(window);
}
static managed_window_t windows[WINDOW_LIMIT];
static uint32_t next_window_id = 1;
static uint32_t next_order = 1;
static uint32_t next_event_sequence = 1;
static uint32_t allocated_surface_bytes;
static uint16_t focused_window;
static uint16_t dragging_window;
static int32_t drag_offset_x;
static int32_t drag_offset_y;
static uint16_t last_mouse_x;
static uint16_t last_mouse_y;
static uint8_t last_mouse_buttons;
static int have_mouse_state;
static uint8_t cursor_background[8 * 12 * 4];
static uint32_t cursor_background_pitch;
static uint32_t cursor_background_width;
static uint32_t cursor_background_height;
static uint16_t cursor_background_x;
static uint16_t cursor_background_y;
static int cursor_background_valid;
static int desktop_active;
static int terminal_owner_pid;
static uint8_t terminal_output[TERMINAL_OUTPUT_CAPACITY];
static uint32_t terminal_output_count;

static uint32_t pixel_bytes(void) {
    return video_bpp() / 8;
}

/* Finds an owned window by its per-process public identifier. */
static managed_window_t* window_by_id(int owner_pid, uint32_t id) {
    for (uint32_t i = 0; i < WINDOW_LIMIT; i++) {
        if (windows[i].used && windows[i].owner_pid == owner_pid &&
            windows[i].id == id) {
            return &windows[i];
        }
    }
    return 0;
}

static managed_window_t* window_by_slot(uint32_t slot) {
    return slot < WINDOW_LIMIT && windows[slot].used ? &windows[slot] : 0;
}

static int top_window_at(uint32_t x, uint32_t y) {
    int selected = -1;
    uint32_t order = 0;
    for (uint32_t i = 0; i < WINDOW_LIMIT; i++) {
        managed_window_t* window = window_by_slot(i);
        if (!window) {
            continue;
        }
        uint32_t outer_width = window->width + WINDOW_FRAME * 2;
        uint32_t outer_height = window->height + window_titlebar_height(window) +
            WINDOW_FRAME * 2;
        if (x >= (uint32_t)window->x && y >= (uint32_t)window->y &&
            x - (uint32_t)window->x < outer_width &&
            y - (uint32_t)window->y < outer_height &&
            window->order >= order) {
            selected = (int)i;
            order = window->order;
        }
    }
    return selected;
}

static void enqueue_event(managed_window_t* window, window_event_type_t type,
                          int32_t x, int32_t y, uint8_t button,
                          int pressed, uint8_t buttons) {
    if (window->event_count == WINDOW_EVENT_CAPACITY) {
        window->event_head =
            (window->event_head + 1) % WINDOW_EVENT_CAPACITY;
        window->event_count--;
        if (window->dropped != UINT16_MAX) {
            window->dropped++;
        }
    }
    uint8_t tail = (window->event_head + window->event_count) %
        WINDOW_EVENT_CAPACITY;
    window->events[tail] = (window_event_t) {
        .type = (uint32_t)type,
        .window_id = window->id,
        .x = x,
        .y = y,
        .buttons = buttons,
        .button = button,
        .pressed = (uint8_t)(pressed != 0),
        .dropped = window->dropped
    };
    window->event_sequences[tail] = next_event_sequence++;
    if (!next_event_sequence) {
        next_event_sequence = 1;
    }
    window->event_count++;
}

/* Restores framebuffer pixels that were hidden beneath the software mouse cursor. */
static void erase_cursor(void) {
    if (!cursor_background_valid) {
        return;
    }
    video_blit_rect(cursor_background,
                    cursor_background_pitch * cursor_background_height,
                    cursor_background_pitch,
                    cursor_background_x, cursor_background_y,
                    cursor_background_width, cursor_background_height);
    cursor_background_valid = 0;
}

/* Draws the software cursor and caches the pixels it replaced for later erase. */
static void draw_cursor(uint32_t x, uint32_t y) {
    static const uint8_t outline[12] = {
        0x80, 0xC0, 0xE0, 0xF0, 0xF8, 0xFC,
        0xFE, 0xF8, 0xD8, 0x8C, 0x0C, 0x06
    };
    static const uint8_t fill[12] = {
        0x00, 0x40, 0x60, 0x70, 0x78, 0x7C,
        0x78, 0x70, 0x50, 0x08, 0x08, 0x00
    };
    if (x >= video_width() || y >= video_height()) {
        cursor_background_valid = 0;
        return;
    }
    uint32_t bytes_per_pixel = pixel_bytes();
    cursor_background_width = video_width() - x < 8
        ? video_width() - x : 8;
    cursor_background_height = video_height() - y < sizeof(outline)
        ? video_height() - y : sizeof(outline);
    cursor_background_pitch = cursor_background_width * bytes_per_pixel;
    cursor_background_x = (uint16_t)x;
    cursor_background_y = (uint16_t)y;
    /* Save only the pointer-sized underlay so redraws do not need a full buffer. */
    cursor_background_valid = video_read_rect(
        cursor_background,
        sizeof(cursor_background),
        cursor_background_pitch, x, y,
        cursor_background_width, cursor_background_height);
    for (uint32_t row = 0; row < sizeof(outline); row++) {
        for (uint32_t column = 0; column < 8; column++) {
            uint8_t bit = (uint8_t)(0x80 >> column);
            if (outline[row] & bit) {
                video_fill_rect(x + column, y + row, 1, 1, 0x000000);
            }
            if (fill[row] & bit) {
                video_fill_rect(x + column, y + row, 1, 1, 0xFF);
            }
        }
    }
}

/* Composites one window surface, frame, title bar, and dock onto the scene. */
static void draw_window(managed_window_t* window) {
    uint32_t x = (uint32_t)window->x;
    uint32_t y = (uint32_t)window->y;
    uint32_t outer_width = window->width + WINDOW_FRAME * 2;
    uint32_t outer_height = window->height + window_titlebar_height(window) +
        WINDOW_FRAME * 2;
    int active = &windows[focused_window] == window;

    /* Frame as four strips instead of a full fill that gets overpainted. */
    uint32_t inner_height = window_titlebar_height(window) + window->height;
    video_fill_rect(x, y, outer_width, WINDOW_FRAME, 0x80);
    video_fill_rect(x, y + WINDOW_FRAME, WINDOW_FRAME, inner_height, 0x80);
    video_fill_rect(x + WINDOW_FRAME + window->width, y + WINDOW_FRAME,
                    WINDOW_FRAME, inner_height, 0x80);
    video_fill_rect(x, y + WINDOW_FRAME + inner_height, outer_width,
                    WINDOW_FRAME, 0x80);
    video_fill_rect(x + WINDOW_FRAME, y + WINDOW_FRAME, window->width,
                    window_titlebar_height(window), active ? 0x10 : 0x70);
    video_fill_rect(x + WINDOW_FRAME + 2, y + WINDOW_FRAME + 4,
                    14, 14, active ? 0x70 : 0x80);
    video_fill_rect(x + WINDOW_FRAME + 5, y + WINDOW_FRAME + 7,
                    8, 8, 0x00);

    uint32_t title_x = (x + WINDOW_FRAME + 22) / 8;
    uint32_t title_y = (y + WINDOW_FRAME + 4) / 16;
    for (uint32_t i = 0; i < WINDOW_TITLE_LENGTH - 1 &&
         window->title[i] && title_x + i < video_width() / 8; i++) {
        video_draw_cell(title_x + i, title_y, (uint8_t)window->title[i],
                        active ? 0x1F : 0x70);
    }

    uint32_t client_x = x + WINDOW_FRAME;
    uint32_t client_y = y + WINDOW_FRAME + window_titlebar_height(window);
    if (window->pixels) {
        video_blit_rect(window->pixels, window->surface_size,
                        window->width * pixel_bytes(),
                        client_x, client_y, window->width, window->height);
    } else {
        video_fill_rect(client_x, client_y, window->width, window->height,
                        0xF0);
    }
}

/* Redraws desktop, windows, focus state, and mouse cursor in stack order. */
static void render_scene(void) {
    if (!video_is_framebuffer()) {
        return;
    }
    video_clear_clip_rect();
    video_begin_frame();
    uint32_t width = video_width();
    uint32_t height = video_height();
    video_clear(0x70);
    cursor_background_valid = 0;
    for (uint32_t y = WINDOW_TOPBAR; y < height - WINDOW_DOCK; y += 4) {
        video_fill_rect(0, y, width, 1, 0x80);
    }

    video_fill_rect(0, 0, width, WINDOW_TOPBAR, 0x70);
    static const char menu[] = "Naroch   File   Edit   View   Special";
    for (uint32_t i = 0; menu[i] && i < width / 8; i++) {
        video_draw_cell(i, 0, (uint8_t)menu[i], 0x70);
    }

    video_fill_rect(0, height - WINDOW_DOCK, width, WINDOW_DOCK, 0x70);
    static const char dock[] = "Naroch Desktop";
    for (uint32_t i = 0; dock[i] && i < width / 8; i++) {
        video_draw_cell(i, (height - 16) / 16, (uint8_t)dock[i], 0x70);
    }

    for (uint32_t order = 1; order < next_order; order++) {
        for (uint32_t i = 0; i < WINDOW_LIMIT; i++) {
            managed_window_t* window = window_by_slot(i);
            if (window && window->order == order) {
                draw_window(window);
            }
        }
    }
    draw_cursor(last_mouse_x, last_mouse_y);
    video_end_frame();
}

static int window_intersects_rect(const managed_window_t* window,
                                  uint32_t x, uint32_t y,
                                  uint32_t width, uint32_t height) {
    uint32_t window_right = (uint32_t)window->x + window->width +
        WINDOW_FRAME * 2;
    uint32_t window_bottom = (uint32_t)window->y + window->height +
        window_titlebar_height(window) + WINDOW_FRAME * 2;
    return (uint32_t)window->x < x + width &&
        window_right > x &&
        (uint32_t)window->y < y + height &&
        window_bottom > y;
}

/*
 * Recompose only the old/new window area. Drawing primitives enforce this
 * screen-space clip, so windows that overlap the damaged area are repainted
 * correctly in stacking order without touching unrelated pixels.
 */
static void compose_region(uint32_t x, uint32_t y,
                           uint32_t width, uint32_t height) {
    uint32_t screen_width = video_width();
    uint32_t screen_height = video_height();
    if (!width || !height || x >= screen_width || y >= screen_height) {
        return;
    }
    if (width > screen_width - x) width = screen_width - x;
    if (height > screen_height - y) height = screen_height - y;

    video_set_clip_rect(x, y, width, height);
    video_fill_rect(x, y, width, height, 0x70);

    uint32_t line_y = y < WINDOW_TOPBAR ? WINDOW_TOPBAR : y;
    if (line_y > WINDOW_TOPBAR) {
        uint32_t remainder = (line_y - WINDOW_TOPBAR) % 4;
        if (remainder) line_y += 4 - remainder;
    }
    for (; line_y < y + height && line_y < screen_height - WINDOW_DOCK;
         line_y += 4) {
        video_fill_rect(0, line_y, screen_width, 1, 0x80);
    }

    if (y < WINDOW_TOPBAR) {
        video_fill_rect(0, 0, screen_width, WINDOW_TOPBAR, 0x70);
        static const char menu[] = "Naroch   File   Edit   View   Special";
        for (uint32_t i = 0; menu[i] && i < screen_width / 8; i++) {
            video_draw_cell(i, 0, (uint8_t)menu[i], 0x70);
        }
    }

    uint32_t dock_y = screen_height - WINDOW_DOCK;
    if (y + height > dock_y) {
        video_fill_rect(0, dock_y, screen_width, WINDOW_DOCK, 0x70);
        static const char dock[] = "Naroch Desktop";
        for (uint32_t i = 0; dock[i] && i < screen_width / 8; i++) {
            video_draw_cell(i, (screen_height - 16) / 16,
                            (uint8_t)dock[i], 0x70);
        }
    }

    cursor_background_valid = 0;
    for (uint32_t order = 1; order < next_order; order++) {
        for (uint32_t i = 0; i < WINDOW_LIMIT; i++) {
            managed_window_t* window = window_by_slot(i);
            if (window && window->order == order &&
                window_intersects_rect(window, x, y, width, height)) {
                draw_window(window);
            }
        }
    }
    video_clear_clip_rect();
}

/* Recompose a region and put the pointer back on top of it. */
static void render_damaged_region(uint32_t x, uint32_t y,
                                  uint32_t width, uint32_t height) {
    video_begin_frame();
    erase_cursor();
    compose_region(x, y, width, height);
    draw_cursor(last_mouse_x, last_mouse_y);
    video_end_frame();
}

static int window_is_topmost(const managed_window_t* window) {
    for (uint32_t i = 0; i < WINDOW_LIMIT; i++) {
        const managed_window_t* candidate = window_by_slot(i);
        if (candidate && candidate->order > window->order) {
            return 0;
        }
    }
    return 1;
}

static void redraw_window_area(const managed_window_t* window) {
    render_damaged_region((uint32_t)window->x, (uint32_t)window->y,
                          window->width + WINDOW_FRAME * 2,
                          window->height + window_titlebar_height(window) + WINDOW_FRAME * 2);
}

/*
 * Drag fast path: the dragged window is on top, so its pixels in the draw
 * buffer are already correct. Move them with one blit and recompose only the
 * strips of the old position that are now uncovered. The cursor must already
 * be erased.
 */
static void redraw_moved_window(const managed_window_t* window,
                                int32_t old_x, int32_t old_y) {
    uint32_t width = window->width + WINDOW_FRAME * 2;
    uint32_t height = window->height + window_titlebar_height(window) + WINDOW_FRAME * 2;
    int32_t dx = window->x - old_x;
    int32_t dy = window->y - old_y;
    uint32_t abs_dx = (uint32_t)(dx < 0 ? -dx : dx);
    uint32_t abs_dy = (uint32_t)(dy < 0 ? -dy : dy);

    if (!window_is_topmost(window) || abs_dx >= width || abs_dy >= height ||
        !video_copy_rect((uint32_t)old_x, (uint32_t)old_y,
                         (uint32_t)window->x, (uint32_t)window->y,
                         width, height)) {
        /* Fallback: old/new bounding box (also covers non-overlapping jumps). */
        uint32_t left = (uint32_t)(old_x < window->x ? old_x : window->x);
        uint32_t top = (uint32_t)(old_y < window->y ? old_y : window->y);
        compose_region(left, top, width + abs_dx, height + abs_dy);
        return;
    }

    /* Horizontal strip of the old rect no longer covered (full width). */
    if (dy > 0) {
        compose_region((uint32_t)old_x, (uint32_t)old_y, width, abs_dy);
    } else if (dy < 0) {
        compose_region((uint32_t)old_x, (uint32_t)(old_y + (int32_t)height + dy),
                       width, abs_dy);
    }
    /* Vertical strip, only over the rows shared by old and new rects. */
    if (dx) {
        uint32_t strip_y = (uint32_t)(dy > 0 ? window->y : old_y);
        uint32_t strip_height = height - abs_dy;
        uint32_t strip_x = (uint32_t)(dx > 0
            ? old_x : old_x + (int32_t)width + dx);
        compose_region(strip_x, strip_y, abs_dx, strip_height);
    }
}

static void focus_window(uint32_t slot) {
    if (focused_window == slot) {
        return;
    }
    managed_window_t* previous = window_by_slot(focused_window);
    if (previous) {
        enqueue_event(previous, WINDOW_EVENT_FOCUS_OUT, 0, 0, 0, 0, 0);
    }
    focused_window = (uint16_t)slot;
    enqueue_event(&windows[slot], WINDOW_EVENT_FOCUS_IN, 0, 0, 0, 0, 0);
    if (next_order == UINT32_MAX) {
        uint32_t order = 1;
        for (uint32_t current = 1; current < WINDOW_LIMIT + 1; current++) {
            for (uint32_t i = 0; i < WINDOW_LIMIT; i++) {
                managed_window_t* window = window_by_slot(i);
                if (window && window->order == current) {
                    window->order = order++;
                }
            }
        }
        next_order = order;
    }
    windows[slot].order = next_order++;
}

/* Initializes window slots and terminal capture state; the desktop is handled by callers. */
void window_manager_init(void) {
    memset(windows, 0, sizeof(windows));
    next_window_id = 1;
    next_order = 1;
    next_event_sequence = 1;
    allocated_surface_bytes = 0;
    focused_window = UINT16_MAX;
    dragging_window = UINT16_MAX;
    drag_offset_x = 0;
    drag_offset_y = 0;
    last_mouse_x = 0;
    last_mouse_y = 0;
    last_mouse_buttons = 0;
    have_mouse_state = 0;
    cursor_background_valid = 0;
    terminal_owner_pid = 0;
    terminal_output_count = 0;
}

int window_manager_create(int owner_pid, const window_create_request_t* request,
                          uint32_t* window_id) {
    if (!video_is_framebuffer() || !request || !window_id) {
        return 0;
    }
    int title_terminated = 0;
    int title_nonempty = 0;
    for (uint32_t i = 0; i < sizeof(request->title); i++) {
        if (!request->title[i]) {
            title_terminated = 1;
            break;
        }
        title_nonempty = 1;
    }
    uint32_t max_width = video_width() > 16 ? video_width() - 16 : 0;
    uint32_t max_height = video_height() > WINDOW_TOPBAR + WINDOW_DOCK + 40
        ? video_height() - WINDOW_TOPBAR - WINDOW_DOCK - 40 : 0;
    if (!request->width || !request->height ||
        request->width > max_width || request->height > max_height ||
        !title_nonempty || !title_terminated) {
        return 0;
    }

    uint32_t slot = WINDOW_LIMIT;
    for (uint32_t i = 0; i < WINDOW_LIMIT; i++) {
        if (!windows[i].used) {
            slot = i;
            break;
        }
    }
    if (slot == WINDOW_LIMIT || next_window_id == 0) {
        return 0;
    }

    managed_window_t* window = &windows[slot];
    memset(window, 0, sizeof(*window));
    window->used = 1;
    window->owner_pid = owner_pid;
        window->no_titlebar = (request->flags & WINDOW_FLAG_NO_TITLEBAR) != 0;
    window->id = next_window_id++;
    window->width = request->width;
    window->height = request->height;
    window->x = request->x;
    window->y = request->y;
    if (window->x < 0) {
        window->x = 0;
    }
    if (window->y < (int32_t)WINDOW_TOPBAR + 2) {
        window->y = WINDOW_TOPBAR + 2;
    }
    uint32_t outer_width = window->width + WINDOW_FRAME * 2;
    uint32_t outer_height = window->height + window_titlebar_height(window) +
        WINDOW_FRAME * 2;
    if ((uint32_t)window->x + outer_width > video_width()) {
        window->x = (int32_t)(video_width() - outer_width);
    }
    if ((uint32_t)window->y + outer_height > video_height() - WINDOW_DOCK) {
        window->y = (int32_t)(video_height() - WINDOW_DOCK - outer_height);
    }
    memcpy(window->title, request->title, sizeof(window->title));
    desktop_active = 1;
    if (!strcmp(window->title, "Naroch Terminal") && !terminal_owner_pid) {
        terminal_owner_pid = owner_pid;
    }
    focus_window(slot);
    *window_id = window->id;
    render_scene();
    return 1;
}

/* Removes one process-owned window and redraws affected screen content. */
int window_manager_destroy(int owner_pid, uint32_t window_id) {
    managed_window_t* window = window_by_id(owner_pid, window_id);
    if (!window) {
        return 0;
    }
    if (window->pixels) {
        allocated_surface_bytes -= window->surface_size;
        kfree(window->pixels);
    }
    uint32_t slot = (uint32_t)(window - windows);
    if (focused_window == slot) {
        focused_window = UINT16_MAX;
        uint32_t order = 0;
        uint32_t next_focus = WINDOW_LIMIT;
        for (uint32_t i = 0; i < WINDOW_LIMIT; i++) {
            managed_window_t* candidate = window_by_slot(i);
            if (i != slot && candidate && candidate->order >= order) {
                next_focus = i;
                order = candidate->order;
            }
        }
        if (next_focus < WINDOW_LIMIT) {
            focus_window(next_focus);
        }
    }
    if (dragging_window == slot) {
        dragging_window = UINT16_MAX;
        drag_offset_x = 0;
        drag_offset_y = 0;
    }
    memset(window, 0, sizeof(*window));
    render_scene();
    return 1;
}

int window_manager_present(int owner_pid, uint32_t window_id,
                           uint32_t user_pixels, uint32_t length) {
    managed_window_t* window = window_by_id(owner_pid, window_id);
    uint64_t expected = window
        ? (uint64_t)window->width * window->height * pixel_bytes() : 0;
    if (!window || !user_pixels || expected > WINDOW_MAX_SURFACE_BYTES ||
        expected > UINT32_MAX || length != expected ||
        !paging_user_range_valid(user_pixels, length)) {
        return 0;
    }
    if (!window->pixels) {
        if (allocated_surface_bytes > WINDOW_TOTAL_SURFACE_BYTES - length) {
            return 0;
        }
        window->pixels = kmalloc(length);
        if (!window->pixels) {
            return 0;
        }
        window->surface_size = length;
        allocated_surface_bytes += length;
    }
    memcpy(window->pixels, (const void*)user_pixels, length);
    uint32_t top_order = 0;
    for (uint32_t i = 0; i < WINDOW_LIMIT; i++) {
        managed_window_t* candidate = window_by_slot(i);
        if (candidate && candidate->order > top_order) {
            top_order = candidate->order;
        }
    }
    if (window->order == top_order) {
        video_begin_frame();
        erase_cursor();
        uint32_t client_x = (uint32_t)window->x + WINDOW_FRAME;
        uint32_t client_y = (uint32_t)window->y +
            WINDOW_FRAME + window_titlebar_height(window);
        video_fill_rect(client_x, client_y, window->width, window->height,
                        0xF0);
        video_blit_rect(window->pixels, window->surface_size,
                        window->width * pixel_bytes(),
                        client_x, client_y, window->width, window->height);
        draw_cursor(last_mouse_x, last_mouse_y);
        video_end_frame();
    } else {
        redraw_window_area(window);
    }
    return 1;
}

int window_manager_present_rect(int owner_pid, uint32_t window_id,
                                uint32_t user_pixels, uint32_t length,
                                uint32_t x, uint32_t y,
                                uint32_t width, uint32_t height) {
    managed_window_t* window = window_by_id(owner_pid, window_id);
    uint64_t expected = window
        ? (uint64_t)window->width * window->height * pixel_bytes() : 0;
    if (!window || !window->pixels || !user_pixels ||
        expected > UINT32_MAX || length != expected ||
        !paging_user_range_valid(user_pixels, length) ||
        !width || !height || x > window->width || y > window->height ||
        width > window->width - x || height > window->height - y) {
        return 0;
    }

    uint32_t bytes_per_pixel = pixel_bytes();
    uint32_t surface_pitch = window->width * bytes_per_pixel;
    uint32_t row_bytes = width * bytes_per_pixel;
    uint32_t x_offset = x * bytes_per_pixel;
    for (uint32_t row = 0; row < height; row++) {
        uint32_t offset = (y + row) * surface_pitch + x_offset;
        memcpy(window->pixels + offset,
               (const void*)(user_pixels + offset), row_bytes);
    }

    uint32_t top_order = 0;
    for (uint32_t i = 0; i < WINDOW_LIMIT; i++) {
        managed_window_t* candidate = window_by_slot(i);
        if (candidate && candidate->order > top_order) {
            top_order = candidate->order;
        }
    }
    if (window->order == top_order) {
        video_begin_frame();
        erase_cursor();
        uint32_t client_x = (uint32_t)window->x + WINDOW_FRAME + x;
        uint32_t client_y = (uint32_t)window->y +
            WINDOW_FRAME + window_titlebar_height(window) + y;
        for (uint32_t row = 0; row < height; row++) {
            uint32_t offset = (y + row) * surface_pitch + x_offset;
            video_blit_rect(window->pixels + offset, row_bytes, row_bytes,
                            client_x, client_y + row, width, 1);
        }
        draw_cursor(last_mouse_x, last_mouse_y);
        video_end_frame();
    } else {
        redraw_window_area(window);
    }
    return 1;
}

/* Copies one queued window event to ring-3 and advances its sequence accounting. */
int window_manager_poll_event(int owner_pid, uint32_t user_event) {
    if (!paging_user_range_writable(user_event, sizeof(window_event_t))) {
        return -1;
    }
    managed_window_t* selected = 0;
    uint32_t selected_sequence = UINT32_MAX;
    for (uint32_t i = 0; i < WINDOW_LIMIT; i++) {
        managed_window_t* window = window_by_slot(i);
        if (!window || window->owner_pid != owner_pid || !window->event_count) {
            continue;
        }
        uint32_t sequence = window->event_sequences[window->event_head];
        if (!selected || sequence < selected_sequence) {
            selected = window;
            selected_sequence = sequence;
        }
    }
    if (!selected) {
        return 0;
    }
    window_event_t event = selected->events[selected->event_head];
    if (!paging_copy_to_user_in(paging_current_address_space(), user_event,
                                &event, sizeof(event))) {
        return -1;
    }
    selected->event_head =
        (selected->event_head + 1) % WINDOW_EVENT_CAPACITY;
    selected->event_count--;
    selected->dropped = 0;
    if (!selected->event_count) {
        selected->event_head = 0;
    }
    return 1;
}

int window_manager_input_pid(void) {
    managed_window_t* window = window_by_slot(focused_window);
    return window ? window->owner_pid : 0;
}

int window_manager_has_window(int owner_pid) {
    for (uint32_t i = 0; i < WINDOW_LIMIT; i++) {
        if (windows[i].used && windows[i].owner_pid == owner_pid) {
            return 1;
        }
    }
    return 0;
}

/* Removes all resources owned by an exiting process and redirects terminal output if needed. */
void window_manager_process_exit(int owner_pid) {
    for (uint32_t i = 0; i < WINDOW_LIMIT; i++) {
        if (windows[i].used && windows[i].owner_pid == owner_pid) {
            window_manager_destroy(owner_pid, windows[i].id);
        }
    }
    if (terminal_owner_pid == owner_pid) {
        terminal_owner_pid = 0;
        terminal_output_count = 0;
    }
}

int window_manager_terminal_output(int writer_parent_pid, const void* data,
                                   uint32_t length) {
    if (!terminal_owner_pid || writer_parent_pid != terminal_owner_pid) {
        return -1;
    }
    uint32_t available = TERMINAL_OUTPUT_CAPACITY - terminal_output_count;
    if (length > available) {
        return -28;
    }
    if (length) {
        memcpy(terminal_output + terminal_output_count, data, length);
        terminal_output_count += length;
    }
    return (int)length;
}

int window_manager_terminal_read(int owner_pid, uint32_t user_buffer,
                                 uint32_t length) {
    if (owner_pid != terminal_owner_pid || !current_task) {
        return 0;
    }
    uint32_t amount = length < terminal_output_count
        ? length : terminal_output_count;
    if (!amount) {
        return 0;
    }
    if (!paging_copy_to_user_in(current_task->page_directory, user_buffer,
                                terminal_output, amount)) {
        return -1;
    }
    terminal_output_count -= amount;
    memmove(terminal_output, terminal_output + amount, terminal_output_count);
    return (int)amount;
}

void window_manager_poll_mouse(void) {
    if (!video_is_framebuffer() || !ps2_mouse_is_available()) {
        return;
    }
    ps2_mouse_state_t state;
    ps2_mouse_get_state(&state);
    if (have_mouse_state && state.x == last_mouse_x &&
        state.y == last_mouse_y && state.buttons == last_mouse_buttons) {
        return;
    }
    int moved = !have_mouse_state || state.x != last_mouse_x ||
        state.y != last_mouse_y;
    uint8_t changed_buttons = state.buttons ^ last_mouse_buttons;
    int redraw_scene = 0;
    int dragged_window_moved = 0;
    int32_t old_window_x = 0;
    int32_t old_window_y = 0;
    managed_window_t* moved_window = 0;
    video_begin_frame();
    if (moved && !redraw_scene) {
        erase_cursor();
    }
    last_mouse_x = state.x;
    last_mouse_y = state.y;
    have_mouse_state = 1;

    if (dragging_window != UINT16_MAX && (state.buttons & 1)) {
        managed_window_t* dragged = window_by_slot(dragging_window);
        if (dragged) {
            int32_t previous_x = dragged->x;
            int32_t previous_y = dragged->y;
            int32_t next_x = (int32_t)state.x - drag_offset_x;
            int32_t next_y = (int32_t)state.y - drag_offset_y;
            uint32_t outer_width = dragged->width + WINDOW_FRAME * 2;
            uint32_t outer_height = dragged->height + window_titlebar_height(window) +
                WINDOW_FRAME * 2;
            if (next_x < 0) {
                next_x = 0;
            }
            if (next_y < (int32_t)WINDOW_TOPBAR) {
                next_y = WINDOW_TOPBAR;
            }
            if ((uint32_t)next_x + outer_width > video_width()) {
                next_x = (int32_t)(video_width() - outer_width);
            }
            if ((uint32_t)next_y + outer_height >
                video_height() - WINDOW_DOCK) {
                next_y = (int32_t)(video_height() - WINDOW_DOCK -
                                   outer_height);
            }
            dragged_window_moved =
                next_x != dragged->x || next_y != dragged->y;
            if (dragged_window_moved) {
                old_window_x = previous_x;
                old_window_y = previous_y;
                moved_window = dragged;
            }
            dragged->x = next_x;
            dragged->y = next_y;
        }
    }

    if (changed_buttons & 1) {
        int slot = top_window_at(state.x, state.y);
        if (slot >= 0 && (state.buttons & 1)) {
            managed_window_t* window = &windows[slot];
            redraw_scene = focused_window != (uint16_t)slot;
            focus_window((uint32_t)slot);
            uint32_t local_x = state.x - (uint32_t)window->x;
            uint32_t local_y = state.y - (uint32_t)window->y;
            if (local_y < window_titlebar_height(window) + WINDOW_FRAME) {
                if (local_x >= WINDOW_FRAME &&
                    local_x < WINDOW_FRAME + 20) {
                    enqueue_event(window, WINDOW_EVENT_CLOSE, 0, 0,
                                  1, 1, state.buttons);
                } else {
                    dragging_window = (uint16_t)slot;
                    drag_offset_x = (int32_t)local_x;
                    drag_offset_y = (int32_t)local_y;
                }
            } else if (local_x >= WINDOW_FRAME &&
                       local_x < WINDOW_FRAME + window->width) {
                enqueue_event(window, WINDOW_EVENT_MOUSE_BUTTON,
                    (int32_t)(local_x - WINDOW_FRAME),
                    (int32_t)(local_y - WINDOW_FRAME - window_titlebar_height(window)),
                    1, 1, state.buttons);
            }
        }
    }
    if (changed_buttons & 1 && !(state.buttons & 1)) {
        if (dragging_window != UINT16_MAX) {
            dragging_window = UINT16_MAX;
            drag_offset_x = 0;
            drag_offset_y = 0;
        } else {
            int slot = top_window_at(state.x, state.y);
            if (slot >= 0) {
                managed_window_t* window = &windows[slot];
                uint32_t local_x = state.x - (uint32_t)window->x;
                uint32_t local_y = state.y - (uint32_t)window->y;
                if (local_x >= WINDOW_FRAME &&
                    local_x < WINDOW_FRAME + window->width &&
                    local_y >= window_titlebar_height(window) + WINDOW_FRAME) {
                    enqueue_event(window, WINDOW_EVENT_MOUSE_BUTTON,
                        (int32_t)(local_x - WINDOW_FRAME),
                        (int32_t)(local_y - WINDOW_FRAME - window_titlebar_height(window)),
                        1, 0, state.buttons);
                }
            }
        }
    }
    if (moved) {
        int slot = top_window_at(state.x, state.y);
        if (slot >= 0) {
            managed_window_t* window = &windows[slot];
            int32_t local_x = (int32_t)state.x - window->x - WINDOW_FRAME;
            int32_t local_y = (int32_t)state.y - window->y - WINDOW_FRAME -
                window_titlebar_height(window);
            enqueue_event(window, WINDOW_EVENT_MOUSE_MOVE,
                          local_x, local_y, 0, 0, state.buttons);
        }
    }
    last_mouse_buttons = state.buttons;
    if (desktop_active) {
        if (redraw_scene) {
            render_scene();
        } else if (dragged_window_moved && moved_window) {
            erase_cursor();
            redraw_moved_window(moved_window, old_window_x, old_window_y);
            draw_cursor(last_mouse_x, last_mouse_y);
        } else if (moved) {
            draw_cursor(last_mouse_x, last_mouse_y);
        }
    }
    video_end_frame();
}