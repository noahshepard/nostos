#include "mmu_test.h"

#include "mmu_macros.h"
#include "mmu_map.h"
#include "mmu_regs.h"
#include "mmu_test_synth.h"
#include "printf.h"
#include "types.h"

// Records one check: bumps *passed if cond holds, otherwise prints a failure
// line naming the check. Always returns 1 (the number of checks run).
static size_t check(bool cond, const char* what, size_t* passed) {
    if (cond) {
        (*passed)++;
    } else {
        printf("TEST FAILED: %s\r\n", what);
    }
    return 1;
}

// The helpers below don't count anything themselves: each returns whether its
// condition holds, printing details when it doesn't, so that a test can
// combine several of them into one check().

// True if ret is 0 (want_ok) or negative (!want_ok).
static bool returned(int ret, bool want_ok) {
    bool ok = want_ok ? ret == 0 : ret < 0;
    if (!ok) {
        printf("  returned %d, expected %s\r\n", ret,
               want_ok ? "0" : "an error");
    }
    return ok;
}

// True if va is mapped to pa with the given attributes: walk finds the right
// descriptor, and translate gives pa both for the start of the page and for a
// byte in the middle of it.
static bool is_mapped(pagetable_t pt, vaddr_t va, paddr_t pa, uint64 attr) {
    uint64* desc = pagetable_walk(pt, va);
    if (!desc) {
        printf("  va %lx: walk returned nullptr\r\n", va);
        return false;
    }
    if (*desc != (pa | attr)) {
        printf("  va %lx: desc %lx, expected %lx\r\n", va, *desc, pa | attr);
        return false;
    }

    paddr_t got = 0;
    int ret = pagetable_translate(pt, va, &got);
    if (ret != 0 || got != pa) {
        printf("  va %lx: translate ret %d pa %lx, expected pa %lx\r\n", va,
               ret, got, pa);
        return false;
    }

    ret = pagetable_translate(pt, va + 0x123, &got);
    if (ret != 0 || got != pa + 0x123) {
        printf("  va %lx: translate ret %d pa %lx, expected pa %lx\r\n",
               va + 0x123, ret, got, pa + 0x123);
        return false;
    }
    return true;
}

// True if va is not mapped: walk gives nullptr and translate fails.
static bool is_unmapped(pagetable_t pt, vaddr_t va) {
    paddr_t got = 0;
    uint64* desc = pagetable_walk(pt, va);
    int ret = pagetable_translate(pt, va, &got);
    if (desc != nullptr || ret >= 0) {
        printf("  va %lx: expected unmapped, walk %p translate ret %d\r\n", va,
               desc, ret);
        return false;
    }
    return true;
}

// True if every page of [va, va + npages * PAGE_SIZE) maps to the matching
// page of [pa, ...), and the pages just before and after are unmapped. Stops
// at (and reports) the first page that is wrong.
static bool range_mapped(pagetable_t pt, vaddr_t va, paddr_t pa, uint64 npages,
                         uint64 attr) {
    for (uint64 i = 0; i < npages; i++) {
        if (!is_mapped(pt, va + i * PAGE_SIZE, pa + i * PAGE_SIZE, attr)) {
            printf("  (page %lu of %lu)\r\n", i, npages);
            return false;
        }
    }
    if (va >= PAGE_SIZE && !is_unmapped(pt, va - PAGE_SIZE)) return false;
    return is_unmapped(pt, va + npages * PAGE_SIZE);
}

