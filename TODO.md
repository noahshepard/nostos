# TODO 

## Virtual Memory/Process Creation
- Implement `fork()` and `exec()` syscalls 
    - copy-on-write fork is the eventual goal: how do we get there? anything first to make it easier? 
    - `exec()` should be fairly trivial: just blow up old pt and adapt spawn code?
    - Implement command line args for exec -- do this by placing args above user stack 
    - We must change _start to parse above sp and put `argc` and `argv` in the right spot 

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
