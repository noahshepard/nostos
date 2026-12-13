// Save/restore context (ARMv8-A AArch64)
#include "constant.h"
#include "aarch64.h"

.global save_context
.global restore_context
.global yield_entry 

restore_context:
    ldr x1, [x0, #248] 
    msr ELR_EL1, x1  // loads saved ELR_EL1 
    ldr x1, [x0, #256]
    msr SPSR_EL1, x1  // loads saved SPSR_EL1
    ldr x1, [x0, #264]
    msr SP_EL0, x1    // loads saved SP_EL0
    ldp fp, lr, [x0] // loads frame pointer and link register
    ldp x2, x3, [x0, #16*2]
    ldp x4, x5, [x0, #16*3]
    ldp x6, x7, [x0, #16*4]
    ldp x8, x9, [x0, #16*5]
    ldp x10, x11, [x0, #16*6]
    ldp x12, x13, [x0, #16*7]
    ldp x14, x15, [x0, #16*8]
    ldp x16, x17, [x0, #16*9]
    ldp x18, x19, [x0, #16*10]
    ldp x20, x21, [x0, #16*11]
    ldp x22, x23, [x0, #16*12]
    ldp x24, x25, [x0, #16*13]
    ldp x26, x27, [x0, #16*14]
    ldr x28, [x0, #16*15] // loads gp regs 2-28 
    add sp, x0, #272  // loads sp as x0 + 272
    ldp x0, x1, [x0, #16] // lastly loads registers x0 and x1
    eret
save_context: 
    stp x0, x1, [sp, #16]
    stp x2, x3, [sp, #16*2]
    stp x4, x5, [sp, #16*3]
    stp x6, x7, [sp, #16*4]
    stp x8, x9, [sp, #16*5]
    stp x10, x11, [sp, #16*6]
    stp x12, x13, [sp, #16*7]
    stp x14, x15, [sp, #16*8]
    stp x16, x17, [sp, #16*9]
    stp x18, x19, [sp, #16*10]
    stp x20, x21, [sp, #16*11]
    stp x22, x23, [sp, #16*12]
    stp x24, x25, [sp, #16*13]
    stp x26, x27, [sp, #16*14]
    str x28, [sp, #16*15]
    mrs x0, ELR_EL1
    str x0, [sp, #248]
    mrs x0, SPSR_EL1
    str x0, [sp, #256]
    mrs x0, SP_EL0
    str x0, [sp, #264]
    ret
yield_entry:
    msr  ELR_EL1, x30           // 2. resume address = our return address
    mov  x9, #SPSR_KERNEL         // 3. processor state to resume the process with
    msr  SPSR_EL1, x9           //    (uses x9 as a scratch register; see below)
    sub  sp, sp, #S_FRAME_SIZE  // 4. make room for the context on the stack
    stp  fp, lr, [sp]           // 5. save fp/lr now: `bl` is about to clobber lr
    bl   save_context           // 6. save everything else
    mov  x0, sp                 // 7. arg0 = pointer to the saved context
    bl   handle_yield           //    ...and into C, never to return
    b    .                      //    (should be unreachable)


.section .user_shared, "ax"
.balign 4096
.global signal_tmp
signal_tmp:
    svc #102 // trampoline return syscall
    ret



