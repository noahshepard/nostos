#ifndef _SLEEPLOCK_H
#define _SLEEPLOCK_H

#include <stdatomic.h>

#include "types.h"

// A sleep lock: a lock that a process may hold while it blocks, for
// example while it waits for the SD card, and that a process that finds it
// taken waits for by blocking, not by spinning.
//
// Why not spin? Our kernel runs on one core. A process that spins, waiting
// for the holder to release the lock, keeps the core -- and the holder,
// which would have to run to release it, never gets it back.
//
// Why atomics? Taking the lock means looking at `locked` and, if it is
// false, setting it to true. On our one core, nothing can happen in
// between: the kernel runs with interrupts masked, and only one process
// runs in the kernel at a time. But on several cores, two processes could
// both see `false` at the same moment, and both take the lock. So we only
// ever touch `locked` with atomic operations: an atomic exchange looks at
// it and sets it in one indivisible step (on AArch64, a load-exclusive and
// a store-exclusive, retried if another core wrote in between), so exactly
// one process sees `false`.
//
// The memory orders matter, too: processors (and compilers) may reorder
// memory accesses that look independent. Taking the lock is an *acquire*:
// nothing that the new holder does in its critical section happens before
// it. Releasing the lock is a *release*: everything that the old holder
// wrote is visible to other cores before the lock looks free.
//
// On a real Pi, the exclusive loads and stores need the data cache on (the
// Pi 3 does not support them on uncached memory, and the store would fail
// forever). Your kernel turns it on in mmu_init() (CACHES_ENABLED, from
// Project 5), before anything takes a sleep lock. QEMU does not care.
//
// Never use one from an interrupt handler: there is no process there that
// could block.

struct sleeplock {
  atomic_bool locked;  // only ever accessed atomically
  const char* name;    // for debugging
};

void sleeplock_init(struct sleeplock* l, const char* name);

// Block until `l` is free, then take it.
void sleeplock_acquire(struct sleeplock* l);

// Free `l`, and wake up everybody who waits for it. One of them gets it.
void sleeplock_release(struct sleeplock* l);

// Is `l` taken? (For assertions: it does not tell you who holds it.)
bool sleeplock_holding(struct sleeplock* l);

#endif  // _SLEEPLOCK_H
