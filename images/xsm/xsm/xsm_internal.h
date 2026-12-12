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
 * @file xsm_internal.h
 * @brief Private data structures of the xSM library. This header is NOT
 *        part of the public API; consumers must use xsm.h.
 *
 * The two-process design follows from the public API:
 *
 *   Memzone layout:
 *     [ xsm_shared_t (header)                                ]   <- fixed
 *     [ s2m messages: sm_spsc_ring + storage                 ]
 *     [ m2s messages: sm_spsc_ring + storage                 ]
 *     [ m2s buffer-return: sm_spsc_ring + storage            ]
 *     [ application data region                              ]   <- variable,
 *                                                                    given to
 *                                                                    XSM_Alloc
 *
 *   The header records protocol magic/version, peer pids, and per-side
 *   hugepage tables so VA<->PA conversion works on either side.
 *
 *   Per-process xsm_handle_t lives in the local heap and caches pointers
 *   into the memzone for fast access.
 */

#ifndef OCUDU_XSM_XSM_XSM_INTERNAL_H
#define OCUDU_XSM_XSM_XSM_INTERNAL_H

#include "core/sm_spsc_ring.h"
#include "core/sm_wakeup.h"
#include "xsm/xsm.h"

#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <sys/types.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Per-side hugepage VA<->PA mapping table. */
typedef struct xsm_hugepage_table
{
    uint32_t page_count;
    uint32_t page_size;          /**< Bytes per hugepage. */
    uint64_t base_va;            /**< Local VA of page[0]. Each side fills
                                      its own copy. */
    uint64_t pages_va[XSM_MAX_HUGEPAGES];
    uint64_t pages_pa[XSM_MAX_HUGEPAGES];
} xsm_hugepage_table_t;

/** Maximum number of slave/master pairs (independent IPC channels) sharing
 *  one memzone. Set to 2 to support the canonical translator-bridge
 *  topology (e.g. L1 <-> XFAPI <-> L2). */
#define XSM_MAX_PAIRS 2

/**
 * Per-pair state. Each pair is one independent slave<->master IPC channel.
 * A memzone holds N of these (N = num_pairs at init time). A single
 * process can hold endpoints in multiple pairs by calling XSM_OpenDual.
 *
 * The three SPSC rings are stored as offsets so the rest of the code can
 * compute pointers from `(uint8_t*)shared + offset`. Storing pointers
 * directly would not work because each process maps the memzone at a
 * different VA.
 */
typedef struct xsm_pair
{
    /* --- Ring offsets within the memzone ------------------------------ */
    uint32_t s2m_msg_ring_off;
    uint32_t m2s_msg_ring_off;
    uint32_t m2s_return_ring_off;
    uint32_t _pad_after_offsets;

    /* --- Wakeups (one per direction) ---------------------------------- */
    sm_wakeup_t slave_wakeup;  /**< Posted by master, waited on by slave. */
    sm_wakeup_t master_wakeup; /**< Posted by slave, waited on by master. */

    /* --- Peer presence (per pair) ------------------------------------- */
    volatile uint32_t slave_pid;   /**< Slave's PID on this pair, 0 if free. */
    volatile uint32_t master_pid;  /**< Master's PID on this pair, 0 if free. */
    volatile uint32_t slave_ready; /**< Slave finished XSM_Alloc on this pair. */
    volatile uint32_t master_ready;/**< Master finished XSM_Alloc on this pair. */

    /* --- Per-side hugepage tables. Each endpoint fills its own. ------- */
    xsm_hugepage_table_t slave_pages;
    xsm_hugepage_table_t master_pages;

    /* --- Slave-side bump pool (per pair) ------------------------------
     * Carved out of a per-pair slice of the application region by the
     * slave at XSM_Alloc time. Lets a slave that wants to send messages
     * obtain buffers via XSM_AcquireBuffer even when the m2s return
     * ring is empty (i.e. before the master has returned anything).
     */
    uint64_t          slave_bump_pool_offset;     /**< Byte offset within memzone. */
    uint32_t          slave_bump_pool_block_size; /**< Bytes per block. 0 if disabled. */
    uint32_t          slave_bump_pool_block_count;
    volatile uint32_t slave_bump_next;            /**< Next free index, atomic. */
    uint32_t          _pad_after_bump;
} xsm_pair_t;

