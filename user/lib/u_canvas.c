#include "u_canvas.h"

#include "font8x8.h"

int set_pixel(canvas_t* canvas, pixel_t x, pixel_t y, color_t color) {
    if (!canvas || x >= canvas->width || y >= canvas->height) {
        return -1;
    }

    canvas->pixels[y * (canvas->pitch / sizeof(uint32)) + x] = color.raw;
    return 0;
}

int fill_rect(canvas_t* canvas, pixel_t x, pixel_t y, pixel_t width,
              pixel_t height, color_t color) {
    if (!canvas || x + width > canvas->width || y + height > canvas->height) {
        return -1;
    }

    for (pixel_t j = 0; j < height; j++) {
        for (pixel_t i = 0; i < width; i++) {
            if (set_pixel(canvas, x + i, y + j, color) != 0) return -1;
        }
    }
    canvas->changed = true;
    return 0;
}

int draw_char(canvas_t* canvas, char c, pixel_t x, pixel_t y, pixel_t scale) {
    return draw_char_color(
        canvas, c, x, y, scale,
        (color_t){.color = {.a = 0xFF, .r = 0x00, .g = 0x00, .b = 0x00}});
}

int draw_char_color(canvas_t* canvas, char c, pixel_t x, pixel_t y,
                    pixel_t scale, color_t color) {
    if ((unsigned char)c > 128) return -1;

    const char* font = font8x8_basic[(unsigned long)c];

    for (pixel_t row = 0; row < 8; row++) {
        char row_spec = font[row];
        for (pixel_t col = 0; col < 8; col++) {
            if ((row_spec >> col) & 0b1) {
                int ret = fill_rect(canvas, x + col * scale, y + row * scale,
                                    scale, scale, color);
                if (ret != 0) {
                    canvas->changed = true;
                    return ret;
                }
            }
        }
    }
    canvas->changed = true;
    return 0;
}

int draw_string(canvas_t* canvas, const char* s, pixel_t x, pixel_t y,
                pixel_t scale) {
    return draw_string_color(
        canvas, s, x, y, scale,
        (color_t){.color = {.a = 0xFF, .r = 0x00, .g = 0x00, .b = 0x00}});
}
int draw_string_color(canvas_t* canvas, const char* s, pixel_t x, pixel_t y,
                      pixel_t scale, color_t color) {
    if (!s) return -1;

    int ret;
    while (s[0] != '\0') {
        ret = draw_char_color(canvas, s[0], x, y, scale, color);
        if (ret != 0) {
            return ret;
        }
        s++;
        x += 8 * scale;
    }
    return 0;
}
