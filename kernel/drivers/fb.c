#include "fb.h"

#include "mbox.h"
#include "memlayout.h"
#include "vm/cache.h"
#include "vm/mmu_macros.h"

static fb_info_t fb_info_data;
fb_info_t* const fb_info = &fb_info_data;

static volatile uint32 __attribute__((aligned(64))) mbox_buf[64];  // 35 used
static volatile uint32
    __attribute__((aligned(64))) offset_mbox_buf[64];  // 8 used;

_Static_assert(sizeof(mbox_buf) % 64 == 0,
               "mbox_buf is a multiple of cache size");
_Static_assert(sizeof(offset_mbox_buf) % 64 == 0,
               "offset_mbox_buf is a multiple of cache size");

int fb_init(void) {
    mbox_buf[0] = 35 * 4;        // total size of this buffer, in bytes
    mbox_buf[1] = MBOX_REQUEST;  // 0 == "this is a request"

    mbox_buf[2] = MBOX_TAG_SET_PHYS_WH;  // set the display resolution
    mbox_buf[3] = 8;                     // value buffer is 2 x uint32
    mbox_buf[4] = 0;
    mbox_buf[5] = FB_WIDTH;
    mbox_buf[6] = FB_HEIGHT;

    mbox_buf[7] = MBOX_TAG_SET_VIRT_WH;  // set the in-memory buffer size
    mbox_buf[8] = 8;  // (identical, for now; Quest 4 changes this)
    mbox_buf[9] = 0;
    mbox_buf[10] = FB_WIDTH;
    mbox_buf[11] = FB_HEIGHT * 2;

    mbox_buf[12] = MBOX_TAG_SET_VIRT_OFFS;  // no panning
    mbox_buf[13] = 8;
    mbox_buf[14] = 0;
    mbox_buf[15] = 0;  // x offset
    mbox_buf[16] = 0;  // y offset

    mbox_buf[17] = MBOX_TAG_SET_DEPTH;
    mbox_buf[18] = 4;
    mbox_buf[19] = 0;
    mbox_buf[20] = FB_DEPTH;  // 32 bits per pixel

    mbox_buf[21] = MBOX_TAG_SET_PIX_ORDER;
    mbox_buf[22] = 4;
    mbox_buf[23] = 0;
    mbox_buf[24] = 1;  // 1 == RGB

    mbox_buf[25] = MBOX_TAG_GET_FB;  // allocate the framebuffer
    mbox_buf[26] = 8;
    mbox_buf[27] = 0;
    mbox_buf[28] = 4096;  // request 4 KiB alignment;
    mbox_buf[29] = 0;     // ...the GPU replaces [28] with the bus address
                          //    and [29] with the size in bytes

    mbox_buf[30] = MBOX_TAG_GET_PITCH;  // ask how many bytes a row takes
    mbox_buf[31] = 4;
    mbox_buf[32] = 0;
    mbox_buf[33] = 0;  // ...the GPU replaces [33] with the pitch

    mbox_buf[34] = MBOX_TAG_LAST;  // end of tag list

    if (!mbox_call(mbox_buf, sizeof(mbox_buf))) {
        *fb_info = (fb_info_t){0};
        return 0;  // the GPU said no
    }

    uint32* cpu_pixels = (uint32*)mmu_pa_to_ptr(mbox_buf[28] & 0x3FFFFFFF);

    *fb_info = (fb_info_t){.width = FB_WIDTH,
                           .height = FB_HEIGHT,
                           .depth = FB_DEPTH,
                           .pitch = mbox_buf[33],
                           .pitch_w = (mbox_buf[33] / 4),
                           .pixels = cpu_pixels};

    return (int)mbox_buf[29];
}

int fb_set_offset(uint32 offset) {
    if (offset > FB_HEIGHT) {
        return -1;  // we never want offset + physical buf height > virtual buf
                    // height
    }

    offset_mbox_buf[0] = 8 * 4;  // buff size in bytes;
    offset_mbox_buf[1] = MBOX_REQUEST;

    offset_mbox_buf[2] = MBOX_TAG_SET_VIRT_OFFS;  // no panning
    offset_mbox_buf[3] = 8;
    offset_mbox_buf[4] = 0;
    offset_mbox_buf[5] = 0;       // x offset
    offset_mbox_buf[6] = offset;  // y offset

    offset_mbox_buf[7] = MBOX_TAG_LAST;

    if (!mbox_call(offset_mbox_buf, sizeof(mbox_buf))) {
        return -1;
    }
    return 0;
}
