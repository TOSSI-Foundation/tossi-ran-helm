/******************************************************************************
*
*   Copyright (c) 2026 ocudu contributors.
*
*   Licensed under the Apache License, Version 2.0 (the "License");
*   you may not use this file except in compliance with the License.
*
*   Licensed under the Apache License, Version 2.0 (the "License");
*   you may not use this file except in compliance with the License.
*   You may obtain a copy of the License at
*
*       http://www.apache.org/licenses/LICENSE-2.0
*
*******************************************************************************/

/**
 * @file xsm_lib.c
 * @brief Implementation of the XSM_* public API.
 *
 * Two-process architecture summary:
 *
 *   Slave (memzone owner)
 *     1. XSM_Open: rte_memzone_reserve_aligned, write magic/version,
 *        initialise the three SPSC rings, init the two wakeups, publish
 *        slave_pid.
 *     2. XSM_Alloc: hugepage VA->PA table populated, app_region_offset
 *        published, slave_ready := 1.
 *
 *   Master (late attacher)
 *     1. XSM_Open: rte_memzone_lookup, validate magic+version, publish
 *        master_pid.
 *     2. XSM_Alloc: spin until slave_ready==1, build own hugepage table,
 *        master_ready := 1.
 *
 * The TX/RX/return-ring pointers cached in xsm_handle_t flip depending on
 * role: slave's TX is master's RX and vice versa.
 */

#define _POSIX_C_SOURCE 200809L

#include "xsm/xsm.h"
#include "xsm/xsm_internal.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#include <rte_eal.h>
#include <rte_errno.h>
#include <rte_memory.h>
#include <rte_memzone.h>

extern int gethugepagesizes(long pagesizes[], int n_elem);

/* ====== Constants & defaults =========================================== */

#define XSM_DEFAULT_QUEUE_CAPACITY        1024u
#define XSM_DEFAULT_RETURN_QUEUE_CAPACITY 1024u
#define XSM_PEER_WAIT_TIMEOUT_MS          10000u
#define XSM_PEER_POLL_INTERVAL_MS         5u

/* Slave-side bump pool (XSM_AcquireBuffer fallback when return ring is empty).
 * Sized to mirror the C++ wrapper's pool (lib/ipc/xsm/xsm_context.cpp), so that
 * a slave that calls XSM_AcquireBuffer through libxsm.so without using the
 * wrapper still has the same buffer budget as a wrapper-using master.
 *
 * Skipped (block_size=0) when the application region is too small to fit the
 * pool plus reasonable headroom. The fallback then degrades to today's
 * behavior: XSM_AcquireBuffer returns XSM_ERR_QUEUE_EMPTY when the ring is
 * empty, and the slave can only send by recycling master-returned buffers. */
#define XSM_BUMP_POOL_BLOCK_SIZE  (128u * 1024u)         /* 128 KB per block. */
#define XSM_BUMP_POOL_BLOCK_COUNT 2048u                  /* 256 MB total. */
#define XSM_BUMP_POOL_TOTAL_BYTES \
    ((uint64_t)XSM_BUMP_POOL_BLOCK_SIZE * (uint64_t)XSM_BUMP_POOL_BLOCK_COUNT)

/* Forward declarations of the memzone-backend operation implementations.
 * Bodies are defined later in this file (unchanged from before the vtable
 * refactor; the rename is mechanical). Declared up front so g_memzone_ops
 * can reference them as initializers below. */
static xsm_status_t xsm_mz_close(xsm_handle_t *handle);
static xsm_status_t xsm_mz_is_peer_ready(xsm_handle_t *handle);
static xsm_status_t xsm_mz_alloc(xsm_handle_t *handle, uint64_t size,
                                 void **region_out);
static xsm_status_t xsm_mz_free(xsm_handle_t *handle, void *region);
static uint64_t     xsm_mz_virt_to_phys(xsm_handle_t *handle, const void *va);
static void *       xsm_mz_phys_to_virt(xsm_handle_t *handle, uint64_t pa);
static xsm_status_t xsm_mz_put(xsm_handle_t *handle, const xsm_msg_t *msg);
static xsm_status_t xsm_mz_get(xsm_handle_t *handle, xsm_msg_t *msg);
static uint32_t     xsm_mz_pending(xsm_handle_t *handle);
static xsm_status_t xsm_mz_wait(xsm_handle_t *handle, uint32_t timeout_ms);
static xsm_status_t xsm_mz_notify(xsm_handle_t *handle);
static xsm_status_t xsm_mz_return_buffer(xsm_handle_t *handle,
                                         uint64_t buffer_pa);
static xsm_status_t xsm_mz_acquire_buffer(xsm_handle_t *handle,
                                          uint64_t *buffer_pa);
static uint32_t     xsm_mz_available_buffers(xsm_handle_t *handle);

/* Memzone-backend operation table. Bound to every handle created by the
 * memzone transport (cfg->transport == XSM_TRANSPORT_MEMZONE, the default). */
static const xsm_ops_t g_memzone_ops = {
    .close             = xsm_mz_close,
    .is_peer_ready     = xsm_mz_is_peer_ready,
    .alloc             = xsm_mz_alloc,
    .free              = xsm_mz_free,
    .virt_to_phys      = xsm_mz_virt_to_phys,
    .phys_to_virt      = xsm_mz_phys_to_virt,
    .put               = xsm_mz_put,
    .get               = xsm_mz_get,
    .pending           = xsm_mz_pending,
    .wait              = xsm_mz_wait,
    .notify            = xsm_mz_notify,
    .return_buffer     = xsm_mz_return_buffer,
    .acquire_buffer    = xsm_mz_acquire_buffer,
    .available_buffers = xsm_mz_available_buffers,
};

/* ====== Status -> string =============================================== */

const char *xsm_strerror(xsm_status_t status)
{
    switch (status) {
        case XSM_OK:                       return "OK";
        case XSM_ERR_INVALID_HANDLE:       return "invalid handle";
        case XSM_ERR_INVALID_ARGUMENT:     return "invalid argument";
        case XSM_ERR_NO_MEMORY:            return "out of memory";
        case XSM_ERR_DPDK_FAILURE:         return "DPDK memzone reserve/lookup failed";
        case XSM_ERR_PEER_NOT_READY:       return "peer not ready / timed out";
        case XSM_ERR_QUEUE_FULL:           return "queue full";
        case XSM_ERR_QUEUE_EMPTY:          return "queue empty";
        case XSM_ERR_PROTOCOL_MISMATCH:    return "protocol magic/version mismatch";
        case XSM_ERR_HUGEPAGE_FAILURE:     return "hugepage VA<->PA conversion failed";
        case XSM_ERR_BUFFER_OVERFLOW:      return "buffer crosses hugepage boundary";
        case XSM_ERR_NOT_INITIALIZED:      return "library not initialized";
        case XSM_ERR_ALREADY_INITIALIZED:  return "already initialized";
        case XSM_ERR_INTERNAL:
        default:                           return "internal error";
    }
}

uint32_t XSM_GetVersion(void)
{
    return ((uint32_t)XSM_VERSION_MAJOR << 16) |
           ((uint32_t)XSM_VERSION_MINOR << 8)  |
            (uint32_t)XSM_VERSION_PATCH;
}

/* ====== Internal helpers =============================================== */

