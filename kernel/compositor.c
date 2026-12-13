#include "compositor.h"

#include "console.h"
#include "debug.h"
#include "drivers/fb.h"
#include "drivers/timer.h"
#include "memlayout.h"
#include "printf.h"
#include "proc.h"
#include "scheduling.h"
#include "utils.h"

bool disp_frame0 = true;

bool borders_frame0_sync = false;
bool borders_frame1_sync = false;

bool queue_borders_frame0_sync = false;
bool queue_borders_frame1_sync = false;

static uint64 stats_last_report_ms = 0;
static uint32 stats_refreshes = 0;
static uint32 stats_draws[5] = {0};  // indexed by window, new frame copied in
static uint32 stats_flips[5] = {0};  // indexed by window, synced from old frame
static uint32 stats_held_back = 0;   // unfinished vsync frames held back
// CNTPCT ticks spent copying, split by copy kind (draw = canvas -> fb,
// flip = old fb frame -> new fb frame)
static uint64 stats_draw_ticks = 0;
static uint64 stats_flip_ticks = 0;

bool killed_windows_frame0[5] = {false};
bool killed_windows_frame1[5] = {false};

// DEBUG_LVL=1: print only the average copy time, once every this many
// refreshes. DEBUG_LVL=2: print the full per-window breakdown every second.
#define COPY_REPORT_REFRESHES 300

static void report_stats() {
    uint64 now = get_uptime_ms();

    if (DEBUG_LEVEL >= 2) {
        if (now - stats_last_report_ms < 1000) return;

        printf("[compositor] %lums: %u refreshes, %u held back |",
               now - stats_last_report_ms, stats_refreshes, stats_held_back);
        for (size_t w = 1; w < 5; w++) {
            printf(" w%u: %u draw %u flip", (uint32)w, stats_draws[w],
                   stats_flips[w]);
        }
        printf(" |");
    } else {
        if (stats_refreshes < COPY_REPORT_REFRESHES) return;

        printf("[compositor] %u refreshes in %lums |", stats_refreshes,
               now - stats_last_report_ms);
    }

    // average copy time in microseconds: ticks / copies / (freq / 1e6)
    uint32 draws = 0, flips = 0;
    for (size_t w = 1; w < 5; w++) {
        draws += stats_draws[w];
        flips += stats_flips[w];
    }
    uint64 freq = get_freq();
    uint64 draw_us = draws ? (stats_draw_ticks * 1000000) / (freq * draws) : 0;
    uint64 flip_us = flips ? (stats_flip_ticks * 1000000) / (freq * flips) : 0;
    printf(" avg copy: draw %luus (%u) flip %luus (%u)", draw_us, draws,
           flip_us, flips);
    printf("\r\n");

    for (size_t w = 1; w < 5; w++) {
        stats_draws[w] = 0;
        stats_flips[w] = 0;
    }
    stats_draw_ticks = 0;
    stats_flip_ticks = 0;
    stats_refreshes = 0;
    stats_held_back = 0;
    stats_last_report_ms = now;
}

static inline size_t x_cord(size_t i) {
    return (i - 1) & 1;
}

static inline size_t y_cord(size_t i) {
    return ((i - 1) >> 1) & 1;
}

static void draw_canvas(canvas_t* canvas, uint32* upixels, size_t x, size_t y) {
    size_t fb_x0 = (x) ? (fb_info->width * 2) + 8 : 8;   // bytes
    size_t fb_y0 = (y) ? (fb_info->height / 2) + 2 : 2;  // rows

    uint32* pixels = (disp_frame0)
                         ? fb_info->pixels + fb_info->pitch_w * fb_info->height
                         : fb_info->pixels;

    uint64 t0 = 0;
    DEBUG(t0 = get_tick_count());
    for (size_t r = 0; r < canvas->height; r++) {
        uint8* fb_start =
            (uint8*)(pixels) + ((fb_y0 + r) * fb_info->pitch + fb_x0);
        uint8* canvas_start = (uint8*)(upixels) + (r * canvas->pitch);
        memcpy(fb_start, canvas_start, canvas->width * 4);
    }
    DEBUG(stats_draw_ticks += get_tick_count() - t0);
}

