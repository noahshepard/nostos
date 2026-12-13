    .section ".text"
    .globl clean_dc
// void clean_dc(vaddr_t va, size_t len)
clean_dc:
    mrs     x3, CTR_EL0
    ubfx    x3, x3, #16, #4      // DminLine = log2(words per line)
    mov     x4, #4
    lsl     x3, x4, x3           // line size in bytes
    add     x1, x0, x1           // end = va + len
    sub     x4, x3, #1
    bic     x0, x0, x4           // align va down to a line boundary
1:  cmp     x0, x1
    b.hs    2f
    dc      cvac, x0             // clean to Point of Coherency
    add     x0, x0, x3
    b       1b
2:  dsb     sy
    ret

    .globl inval_dc
// void inval_dc(vaddr_t va, size_t len)
inval_dc:
    dsb sy
    mrs     x3, CTR_EL0
    ubfx    x3, x3, #16, #4      // DminLine = log2(words per line)
    mov     x4, #4
    lsl     x3, x4, x3           // line size in bytes
    add     x1, x0, x1           // end = va + len
    sub     x4, x3, #1
    bic     x0, x0, x4           // align va down to a line boundary
1:  cmp     x0, x1
    b.hs    2f
    dc      ivac, x0             // invalidate to Point of Coherency
    add     x0, x0, x3
    b       1b
2:  dsb     sy
    ret
    .globl syn_idc

// void syn_idc(vaddr_t va, size_t len)
syn_idc: 
    mrs     x3, CTR_EL0
    ubfx    x3, x3, #16, #4      // DminLine = log2(words per line)
    mov     x4, #4
    lsl     x3, x4, x3           // line size in bytes
    add     x1, x0, x1           // end = va + len
    sub     x4, x3, #1
    bic     x0, x0, x4           // align va down to a line boundary
1:  cmp     x0, x1
    b.hs    2f
    dc      cvau, x0             // clean to Point of Unification
    add     x0, x0, x3
    b       1b
2:  dsb     ish
    ic      iallu 
    dsb     ish 
    isb 
    ret

