#include "lib/u_common.h"
#include "lib/u_syscalls.h"
#include "lib/u_vterm.h"

typedef enum ansi_state {
    ANSI_NORMAL,  // plain text
    ANSI_ESC,     // saw ESC
    ANSI_CSI,     // saw ESC [
    ANSI_CSI_2,   // saw ESC [ 2
} ansi_state_e;

#define ASCII_ESC 0x1B

static void term_clear_screen(term_t* term) {
    fill_rect(term->canvas, 0, 0, term->canvas->width, term->canvas->height,
              term->background_color);
    term->canvas->changed = true;
}

static void term_cursor_home(term_t* term) {
    term->row_number = 0;
    term->column_number = 0;
}

static void gterm_putc(term_t* term, ansi_state_e* state, char c) {
    switch (*state) {
        case ANSI_ESC:
            if (c == '[') {
                *state = ANSI_CSI;
                return;
            }
            break;
        case ANSI_CSI:
            if (c == 'H') {
                term_cursor_home(term);
                *state = ANSI_NORMAL;
                return;
            }
            if (c == '2') {
                *state = ANSI_CSI_2;
                return;
            }
            break;
        case ANSI_CSI_2:
            if (c == 'J') {
                term_clear_screen(term);
                *state = ANSI_NORMAL;
                return;
            }
            break;
        case ANSI_NORMAL:
            break;
    }

    // Plain text, or the byte that ended an unrecognized sequence
    if (c == ASCII_ESC) {
        *state = ANSI_ESC;
        return;
    }
    *state = ANSI_NORMAL;
    term_putc(term, c);
}

int main(void) {
    canvas_t* canvas = init_canvas();
    term_t term;

    color_t bg = {.color = {.a = 0xFF, .r = 0x00, .g = 0x00, .b = 0xFF}};
    color_t tx = {.color = {.a = 0xFF, .r = 0xFF, .g = 0xFF, .b = 0xFF}};

    if (term_init(&term, canvas, 1, bg, tx) != 0) {
        printf("GTERM: Error with term init!\n");
        return -1;
    }

    close(0);
    int console = open_console();  // console now opens at fd0 (stdin)

    int to_child[2];
    int from_child[2];

    if (pipe(to_child) == -1) return -1;
    if (pipe(from_child) == -1) return -1;

    spawn("sh", to_child[0], from_child[1]);
    close(to_child[0]);
    close(from_child[1]);

    int chars_waiting;
    char buf[128];
    ansi_state_e ansi_state = ANSI_NORMAL;

    while (true) {
        while ((chars_waiting = peek(console))) {
            if (chars_waiting < 0) return 1;
            int rd =
                read(console, buf, (chars_waiting > 128) ? 128 : chars_waiting);
            write(to_child[1], buf, (size_t)rd);
        }

        while ((chars_waiting = peek(from_child[0]))) {
            if (chars_waiting < 0) return 1;
            int rd = read(from_child[0], buf,
                          (chars_waiting > 128) ? 128 : chars_waiting);
            for (size_t i = 0; i < (size_t)rd; i++) {
                gterm_putc(&term, &ansi_state, buf[i]);
            }
        }
        yield();
    }
}