/* DPDK memzone-flag mapping for the requested hugepage size. */
static uint32_t xsm_hugepagesz_flag(uint64_t hugepage_sz)
{
    switch (hugepage_sz) {
        case RTE_PGSIZE_2M:   return RTE_MEMZONE_2MB;
        case RTE_PGSIZE_16M:  return RTE_MEMZONE_16MB;
        case RTE_PGSIZE_256M: return RTE_MEMZONE_256MB;
        case RTE_PGSIZE_512M: return RTE_MEMZONE_512MB;
        case RTE_PGSIZE_1G:   return RTE_MEMZONE_1GB;
        case RTE_PGSIZE_4G:   return RTE_MEMZONE_4GB;
        case RTE_PGSIZE_16G:  return RTE_MEMZONE_16GB;
        default:              return 0;
    }
}

/* Round up to the next power of two cache-line boundary. */
static inline uint64_t xsm_align_up(uint64_t v, uint64_t align)
{
    return (v + align - 1u) & ~(align - 1u);
}

/* Sleep for `ms` milliseconds. Used while polling for peer presence. */
static inline void xsm_sleep_ms(uint32_t ms)
{
    struct timespec ts;
    ts.tv_sec  = (time_t)(ms / 1000u);
    ts.tv_nsec = (long)((ms % 1000u) * 1000000u);
    nanosleep(&ts, NULL);
}

/* ----- Memzone size planner -------------------------------------------- */
/*
 * The memzone is laid out as:
 *
 *   [ xsm_shared_t header (cache-aligned) ]
 *   [ pair[0] s2m_msg_ring + storage      ]
 *   [ pair[0] m2s_msg_ring + storage      ]
 *   [ pair[0] m2s_return_ring + storage   ]
 *   [ pair[1] s2m_msg_ring + storage      ]   (if num_pairs >= 2)
 *   [ pair[1] m2s_msg_ring + storage      ]
 *   [ pair[1] m2s_return_ring + storage   ]
 *   ... (one ring-set per pair)
 *   [ application data region              ]   <- variable
 *
 * Offsets are computed once and stored in xsm_shared_t / per-pair fields
 * so both sides of every pair resolve them identically.
 */

typedef struct xsm_layout
{
    uint64_t header_size;
    /* Per-pair ring offsets, indexed [0..num_pairs). */
    uint64_t pair_s2m_msg_off[XSM_MAX_PAIRS];
    uint64_t pair_m2s_msg_off[XSM_MAX_PAIRS];
    uint64_t pair_m2s_return_off[XSM_MAX_PAIRS];
    uint64_t app_region_off;
    uint64_t total;
    uint32_t num_pairs;
    uint32_t msg_ring_capacity;
    uint32_t return_ring_capacity;
} xsm_layout_t;

static void xsm_compute_layout(const xsm_config_t *cfg,
                               uint32_t num_pairs,
                               xsm_layout_t *layout)
{
    uint32_t msg_cap =
        cfg->queue_capacity ? cfg->queue_capacity : XSM_DEFAULT_QUEUE_CAPACITY;
    uint32_t ret_cap =
        cfg->return_queue_capacity ? cfg->return_queue_capacity
                                   : XSM_DEFAULT_RETURN_QUEUE_CAPACITY;

    uint64_t header_size =
        xsm_align_up(sizeof(xsm_shared_t), SM_CACHE_LINE_SIZE);
    uint64_t msg_ring_size =
        xsm_align_up(sm_spsc_ring_size(msg_cap, sizeof(xsm_msg_t)),
                     SM_CACHE_LINE_SIZE);
    uint64_t return_ring_size =
        xsm_align_up(sm_spsc_ring_size(ret_cap, sizeof(uint64_t)),
                     SM_CACHE_LINE_SIZE);

    layout->header_size = header_size;
    layout->num_pairs   = num_pairs;

    uint64_t off = header_size;
    for (uint32_t p = 0; p < num_pairs; ++p) {
        layout->pair_s2m_msg_off[p]    = off;
        off += msg_ring_size;
        layout->pair_m2s_msg_off[p]    = off;
        off += msg_ring_size;
        layout->pair_m2s_return_off[p] = off;
        off += return_ring_size;
    }
    layout->app_region_off = xsm_align_up(off, SM_CACHE_LINE_SIZE);
    layout->total          = layout->app_region_off + cfg->memory_size;
    layout->msg_ring_capacity    = msg_cap;
    layout->return_ring_capacity = ret_cap;
}

uint64_t xsm_internal_memzone_size(const xsm_config_t *cfg)
{
    xsm_layout_t layout;
    /* Caller asks for the size assuming the legacy single-pair layout.
     * Multi-pair layout is decided when xsm_slave_create_memzone runs. */
    xsm_compute_layout(cfg, 1, &layout);
    return layout.total;
}

/* ----- Validation ------------------------------------------------------ */

static xsm_status_t xsm_validate_config(const xsm_config_t *cfg)
{
    if (!cfg) {
        return XSM_ERR_INVALID_ARGUMENT;
    }
    if (cfg->device_name[0] == '\0') {
        return XSM_ERR_INVALID_ARGUMENT;
    }
    if (cfg->role != XSM_ROLE_SLAVE && cfg->role != XSM_ROLE_MASTER) {
        return XSM_ERR_INVALID_ARGUMENT;
    }
    if (cfg->wakeup_mode != XSM_WAKEUP_POSIX_SEM) {
        return XSM_ERR_INVALID_ARGUMENT;
    }
    if (cfg->numa_hint != 0) {
        return XSM_ERR_INVALID_ARGUMENT;
    }
    if (cfg->pair_index >= XSM_MAX_PAIRS) {
        return XSM_ERR_INVALID_ARGUMENT;
    }
    if (cfg->num_pairs > XSM_MAX_PAIRS) {
        return XSM_ERR_INVALID_ARGUMENT;
    }
    /* Capacity must be 0 (use default) or a power of two. */
    if (cfg->queue_capacity != 0 &&
        (cfg->queue_capacity & (cfg->queue_capacity - 1u)) != 0) {
        return XSM_ERR_INVALID_ARGUMENT;
    }
    if (cfg->return_queue_capacity != 0 &&
        (cfg->return_queue_capacity & (cfg->return_queue_capacity - 1u)) != 0) {
        return XSM_ERR_INVALID_ARGUMENT;
    }
    if (cfg->role == XSM_ROLE_SLAVE && cfg->memory_size == 0) {
        return XSM_ERR_INVALID_ARGUMENT;
    }
    return XSM_OK;
}

/* ----- Memzone creation + per-pair init -------------------------------
 *
 * In v3 the memzone holds N slot pairs. Creation is split into:
 *   xsm_create_memzone_if_needed() : reserve the memzone if it does not
 *                                    yet exist, write the global header
 *                                    and per-pair ring/wakeup init.
 *                                    Idempotent across pairs.
 *   xsm_slave_claim_pair()         : claim shared->pairs[idx].slave_pid.
 *   xsm_master_claim_pair()        : claim shared->pairs[idx].master_pid.
 *
 * The memzone creation requires DPDK PRIMARY. Subsequent pair claims
 * work from any process that mapped the memzone.
 */

/* Reserve the memzone if absent and initialise its global header + N
 * slot pairs. On success, returns the live memzone via *mz_out and the
 * shared header via *shared_out. Safe to call multiple times against the
 * same memzone name (subsequent calls just look up and validate). */
