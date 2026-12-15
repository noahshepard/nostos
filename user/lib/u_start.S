// _start: where every user program begins (linked with `-e _start`).
// Calls main(), passes its return value to exit(), and spins if exit() returns.

    .text
    .global _start
    .type   _start, %function
_start:
    mov     x29, #0         // mark the outermost frame so GDB backtraces stop here
    mov     x30, #0
    // x0/x1 go to main untouched, so if the kernel puts argc/argv there,
    // main(int argc, char **argv) gets them for free.
    bl      main
    bl      exit            // x0 = main's return value
1:  b       1b              // exit() returned: spin forever
    .size   _start, . - _start
