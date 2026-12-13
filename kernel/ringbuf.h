#ifndef RING_BUF_H
#define RING_BUF_H

#define RBUF_MAX_SIZE 513

#include "types.h"

typedef struct rbuf {
    uint8 data[RBUF_MAX_SIZE];
    size_t tail;
    size_t head;
} rbuf_t;

void reset_rbuf(rbuf_t* buf);

int rbuf_full(const rbuf_t* buf);

int rbuf_empty(const rbuf_t* buf);

size_t rbuf_size(const rbuf_t* buf);

uint8 rbuf_front(const rbuf_t* buf);

uint8 rbuf_back(const rbuf_t* buf);

int rbuf_push(rbuf_t* buf, uint8 e);

void rbuf_pop(rbuf_t* buf);

#endif  // RING_BUF_H
