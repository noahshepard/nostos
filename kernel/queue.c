#include "queue.h"

void reset_queue(queue_t* q) {
    q->tail = 0;
    q->head = 0;
}

int queue_empty(const queue_t* q) {
    return q->head == q->tail;
}

int queue_full(const queue_t* q) {
    return (q->tail + 1) % QUEUE_MAX_SIZE == q->head;
}

void* queue_front(const queue_t* q) {
    if (!q || queue_empty(q)) return NULL;
    return q->data[q->head];
}

void* queue_back(const queue_t* q) {
    if (!q || queue_empty(q)) return NULL;
    return q->data[(q->tail + QUEUE_MAX_SIZE - 1) % QUEUE_MAX_SIZE];
}

int queue_push(queue_t* q, void* e) {
    if (!q || queue_full(q)) return -1;
    q->data[q->tail] = e;
    q->tail = (q->tail + 1) % QUEUE_MAX_SIZE;
    return 0;
}

void queue_pop(queue_t* q) {
    if (!q || queue_empty(q)) return;
    q->head = (q->head + 1) % QUEUE_MAX_SIZE;
}