static xsm_status_t xsm_ensure_memzone(const xsm_config_t *cfg,
                                       uint32_t num_pairs,
                                       const xsm_layout_t *layout,
                                       const struct rte_memzone **mz_out,
                                       xsm_shared_t **shared_out)
{
    /* Look up first; lookup-then-create is the only way for a non-primary
     * to attach to an existing memzone, and saves us from re-reserving
     * when the second pair-claim of an XSM_OpenDual call comes through. */
    const struct rte_memzone *mz = rte_memzone_lookup(cfg->device_name);
    if (mz != NULL) {
        xsm_shared_t *shared = (xsm_shared_t *)mz->addr;
        if (__atomic_load_n(&shared->magic, __ATOMIC_ACQUIRE) != XSM_PROTOCOL_MAGIC ||
            shared->version != XSM_PROTOCOL_VERSION ||
            shared->header_size != sizeof(*shared)) {
            return XSM_ERR_PROTOCOL_MISMATCH;
        }
        *mz_out     = mz;
        *shared_out = shared;
        return XSM_OK;
    }

    /* Memzone doesn't exist yet — create it. Requires DPDK PRIMARY. */
    if (rte_eal_process_type() != RTE_PROC_PRIMARY) {
        return XSM_ERR_DPDK_FAILURE;
    }

    long hugepage_sz = 0;
    gethugepagesizes(&hugepage_sz, 1);
    if (hugepage_sz <= 0) {
        return XSM_ERR_HUGEPAGE_FAILURE;
    }
    uint32_t flag = xsm_hugepagesz_flag((uint64_t)hugepage_sz);

    mz = rte_memzone_reserve_aligned(cfg->device_name, layout->total,
                                     rte_socket_id(), flag,
                                     (unsigned)hugepage_sz);
    if (!mz) {
        return XSM_ERR_DPDK_FAILURE;
    }

    xsm_shared_t *shared = (xsm_shared_t *)mz->addr;
    memset(shared, 0, layout->header_size);

    shared->magic             = XSM_PROTOCOL_MAGIC;
    shared->version           = XSM_PROTOCOL_VERSION;
    shared->header_size       = (uint32_t)sizeof(*shared);
    shared->total_size        = layout->total;
    shared->app_region_offset = layout->app_region_off;
    shared->app_region_size   = cfg->memory_size;
    shared->num_pairs         = num_pairs;

    /* Initialise each pair's rings + wakeups. */
    for (uint32_t p = 0; p < num_pairs; ++p) {
        xsm_pair_t *pair = &shared->pairs[p];
        pair->s2m_msg_ring_off    = (uint32_t)layout->pair_s2m_msg_off[p];
        pair->m2s_msg_ring_off    = (uint32_t)layout->pair_m2s_msg_off[p];
        pair->m2s_return_ring_off = (uint32_t)layout->pair_m2s_return_off[p];

        sm_spsc_ring_t *s2m =
            xsm_internal_ring_at(shared, pair->s2m_msg_ring_off);
        sm_spsc_ring_t *m2s =
            xsm_internal_ring_at(shared, pair->m2s_msg_ring_off);
        sm_spsc_ring_t *ret =
            xsm_internal_ring_at(shared, pair->m2s_return_ring_off);

        if (!sm_spsc_ring_init(s2m, layout->msg_ring_capacity,
                               sizeof(xsm_msg_t)) ||
            !sm_spsc_ring_init(m2s, layout->msg_ring_capacity,
                               sizeof(xsm_msg_t)) ||
            !sm_spsc_ring_init(ret, layout->return_ring_capacity,
                               sizeof(uint64_t))) {
            rte_memzone_free(mz);
            return XSM_ERR_INTERNAL;
        }
        if (!sm_wakeup_init(&pair->slave_wakeup) ||
            !sm_wakeup_init(&pair->master_wakeup)) {
            rte_memzone_free(mz);
            return XSM_ERR_INTERNAL;
        }
    }

    *mz_out     = mz;
    *shared_out = shared;
    return XSM_OK;
}

/* Claim the slave endpoint of pair `idx` for this process. Atomically
 * CAS our pid into pair[idx].slave_pid. Returns XSM_ERR_DPDK_FAILURE if
 * the slot is already taken. */
static xsm_status_t xsm_claim_slave_pair(xsm_shared_t *shared, uint32_t idx)
{
    if (idx >= shared->num_pairs) {
        return XSM_ERR_INVALID_ARGUMENT;
    }
    uint32_t expected = 0u;
    uint32_t our_pid  = (uint32_t)getpid();
    if (!__atomic_compare_exchange_n(&shared->pairs[idx].slave_pid,
                                     &expected, our_pid,
                                     false,
                                     __ATOMIC_ACQ_REL,
                                     __ATOMIC_ACQUIRE)) {
        return XSM_ERR_ALREADY_INITIALIZED;
    }
    return XSM_OK;
}

/* Claim the master endpoint of pair `idx` for this process. */
static xsm_status_t xsm_claim_master_pair(xsm_shared_t *shared, uint32_t idx)
{
    if (idx >= shared->num_pairs) {
        return XSM_ERR_INVALID_ARGUMENT;
    }
    uint32_t expected = 0u;
    uint32_t our_pid  = (uint32_t)getpid();
    if (!__atomic_compare_exchange_n(&shared->pairs[idx].master_pid,
                                     &expected, our_pid,
                                     false,
                                     __ATOMIC_ACQ_REL,
                                     __ATOMIC_ACQUIRE)) {
        return XSM_ERR_ALREADY_INITIALIZED;
    }
    return XSM_OK;
}

/* Slave-side: ensure memzone, then claim our pair's slave slot. */
static xsm_status_t xsm_slave_create_memzone(const xsm_config_t *cfg,
                                             const xsm_layout_t *layout,
                                             xsm_handle_t *handle)
{
    const struct rte_memzone *mz = NULL;
    xsm_shared_t             *shared = NULL;
    xsm_status_t st = xsm_ensure_memzone(cfg, layout->num_pairs,
                                         layout, &mz, &shared);
    if (st != XSM_OK) {
        return st;
    }

    st = xsm_claim_slave_pair(shared, cfg->pair_index);
    if (st != XSM_OK) {
        return st;
    }

    handle->shared         = shared;
    handle->memzone_handle = (void *)mz;
    handle->pair_index     = cfg->pair_index;
    return XSM_OK;
}

/* ----- Master: attach to existing memzone ----------------------------- */

static xsm_status_t xsm_master_attach_memzone(const xsm_config_t *cfg,
                                              xsm_handle_t *handle)
{
    const struct rte_memzone *mz = rte_memzone_lookup(cfg->device_name);
    if (!mz) {
        return XSM_ERR_DPDK_FAILURE;
    }

    xsm_shared_t *shared = (xsm_shared_t *)mz->addr;

    /* Validate the slave's memzone was set up for OUR protocol. */
    uint64_t observed_magic   = __atomic_load_n(&shared->magic, __ATOMIC_ACQUIRE);
    uint32_t observed_version = shared->version;
    uint32_t observed_hsize   = shared->header_size;
    if (observed_magic != XSM_PROTOCOL_MAGIC) {
        return XSM_ERR_PROTOCOL_MISMATCH;
    }
    if (observed_version != XSM_PROTOCOL_VERSION) {
        return XSM_ERR_PROTOCOL_MISMATCH;
    }
    if (observed_hsize != sizeof(*shared)) {
        return XSM_ERR_PROTOCOL_MISMATCH;
    }

    /* Validate the requested pair index is in range for this memzone. */
    if (cfg->pair_index >= shared->num_pairs) {
        return XSM_ERR_INVALID_ARGUMENT;
    }

    xsm_pair_t *pair = &shared->pairs[cfg->pair_index];

    /* Wait for the slave on OUR pair to publish presence. */
    uint32_t waited_ms = 0;
    while (__atomic_load_n(&pair->slave_pid, __ATOMIC_ACQUIRE) == 0) {
        if (waited_ms >= XSM_PEER_WAIT_TIMEOUT_MS) {
            return XSM_ERR_PEER_NOT_READY;
        }
        xsm_sleep_ms(XSM_PEER_POLL_INTERVAL_MS);
        waited_ms += XSM_PEER_POLL_INTERVAL_MS;
    }

    /* Atomically claim the master slot on this pair. */
    xsm_status_t st = xsm_claim_master_pair(shared, cfg->pair_index);
    if (st != XSM_OK) {
        return st;
    }

    handle->shared         = shared;
    handle->memzone_handle = (void *)mz;
    handle->pair_index     = cfg->pair_index;
    return XSM_OK;
}

