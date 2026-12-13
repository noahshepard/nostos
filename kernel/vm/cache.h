#ifndef __CACHE_H
#define __CACHE_H

#include "mmu_map.h"

void clean_dc(vaddr_t va, size_t len);
void inval_dc(vaddr_t va, size_t len);
void syn_idc(vaddr_t va, size_t len);

#endif  // __CACHE_H