/**
 * Header at the start of the shared memzone. Layout MUST be stable once
 * a peer has attached.
 */
typedef struct xsm_shared
{
    /* --- Identification ----------------------------------------------- */
    uint64_t magic;            /**< XSM_PROTOCOL_MAGIC. */
    uint32_t version;          /**< XSM_PROTOCOL_VERSION. */
    uint32_t header_size;      /**< sizeof(xsm_shared_t). */

    /* --- Sizing (filled by first slave at init) ----------------------- */
    uint64_t total_size;       /**< Total memzone size in bytes. */
    uint64_t app_region_offset;/**< Offset to the start of the user data. */
    uint64_t app_region_size;  /**< Size of the user data region. */

    /* --- Pair count (set at init by the memzone creator) -------------- */
    uint32_t num_pairs;        /**< 1 = legacy single, 2 = dual (translator bridge). */
    uint32_t _pad_after_npairs;

    /* --- Per-pair state. Indexed [0..num_pairs). ---------------------- */
    xsm_pair_t pairs[XSM_MAX_PAIRS];
} xsm_shared_t;

/**
 * Per-handle operations table. Picked at XSM_Open time based on
 * cfg->transport and never changes afterwards. Lets the public XSM_Put /
 * XSM_Get / XSM_Wait / ... dispatch to the right backend without each call
 * branching on the transport.
 *
 * The memzone backend lives in xsm_lib.c (the file you're reading); the
 * DPDK-Ethernet backend lives in xsm_dpdk_eth.c. Both implement this
 * same surface.
 */
struct xsm_handle;
struct xsm_ops
{
    xsm_status_t (*close)(struct xsm_handle *handle);
    xsm_status_t (*is_peer_ready)(struct xsm_handle *handle);

    xsm_status_t (*alloc)(struct xsm_handle *handle, uint64_t size,
                          void **region_out);
    xsm_status_t (*free)(struct xsm_handle *handle, void *region);

    uint64_t     (*virt_to_phys)(struct xsm_handle *handle, const void *va);
    void *       (*phys_to_virt)(struct xsm_handle *handle, uint64_t pa);

    xsm_status_t (*put)(struct xsm_handle *handle, const xsm_msg_t *msg);
    xsm_status_t (*get)(struct xsm_handle *handle, xsm_msg_t *msg);
    uint32_t     (*pending)(struct xsm_handle *handle);

    xsm_status_t (*wait)(struct xsm_handle *handle, uint32_t timeout_ms);
    xsm_status_t (*notify)(struct xsm_handle *handle);

    xsm_status_t (*return_buffer)(struct xsm_handle *handle,
                                  uint64_t buffer_pa);
    xsm_status_t (*acquire_buffer)(struct xsm_handle *handle,
                                   uint64_t *buffer_pa);
    uint32_t     (*available_buffers)(struct xsm_handle *handle);
};
typedef struct xsm_ops xsm_ops_t;

/**
 * Per-process handle. Allocated in the local heap by XSM_Open. Holds cached
 * pointers into the memzone and per-side state.
 */
struct xsm_handle
{
    /* Backend dispatch. Set once at Open time, never NULL afterwards.
     * Public XSM_* functions for hot-path ops are 1-line wrappers around
     * handle->ops->xxx(handle, ...). */
    const xsm_ops_t *ops;
    xsm_transport_t  transport; /* mirrors cfg->transport for diagnostics. */

    /* Opaque pointer to backend-private state. Used by the DPDK-ETH backend
     * (xsm_dpdk_eth.c) to hang its xsm_eth_state_t off the handle without
     * leaking its fields into this struct. The memzone backend leaves this
     * NULL — it stores its state in the shared/memzone_handle/tx_ring/...
     * fields below. */
    void            *backend_state;

    /* --- Identification ----------------------------------------------- */
    char        device_name[XSM_DEVICE_NAME_MAX];
    xsm_role_t  role;
    uint32_t    pair_index;        /**< Which slot pair within shared->pairs[]
                                        this handle operates on. 0 by default
                                        (single-context legacy XSM_Open). */