/* ----- Cache ring/wakeup pointers in the handle ------------------------ */

static void xsm_cache_pointers(xsm_handle_t *handle)
{
    xsm_shared_t *shared = handle->shared;
    xsm_pair_t   *pair   = &shared->pairs[handle->pair_index];

    sm_spsc_ring_t *s2m =
        xsm_internal_ring_at(shared, pair->s2m_msg_ring_off);
    sm_spsc_ring_t *m2s =
        xsm_internal_ring_at(shared, pair->m2s_msg_ring_off);
    sm_spsc_ring_t *ret =
        xsm_internal_ring_at(shared, pair->m2s_return_ring_off);

    if (handle->role == XSM_ROLE_SLAVE) {
        handle->tx_ring     = s2m;
        handle->rx_ring     = m2s;
        handle->return_ring = ret;
        handle->peer_wakeup = &pair->master_wakeup;
        handle->self_wakeup = &pair->slave_wakeup;
        handle->pages       = &pair->slave_pages;
    } else {
        handle->tx_ring     = m2s;
        handle->rx_ring     = s2m;
        handle->return_ring = ret;
        handle->peer_wakeup = &pair->slave_wakeup;
        handle->self_wakeup = &pair->master_wakeup;
        handle->pages       = &pair->master_pages;
    }
}

/* ====== Public lifecycle =============================================== */

xsm_status_t XSM_Open(const xsm_config_t *cfg, xsm_handle_t **handle_out)
{
    if (!handle_out) {
        return XSM_ERR_INVALID_ARGUMENT;
    }
    *handle_out = NULL;

    if (!cfg) {
        return XSM_ERR_INVALID_ARGUMENT;
    }

    /* Transport dispatch. Memzone is the legacy default and falls through
     * to the existing path below. DPDK-Ethernet is delegated to its own
     * constructor in xsm_dpdk_eth.c, which builds the handle, binds its
     * vtable, and returns. */
    switch (cfg->transport) {
    case XSM_TRANSPORT_MEMZONE:
        /* fall through to memzone open below. */
        break;
    case XSM_TRANSPORT_DPDK_ETH:
        return xsm_eth_open(cfg, handle_out);
    default:
        return XSM_ERR_INVALID_ARGUMENT;
    }

    xsm_status_t st = xsm_validate_config(cfg);
    if (st != XSM_OK) {
        return st;
    }

    xsm_handle_t *handle = calloc(1, sizeof(*handle));
    if (!handle) {
        return XSM_ERR_NO_MEMORY;
    }

    /* Bind the memzone backend's operation table to this handle. Every
     * subsequent XSM_* call goes through this vtable. */
    handle->ops       = &g_memzone_ops;
    handle->transport = XSM_TRANSPORT_MEMZONE;

    /* Per-handle process-local mutexes for hot-path serialization.
     * Required because multiple PHY threads in the same process may call
     * XSM_Put / XSM_Get concurrently and the underlying ring is SPSC. */
    if (pthread_mutex_init(&handle->put_mutex, NULL) != 0 ||
        pthread_mutex_init(&handle->get_mutex, NULL) != 0) {
        free(handle);
        return XSM_ERR_INTERNAL;
    }

    /* memcpy + explicit NUL avoids the -Wstringop-truncation warning that
     * strncpy(dst, src, sizeof(dst) - 1) emits with newer GCC. */
    size_t name_len = strnlen(cfg->device_name, XSM_DEVICE_NAME_MAX - 1u);
    memcpy(handle->device_name, cfg->device_name, name_len);
    handle->device_name[name_len] = '\0';
    handle->role                  = cfg->role;
    handle->queue_capacity        = cfg->queue_capacity ?
                                    cfg->queue_capacity :
                                    XSM_DEFAULT_QUEUE_CAPACITY;
    handle->return_queue_capacity = cfg->return_queue_capacity ?
                                    cfg->return_queue_capacity :
                                    XSM_DEFAULT_RETURN_QUEUE_CAPACITY;

    if (cfg->role == XSM_ROLE_SLAVE) {
        /* Default to 1 pair (legacy single-context behaviour). The slave
         * may set cfg->num_pairs to a higher value if a translator-bridge
         * peer (XSM_OpenDual) is expected to claim additional pairs later
         * — the memzone has to be sized for them at create time. */
        uint32_t requested_pairs = cfg->num_pairs ? cfg->num_pairs : 1u;
        xsm_layout_t layout;
        xsm_compute_layout(cfg, requested_pairs, &layout);
        st = xsm_slave_create_memzone(cfg, &layout, handle);
    } else {
        st = xsm_master_attach_memzone(cfg, handle);
    }

    if (st != XSM_OK) {
        pthread_mutex_destroy(&handle->put_mutex);
        pthread_mutex_destroy(&handle->get_mutex);
        free(handle);
        return st;
    }

    xsm_cache_pointers(handle);

    *handle_out = handle;
    return XSM_OK;
}

/* ----- XSM_OpenDual ---------------------------------------------------- */

/* Helper: allocate a handle and initialise its mutexes / name / role / pair
 * fields from a config. Used twice by XSM_OpenDual. Returns NULL on OOM. */
static xsm_handle_t *xsm_alloc_handle(const xsm_config_t *cfg)
{
    xsm_handle_t *handle = calloc(1, sizeof(*handle));
    if (!handle) {
        return NULL;
    }
    if (pthread_mutex_init(&handle->put_mutex, NULL) != 0 ||
        pthread_mutex_init(&handle->get_mutex, NULL) != 0) {
        free(handle);
        return NULL;
    }
    /* XSM_OpenDual is memzone-only by definition (two pairs in one shared
     * memzone). Callers ask for memzone implicitly via cfg->transport==0.
     * Defensively bind the memzone vtable here too. */
    handle->ops       = &g_memzone_ops;
    handle->transport = XSM_TRANSPORT_MEMZONE;

    size_t name_len = strnlen(cfg->device_name, XSM_DEVICE_NAME_MAX - 1u);
    memcpy(handle->device_name, cfg->device_name, name_len);
    handle->device_name[name_len] = '\0';
    handle->role                  = cfg->role;
    handle->pair_index            = cfg->pair_index;
    handle->queue_capacity        = cfg->queue_capacity ? cfg->queue_capacity
                                                        : XSM_DEFAULT_QUEUE_CAPACITY;
    handle->return_queue_capacity = cfg->return_queue_capacity ?
                                    cfg->return_queue_capacity :
                                    XSM_DEFAULT_RETURN_QUEUE_CAPACITY;
    return handle;
}

static void xsm_free_handle(xsm_handle_t *handle)
{
    if (!handle) {
        return;
    }
    pthread_mutex_destroy(&handle->put_mutex);
    pthread_mutex_destroy(&handle->get_mutex);
    free(handle);
}

