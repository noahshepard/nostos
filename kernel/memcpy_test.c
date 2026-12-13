#include "memcpy_test.h"

#include "printf.h"
#include "types.h"
#include "utils.h"

#define MAX_LEN 4096
// Room on either side of the copy for alignment offsets and guard bytes.
#define PAD 32
#define GUARD 0xA5

static uint8 src_buf[MAX_LEN + 2 * PAD] __attribute__((aligned(8)));
static uint8 dst_buf[MAX_LEN + 2 * PAD] __attribute__((aligned(8)));

static const uint64 lengths[] = {0, 1, 7, 8, 9, 31, 32, 33, 300, 4000};

// (dest offset, src offset) pairs. Equal residues mod 8 take memcpy's
// word-for-word path; differing residues take the shifted path.
static const uint64 offsets[][2] = {{0, 0}, {3, 3}, {0, 5}, {5, 0}, {3, 7}};

// A pattern with no period of 8, so a word copied from the wrong offset
// shows up as a mismatch.
static uint8 pattern(uint64 i) { return (uint8)(i * 7 + (i >> 8) + 1); }

// Returns 1 if the copy is correct, 0 otherwise.
static int run_case(uint64 len, uint64 doff, uint64 soff) {
    for (uint64 i = 0; i < sizeof(src_buf); i++) {
        src_buf[i] = pattern(i);
        dst_buf[i] = GUARD;
    }

    uint8* d = dst_buf + PAD + doff;
    const uint8* s = src_buf + PAD + soff;

    if (memcpy(d, s, len) != d) {
        printf("  len=%u doff=%u soff=%u: wrong return value\r\n",
               (uint32)len, (uint32)doff, (uint32)soff);
        return 0;
    }

    for (uint64 i = 0; i < sizeof(dst_buf); i++) {
        uint8* p = dst_buf + i;
        uint8 want = (p >= d && p < d + len) ? s[p - d] : GUARD;
        if (*p != want) {
            printf(
                "  len=%u doff=%u soff=%u: byte %d is 0x%x, expected 0x%x\r\n",
                (uint32)len, (uint32)doff, (uint32)soff, (int)(p - d),
                (uint32)*p, (uint32)want);
            return 0;
        }
    }
    return 1;
}

void memcpy_test_run(void) {
    uint64 nlen = sizeof(lengths) / sizeof(lengths[0]);
    uint64 noff = sizeof(offsets) / sizeof(offsets[0]);
    int failed = 0;

    printf("memcpy tests:\r\n");
    for (uint64 i = 0; i < nlen; i++) {
        int ok = 1;
        for (uint64 j = 0; j < noff; j++) {
            ok &= run_case(lengths[i], offsets[j][0], offsets[j][1]);
        }
        printf("  [%s] len=%u\r\n", ok ? "PASS" : "FAIL", (uint32)lengths[i]);
        failed += !ok;
    }

    if (failed) {
        panic("memcpy tests: %d of %d lengths failed\r\n", failed, (int)nlen);
    }
    printf("memcpy tests: all %d lengths passed\r\n", (int)nlen);
}
