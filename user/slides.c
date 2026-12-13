// slides.c - a slide show (Project 6, Quest 8). Shows the BMP images in the
// working directory, in the order of their names, in this program's window:
//
//   cd /fat/slides
//   slides
//
// Keys (on the serial console, or wherever your terminal reads them):
//   space, n   next slide
//   p, b       previous slide
//   z          zoom in on a quarter of the slide; again for the next
//              quarter; after the fourth, back to the whole slide
//   q          quit
//
// A slide is a file whose name ends in ".bmp" (in any case): an
// uncompressed BMP image with 24 or 32 bits per pixel, at most 4096 pixels
// wide. Any size works: each slide is scaled to fit the window, keeping its
// proportions. To make one on your laptop:
//
//   macOS:    sips -s format bmp slide.png --out 1-slide.bmp
//   Linux:    convert slide.png -type TrueColor 1-slide.bmp   (ImageMagick)
//   Windows:  open it in Paint, and save it as a 24-bit bitmap
//
// The program reads each slide a row at a time, straight from the file, so
// slides can be much larger than this program's memory.

#include "u_canvas.h"
#include "u_common.h"
#include "u_fs.h"
#include "u_syscalls.h"

#define MAX_SLIDES 32
#define MAX_WIDTH 4096

static char names[MAX_SLIDES][NAME_MAX + 1];
static int nslides;
static uint8 row[4 * MAX_WIDTH];  // one row of the slide on screen

// What we need to know about an open BMP file.
struct bmp {
    int fd;
    uint32 width;
    uint32 height;
    bool top_down;  // rows stored from the top (BMP's usual order is bottom-up)
    uint32 bpp;     // bits per pixel: 24 or 32
    uint32 offset;  // where the pixels start in the file
    uint32 stride;  // bytes per stored row, padded to a multiple of 4
    uint32 rshift;  // where red, green and blue are in a 32-bit pixel
    uint32 gshift;
    uint32 bshift;
};

// ---------------------------------------------------------------------------
// Small helpers (our own, so as not to depend on your user/lib/u_string)
// ---------------------------------------------------------------------------

static uint32 le16(const uint8* p) {
    return (uint32)p[0] | (uint32)p[1] << 8;
}

static uint32 le32(const uint8* p) {
    return (uint32)p[0] | (uint32)p[1] << 8 | (uint32)p[2] << 16 |
           (uint32)p[3] << 24;
}

static char lower(char c) {
    return c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c;
}

static bool is_slide_name(const char* name, uint32 len) {
    return len > 4 && name[len - 4] == '.' && lower(name[len - 3]) == 'b' &&
           lower(name[len - 2]) == 'm' && lower(name[len - 1]) == 'p';
}

static int compare(const char* a, const char* b) {
    while (*a != '\0' && *a == *b) {
        a++;
        b++;
    }
    return (int)(uint8)*a - (int)(uint8)*b;
}

static void copy_name(char* dst, const char* src) {
    while ((*dst++ = *src++) != '\0') {
    }
}

// The position of the lowest set bit of an 8-bit-wide channel mask, or -1
// if `mask` is not 8 bits in a row on a byte boundary.
static int channel_shift(uint32 mask) {
    for (int s = 0; s <= 24; s += 8) {
        if (mask == 0xFFu << s) {
            return s;
        }
    }
    return -1;
}

// ---------------------------------------------------------------------------
// Finding the slides
// ---------------------------------------------------------------------------

// The names of the slides in the working directory, sorted, in `names`.
static int find_slides(void) {
    int fd = open(".", O_RDONLY);
    if (fd < 0) {
        return fd;
    }
    struct dirent d;
    nslides = 0;
    while (nslides < MAX_SLIDES && readdir(fd, &d) == 1) {
        if (d.type != T_FILE || !is_slide_name(d.name, d.namelen)) {
            continue;
        }
        // Insertion sort: there are only a few.
        int i = nslides++;
        while (i > 0 && compare(names[i - 1], d.name) > 0) {
            copy_name(names[i], names[i - 1]);
            i--;
        }
        copy_name(names[i], d.name);
    }
    close(fd);
    return 0;
}

// ---------------------------------------------------------------------------
// Reading BMP files
// ---------------------------------------------------------------------------

// Open slide `name`, and check that it is a BMP file that we can show.
// Returns 0, or prints why not and returns -1.
static int bmp_open(const char* name, struct bmp* b) {
    uint8 h[70];
    b->fd = open(name, O_RDONLY);
    if (b->fd < 0) {
        printf("slides: %s: %s\r\n", name, strerror(b->fd));
        return -1;
    }
    const char* why = nullptr;
    if (read(b->fd, h, sizeof(h)) != (int64)sizeof(h) || h[0] != 'B' ||
        h[1] != 'M') {
        why = "not a BMP file";
    } else {
        int32 width = (int32)le32(h + 18);
        int32 height = (int32)le32(h + 22);
        uint32 compression = le32(h + 30);
        b->offset = le32(h + 10);
        b->bpp = le16(h + 28);
        b->top_down = height < 0;
        b->width = width > 0 ? (uint32)width : 0;
        b->height = height < 0 ? (uint32)-height : (uint32)height;
        b->stride = (b->width * b->bpp + 31) / 32 * 4;
        // BI_RGB: blue, green, red (and, with 32 bits, one unused byte).
        b->bshift = 0;
        b->gshift = 8;
        b->rshift = 16;
        if (b->width == 0 || b->width > MAX_WIDTH || b->height == 0 ||
            b->height > 8 * MAX_WIDTH) {
            why = "too large, or empty";
        } else if (le32(h + 14) < 40 || le16(h + 26) != 1) {
            why = "an old kind of BMP file";
        } else if (b->bpp == 24 && compression == 0) {
            // fine
        } else if (b->bpp == 32 && compression == 0) {
            // fine
        } else if (b->bpp == 32 && compression == 3) {
            // BI_BITFIELDS: masks say where red, green and blue are.
            int r = channel_shift(le32(h + 54));
            int g = channel_shift(le32(h + 58));
            int bl = channel_shift(le32(h + 62));
            if (r < 0 || g < 0 || bl < 0) {
                why = "an unusual pixel format";
            } else {
                b->rshift = (uint32)r;
                b->gshift = (uint32)g;
                b->bshift = (uint32)bl;
            }
        } else {
            why = "not 24 or 32 bits per pixel, or compressed";
        }
    }
    if (why != nullptr) {
        printf("slides: %s: %s (see the top of user/slides.c)\r\n", name, why);
        close(b->fd);
        return -1;
    }
    return 0;
}