xsm_status_t XSM_OpenDual(const xsm_config_t *cfg_a,
                          const xsm_config_t *cfg_b,
                          xsm_handle_t **handle_a_out,
                          xsm_handle_t **handle_b_out)
{
    if (!handle_a_out || !handle_b_out) {
        return XSM_ERR_INVALID_ARGUMENT;
    }
    *handle_a_out = NULL;
    *handle_b_out = NULL;

    if (!cfg_a || !cfg_b) {
        return XSM_ERR_INVALID_ARGUMENT;
    }

    /* XSM_OpenDual is memzone-only by definition: two pairs share one
     * memzone. A DPDK-Ethernet endpoint has no second pair to share, so
     * mixing transports is meaningless. Reject explicitly. */
    if (cfg_a->transport != XSM_TRANSPORT_MEMZONE ||
        cfg_b->transport != XSM_TRANSPORT_MEMZONE) {
        return XSM_ERR_INVALID_ARGUMENT;
    }

    xsm_status_t st = xsm_validate_config(cfg_a);
    if (st != XSM_OK) {
        return st;
    }
    st = xsm_validate_config(cfg_b);
    if (st != XSM_OK) {
        return st;
    }

    /* The two pair indices must be different and the device names must
     * match (same memzone). */
    if (cfg_a->pair_index == cfg_b->pair_index) {
        return XSM_ERR_INVALID_ARGUMENT;
    }
    if (strncmp(cfg_a->device_name, cfg_b->device_name,
                XSM_DEVICE_NAME_MAX) != 0) {
        return XSM_ERR_INVALID_ARGUMENT;
    }

    /* At least one side must be SLAVE so the memzone can be created if
     * it doesn't yet exist. (A bridge process typically opens master on
     * one pair and slave on the other.) */
    bool any_slave = (cfg_a->role == XSM_ROLE_SLAVE) ||
                     (cfg_b->role == XSM_ROLE_SLAVE);

    xsm_handle_t *ha = xsm_alloc_handle(cfg_a);
    xsm_handle_t *hb = xsm_alloc_handle(cfg_b);
    if (!ha || !hb) {
        xsm_free_handle(ha);
        xsm_free_handle(hb);
        return XSM_ERR_NO_MEMORY;
    }

    /* Plan the layout for 2 pairs. The slave's cfg is authoritative for
     * memory_size; if both configs are master, ensure_memzone will fail
     * on lookup-or-create at line "rte_eal_process_type() != PRIMARY"
     * (or on lookup if neither created yet). */
    const xsm_config_t *layout_cfg =
        (cfg_a->role == XSM_ROLE_SLAVE) ? cfg_a :
        (cfg_b->role == XSM_ROLE_SLAVE) ? cfg_b : cfg_a;

    xsm_layout_t layout;
    xsm_compute_layout(layout_cfg, /*num_pairs=*/2, &layout);

    /* Ensure the memzone exists with 2 pairs. Idempotent on re-call. */
    const struct rte_memzone *mz = NULL;
    xsm_shared_t             *shared = NULL;
    st = xsm_ensure_memzone(layout_cfg, /*num_pairs=*/2,
                            &layout, &mz, &shared);
    if (st != XSM_OK) {
        xsm_free_handle(ha);
        xsm_free_handle(hb);
        return st;
    }
    /* If the memzone already existed (created by an earlier opener), make
     * sure it was created with at least num_pairs=2; otherwise reject. */
    if (shared->num_pairs < 2u) {
        xsm_free_handle(ha);
        xsm_free_handle(hb);
        return XSM_ERR_PROTOCOL_MISMATCH;
    }
    (void)any_slave;  /* validated implicitly by ensure_memzone returning OK. */

    /* Claim both pairs in the requested roles. */
    if (cfg_a->role == XSM_ROLE_SLAVE) {
        st = xsm_claim_slave_pair(shared, cfg_a->pair_index);
    } else {
        /* Master path: wait for the corresponding slave to publish first. */
        uint32_t waited_ms = 0;
        while (__atomic_load_n(&shared->pairs[cfg_a->pair_index].slave_pid,
                               __ATOMIC_ACQUIRE) == 0u) {
            if (waited_ms >= XSM_PEER_WAIT_TIMEOUT_MS) {
                xsm_free_handle(ha);
                xsm_free_handle(hb);
                return XSM_ERR_PEER_NOT_READY;
            }
            xsm_sleep_ms(XSM_PEER_POLL_INTERVAL_MS);
            waited_ms += XSM_PEER_POLL_INTERVAL_MS;
        }
        st = xsm_claim_master_pair(shared, cfg_a->pair_index);
    }
    if (st != XSM_OK) {
        xsm_free_handle(ha);
        xsm_free_handle(hb);
        return st;
    }
    ha->shared         = shared;
    ha->memzone_handle = (void *)mz;
    /* pair_index already set by xsm_alloc_handle from cfg_a. */
    xsm_cache_pointers(ha);

    if (cfg_b->role == XSM_ROLE_SLAVE) {
        st = xsm_claim_slave_pair(shared, cfg_b->pair_index);
    } else {
        uint32_t waited_ms = 0;
        while (__atomic_load_n(&shared->pairs[cfg_b->pair_index].slave_pid,
                               __ATOMIC_ACQUIRE) == 0u) {
            if (waited_ms >= XSM_PEER_WAIT_TIMEOUT_MS) {
                /* Roll back the A pair claim. */
                if (cfg_a->role == XSM_ROLE_SLAVE) {
                    __atomic_store_n(&shared->pairs[cfg_a->pair_index].slave_pid,
                                     0u, __ATOMIC_RELEASE);
                } else {
                    __atomic_store_n(&shared->pairs[cfg_a->pair_index].master_pid,
                                     0u, __ATOMIC_RELEASE);
                }
                xsm_free_handle(ha);
                xsm_free_handle(hb);
                return XSM_ERR_PEER_NOT_READY;
            }
            xsm_sleep_ms(XSM_PEER_POLL_INTERVAL_MS);
            waited_ms += XSM_PEER_POLL_INTERVAL_MS;
        }
        st = xsm_claim_master_pair(shared, cfg_b->pair_index);
    }
    if (st != XSM_OK) {
        if (cfg_a->role == XSM_ROLE_SLAVE) {
            __atomic_store_n(&shared->pairs[cfg_a->pair_index].slave_pid,
                             0u, __ATOMIC_RELEASE);
        } else {
            __atomic_store_n(&shared->pairs[cfg_a->pair_index].master_pid,
                             0u, __ATOMIC_RELEASE);
        }
        xsm_free_handle(ha);
        xsm_free_handle(hb);
        return st;
    }
    hb->shared         = shared;
    hb->memzone_handle = (void *)mz;
    xsm_cache_pointers(hb);

    *handle_a_out = ha;
    *handle_b_out = hb;
    return XSM_OK;
}

