#ifndef _V_TERM_H
#define _V_TERM_H

#include "u_canvas.h"
#include "u_types.h"

typedef struct term {
    canvas_t* canvas;
    unsigned int row_number;
    unsigned int column_number;
    unsigned int font_size;
    unsigned int font_scale;
    color_t background_color;
    color_t text_color;
    char fmt_buf[256];
} term_t;

int term_init(term_t* term, canvas_t* canvas, pixel_t scale,
              color_t background_color, color_t text_color);

int term_putc(term_t* term, char c);

int term_printf(term_t* term, const char* fmt, ...);

#endif  // _V_TERM_H
