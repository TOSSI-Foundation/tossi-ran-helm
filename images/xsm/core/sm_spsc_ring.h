/******************************************************************************
*
*   Copyright (c) 2026 ocudu contributors.
*
*   Licensed under the Apache License, Version 2.0 (the "License");
*   you may not use this file except in compliance with the License.
*   You may obtain a copy of the License at
*
*       http://www.apache.org/licenses/LICENSE-2.0
*
*******************************************************************************/

/**
 * @file sm_spsc_ring.h
 * @brief Single-producer single-consumer bounded ring buffer designed for
 *        cross-process shared memory.
 *
 * Layout principles:
 *
 *   - Head and tail indices live on separate cache lines. The producer never
 *     dirties the consumer's line and vice versa.  This eliminates the false
 *     sharing that the original WLS WLS_MSG_QUEUE structure suffered from
 *     (head/tail/size/sema all packed into one struct).
 *
 *   - The control block and the element storage are placement-allocated by
 *     the caller into shared memory.  `sm_spsc_ring_layout()` reports the
 *     required size and alignment for a given capacity and element size.
 *
 *   - Capacity must be a power of two so index wrap is a single bitwise AND.
 *
 *   - Element size must be a power of two.  Two specializations are exposed
 *     as inline helpers: 8-byte (raw uint64_t, used for buffer-return queue)
 *     and 16-byte (xsm_msg_t, used for the message queue).  Other sizes
 *     work via memcpy fallback.
 *
 * Memory ordering:
 *
 *   - Producer commits with __atomic_store_n(&head, _, RELEASE) so all prior
 *     element writes are visible before the head moves.
 *   - Consumer reads head with ACQUIRE so it sees those writes.
 *   - Consumer commits tail with RELEASE; producer reads tail with ACQUIRE
 *     to see freed slots.
 *
 * Cross-process safety: because both processes mmap the same memzone and
 * x86 has total store order, atomic_thread_fence release/acquire on
 * __ATOMIC_RELEASE / __ATOMIC_ACQUIRE compile to no extra instructions on
 * x86_64 (the existing WLS code uses bare mfence/sfence, which is stricter
 * than required). The C11 atomics let the compiler keep the variables in
 * registers across the rest of the function while still emitting the
 * correct fences.
 */

#ifndef OCUDU_WLS_MOD_CORE_SM_SPSC_RING_H
#define OCUDU_WLS_MOD_CORE_SM_SPSC_RING_H

#include <stdalign.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SM_CACHE_LINE_SIZE 64

/**
 * Ring control block. Stored at the beginning of the shared region; storage
 * for elements follows immediately after, aligned to a cache line.
 *
 * Total size with default settings: 192 bytes header + capacity*element_size.
 */
typedef struct sm_spsc_ring
{
    /* --- Producer cache line (written by producer, read by consumer) --- */
    alignas(SM_CACHE_LINE_SIZE) volatile uint32_t head;
    uint32_t  _pad_after_head[(SM_CACHE_LINE_SIZE - sizeof(uint32_t)) / sizeof(uint32_t)];

    /* --- Consumer cache line (written by consumer, read by producer) --- */
    alignas(SM_CACHE_LINE_SIZE) volatile uint32_t tail;
    uint32_t  _pad_after_tail[(SM_CACHE_LINE_SIZE - sizeof(uint32_t)) / sizeof(uint32_t)];

    /* --- Read-only after init -------------------------------------- */
    alignas(SM_CACHE_LINE_SIZE) uint32_t capacity;       /**< Power of two. */
    uint32_t mask;                                        /**< capacity - 1. */
    uint32_t element_size;                                /**< Power of two. */
    uint32_t storage_offset;                              /**< Byte offset to storage[]. */
    uint32_t _pad_after_meta[(SM_CACHE_LINE_SIZE - 4 * sizeof(uint32_t)) / sizeof(uint32_t)];

    /* Element storage follows at offset `storage_offset`, cache-line aligned. */
} sm_spsc_ring_t;

/**
 * Required size in bytes for a ring with the given capacity and element size.
 * Includes the header AND the element storage. Capacity and element_size
 * must be powers of two.
 */
static inline size_t sm_spsc_ring_size(uint32_t capacity, uint32_t element_size)
{
    size_t header  = sizeof(sm_spsc_ring_t);
    size_t aligned = (header + SM_CACHE_LINE_SIZE - 1u) & ~((size_t)SM_CACHE_LINE_SIZE - 1u);
    return aligned + (size_t)capacity * (size_t)element_size;
}

