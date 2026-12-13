#include "u_vterm.h"

#include "u_canvas.h"
#include "u_string.h"

static inline uint32 n_cols(term_t* term) {
    return term->canvas->width / (term->font_size * term->font_scale);
}
static inline uint32 n_rows(term_t* term) {
    return term->canvas->height / (term->font_size * term->font_scale);
}

int term_init(term_t* term, canvas_t* canvas, pixel_t scale,
              color_t background_color, color_t text_color) {
    if (!term || !canvas || scale == 0) return -1;

    term->canvas = canvas;
    term->column_number = 0;
    term->row_number = 0;
    term->font_size = 8;
    term->font_scale = scale;
    term->background_color = background_color;
    term->text_color = text_color;

    if (fill_rect(canvas, 0, 0, canvas->width, canvas->height,
                  background_color) != 0) {
        return -1;
    }
    canvas->changed = true;

    return 0;
}

static int scroll_screen(term_t* term) {
    if (!term || !term->canvas) return -1;

    size_t char_size = term->font_size * term->font_scale;

    canvas_t* canvas = term->canvas;
    size_t pitch = canvas->pitch;  // bytes/row

    uint8* pixels = (uint8*)canvas->pixels;
    size_t line_offset = pitch * char_size;

    size_t n = pitch * canvas->height - line_offset;

    memmove(pixels, pixels + line_offset, n);

    int ret = fill_rect(canvas, 0, canvas->height - char_size, canvas->width,
                        char_size, term->background_color);
    canvas->changed = true;
    return ret;
}

int term_putc(term_t* term, char c) {
    if (!term || !term->canvas) return -1;

    if (c == '\n') {
        term->column_number = 0;
        term->row_number++;
        return 0;
    }

    if (c == '\r') {
        term->column_number = 0;
        return 0;
    }

    if (c == '\b' || c == 0x7F) {
        if (term->column_number == 0 && term->row_number == 0) {
            return 0;
        }

        if (term->column_number == 0) {
            term->row_number--;
            term->column_number = n_cols(term) - 1;
        } else {
            term->column_number--;
        }

        uint32 char_size = term->font_size * term->font_scale;

        return fill_rect(term->canvas, term->column_number * char_size,
                         term->row_number * char_size, char_size, char_size,
                         term->background_color);
    }

    if (term->column_number >= n_cols(term)) {
        term->column_number = 0;
        term->row_number++;
    }

    while (term->row_number >= n_rows(term)) {
        int ret = scroll_screen(term);
        if (ret != 0) return ret;
        term->row_number--;
        term->column_number = 0;
    }

    uint32 char_size = (term->font_size * term->font_scale);
    pixel_t x = term->column_number * char_size;
    pixel_t y = term->row_number * char_size;

    // Clear the cell first; draw_char_color only sets the glyph's pixels.
    int ret = fill_rect(term->canvas, x, y, char_size, char_size,
                        term->background_color);
    if (ret != 0) return ret;

    ret = draw_char_color(term->canvas, c, x, y, term->font_scale,
                          term->text_color);
    if (ret != 0) return ret;

    term->column_number++;
    return 0;
}

int term_printf(term_t* term, const char* fmt, ...) {
    if (!term) return -1;

    va_list args;
    va_start(args, fmt);
    int fmt_sz = vsnprintf(term->fmt_buf, sizeof(term->fmt_buf), fmt, args);
    va_end(args);
    if (fmt_sz < 0) return fmt_sz;

    if ((size_t)fmt_sz >= sizeof(term->fmt_buf)) {
        fmt_sz = sizeof(term->fmt_buf) - 1;
    }

    for (int i = 0; i < fmt_sz; i++) {
        if (term_putc(term, term->fmt_buf[i]) != 0) return -1;
    }

    return 0;
}