    /* --- Shared memzone ----------------------------------------------- */
    xsm_shared_t *shared;          /**< Memzone header (== memzone base VA). */
    void         *memzone_handle;  /**< Opaque rte_memzone* (avoid leaking
                                        DPDK headers into xsm_internal.h). */

    /* --- Cached ring pointers (resolved from memzone offsets) --------- */
    sm_spsc_ring_t *tx_ring;       /**< Where THIS side enqueues messages. */
    sm_spsc_ring_t *rx_ring;       /**< Where THIS side dequeues messages. */
    sm_spsc_ring_t *return_ring;   /**< m2s buffer return ring (master writes,
                                        slave reads). */

    /* --- Cached wakeups ------------------------------------------------ */
    sm_wakeup_t *peer_wakeup;      /**< sem we post to wake the peer. */
    sm_wakeup_t *self_wakeup;      /**< sem we wait on. */

    /* --- Application memory region ------------------------------------- */
    void     *app_region_va;       /**< Local VA of the user data region. */
    uint64_t  app_region_size;     /**< Size in bytes. */

    /* --- Pointer to OUR hugepage table inside the memzone -------------- */
    xsm_hugepage_table_t *pages;   /**< &shared->slave_pages or
                                        &shared->master_pages. */

    /* --- Configuration snapshot --------------------------------------- */
    uint32_t  queue_capacity;
    uint32_t  return_queue_capacity;

    /* --- Telemetry counters (local, not shared) ----------------------- */
    xsm_stats_t stats;

    /* --- Per-handle mutexes for hot paths -----------------------------
     * The SPSC rings are single-producer / single-consumer at the shared-
     * memory protocol level (one side produces, the other consumes). But a
     * single process can have MULTIPLE THREADS calling XSM_Put concurrently
     * (e.g. PHY firing slot + indication notifications from different
     * threads). Without a process-local serializer those concurrent puts
     * would race on the producer indices and corrupt the ring.
     *
     * Likewise, although typical consumers run a single RX thread, we
     * serialize XSM_Get under a separate mutex to keep the contract
     * symmetric and let multi-consumer setups work correctly.
     *
     * These are PROCESS-LOCAL mutexes (not in shared memory). The peer
     * process has its own pair. */
    pthread_mutex_t put_mutex;
    pthread_mutex_t get_mutex;
};

/* ----- Internal helpers used by xsm_lib.c only ------------------------- */

/** Compute the memzone size needed for a given configuration. */
uint64_t xsm_internal_memzone_size(const xsm_config_t *cfg);

/** Walk an application region one hugepage at a time and populate the
 *  given hugepage table with (VA, IOVA) pairs. Used by both the memzone
 *  backend (operating on the shared memzone region) and the DPDK-Ethernet
 *  backend (operating on its per-handle local memzone). */
xsm_status_t xsm_internal_build_hugepage_table(xsm_hugepage_table_t *table,
                                               void *base_va,
                                               uint64_t size);

/** Resolve a ring pointer from an offset stored in xsm_shared_t. */
static inline sm_spsc_ring_t *xsm_internal_ring_at(xsm_shared_t *shared,
                                                   uint32_t offset)
{
    return (sm_spsc_ring_t *)((uint8_t *)shared + offset);
}

/* ----- DPDK-Ethernet backend (xsm_dpdk_eth.c) ------------------------- */

/** Constructor for the DPDK-Ethernet transport. Called by XSM_Open when
 *  cfg->transport == XSM_TRANSPORT_DPDK_ETH. Allocates the handle, the
 *  per-handle backend state, and binds the eth vtable. On success the
 *  returned handle behaves like any other xsm_handle_t — XSM_Put / Get /
 *  Wait / ... dispatch through handle->ops. */
xsm_status_t xsm_eth_open(const xsm_config_t *cfg, xsm_handle_t **handle_out);

/** Return the RX mbuf pool for a DPDK-Ethernet handle, or NULL if the
 *  handle is of a different transport / the pool has not been created.
 *  Used by the public XSM_GetRxMempool dispatcher. */
struct rte_mempool *xsm_eth_get_rx_pool(xsm_handle_t *handle);

#ifdef __cplusplus
}
#endif

#endif /* OCUDU_XSM_XSM_XSM_INTERNAL_H */