static size_t tests_mmu_walk_synth(size_t* passed) {
    printf("-------- MMU WALK TESTS --------\r\n");
    size_t ran = 0;
    const struct synth_pt_case* cases;
    uint64 ncases;
    pagetable_t top = mmu_test_generate_synth_pt(&cases, &ncases);
    for (uint64 i = 0; i < ncases; i++) {
        // Walk and translate cases[i].va in top, compare with cases[i], and
        // print a fail line that includes cases[i].what.
        uint64* desc = pagetable_walk(top, cases[i].va);
        paddr_t pa;
        int ret = pagetable_translate(top, cases[i].va, &pa);
        if (cases[i].mapped) {
            if (ret != 0 || pa != cases[i].pa) {
                printf("  translate ret %d pa %lx, expected pa %lx\r\n", ret,
                       pa, cases[i].pa);
            }
            ran += check(ret == 0 && pa == cases[i].pa, cases[i].what, passed);

            if (!desc) {
                printf("  walk returned nullptr, expected desc %lx\r\n",
                       cases[i].desc);
            } else if (*desc != cases[i].desc) {
                printf("  desc %lx, expected desc %lx\r\n", *desc,
                       cases[i].desc);
            }
            ran += check(desc && *desc == cases[i].desc, cases[i].what, passed);
        } else {
            if (ret == 0 || pa != 0) {
                printf("  unmapped va translated: ret %d pa %lx\r\n", ret, pa);
            }
            ran += check(ret < 0 && pa == 0, cases[i].what, passed);

            if (desc) {
                printf("  unmapped va has desc pointer %p\r\n", desc);
            }
            ran += check(desc == nullptr, cases[i].what, passed);
        }
    }
    return ran;
}

static size_t tests_create_pt(size_t* passed) {
    printf("-------- CREATE PT TESTS --------\r\n");
    size_t ran = 0;
    pagetable_t pt = pagetable_create();

    ran += check(pt != nullptr, "create_pt: pagetable_create returns a table",
                 passed);
    if (!pt) return ran;

    bool zeroed = true;
    for (size_t i = 0; i < PAGE_SIZE / 8; i++) {
        if (pt[i] != 0) {
            printf("  entry %lu of ptable not zeroed (%lx)\r\n", i, pt[i]);
            zeroed = false;
            break;
        }
    }
    ran += check(zeroed, "create_pt: new table is zeroed", passed);

    return ran;
}

static size_t tests_map_addrs(size_t* passed) {
    printf("-------- MAP ADDR TESTS --------\r\n");
    size_t ran = 0;
    uint64 attr = DESC_DEFAULT_PAGE_ATTR;

    pagetable_t pt = pagetable_create();
    if (!pt) return check(false, "map_addrs: pagetable_create", passed);

    // Top-level index 1, all lower indices 0.
    vaddr_t va1 = 0x0008000000000;
    paddr_t pa1 = 0xFFF000;
    ran += check(
        returned(pagetable_add_mapping(pt, va1, pa1, attr), true) &&
            is_mapped(pt, va1, pa1, attr) && is_unmapped(pt, va1 + PAGE_SIZE),
        "map_addrs: va1 maps to pa1, next page stays unmapped", passed);

    // Same top-level and 2nd/3rd-level tables as va1, different last-level
    // index.
    vaddr_t va2 = va1 + 5 * PAGE_SIZE;
    paddr_t pa2 = 0x2000000;
    ran += check(returned(pagetable_add_mapping(pt, va2, pa2, attr), true) &&
                     is_mapped(pt, va2, pa2, attr),
                 "map_addrs: va2 (same last-level table) maps to pa2", passed);

    // Same top-level entry as va1, but different 2nd-, 3rd- and last-level
    // indices.
    vaddr_t va3 = va1 + (1ULL << 30) + (1ULL << 21) + (1ULL << 12);
    paddr_t pa3 = 0x3456000;
    ran += check(returned(pagetable_add_mapping(pt, va3, pa3, attr), true) &&
                     is_mapped(pt, va3, pa3, attr),
                 "map_addrs: va3 (same L0, new L1/L2/L3) maps to pa3", passed);

    // Different top-level entry: the very last page of the low half.
    vaddr_t va4 = 0x7FFFFFFFF000;
    paddr_t pa4 = 0x7000000;
    ran += check(returned(pagetable_add_mapping(pt, va4, pa4, attr), true) &&
                     is_mapped(pt, va4, pa4, attr),
                 "map_addrs: va4 (different L0) maps to pa4", passed);

    // Earlier mappings must survive later ones.
    ran +=
        check(is_mapped(pt, va1, pa1, attr) && is_mapped(pt, va2, pa2, attr) &&
                  is_mapped(pt, va3, pa3, attr),
              "map_addrs: va1-va3 still mapped at end", passed);

    // Address 0 was never mapped.
    ran += check(is_unmapped(pt, 0), "map_addrs: va 0 unmapped", passed);

    return ran;
}