static xsm_status_t xsm_mz_close(xsm_handle_t *handle)
{
    if (!handle) {
        return XSM_ERR_INVALID_HANDLE;
    }

    xsm_shared_t *shared = handle->shared;
    xsm_pair_t   *pair   = &shared->pairs[handle->pair_index];

    /* Detach this side from its pair. */
    if (handle->role == XSM_ROLE_SLAVE) {
        __atomic_store_n(&pair->slave_pid,   0, __ATOMIC_RELEASE);
        __atomic_store_n(&pair->slave_ready, 0, __ATOMIC_RELEASE);
    } else {
        __atomic_store_n(&pair->master_pid,   0, __ATOMIC_RELEASE);
        __atomic_store_n(&pair->master_ready, 0, __ATOMIC_RELEASE);
    }

    /* Free the memzone only if EVERY pair has both sides detached. With
     * the multi-pair (translator-bridge) topology one process may still
     * be holding endpoints in other pairs; we must not yank the memzone
     * from under it. */
    bool all_detached = true;
    for (uint32_t p = 0; p < shared->num_pairs && all_detached; ++p) {
        if (__atomic_load_n(&shared->pairs[p].slave_pid,  __ATOMIC_ACQUIRE) != 0 ||
            __atomic_load_n(&shared->pairs[p].master_pid, __ATOMIC_ACQUIRE) != 0) {
            all_detached = false;
        }
    }

    if (all_detached) {
        for (uint32_t p = 0; p < shared->num_pairs; ++p) {
            sm_wakeup_destroy(&shared->pairs[p].slave_wakeup);
            sm_wakeup_destroy(&shared->pairs[p].master_wakeup);
        }
        if (handle->memzone_handle) {
            rte_memzone_free((const struct rte_memzone *)handle->memzone_handle);
        }
    }

    pthread_mutex_destroy(&handle->put_mutex);
    pthread_mutex_destroy(&handle->get_mutex);

    free(handle);
    return XSM_OK;
}

static xsm_status_t xsm_mz_is_peer_ready(xsm_handle_t *handle)
{
    if (!handle || !handle->shared) {
        return XSM_ERR_INVALID_HANDLE;
    }
    xsm_pair_t *pair = &handle->shared->pairs[handle->pair_index];
    uint32_t peer_pid =
        handle->role == XSM_ROLE_SLAVE ?
            __atomic_load_n(&pair->master_pid, __ATOMIC_ACQUIRE) :
            __atomic_load_n(&pair->slave_pid,  __ATOMIC_ACQUIRE);
    return peer_pid != 0 ? XSM_OK : XSM_ERR_PEER_NOT_READY;
}

/* ====== Memory management ============================================== */

/* Walk the application region one page at a time; record (VA, IOVA) pairs
 * so XSM_VirtToPhys / XSM_PhysToVirt can do O(1) (well, O(N pages)) lookups.
 *
 * Non-static so the DPDK-Ethernet backend (xsm_dpdk_eth.c) can reuse it for
 * the per-handle local memzone it reserves. Declared in xsm_internal.h. */
xsm_status_t xsm_internal_build_hugepage_table(xsm_hugepage_table_t *table,
                                               void *base_va,
                                               uint64_t size)
{
    long hugepage_sz = 0;
    gethugepagesizes(&hugepage_sz, 1);
    if (hugepage_sz <= 0) {
        return XSM_ERR_HUGEPAGE_FAILURE;
    }
    uint64_t mask = (uint64_t)hugepage_sz - 1u;

    /* Snap to the start of the hugepage that contains base_va. */
    uint64_t walk_va = (uint64_t)base_va & ~mask;
    uint64_t end_va  = (uint64_t)base_va + size;

    uint32_t n = 0;
    while (walk_va < end_va) {
        if (n >= XSM_MAX_HUGEPAGES) {
            return XSM_ERR_HUGEPAGE_FAILURE;
        }
        /* Touch the page so the kernel commits a physical frame.
         * IMPORTANT: must be a READ, not a write. The hugepage may overlap
         * with shared header data (magic/version/etc.) for the first page,
         * and with previously-written ring/buffer state for subsequent pages.
         * A write would clobber whatever is there; a read still triggers
         * the page fault that commits the frame. */
        (void)*(volatile unsigned char *)walk_va;

        rte_iova_t iova = rte_mem_virt2iova((const void *)walk_va);
        if (iova == RTE_BAD_IOVA) {
            return XSM_ERR_HUGEPAGE_FAILURE;
        }

        table->pages_va[n] = walk_va;
        table->pages_pa[n] = (uint64_t)iova;
        n++;
        walk_va += (uint64_t)hugepage_sz;
    }

    table->page_count = n;
    table->page_size  = (uint32_t)hugepage_sz;
    table->base_va    = (uint64_t)base_va;
    return XSM_OK;
}

static xsm_status_t xsm_mz_alloc(xsm_handle_t *handle, uint64_t size, void **region_out)
{
    if (!handle || !handle->shared) {
        return XSM_ERR_INVALID_HANDLE;
    }
    if (!region_out) {
        return XSM_ERR_INVALID_ARGUMENT;
    }

    xsm_shared_t *shared = handle->shared;
    xsm_pair_t   *pair   = &shared->pairs[handle->pair_index];

    /* Master inherits the size from the slave's published value. */
    if (handle->role == XSM_ROLE_MASTER) {
        size = shared->app_region_size;
    } else if (size > shared->app_region_size) {
        return XSM_ERR_INVALID_ARGUMENT;
    }

    void *region_va =
        (void *)((uint8_t *)shared + shared->app_region_offset);

    xsm_status_t st = xsm_internal_build_hugepage_table(handle->pages,
                                                        region_va, size);
    if (st != XSM_OK) {
        return st;
    }

    handle->app_region_va   = region_va;
    handle->app_region_size = size;

    /* Mark this side ready. Master then waits for slave; slave is
     * already past its own ready point but master may have published
     * master_pid before slave's Alloc completed. */
    if (handle->role == XSM_ROLE_SLAVE) {
        /* Carve a per-pair slave bump pool out of the tail of the
         * application region. Each pair gets its own non-overlapping slice:
         *   pair[0] -> [region_end - 1*BUMP, region_end - 0*BUMP)
         *   pair[1] -> [region_end - 2*BUMP, region_end - 1*BUMP)
         * App-region front is left for any master-side pool the C++
         * wrapper might still want. */
        uint64_t bump_total = XSM_BUMP_POOL_TOTAL_BYTES;
        uint64_t budget     = (uint64_t)shared->num_pairs * bump_total
                              + (256u * 1024u * 1024u); /* + master pool headroom */
        if (size >= budget) {
            uint64_t pool_offset_in_region =
                size - (uint64_t)(handle->pair_index + 1u) * bump_total;
            pair->slave_bump_pool_offset =
                shared->app_region_offset + pool_offset_in_region;
            pair->slave_bump_pool_block_size  = XSM_BUMP_POOL_BLOCK_SIZE;
            pair->slave_bump_pool_block_count = XSM_BUMP_POOL_BLOCK_COUNT;
            __atomic_store_n(&pair->slave_bump_next, 0u, __ATOMIC_RELEASE);
        } else {
            /* Region too small for the pool budget. Disable bump pools
             * for this pair; the slave can still send by recycling
             * master-returned buffers. */
            pair->slave_bump_pool_offset      = 0u;
            pair->slave_bump_pool_block_size  = 0u;
            pair->slave_bump_pool_block_count = 0u;
            __atomic_store_n(&pair->slave_bump_next, 0u, __ATOMIC_RELEASE);
        }
        __atomic_store_n(&pair->slave_ready, 1u, __ATOMIC_RELEASE);
    } else {
        /* Master: ensure slave finished its Alloc before we declare ready,
         * so subsequent VA<->PA lookups see slave_pages populated. */
        uint32_t waited_ms = 0;
        while (__atomic_load_n(&pair->slave_ready, __ATOMIC_ACQUIRE) == 0u) {
            if (waited_ms >= XSM_PEER_WAIT_TIMEOUT_MS) {
                return XSM_ERR_PEER_NOT_READY;
            }
            xsm_sleep_ms(XSM_PEER_POLL_INTERVAL_MS);
            waited_ms += XSM_PEER_POLL_INTERVAL_MS;
        }
        __atomic_store_n(&pair->master_ready, 1u, __ATOMIC_RELEASE);
    }

    *region_out = region_va;
    return XSM_OK;
}