static void draw_border(canvas_t* canvas, size_t x, size_t y,
                        bool is_foreground) {
    uint32 outer_border = 0xFF808080;
    uint32 inner_border = (is_foreground) ? 0xFF00FFFF : outer_border;

    size_t fb_x0 = (x) ? (fb_info->width / 2) : 0;   // cols
    size_t fb_y0 = (y) ? (fb_info->height / 2) : 0;  // rows

    uint32* pixels = (disp_frame0)
                         ? fb_info->pixels + fb_info->pitch_w * fb_info->height
                         : fb_info->pixels;

    // draw horizontal borders
    for (uint32 i = 0; i < (fb_info->width / 2); i++) {
        *(pixels + (fb_y0 * fb_info->pitch_w) + fb_x0 + i) = outer_border;
        *(pixels + ((fb_y0 + 1) * fb_info->pitch_w) + fb_x0 + i) = inner_border;

        *(pixels + ((fb_y0 + canvas->height + 3) * fb_info->pitch_w) + fb_x0 +
          i) = outer_border;
        *(pixels + ((fb_y0 + canvas->height + 2) * fb_info->pitch_w) + fb_x0 +
          i) = inner_border;
    }

    // draw vertical borders
    for (uint32 j = 2; j < (fb_info->height / 2) - 2; j++) {
        *(pixels + ((fb_y0 + j) * fb_info->pitch_w) + fb_x0) = outer_border;
        *(pixels + ((fb_y0 + j) * fb_info->pitch_w) + fb_x0 + 1) = inner_border;

        *(pixels + ((fb_y0 + j) * fb_info->pitch_w) + fb_x0 + canvas->width +
          3) = outer_border;
        *(pixels + ((fb_y0 + j) * fb_info->pitch_w) + fb_x0 + canvas->width +
          2) = inner_border;
    }

    *(pixels + ((fb_y0 + 1) * fb_info->pitch_w) + fb_x0) = outer_border;
    *(pixels + ((fb_y0 + 1) * fb_info->pitch_w) + fb_x0 + (canvas->width + 3)) =
        outer_border;

    *(pixels + ((fb_y0 + canvas->height + 2) * fb_info->pitch_w) + fb_x0) =
        outer_border;
    *(pixels + ((fb_y0 + canvas->height + 2) * fb_info->pitch_w) + fb_x0 +
      (canvas->width + 3)) = outer_border;
}

static void flip_frame(canvas_t* canvas, size_t x, size_t y) {
    size_t fb_x0 = (x) ? (fb_info->width * 2) + 8 : 8;   // bytes
    size_t fb_y0 = (y) ? (fb_info->height / 2) + 2 : 2;  // rows

    uint32* pixels_new =
        (disp_frame0) ? fb_info->pixels + fb_info->pitch_w * fb_info->height
                      : fb_info->pixels;

    uint32* pixels_old =
        (disp_frame0) ? fb_info->pixels
                      : fb_info->pixels + fb_info->pitch_w * fb_info->height;

    uint64 t0 = 0;
    DEBUG(t0 = get_tick_count());
    for (size_t r = 0; r < canvas->height; r++) {
        uint8* fb_start_new =
            (uint8*)(pixels_new) + ((fb_y0 + r) * fb_info->pitch + fb_x0);
        uint8* fb_start_old =
            (uint8*)(pixels_old) + ((fb_y0 + r) * fb_info->pitch + fb_x0);
        memcpy(fb_start_new, fb_start_old, canvas->width * 4);
    }
    DEBUG(stats_flip_ticks += get_tick_count() - t0);
}

static void reset_canvas(size_t x, size_t y) {
    size_t fb_x0 = (x) ? (fb_info->width / 2) * 4 : 0;  // bytes
    size_t fb_y0 = (y) ? (fb_info->height / 2) : 0;     // rows
    size_t w = fb_info->width / 2;                      // px
    size_t h = fb_info->height / 2;                     // rows

    uint32* pixels = (disp_frame0)
                         ? fb_info->pixels + fb_info->pitch_w * fb_info->height
                         : fb_info->pixels;

    for (size_t r = 0; r < h; r++) {
        uint8* fb_start = (uint8*)pixels + (fb_y0 + r) * fb_info->pitch + fb_x0;
        memset(fb_start, 0, w * 4);
    }
}

