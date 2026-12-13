#include "sleeplock.h"

#include "scheduling.h"

void sleeplock_init(struct sleeplock* l, const char* name) {
  atomic_init(&l->locked, false);
  l->name = name;
}

void sleeplock_acquire(struct sleeplock* l) {
  // Set `locked` to true, and find out what it was, in one atomic step. If
  // it was already true, somebody else holds the lock, and we changed
  // nothing: block until they release it, and try again.
  //
  // A loop, not an `if`: being woken up means that the lock was free at
  // that moment, but every waiter is woken, and another one may have run
  // first and taken it again.
  while (atomic_exchange_explicit(&l->locked, true, memory_order_acquire)) {
    block(l);
  }
}

void sleeplock_release(struct sleeplock* l) {
  atomic_store_explicit(&l->locked, false, memory_order_release);
  wakeup(l);
}

bool sleeplock_holding(struct sleeplock* l) {
  return atomic_load_explicit(&l->locked, memory_order_relaxed);
}