static xsm_status_t xsm_mz_free(xsm_handle_t *handle, void *region)
{
    if (!handle) {
        return XSM_ERR_INVALID_HANDLE;
    }
    /* The app region is part of the memzone; we don't free it independently.
     * Just clear the local pointer so subsequent ops fail early. */
    if (region != handle->app_region_va) {
        return XSM_ERR_INVALID_ARGUMENT;
    }
    handle->app_region_va = NULL;
    return XSM_OK;
}

static uint64_t xsm_mz_virt_to_phys(xsm_handle_t *handle, const void *va)
{
    if (!handle || !handle->pages || handle->pages->page_count == 0) {
        return 0;
    }
    xsm_hugepage_table_t *t = handle->pages;
    uint64_t addr = (uint64_t)va;
    uint64_t mask = (uint64_t)t->page_size - 1u;
    uint64_t base = addr & ~mask;
    uint64_t off  = addr & mask;

    /* Linear search; max 32 pages. */
    for (uint32_t i = 0; i < t->page_count; ++i) {
        if (t->pages_va[i] == base) {
            return t->pages_pa[i] + off;
        }
    }
    return 0;
}

static void *xsm_mz_phys_to_virt(xsm_handle_t *handle, uint64_t pa)
{
    if (!handle || !handle->pages || handle->pages->page_count == 0) {
        return NULL;
    }
    xsm_hugepage_table_t *t = handle->pages;
    uint64_t mask = (uint64_t)t->page_size - 1u;
    uint64_t base = pa & ~mask;
    uint64_t off  = pa & mask;

    for (uint32_t i = 0; i < t->page_count; ++i) {
        if (t->pages_pa[i] == base) {
            return (void *)(uintptr_t)(t->pages_va[i] + off);
        }
    }
    return NULL;
}

/* ====== Messaging ====================================================== */

static xsm_status_t xsm_mz_put(xsm_handle_t *handle, const xsm_msg_t *msg)
{
    if (!handle || !handle->tx_ring) {
        return XSM_ERR_INVALID_HANDLE;
    }
    if (!msg || msg->payload_size == 0) {
        return XSM_ERR_INVALID_ARGUMENT;
    }

    /* Buffer must lie within one hugepage. */
    if (handle->pages && handle->pages->page_size != 0) {
        uint64_t mask = (uint64_t)handle->pages->page_size - 1u;
        if (((msg->payload_pa & ~mask) !=
             ((msg->payload_pa + msg->payload_size - 1u) & ~mask))) {
            return XSM_ERR_BUFFER_OVERFLOW;
        }
    }

    /* Serialize concurrent producers in this process. The ring is SPSC at
     * the cross-process protocol level, but multiple PHY threads in the
     * same process may push concurrently. */
    pthread_mutex_lock(&handle->put_mutex);

    if (!sm_spsc_ring_push(handle->tx_ring, msg)) {
        handle->stats.tx_full_drops++;
        pthread_mutex_unlock(&handle->put_mutex);
        return XSM_ERR_QUEUE_FULL;
    }

    handle->stats.tx_msgs++;
    pthread_mutex_unlock(&handle->put_mutex);

    /* Wake the peer. Outside the lock to keep critical section minimal. */
    sm_wakeup_notify(handle->peer_wakeup);
    handle->stats.notify_count++;

    return XSM_OK;
}

static xsm_status_t xsm_mz_get(xsm_handle_t *handle, xsm_msg_t *msg)
{
    if (!handle || !handle->rx_ring) {
        return XSM_ERR_INVALID_HANDLE;
    }
    if (!msg) {
        return XSM_ERR_INVALID_ARGUMENT;
    }

    /* Serialize concurrent consumers in this process. */
    pthread_mutex_lock(&handle->get_mutex);

    if (!sm_spsc_ring_pop(handle->rx_ring, msg)) {
        pthread_mutex_unlock(&handle->get_mutex);
        return XSM_ERR_QUEUE_EMPTY;
    }

    handle->stats.rx_msgs++;
    pthread_mutex_unlock(&handle->get_mutex);
    return XSM_OK;
}

static uint32_t xsm_mz_pending(xsm_handle_t *handle)
{
    if (!handle || !handle->rx_ring) {
        return 0;
    }
    return sm_spsc_ring_count(handle->rx_ring);
}

static xsm_status_t xsm_mz_wait(xsm_handle_t *handle, uint32_t timeout_ms)
{
    if (!handle || !handle->self_wakeup) {
        return XSM_ERR_INVALID_HANDLE;
    }
    handle->stats.wait_count++;

    bool ok;
    if (timeout_ms == UINT32_MAX) {
        ok = sm_wakeup_wait(handle->self_wakeup);
    } else {
        ok = sm_wakeup_wait_timed(handle->self_wakeup, timeout_ms);
    }
    return ok ? XSM_OK : XSM_ERR_PEER_NOT_READY;
}

static xsm_status_t xsm_mz_notify(xsm_handle_t *handle)
{
    if (!handle || !handle->peer_wakeup) {
        return XSM_ERR_INVALID_HANDLE;
    }
    handle->stats.notify_count++;
    return sm_wakeup_notify(handle->peer_wakeup) ? XSM_OK : XSM_ERR_INTERNAL;
}

xsm_status_t XSM_WaitGet(xsm_handle_t *handle, uint32_t timeout_ms,
                         xsm_msg_t *msg)
{
    if (!handle || !handle->ops) {
        return XSM_ERR_INVALID_HANDLE;
    }
    xsm_status_t st = handle->ops->get(handle, msg);
    if (st == XSM_OK) {
        return XSM_OK;
    }
    st = handle->ops->wait(handle, timeout_ms);
    if (st != XSM_OK) {
        return st;
    }
    return handle->ops->get(handle, msg);
}

/* ====== Buffer recycling =============================================== */

static xsm_status_t xsm_mz_return_buffer(xsm_handle_t *handle, uint64_t buffer_pa)
{
    if (!handle || !handle->return_ring) {
        return XSM_ERR_INVALID_HANDLE;
    }
    if (handle->role != XSM_ROLE_MASTER) {
        return XSM_ERR_INVALID_ARGUMENT;
    }
    if (!sm_spsc_ring_push_u64(handle->return_ring, buffer_pa)) {
        return XSM_ERR_QUEUE_FULL;
    }
    handle->stats.buffers_returned++;
    return XSM_OK;
}