static size_t tests_map_ranges(size_t* passed) {
    printf("-------- MAP RANGE TESTS --------\r\n");
    size_t ran = 0;
    uint64 attr = DESC_DEFAULT_PAGE_ATTR;

    pagetable_t pt = pagetable_create();
    if (!pt) return check(false, "map_ranges: pagetable_create", passed);

    // 1 page.
    vaddr_t va = 0x10000000;
    paddr_t pa = 0x40000000;
    ran +=
        check(returned(pagetable_add_range_mapping(pt, va, pa, PAGE_SIZE, attr),
                       true) &&
                  range_mapped(pt, va, pa, 1, attr),
              "map_ranges: 1-page range", passed);

    // 10 pages.
    va = 0x20000000;
    pa = 0x41000000;
    ran += check(
        returned(pagetable_add_range_mapping(pt, va, pa, 10 * PAGE_SIZE, attr),
                 true) &&
            range_mapped(pt, va, pa, 10, attr),
        "map_ranges: 10-page range", passed);

    // 1000 pages, starting at last-level index 500, so it spans three
    // last-level tables (crosses two L3 table boundaries).
    va = 0x30000000 + 500 * PAGE_SIZE;
    pa = 0x50000000;
    ran += check(returned(pagetable_add_range_mapping(pt, va, pa,
                                                      1000 * PAGE_SIZE, attr),
                          true) &&
                     range_mapped(pt, va, pa, 1000, attr),
                 "map_ranges: 1000-page range across L3 tables", passed);

    // 8 pages straddling a 1 GB boundary, so the range also crosses into a
    // different 2nd-level entry (and so a different 3rd-level table too).
    va = (2ULL << 30) - 4 * PAGE_SIZE;
    pa = 0x60000000;
    ran += check(
        returned(pagetable_add_range_mapping(pt, va, pa, 8 * PAGE_SIZE, attr),
                 true) &&
            range_mapped(pt, va, pa, 8, attr),
        "map_ranges: 8-page range straddling 1 GB boundary", passed);

    // The earlier small ranges are still intact.
    ran += check(range_mapped(pt, 0x10000000, 0x40000000, 1, attr) &&
                     range_mapped(pt, 0x20000000, 0x41000000, 10, attr),
                 "map_ranges: earlier ranges still intact", passed);

    return ran;
}

static size_t reject_invalid_addrs(size_t* passed) {
    printf("-------- REJECT INVALID ADDR TESTS --------\r\n");
    size_t ran = 0;
    uint64 attr = DESC_DEFAULT_PAGE_ATTR;

    pagetable_t pt = pagetable_create();
    if (!pt) return check(false, "reject_invalid: pagetable_create", passed);

    vaddr_t va = 0x40000000;
    paddr_t pa = 0x80000000;

    // Each rejection must also leave va unmapped.
    ran +=
        check(returned(pagetable_add_mapping(pt, va + 0x10, pa, attr), false) &&
                  is_unmapped(pt, va),
              "reject_invalid: add_mapping rejects unaligned va", passed);

    ran +=
        check(returned(pagetable_add_mapping(pt, va, pa + 0x10, attr), false) &&
                  is_unmapped(pt, va),
              "reject_invalid: add_mapping rejects unaligned pa", passed);

    ran +=
        check(returned(pagetable_add_mapping(pt, va + PAGE_SIZE - 1, pa, attr),
                       false) &&
                  is_unmapped(pt, va),
              "reject_invalid: add_mapping rejects va + PAGE_SIZE - 1", passed);

    ran += check(returned(pagetable_add_range_mapping(pt, va + 0x10, pa,
                                                      4 * PAGE_SIZE, attr),
                          false) &&
                     is_unmapped(pt, va),
                 "reject_invalid: range rejects unaligned va", passed);

    ran += check(returned(pagetable_add_range_mapping(pt, va, pa + 0x10,
                                                      4 * PAGE_SIZE, attr),
                          false) &&
                     is_unmapped(pt, va),
                 "reject_invalid: range rejects unaligned pa", passed);

    ran += check(returned(pagetable_add_range_mapping(pt, va, pa,
                                                      4 * PAGE_SIZE + 8, attr),
                          false) &&
                     is_unmapped(pt, va),
                 "reject_invalid: range rejects unaligned size", passed);

    ran += check(
        returned(pagetable_add_range_mapping(pt, va, pa, 1, attr), false) &&
            is_unmapped(pt, va),
        "reject_invalid: range rejects 1-byte size", passed);

    // Sanity: the same aligned values are accepted afterwards.
    ran += check(returned(pagetable_add_mapping(pt, va, pa, attr), true) &&
                     is_mapped(pt, va, pa, attr),
                 "reject_invalid: aligned va/pa accepted after rejections",
                 passed);

    return ran;
}

