#ifndef _LL_H
#define _LL_H

struct list_head {
    struct list_head *next, *prev;
};

static inline void __list_add(struct list_head* new, struct list_head* prev,
                              struct list_head* next) {
    next->prev = new;
    new->next = next;
    new->prev = prev;
    prev->next = new;
}

static inline void list_add(struct list_head* new, struct list_head* head) {
    __list_add(new, head, head->next);  // Stack (LIFO)
}

static inline void list_add_tail(struct list_head* new,
                                 struct list_head* head) {
    __list_add(new, head->prev, head);  // Queue (FIFO)
}

static inline void __list_del(struct list_head* prev, struct list_head* next) {
    next->prev = prev;
    prev->next = next;
}

static inline void list_del(struct list_head* entry) {
    __list_del(entry->prev, entry->next);
}

static inline void list_init(struct list_head* h) {
    h->next = h->prev = h;
}
static inline int list_empty(struct list_head* h) {
    return h->next == h;
}

#endif  // _LL_H
