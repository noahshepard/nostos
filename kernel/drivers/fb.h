#ifndef FB_HEADER
#define FB_HEADER

#include "types.h"

#define FB_WIDTH 640
#define FB_HEIGHT 480

#define FB_DEPTH 32

typedef struct fb_info {
    uint32 width;
    uint32 height;
    uint32 pitch;    // bytes/row
    uint32 pitch_w;  // u32/row
    uint32 depth;    // bits/pixel
    uint32* pixels;
} fb_info_t;

extern fb_info_t* const fb_info;

int fb_init();

int fb_set_offset(uint32 offset);

#endif  // FB_HEADER