static size_t reject_dup_addrs(size_t* passed) {
    printf("-------- REJECT DUPLICATE ADDR TESTS --------\r\n");
    size_t ran = 0;
    uint64 attr = DESC_DEFAULT_PAGE_ATTR;

    pagetable_t pt = pagetable_create();
    if (!pt) return check(false, "reject_dup: pagetable_create", passed);

    // An individual page at A, and an 8-page range at B.
    vaddr_t a = 0x50000000;
    paddr_t a_pa = 0x90000000;
    vaddr_t b = 0x60000000;
    paddr_t b_pa = 0xA0000000;
    paddr_t other_pa = 0xB0000000;

    ran += check(
        returned(pagetable_add_mapping(pt, a, a_pa, attr), true) &&
            returned(
                pagetable_add_range_mapping(pt, b, b_pa, 8 * PAGE_SIZE, attr),
                true) &&
            is_mapped(pt, a, a_pa, attr) && range_mapped(pt, b, b_pa, 8, attr),
        "reject_dup: setup maps page A and 8-page range B", passed);

    // Each rejection must also leave A / B exactly as they were.
    ran +=
        check(returned(pagetable_add_mapping(pt, a, other_pa, attr), false) &&
                  is_mapped(pt, a, a_pa, attr),
              "reject_dup: single page on top of A rejected", passed);

    ran += check(
        returned(pagetable_add_mapping(pt, b + 3 * PAGE_SIZE, other_pa, attr),
                 false) &&
            range_mapped(pt, b, b_pa, 8, attr),
        "reject_dup: single page inside B rejected", passed);

    // Starts 2 pages before A and runs into it. The 2 pages mapped before the
    // overlap was hit should be rolled back.
    ran += check(
        returned(pagetable_add_range_mapping(pt, a - 2 * PAGE_SIZE, other_pa,
                                             4 * PAGE_SIZE, attr),
                 false) &&
            is_mapped(pt, a, a_pa, attr) &&
            is_unmapped(pt, a - 2 * PAGE_SIZE) &&
            is_unmapped(pt, a - PAGE_SIZE),
        "reject_dup: range running into A rejected and rolled back", passed);

    ran += check(
        returned(pagetable_add_range_mapping(pt, b - 2 * PAGE_SIZE, other_pa,
                                             4 * PAGE_SIZE, attr),
                 false) &&
            range_mapped(pt, b, b_pa, 8, attr),
        "reject_dup: range running into B rejected", passed);

    ran += check(
        returned(pagetable_add_range_mapping(pt, b + 6 * PAGE_SIZE, other_pa,
                                             4 * PAGE_SIZE, attr),
                 false) &&
            range_mapped(pt, b, b_pa, 8, attr),
        "reject_dup: range starting inside B rejected", passed);

    ran += check(returned(pagetable_add_range_mapping(pt, b, other_pa,
                                                      8 * PAGE_SIZE, attr),
                          false) &&
                     range_mapped(pt, b, b_pa, 8, attr),
                 "reject_dup: exact duplicate of B rejected", passed);

    return ran;
}

void mmu_run_tests() {
    size_t passed = 0;
    size_t ran = 0;

    ran += tests_mmu_walk_synth(&passed);
    ran += tests_create_pt(&passed);
    ran += tests_map_addrs(&passed);
    ran += tests_map_ranges(&passed);
    ran += reject_invalid_addrs(&passed);
    ran += reject_dup_addrs(&passed);

    printf("TESTING COMPLETE: %lu/%lu tests passed\r\n", passed, ran);
}
