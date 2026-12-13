#include "uaccess.h"

#include "debug.h"
#include "limits.h"
#include "printf.h"
#include "proc.h"
#include "vm/mmu_macros.h"
#include "vm/mmu_map.h"
#include "vm/mmu_regs.h"

static bool user_pages_ok(const void* uaddr, size_t n, uint64 required,
                          uint64 forbidden) {
    if ((uintptr_t)uaddr + n < (uintptr_t)uaddr) {
        DEBUG(printf("uaddr (%p) + n (%lu) results in unsigned overflow\n",
                     uaddr, n));
        return false;
    }

    if (n == 0) return true;

    if (!current_proc || !current_proc->pt_l0) return false;

    vaddr_t page = PAGE_ALIGN_DOWN(uaddr);
    vaddr_t last = PAGE_ALIGN_DOWN((uintptr_t)uaddr + n - 1);

    for (;; page += PAGE_SIZE) {
        uint64* desc = pagetable_walk(current_proc->pt_l0, page);
        if (!desc) {
            DEBUG(printf("user page %lx is not mapped\n", page));
            return false;
        }
        if ((*desc & required) != required || (*desc & forbidden)) {
            DEBUG(printf("user page %lx has bad permissions (desc %lx)\n", page,
                         *desc));
            return false;
        }
        if (page == last) break;
    }

    return true;
}

// AP[1] (bit 6) set means EL0 can access the page. Without this check, a
// process could hand the kernel a pointer into kernel memory, which is mapped
// (EL1-only) in every user page table.
#define DESC_AP_EL0_ACCESS (U64C(1) << 6)
// AP[2] (bit 7) set means the page is read-only.
#define DESC_AP_READ_ONLY (U64C(1) << 7)

bool user_range_ok(const void* uaddr, size_t n) {
    return user_pages_ok(uaddr, n, DESC_AP_EL0_ACCESS, 0);
}

bool user_writable_range_ok(const void* uaddr, size_t n) {
    return user_pages_ok(uaddr, n, DESC_AP_EL0_ACCESS, DESC_AP_READ_ONLY);
}

bool copy_to_user(void* uaddr, const void* kaddr, size_t n) {
    if (!user_writable_range_ok(uaddr, n)) {
        return false;
    }

    memcpy(uaddr, kaddr, n);
    return true;
}

bool copy_from_user(void* kaddr, const void* uaddr, size_t n) {
    if (!user_range_ok(uaddr, n)) {
        return false;
    }

    memcpy(kaddr, uaddr, n);
    return true;
}

bool copy_string_from_user(char* kstr, const char* ustr, size_t n) {
    if (n == 0) return false;

    for (size_t i = 0; i < n; i++) {
        if (i == 0 || PAGE_ALIGNED(&ustr[i])) {
            if (!user_range_ok(&ustr[i], 1)) {
                kstr[0] = '\0';
                return false;
            }
        }

        kstr[i] = ustr[i];
        if (kstr[i] == '\0') return true;
    }

    kstr[0] = '\0';
    return false;
}
