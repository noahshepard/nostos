#ifndef U_CANVAS_H
#define U_CANVAS_H

#include "u_types.h"

typedef unsigned int pixel_t;

// Mirrors canvas_t in kernel/proc.h
typedef struct canvas {
    uint32* pixels;
    uint32 width;
    uint32 height;
    uint32 pitch;  // bytes
    uint32 pitch_w;
    volatile uint32 changed;
} canvas_t;

typedef struct color_val {
    unsigned char r;
    unsigned char g;
    unsigned char b;
    unsigned char a;
} color_val_t;

typedef union color {
    color_val_t color;
    unsigned int raw;
} color_t;

int set_pixel(canvas_t* canvas, pixel_t x, pixel_t y, color_t color);
int fill_rect(canvas_t* canvas, pixel_t x, pixel_t y, pixel_t width,
              pixel_t height, color_t color);

int draw_char(canvas_t* canvas, char c, pixel_t x, pixel_t y, pixel_t scale);
int draw_char_color(canvas_t* canvas, char c, pixel_t x, pixel_t y,
                    pixel_t scale, color_t color);

int draw_string(canvas_t* canvas, const char* s, pixel_t x, pixel_t y,
                pixel_t scale);
int draw_string_color(canvas_t* canvas, const char* s, pixel_t x, pixel_t y,
                      pixel_t scale, color_t color);

#endif  // U_CANVAS_H
