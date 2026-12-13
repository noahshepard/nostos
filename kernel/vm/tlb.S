// TLB maintenance (provided). See vm/tlb.h for what these functions do, and
// the background on barriers in Quest 5, Part D of the handout for why each
// barrier is here.
//
// Two kinds of barrier appear below:
//   dsb ("data synchronization barrier") waits until every memory access and
//       TLB maintenance instruction before it has completed. "ishst" waits
//       for stores only; "ish" for everything. Both cover every core in the
//       inner shareable domain (on the Pi: all four cores).
//   isb ("instruction synchronization barrier") flushes the CPU's pipeline,
//       so that every instruction after it is fetched and translated afresh,
//       with the effects of everything before it.

    .section ".text"

// void tlb_flush_all(void)
    .globl tlb_flush_all
tlb_flush_all:
    dsb  ishst          // 1. earlier page table writes reach memory, where
                        //    the table walker reads them
    tlbi vmalle1is      // 2. invalidate all EL1&0 translations, on every core
                        //    in the inner shareable domain
    dsb  ish            // 3. wait until the invalidation has finished on
                        //    every core
    isb                 // 4. flush the pipeline: instructions that were
                        //    fetched with an old translation are fetched again
    ret

// void tlb_flush_va(uint64 va)
    .globl tlb_flush_va
tlb_flush_va:
    lsr  x0, x0, #12    // 1. the instruction takes the page number (VA bits
                        //    55:12) in bits 43:0, and the ASID in bits 63:48
                        //    (0, and ignored for global pages)
    dsb  ishst          // 2. as in tlb_flush_all
    tlbi vae1is, x0     // 3. invalidate the translations for that page, on
                        //    every core in the inner shareable domain
    dsb  ish            // 4. as in tlb_flush_all
    isb                 // 5. as in tlb_flush_all
    ret
