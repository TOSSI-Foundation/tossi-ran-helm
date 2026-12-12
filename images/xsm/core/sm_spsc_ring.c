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
 * @file sm_spsc_ring.c
 * @brief SPSC ring control-block initialization. The hot enqueue/dequeue
 *        paths are inline in the header.
 */

#include "wls_mod/core/sm_spsc_ring.h"

static bool is_power_of_two(uint32_t v)
{
    return v != 0u && (v & (v - 1u)) == 0u;
}

bool sm_spsc_ring_init(sm_spsc_ring_t *ring,
                       uint32_t capacity,
                       uint32_t element_size)
{
    if (!ring) {
        return false;
    }
    if (!is_power_of_two(capacity) || capacity > (1u << 30)) {
        return false;
    }
    if (!is_power_of_two(element_size) || element_size > 256u) {
        return false;
    }

    /* Wipe the header so the indices start at zero and the padding is
     * deterministic. We do not touch the element storage area. */
    memset(ring, 0, sizeof(*ring));

    size_t header_aligned =
        (sizeof(sm_spsc_ring_t) + SM_CACHE_LINE_SIZE - 1u) &
        ~((size_t)SM_CACHE_LINE_SIZE - 1u);

    ring->capacity       = capacity;
    ring->mask           = capacity - 1u;
    ring->element_size   = element_size;
    ring->storage_offset = (uint32_t)header_aligned;

    return true;
}
