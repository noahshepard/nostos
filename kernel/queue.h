#ifndef QUEUE_H
#define QUEUE_H

#define QUEUE_MAX_SIZE 17

#include "types.h"

typedef struct queue {
    void* data[QUEUE_MAX_SIZE];
    size_t tail;
    size_t head;
} queue_t;

void reset_queue(queue_t* q);

int queue_full(const queue_t* q);

int queue_empty(const queue_t* q);

void* queue_front(const queue_t* q);

void* queue_back(const queue_t* q);

int queue_push(queue_t* q, void* e);

void queue_pop(queue_t* q);

#endif  // QUEUE_H
