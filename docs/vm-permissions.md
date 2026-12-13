| Region | EL1 Perm | EL0 Perm | Mem. Type |
|---|---|---|---|
| Kernel code | R-X |--- |N |
| Kernel read-only data, and the embedded user programs |R-- |--- |N |
| Kernel data and bss, the initial kernel stack, the kernel stacks |RW- |--- |N |
| The kalloc() pool (which holds every page table) |RW- |--- |N |
| The canvases, in the high map |RW- |--- |N |
| MMIO addresses and the framebuffer |RW- |--- |D |
| User process code and read-only data |R-- |R-X |N |
| User process data and bss |RW- |RW- |N |
| The user process’s stack |RW- |RW- |N |
| The user process’s canvas, at USER_CANVAS_BASE |RW- |RW- |N |
| The page below the user process stack, and everything below USER_MIN_VA |--- |--- |N |
