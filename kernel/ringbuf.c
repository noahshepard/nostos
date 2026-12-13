
#include "ringbuf.h"

void reset_rbuf(rbuf_t* buf) {
    if (!buf) return;
    buf->tail = 0;
    buf->head = 0;
}

int rbuf_empty(const rbuf_t* buf) {
    if (!buf) return -1;
    return buf->head == buf->tail;
}

int rbuf_full(const rbuf_t* buf) {
    if (!buf) return -1;
    return (buf->tail + 1) % RBUF_MAX_SIZE == buf->head;
}

size_t rbuf_size(const rbuf_t* buf) {
    if (!buf) return 0;
    return (buf->tail + RBUF_MAX_SIZE - buf->head) % RBUF_MAX_SIZE;
}

uint8 rbuf_front(const rbuf_t* buf) {
    if (!buf || rbuf_empty(buf)) return 0;
    return buf->data[buf->head];
}

uint8 rbuf_back(const rbuf_t* buf) {
    if (!buf || rbuf_empty(buf)) return 0;
    return buf->data[(buf->tail + RBUF_MAX_SIZE - 1) % RBUF_MAX_SIZE];
}

int rbuf_push(rbuf_t* buf, uint8 e) {
    if (!buf || rbuf_full(buf)) return -1;
    buf->data[buf->tail] = e;
    buf->tail = (buf->tail + 1) % RBUF_MAX_SIZE;
    return 0;
}

void rbuf_pop(rbuf_t* buf) {
    if (!buf || rbuf_empty(buf)) return;
    buf->head = (buf->head + 1) % RBUF_MAX_SIZE;
}
