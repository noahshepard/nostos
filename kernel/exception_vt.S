.section .text 
.globl exception_vector_table 
.balign 0x800
exception_vector_table: 
// Current EL, SP_EL0 
    .balign 0x80 
    b .         // 0x000: synchronous
    .balign 0x80 
    b .         // 0x080: IRQ
    .balign 0x80 
    b .         // 0x100: FIQ 
    .balign 0x80 
    b .         // 0x180: SError
// Current EL, Using SP_ELx, x>0
    .balign 0x80 
                // 0x200: synchronous
    sub sp, sp, #272 
    stp fp, lr, [sp]
    bl save_context 
    bl handle_el1_sync
    .balign 0x80 
                // 0x280: IRQ
    sub sp, sp, #272
    stp fp, lr, [sp]
    bl save_context 
    mov x0, sp 
    bl handle_interrupt
    .balign 0x80 
    b .         // 0x300: FIQ 
    .balign 0x80 
    b .         // 0x380: SError
// Lower EL, in AArch64 
    .balign 0x80 
                // 0x400: synchronous   
    sub sp, sp, #272 
    stp fp, lr, [sp]
    bl save_context
    mov x0, sp 
    bl handle_el0_sync
    .balign 0x80 
               // 0x480: IRQ
    sub sp, sp, #272
    stp fp, lr, [sp]
    bl save_context 
    mov x0, sp 
    bl handle_interrupt
    .balign 0x80 
    b .         // 0x500: FIQ 
    .balign 0x80 
    b .         // 0x580: SError
// Lower EL, in AArch32 
    .balign 0x80 
    b .         // 0x600: synchronous  
    .balign 0x80 
    b .         // 0x680: IRQ
    .balign 0x80 
    b .         // 0x700: FIQ 
    .balign 0x80 
    b .         // 0x780: SError 
