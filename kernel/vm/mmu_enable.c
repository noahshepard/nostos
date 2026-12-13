#include "mmu_macros.h"

// Whether the MMU is on (see vm/mmu_macros.h). It is false until
// mmu_boot_enable (vm/mmu_boot.S) turns on the MMU, early in boot.S.
bool mmu_active = false;