// Read row `y` (counting from the top) of the image into `row`.
static bool bmp_row(struct bmp* b, uint32 y) {
    uint32 stored = b->top_down ? y : b->height - 1 - y;
    uint64 at = b->offset + (uint64)stored * b->stride;
    uint32 n = b->width * (b->bpp / 8);
    return lseek(b->fd, (int64)at, SEEK_SET) == (int64)at &&
           read(b->fd, row, n) == (int64)n;
}

// Pixel x of `row`, as the canvas wants it: 0xAABBGGRR.
static uint32 bmp_pixel(struct bmp* b, uint32 x) {
    uint32 r, g, bl;
    if (b->bpp == 24) {
        const uint8* p = row + 3 * x;
        bl = p[0];
        g = p[1];
        r = p[2];
    } else {
        uint32 v = le32(row + 4 * x);
        r = (v >> b->rshift) & 0xFF;
        g = (v >> b->gshift) & 0xFF;
        bl = (v >> b->bshift) & 0xFF;
    }
    return 0xFF000000u | bl << 16 | g << 8 | r;
}

// ---------------------------------------------------------------------------
// Drawing
// ---------------------------------------------------------------------------

// Show slide `name` on canvas `c`: all of it (zoom 0), or one quarter of it
// (zoom 1 to 4: top left, top right, bottom left, bottom right), scaled to
// fit, in the middle, on black.
static void show(struct canvas* c, const char* name, int zoom) {
    for (uint32 y = 0; y < c->height; y++) {
        for (uint32 x = 0; x < c->width; x++) {
            c->pixels[y * c->pitch_w + x] = 0xFF000000u;
        }
    }
    struct bmp b;
    if (bmp_open(name, &b) == 0) {
        // The part of the slide to show: (sx, sy), sw by sh pixels.
        uint32 sw = zoom == 0 ? b.width : (b.width + 1) / 2;
        uint32 sh = zoom == 0 ? b.height : (b.height + 1) / 2;
        uint32 sx = zoom == 2 || zoom == 4 ? b.width - sw : 0;
        uint32 sy = zoom == 3 || zoom == 4 ? b.height - sh : 0;

        // As large as fits, with the same proportions: dw by dh pixels, at
        // (dx, dy) on the canvas.
        uint32 dw = c->width;
        uint32 dh = (uint32)((uint64)sh * dw / sw);
        if (dh > c->height) {
            dh = c->height;
            dw = (uint32)((uint64)sw * dh / sh);
        }
        uint32 dx = (c->width - dw) / 2;
        uint32 dy = (c->height - dh) / 2;

        uint32 last = (uint32)-1;  // the image row that is in `row` now
        bool ok = true;
        for (uint32 y = 0; ok && y < dh; y++) {
            uint32 iy = sy + (uint32)((uint64)y * sh / dh);
            if (iy != last) {
                ok = bmp_row(&b, iy);
                last = iy;
            }
            uint32* out = c->pixels + (dy + y) * c->pitch_w + dx;
            for (uint32 x = 0; ok && x < dw; x++) {
                out[x] = bmp_pixel(&b, sx + (uint32)((uint64)x * sw / dw));
            }
        }
        if (!ok) {
            printf("slides: %s: could not read all of it\r\n", name);
        }
        close(b.fd);
    }
    c->changed = 1;
    wait_for_vsync();
}

int main(void) {
    char cwd[PATH_MAX];
    if (getcwd(cwd, sizeof(cwd)) < 0) {
        cwd[0] = '.';
        cwd[1] = '\0';
    }
    int err = find_slides();
    if (err < 0) {
        printf("slides: cannot read %s: %s\r\n", cwd, strerror(err));
        return 1;
    }
    if (nslides == 0) {
        printf("slides: no slides (*.bmp files) in %s\r\n", cwd);
        return 1;
    }
    struct canvas* c = init_canvas();
    if (c == nullptr) {
        printf("slides: no window: is there a display? (make qemu-fb)\r\n");
        return 1;
    }
    printf(
        "slides: %d slides in %s. Keys: space next, p previous, z zoom, "
        "q quit\r\n",
        nslides, cwd);

    int i = 0;
    int zoom = 0;
    for (;;) {
        printf("slides: %d of %d: %s%s\r\n", i + 1, nslides, names[i],
               zoom ? " (zoomed in)" : "");
        show(c, names[i], zoom);
        char key;
        if (read(0, &key, 1) != 1 || key == 'q') {
            return 0;
        }
        if (key == ' ' || key == 'n') {
            i = i + 1 < nslides ? i + 1 : i;
            zoom = 0;
        } else if (key == 'p' || key == 'b') {
            i = i > 0 ? i - 1 : 0;
            zoom = 0;
        } else if (key == 'z') {
            zoom = (zoom + 1) % 5;
        }
    }
}
