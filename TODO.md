# TODO 

## Virtual Memory/Process Creation
- Implement use of the `TTBR1_EL1` pagetable for kernel address space, `TTBR0_EL1` for user address space 
    - Create initial kernel mapping in `TTBR1` 
    - Have creation of user pagetables not copy kernel addrs. 
    - Think about how this affects all memory that's used --> we have to add a non-identity mapping to MMIO since it will be in the `TTBR1`
    - For mappings: we need to convert boot VAs --> PAs --> ttbr1 VAs
- Implement `fork()` and `exec()` syscalls 
    - after switch to the two pagetables, `fork()` will be easier since all mappings in each proc's `TTBR0` are physically in the kalloc pool, so we can naively walk the pt and `kalloc` a new page.
    - copy-on-write fork is the eventual goal: how do we get there? anything first to make it easier? 
    - `exec()` should be fairly trivial: just blow up old pt and adapt spawn code?
    - Implement command line args for exec -- do this by placing args above user stack 

## Graphics
- Implement DMA/better optimized use of the graphics processor for compositing 
- Create a full-screen mode where one process gets the whole screen and shift-tab rotates. 

## I/O
- Find an open-source USB driver and use it to implement proper keyboard support (not just UART)

## User Programs 

### Memory 
- implement malloc/mmap for user programs
- any more memory security things? addr randomization? 

### Terminal Experience 
- Proper scrolling/edit history for kernel 
- autocomplete for file paths when typing
- proper implementation of process groups + ^C interrupt handling. 

I also want to find other deficencies that accumulated throughout the semester and work on fixing them. 
