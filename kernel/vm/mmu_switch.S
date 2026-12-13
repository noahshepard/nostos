// Switching page tables (provided). See vm/mmu_switch.h.
//
// The kernel always runs with interrupts masked, so nothing can interrupt us
// halfway through the switch.

    .section ".text"

// void mmu_switch_ttbr0(uint64 pagetable_pa)
    .globl mmu_switch_ttbr0
mmu_switch_ttbr0:
    dsb  ishst          // 1. earlier writes to the new page table reach
                        //    memory, where the table walker reads them
    msr  TTBR0_EL1, x0  // 2. point the MMU at the new top-level table
    isb                 // 3. later instructions see the new TTBR0
    tlbi vmalle1is      // 4. forget the old page table's translations
                        //    (we use no ASIDs; see Quest 4, Part B)
    dsb  ish            // 5. wait until the invalidation has finished
    isb                 // 6. flush the pipeline
    ret
// void mmu_switch_ttbr1(uint64 pagetable_pa)
    .globl mmu_switch_ttbr1
mmu_switch_ttbr1:
    dsb  ishst          // 1. earlier writes to the new page table reach
                        //    memory, where the table walker reads them
    msr  TTBR1_EL1, x0  // 2. point the MMU at the new top-level table
    isb                 // 3. later instructions see the new TTBR0
    tlbi vmalle1is      // 4. forget the old page table's translations
                        //    (we use no ASIDs; see Quest 4, Part B)
    dsb  ish            // 5. wait until the invalidation has finished
    isb                 // 6. flush the pipeline
    ret