static xsm_status_t xsm_mz_acquire_buffer(xsm_handle_t *handle, uint64_t *buffer_pa)
{
    if (!handle || !handle->return_ring) {
        return XSM_ERR_INVALID_HANDLE;
    }
    if (!buffer_pa) {
        return XSM_ERR_INVALID_ARGUMENT;
    }
    if (handle->role != XSM_ROLE_SLAVE) {
        return XSM_ERR_INVALID_ARGUMENT;
    }

    /* Preferred path: pop a buffer the master has already returned. */
    if (sm_spsc_ring_pop_u64(handle->return_ring, buffer_pa)) {
        handle->stats.buffers_acquired++;
        return XSM_OK;
    }

    /* Fallback: dispense from the slave-side bump pool for THIS pair,
     * carved at XSM_Alloc time. This unblocks the bring-up case where
     * the slave needs to send before the master has returned anything
     * (e.g. XFAPI forwarding L2->L1 PARAM.request, where the L1 master
     * has no reason to push buffers into the return queue at startup).
     *
     * Pool is opt-in by the slave's XSM_Alloc (block_size > 0). Once it
     * empties, we fall through to XSM_ERR_QUEUE_EMPTY — the contract is
     * unchanged from a caller's perspective. */
    xsm_shared_t *shared = handle->shared;
    xsm_pair_t   *pair   = &shared->pairs[handle->pair_index];
    if (pair->slave_bump_pool_block_size != 0u) {
        for (;;) {
            uint32_t cur = __atomic_load_n(&pair->slave_bump_next, __ATOMIC_ACQUIRE);
            if (cur >= pair->slave_bump_pool_block_count) {
                break;  /* exhausted */
            }
            if (__atomic_compare_exchange_n(&pair->slave_bump_next,
                                            &cur, cur + 1u,
                                            false,
                                            __ATOMIC_ACQ_REL,
                                            __ATOMIC_ACQUIRE)) {
                /* Block N starts at slave_bump_pool_offset + N * block_size.
                 * Convert that local VA to PA via the slave's hugepage
                 * table (populated by XSM_Alloc for the whole region). */
                uint8_t *block_va = (uint8_t *)shared
                                  + pair->slave_bump_pool_offset
                                  + (uint64_t)cur * pair->slave_bump_pool_block_size;
                uint64_t pa = xsm_mz_virt_to_phys(handle, block_va);
                if (pa == 0u) {
                    /* Should not happen because XSM_Alloc populated the
                     * hugepage table for the whole region. Surface as a
                     * generic empty rather than a misleading internal. */
                    break;
                }
                *buffer_pa = pa;
                handle->stats.buffers_acquired++;
                return XSM_OK;
            }
            /* CAS lost; retry. */
        }
    }

    return XSM_ERR_QUEUE_EMPTY;
}

static uint32_t xsm_mz_available_buffers(xsm_handle_t *handle)
{
    if (!handle || !handle->return_ring) {
        return 0;
    }
    uint32_t ring_count = sm_spsc_ring_count(handle->return_ring);

    /* For slaves, also report remaining bump-pool capacity so callers can
     * tell that XSM_AcquireBuffer will succeed even if the return ring
     * happens to be empty. */
    if (handle->role == XSM_ROLE_SLAVE && handle->shared) {
        xsm_pair_t *pair = &handle->shared->pairs[handle->pair_index];
        if (pair->slave_bump_pool_block_size != 0u) {
            uint32_t used = __atomic_load_n(&pair->slave_bump_next, __ATOMIC_ACQUIRE);
            if (used < pair->slave_bump_pool_block_count) {
                ring_count += pair->slave_bump_pool_block_count - used;
            }
        }
    }
    return ring_count;
}

/* ====== Diagnostics ==================================================== */

xsm_status_t XSM_GetStats(xsm_handle_t *handle, xsm_stats_t *stats)
{
    if (!handle) {
        return XSM_ERR_INVALID_HANDLE;
    }
    if (!stats) {
        return XSM_ERR_INVALID_ARGUMENT;
    }
    *stats = handle->stats;
    return XSM_OK;
}

/* ====== Public XSM_* dispatchers =======================================
 * One-line wrappers that route through the per-handle vtable. The body of
 * each backend operation lives in xsm_mz_* (this file) or xsm_eth_* (in
 * xsm_dpdk_eth.c, added in a later step). */

xsm_status_t XSM_Close(xsm_handle_t *handle)
{
    if (!handle || !handle->ops) {
        return XSM_ERR_INVALID_HANDLE;
    }
    return handle->ops->close(handle);
}

xsm_status_t XSM_IsPeerReady(xsm_handle_t *handle)
{
    if (!handle || !handle->ops) {
        return XSM_ERR_INVALID_HANDLE;
    }
    return handle->ops->is_peer_ready(handle);
}

xsm_status_t XSM_Alloc(xsm_handle_t *handle, uint64_t size, void **region_out)
{
    if (!handle || !handle->ops) {
        return XSM_ERR_INVALID_HANDLE;
    }
    return handle->ops->alloc(handle, size, region_out);
}

xsm_status_t XSM_Free(xsm_handle_t *handle, void *region)
{
    if (!handle || !handle->ops) {
        return XSM_ERR_INVALID_HANDLE;
    }
    return handle->ops->free(handle, region);
}

uint64_t XSM_VirtToPhys(xsm_handle_t *handle, const void *va)
{
    if (!handle || !handle->ops) {
        return 0u;
    }
    return handle->ops->virt_to_phys(handle, va);
}

void *XSM_PhysToVirt(xsm_handle_t *handle, uint64_t pa)
{
    if (!handle || !handle->ops) {
        return NULL;
    }
    return handle->ops->phys_to_virt(handle, pa);
}

xsm_status_t XSM_Put(xsm_handle_t *handle, const xsm_msg_t *msg)
{
    if (!handle || !handle->ops) {
        return XSM_ERR_INVALID_HANDLE;
    }
    return handle->ops->put(handle, msg);
}

xsm_status_t XSM_Get(xsm_handle_t *handle, xsm_msg_t *msg)
{
    if (!handle || !handle->ops) {
        return XSM_ERR_INVALID_HANDLE;
    }
    return handle->ops->get(handle, msg);
}

uint32_t XSM_Pending(xsm_handle_t *handle)
{
    if (!handle || !handle->ops) {
        return 0u;
    }
    return handle->ops->pending(handle);
}

xsm_status_t XSM_Wait(xsm_handle_t *handle, uint32_t timeout_ms)
{
    if (!handle || !handle->ops) {
        return XSM_ERR_INVALID_HANDLE;
    }
    return handle->ops->wait(handle, timeout_ms);
}

xsm_status_t XSM_Notify(xsm_handle_t *handle)
{
    if (!handle || !handle->ops) {
        return XSM_ERR_INVALID_HANDLE;
    }
    return handle->ops->notify(handle);
}

xsm_status_t XSM_ReturnBuffer(xsm_handle_t *handle, uint64_t buffer_pa)
{
    if (!handle || !handle->ops) {
        return XSM_ERR_INVALID_HANDLE;
    }
    return handle->ops->return_buffer(handle, buffer_pa);
}

xsm_status_t XSM_AcquireBuffer(xsm_handle_t *handle, uint64_t *buffer_pa)
{
    if (!handle || !handle->ops) {
        return XSM_ERR_INVALID_HANDLE;
    }
    return handle->ops->acquire_buffer(handle, buffer_pa);
}

uint32_t XSM_AvailableBuffers(xsm_handle_t *handle)
{
    if (!handle || !handle->ops) {
        return 0u;
    }
    return handle->ops->available_buffers(handle);
}

/* Transport-specific: only meaningful for XSM_TRANSPORT_DPDK_ETH. The
 * memzone backend has no RX mempool concept (its rings live in the shared
 * memzone, not in DPDK mbufs), so it returns NULL. */
struct rte_mempool *XSM_GetRxMempool(xsm_handle_t *handle)
{
    if (!handle) {
        return NULL;
    }
    if (handle->transport != XSM_TRANSPORT_DPDK_ETH) {
        return NULL;
    }
    return xsm_eth_get_rx_pool(handle);
}