/**
 * Initialize a ring control block in place. The memory pointed to by `ring`
 * must be at least `sm_spsc_ring_size(capacity, element_size)` bytes and
 * must be cache-line aligned. capacity and element_size must be powers of
 * two; capacity in [2, 2^30].
 *
 * @return true on success, false on invalid arguments.
 */
bool sm_spsc_ring_init(sm_spsc_ring_t *ring,
                       uint32_t capacity,
                       uint32_t element_size);

/**
 * Helper: pointer to element storage given a control block. The storage
 * lives in the same allocation immediately after the header.
 */
static inline void *sm_spsc_ring_storage(const sm_spsc_ring_t *ring)
{
    return (void *)((uint8_t *)ring + ring->storage_offset);
}

/**
 * Number of items currently in the ring. Read-only; safe from either side.
 */
static inline uint32_t sm_spsc_ring_count(const sm_spsc_ring_t *ring)
{
    uint32_t head = __atomic_load_n(&ring->head, __ATOMIC_ACQUIRE);
    uint32_t tail = __atomic_load_n(&ring->tail, __ATOMIC_ACQUIRE);
    return head - tail;  /* Wraps correctly modulo 2^32. */
}

/**
 * True if the ring is empty.
 */
static inline bool sm_spsc_ring_is_empty(const sm_spsc_ring_t *ring)
{
    return __atomic_load_n(&ring->head, __ATOMIC_ACQUIRE) ==
           __atomic_load_n(&ring->tail, __ATOMIC_ACQUIRE);
}

/* ----- Element-size-specialized fast paths ------------------------------ */

/**
 * Push one 8-byte (uint64_t) element. Returns false if the ring is full.
 * Requires the ring to have been initialized with element_size == 8.
 */
static inline bool sm_spsc_ring_push_u64(sm_spsc_ring_t *ring, uint64_t value)
{
    uint32_t head = ring->head;  /* Producer-private; relaxed read OK. */
    uint32_t tail = __atomic_load_n(&ring->tail, __ATOMIC_ACQUIRE);
    if ((head - tail) >= ring->capacity) {
        return false;
    }
    uint64_t *storage = (uint64_t *)sm_spsc_ring_storage(ring);
    storage[head & ring->mask] = value;
    __atomic_store_n(&ring->head, head + 1, __ATOMIC_RELEASE);
    return true;
}

/**
 * Pop one 8-byte (uint64_t) element. Returns false if the ring is empty.
 */
static inline bool sm_spsc_ring_pop_u64(sm_spsc_ring_t *ring, uint64_t *out)
{
    uint32_t tail = ring->tail;  /* Consumer-private. */
    uint32_t head = __atomic_load_n(&ring->head, __ATOMIC_ACQUIRE);
    if (head == tail) {
        return false;
    }
    const uint64_t *storage = (const uint64_t *)sm_spsc_ring_storage(ring);
    *out = storage[tail & ring->mask];
    __atomic_store_n(&ring->tail, tail + 1, __ATOMIC_RELEASE);
    return true;
}

/**
 * Generic push: copy `element_size` bytes from `element` into the next slot.
 * For 8/16/32-byte elements the compiler resolves the memcpy to a single
 * MOV/MOVDQA pair. Use the typed helpers above when the size is known.
 */
static inline bool sm_spsc_ring_push(sm_spsc_ring_t *ring, const void *element)
{
    uint32_t head = ring->head;
    uint32_t tail = __atomic_load_n(&ring->tail, __ATOMIC_ACQUIRE);
    if ((head - tail) >= ring->capacity) {
        return false;
    }
    uint8_t *storage = (uint8_t *)sm_spsc_ring_storage(ring);
    memcpy(storage + (size_t)(head & ring->mask) * ring->element_size,
           element,
           ring->element_size);
    __atomic_store_n(&ring->head, head + 1, __ATOMIC_RELEASE);
    return true;
}

/**
 * Generic pop: copy the next slot's bytes into `out_element`.
 */
static inline bool sm_spsc_ring_pop(sm_spsc_ring_t *ring, void *out_element)
{
    uint32_t tail = ring->tail;
    uint32_t head = __atomic_load_n(&ring->head, __ATOMIC_ACQUIRE);
    if (head == tail) {
        return false;
    }
    const uint8_t *storage = (const uint8_t *)sm_spsc_ring_storage(ring);
    memcpy(out_element,
           storage + (size_t)(tail & ring->mask) * ring->element_size,
           ring->element_size);
    __atomic_store_n(&ring->tail, tail + 1, __ATOMIC_RELEASE);
    return true;
}

#ifdef __cplusplus
}
#endif

#endif /* OCUDU_WLS_MOD_CORE_SM_SPSC_RING_H */