void compositor_tick() {
    if (fb_info->pixels == NULL) {
        wakeup((void*)fb_info);
        return;
    }

    bool* killed_windows =
        (disp_frame0) ? killed_windows_frame1 : killed_windows_frame0;

    for (size_t i = 0; i < N_PROC; i++) {
        if (proc_table[i].state != UNUSED && proc_table[i].state != ZOMBIE &&
            proc_table[i].window > 0 && proc_table[i].window < 5) {
            if (killed_windows[proc_table[i].window]) {
                killed_windows[proc_table[i].window] = false;
            }

            size_t x = x_cord(proc_table[i].window);
            size_t y = y_cord(proc_table[i].window);

            if (foreground_proc_update) {
                proc_t* foreground_proc = get_foreground_proc();
                draw_border(proc_table[i].canvas, x, y,
                            foreground_proc != NULL &&
                                proc_table[i].pid == foreground_proc->pid);
            } else {
                if (disp_frame0 && !borders_frame1_sync) {
                    queue_borders_frame1_sync = true;
                    proc_t* foreground_proc = get_foreground_proc();
                    draw_border(proc_table[i].canvas, x, y,
                                foreground_proc != NULL &&
                                    proc_table[i].pid == foreground_proc->pid);
                }
                if (!disp_frame0 && !borders_frame0_sync) {
                    queue_borders_frame0_sync = true;
                    proc_t* foreground_proc = get_foreground_proc();
                    draw_border(proc_table[i].canvas, x, y,
                                foreground_proc != NULL &&
                                    proc_table[i].pid == foreground_proc->pid);
                }
            }

            if (proc_table[i].canvas->changed) {
                proc_table[i].canvas->changed = false;
                proc_table[i].canvas->in_sync0 = !disp_frame0;
                proc_table[i].canvas->in_sync1 = disp_frame0;

                if (proc_table[i].uses_vsync &&
                    proc_table[i].blocked_on ==
                        (void*)fb_info) {
                    // update and unblock;
                    draw_canvas(proc_table[i].canvas, proc_table[i].pixels_kptr,
                                x, y);
                    DEBUG(stats_draws[proc_table[i].window]++);
                } else if (proc_table[i].uses_vsync) {
                    // not blocked yet, copy data to other frame
                    flip_frame(proc_table[i].canvas, x, y);
                    DEBUG(stats_flips[proc_table[i].window]++);
                    DEBUG(stats_held_back++);
                } else {
                    // doesn't use vsync, update normally;
                    draw_canvas(proc_table[i].canvas, proc_table[i].pixels_kptr,
                                x, y);
                    DEBUG(stats_draws[proc_table[i].window]++);
                }
            } else {
                if (proc_table[i].canvas->in_sync1 &&
                    proc_table[i].canvas->in_sync0) {
                    continue;
                } else {
                    proc_table[i].canvas->in_sync0 = true;
                    proc_table[i].canvas->in_sync1 = true;
                    flip_frame(proc_table[i].canvas, x, y);
                    DEBUG(stats_flips[proc_table[i].window]++);
                }
            }
        }
    }
    if (foreground_proc_update) {
        borders_frame0_sync = !disp_frame0;
        borders_frame1_sync = disp_frame0;
    } else {
        borders_frame0_sync = queue_borders_frame0_sync;
        borders_frame1_sync = queue_borders_frame1_sync;
        queue_borders_frame0_sync = false;
        queue_borders_frame1_sync = false;
    }
    foreground_proc_update = false;

    for (size_t i = 1; i < 5; i++) {
        if (killed_windows[i]) {
            killed_windows[i] = false;
            reset_canvas(x_cord(i), y_cord(i));
        }
    }
    asm volatile("dsb sy" : : : "memory");
    wakeup((void*)fb_info);
    disp_frame0 = !disp_frame0;
    fb_set_offset(disp_frame0 ? 0 : fb_info->height);

    DEBUG(stats_refreshes++);
    DEBUG(report_stats());
}

void kill_window(uint8 window) {
    if (window > 4 || window == 0) return;

    killed_windows_frame0[window] = true;
    killed_windows_frame1[window] = true;
}
