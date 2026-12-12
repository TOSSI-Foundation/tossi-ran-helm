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
 * @file xsm.h
 * @brief Public API of the xSM (eXtended Shared Memory) IPC library.
 *
 * xSM is the modern replacement for the legacy WLS API. It provides
 * single-host, two-process shared-memory message passing on top of DPDK
 * memzones and Linux hugepages. The two endpoints are designated MASTER and
 * SLAVE; either side can send or receive once both have attached.
 *
 * Compared to the WLS API, xSM offers:
 *   - A typed handle (`xsm_handle_t *`) instead of `void *`.
 *   - Named status codes (`xsm_status_t`) instead of -1/0 returns.
 *   - A configuration struct (`xsm_config_t`) instead of seven positional
 *     arguments to Open.
 *   - Cache-line-padded SPSC ring buffers in shared memory.
 *   - A simplified wakeup primitive (POSIX semaphore in shared memzone, no
 *     userspace bookkeeping FIFO).
 *   - Per-handle state (no file-scope globals).
 *
 * The library exports both `XSM_*` and the legacy `WLS_*` C symbols. Existing
 * consumers of WLS continue to work unchanged. New code should call XSM_*.
 */

#ifndef OCUDU_XSM_XSM_XSM_H
#define OCUDU_XSM_XSM_XSM_H

#include <stddef.h>
#include <stdint.h>

/* Forward declaration so xsm.h does not have to drag in <rte_mempool.h>.
 * The pointer returned by XSM_GetRxMempool() is a DPDK rte_mempool*; the
 * caller passes it straight to rte_eth_rx_queue_setup(). */
struct rte_mempool;

#ifdef __cplusplus
extern "C" {
#endif

/** Library version reported by `XSM_GetVersion`. */
#define XSM_VERSION_MAJOR 1
#define XSM_VERSION_MINOR 0
#define XSM_VERSION_PATCH 0

/** Wire-format magic and protocol version stamped into the memzone control
 *  block. Mismatched peers fail Open rather than corrupt each other's state. */
#define XSM_PROTOCOL_MAGIC   0x0058534D31303030ULL  /* "XSM1000" */
#define XSM_PROTOCOL_VERSION 3  /* v3: per-pair structure (multi-pair memzone, XSM_OpenDual) */

/** Maximum length of the device/memzone name including NUL terminator. */
#define XSM_DEVICE_NAME_MAX 32

/** Maximum number of hugepages a single XSM_Alloc may map. Matches
 *  the per-handle hugepage table capacity. */
#define XSM_MAX_HUGEPAGES 32

/* ----- Status / error type ---------------------------------------------- */

typedef enum xsm_status
{
    XSM_OK                       = 0,
    XSM_ERR_INVALID_HANDLE       = -1,
    XSM_ERR_INVALID_ARGUMENT     = -2,
    XSM_ERR_NO_MEMORY            = -3,
    XSM_ERR_DPDK_FAILURE         = -4,    /**< rte_memzone reserve/lookup failed. */
    XSM_ERR_PEER_NOT_READY       = -5,    /**< Master waited for slave / vice versa, timed out. */
    XSM_ERR_QUEUE_FULL           = -6,
    XSM_ERR_QUEUE_EMPTY          = -7,
    XSM_ERR_PROTOCOL_MISMATCH    = -8,    /**< Memzone exists but magic/version differs. */
    XSM_ERR_HUGEPAGE_FAILURE     = -9,    /**< VA->IOVA conversion failed or page count exceeded. */
    XSM_ERR_BUFFER_OVERFLOW      = -10,   /**< Message size exceeds one hugepage. */
    XSM_ERR_NOT_INITIALIZED      = -11,
    XSM_ERR_ALREADY_INITIALIZED  = -12,
    XSM_ERR_INTERNAL             = -99
} xsm_status_t;

/** Human-readable string for a status. Returned pointer is statically
 *  allocated and never NULL. */
const char *xsm_strerror(xsm_status_t status);

/* ----- Role ------------------------------------------------------------- */

typedef enum xsm_role
{
    XSM_ROLE_SLAVE  = 0,    /**< Reservation owner of the memzone. */
    XSM_ROLE_MASTER = 1     /**< Late attacher to an existing memzone. */
} xsm_role_t;

/* ----- Wakeup mode (Phase 2: only POSIX_SEM is implemented) ------------- */

typedef enum xsm_wakeup_mode
{
    XSM_WAKEUP_POSIX_SEM = 0    /**< Process-shared sem_t in the memzone. */
} xsm_wakeup_mode_t;

/* ----- Transport selector ---------------------------------------------- */

/**
 * Which underlying transport an xSM handle uses.
 *
 * The default (value 0) is the legacy DPDK-memzone shared-memory transport
 * — every existing caller that zero-initializes xsm_config_t keeps working
 * unchanged.
 *
 * XSM_TRANSPORT_DPDK_ETH adds a raw-Ethernet transport between two hosts.
 * The xsm_msg_t / XSM_Put / XSM_Get / XSM_Wait contracts are unchanged;
 * the wire is just an Ethernet link instead of shared memory. See
 * docs/xfapi_split_architecture.pdf for the full architecture.
 */
typedef enum xsm_transport
{
    XSM_TRANSPORT_MEMZONE  = 0,  /**< Default: DPDK memzone in shared memory. */
    XSM_TRANSPORT_DPDK_ETH = 1   /**< DPDK raw Ethernet between two hosts. */
} xsm_transport_t;

/**
 * Per-endpoint parameters for the DPDK raw-Ethernet transport.
 *
 * The CALLER (XFAPI) configures the NIC port — runs rte_eth_dev_configure,
 * rx/tx queue setup, and rte_eth_dev_start — and hands the resulting
 * port_id to libxsm. libxsm only does rte_eth_rx_burst / rte_eth_tx_burst
 * on that port plus per-handle mempools.
 *
 * The local application region lives in its OWN memzone (separate from any
 * memzone used by a parallel XSM_TRANSPORT_MEMZONE handle in the same
 * process); libxsm reserves it during XSM_Alloc.
 */
typedef struct xsm_eth_params
{
    /** DPDK port_id of the already-configured NIC port. Required. */
    uint16_t     local_port_id;

    /** Peer MAC address (binary, 6 bytes). Required — discovery is by
     *  config, not by ARP. Used as the destination MAC for all outbound
     *  frames until a HELLO from the peer's actual source MAC arrives,
     *  after which the learned MAC takes over. */
    uint8_t      peer_mac[6];

    /** NIC MTU in bytes. 0 -> default 8192 (jumbo). The library uses
     *  this minus the xSM-Ethernet headers as the per-segment payload. */
    uint16_t     mtu;

    /** CPU core for the busy-polling RX worker (pthread_setaffinity). -1
     *  to skip affinity. */
    int32_t      rx_lcore_id;

    /** Name of the rte_memzone backing this handle's application region.
     *  Must be unique within the local DPDK runtime. Required. */
    char         local_memzone_name[XSM_DEVICE_NAME_MAX];

    /** Size in bytes of the local application region (passed to
     *  rte_memzone_reserve). Required. */
    uint64_t     local_memzone_size;

    /** When non-zero, the backend ATTACHES to an existing memzone and
     *  pre-created TX/RX mbuf pools (via rte_memzone_lookup +
     *  rte_mempool_lookup) instead of creating them itself. Required for
     *  DPDK SECONDARY callers (XFAPI-L1 on the host where OCUDU-L1 is
     *  PRIMARY) because DPDK forbids SECONDARY processes from calling
     *  rte_memzone_reserve_* or rte_pktmbuf_pool_create. The names used
     *  for the lookups are:
     *    memzone: local_memzone_name (above)
     *    tx pool: "<local_memzone_name>_tx"
     *    rx pool: "<local_memzone_name>_rx"
     *  The PRIMARY (e.g. OCUDU-L1) must have created all three using
     *  exactly these names before this handle is opened. */
    uint8_t      attach_existing;

    /** Reserved bits for forward compatibility. Must be 0. */
    uint8_t      _pad_attach[7];
    uint64_t     reserved[4];
} xsm_eth_params_t;

/* ----- Configuration struct --------------------------------------------- */

/**
 * Configuration passed to `XSM_Open`. Zero-initialize and override the
 * fields you care about. Default values (when set to 0) are documented
 * per field.
 */
typedef struct xsm_config
{
    /** Memzone / device name. NUL-terminated. Required. */
    char         device_name[XSM_DEVICE_NAME_MAX];

    /** Role of this endpoint. Required. */
    xsm_role_t   role;

    /** Total shared memory size in bytes. The slave reserves this on Open;
     *  the master inherits the size from the existing memzone. Required for
     *  slave; ignored for master (set to 0). */
    uint64_t     memory_size;

    /** Max in-flight messages per direction. 0 -> default 1024. Must be a
     *  power of two if non-zero (ring buffer requirement). */
    uint32_t     queue_capacity;

    /** Size of the slave->master free-buffer return queue. 0 -> default 1024. */
    uint32_t     return_queue_capacity;

    /** Wakeup mechanism. Phase 2 only supports XSM_WAKEUP_POSIX_SEM. */
    xsm_wakeup_mode_t wakeup_mode;

    /** Reserved for future NUMA hinting. Must be 0 in Phase 2. */
    int32_t      numa_hint;

    /** Slot pair index within the memzone (0..XSM_MAX_PAIRS-1). Default 0
     *  matches legacy single-pair behaviour. Set to 1 to claim the second
     *  pair (used by translator-bridge processes via XSM_OpenDual, but a
     *  caller may also pass pair_index=1 directly via XSM_Open). */
    uint32_t     pair_index;

    /** Total number of pairs the memzone should be sized for. Honoured only
     *  when this Open call is the FIRST opener (i.e. it actually reserves
     *  the memzone) — subsequent openers find the memzone already created
     *  with whatever num_pairs the first opener picked.
     *
     *  0 (default) means 1 pair (legacy behaviour). Set to 2 if you know
     *  a translator-bridge process will later claim pair 1. The slave that
     *  creates the memzone must set this to 2 when a XSM_OpenDual peer is
     *  expected; otherwise XSM_OpenDual fails with XSM_ERR_PROTOCOL_MISMATCH.
     *
     *  Range: 0 (=> 1) ... XSM_MAX_PAIRS_PUBLIC. */
    uint32_t     num_pairs;

    /** Reserved bits for forward compatibility. Must be 0. */
    uint64_t     reserved[4];

    /** Which transport this handle uses. Default 0 == XSM_TRANSPORT_MEMZONE,
     *  i.e. existing callers see no change. Set to XSM_TRANSPORT_DPDK_ETH to
     *  open a network endpoint instead; in that case the memzone-related
     *  fields above (device_name, memory_size, num_pairs, ...) are ignored
     *  and the `eth` sub-struct below is consulted. */
    xsm_transport_t  transport;

    /** Parameters for XSM_TRANSPORT_DPDK_ETH. Ignored when transport is
     *  XSM_TRANSPORT_MEMZONE. */
    xsm_eth_params_t eth;
} xsm_config_t;

/** Maximum number of slot pairs supported in one memzone. Memzone bytes
 *  scale linearly with this; current value is 2 (translator bridge). */
#define XSM_MAX_PAIRS_PUBLIC 2

/* ----- Opaque handle ---------------------------------------------------- */

typedef struct xsm_handle xsm_handle_t;

/* ----- Message descriptor ----------------------------------------------- */

/**
 * Message descriptor returned by `XSM_Get`. The `payload_pa` is the IOVA in
 * shared memory; convert to a local VA via `XSM_PhysToVirt`.
 */
typedef struct xsm_msg
{
    uint64_t payload_pa;     /**< IOVA / physical address of the payload. */
    uint32_t payload_size;   /**< Size in bytes. */
    uint16_t type_id;        /**< Application-defined message type. */
    uint16_t flags;          /**< Application-defined flag bits. */
} xsm_msg_t;

/* ----- Statistics counters ---------------------------------------------- */

typedef struct xsm_stats
{
    uint64_t tx_msgs;            /**< XSM_Put calls that succeeded. */
    uint64_t tx_full_drops;      /**< XSM_Put calls that found the ring full
                                       (total across both DPDK-eth modes). */
    uint64_t rx_msgs;            /**< XSM_Get calls that returned a message. */
    uint64_t wait_count;         /**< XSM_Wait calls. */
    uint64_t notify_count;       /**< XSM_Notify calls. */
    uint64_t buffers_returned;   /**< XSM_ReturnBuffer calls. */
    uint64_t buffers_acquired;   /**< XSM_AcquireBuffer calls. */
    /* DPDK-eth-only diagnostic split of tx_full_drops. Lets the operator
     * tell whether the TX mbuf pool is exhausted (alloc fail) or the NIC
     * TX descriptor ring is full (driver back-pressure) — the two require
     * different remediation. Always 0 on the memzone backend. */
    uint64_t tx_alloc_fail_drops;  /**< rte_pktmbuf_alloc(tx_pool) returned NULL. */
    uint64_t tx_burst_short_drops; /**< rte_eth_tx_burst accepted < requested. */
} xsm_stats_t;

/* ===== Library / version ================================================ */

/** Returns library version as ((major<<16) | (minor<<8) | patch). */
uint32_t XSM_GetVersion(void);

/* ===== Lifecycle ======================================================== */

/**
 * Open an xSM endpoint. The slave reserves the memzone; the master attaches
 * to an existing one. Both sides must call XSM_Alloc afterwards to back the
 * application memory with hugepages.
 *
 * @param cfg     Endpoint configuration. Caller retains ownership; the
 *                handle takes a copy.
 * @param handle  On success, set to a newly-allocated handle. Free via
 *                XSM_Close.
 * @return XSM_OK on success.
 */
xsm_status_t XSM_Open(const xsm_config_t *cfg, xsm_handle_t **handle);

/**
 * Open TWO endpoints in the same memzone, in two different slot pairs.
 *
 * Used by translator-bridge processes that mediate between two peers over
 * a shared memzone (e.g. XFAPI between L1 and L2). The returned handles
 * behave like normal xsm_handle_t: independently call Alloc, Put, Get,
 * Wait, Notify, etc. on each.
 *
 * Constraints:
 *   - cfg_a->pair_index and cfg_b->pair_index must be different and in
 *     [0, XSM_MAX_PAIRS_PUBLIC).
 *   - cfg_a->device_name == cfg_b->device_name (same memzone).
 *   - Roles per pair are independent. A typical translator passes
 *     role=MASTER for cfg_a (talks to the L1 slave) and role=SLAVE for
 *     cfg_b (acts as endpoint that L2 master attaches to).
 *
 * If the memzone does not yet exist when the call runs:
 *   - At least one of cfg_a / cfg_b must be SLAVE (so the memzone can be
 *     created). If both are MASTER, returns XSM_ERR_DPDK_FAILURE.
 *   - Memory size for the memzone comes from the slave's cfg.memory_size.
 *
 * @return XSM_OK on success and both handles populated. On failure, both
 *         output handles are NULL.
 */
xsm_status_t XSM_OpenDual(const xsm_config_t *cfg_a,
                          const xsm_config_t *cfg_b,
                          xsm_handle_t **handle_a,
                          xsm_handle_t **handle_b);

/**
 * Close an xSM endpoint. Releases all per-handle resources. If this was the
 * last endpoint attached to the memzone, the memzone itself is freed.
 *
 * @param handle  Handle to close. After this call the pointer is invalid.
 * @return XSM_OK on success.
 */
xsm_status_t XSM_Close(xsm_handle_t *handle);

/**
 * Test whether the peer endpoint has attached.
 *
 * @return XSM_OK if the peer is present, XSM_ERR_PEER_NOT_READY otherwise.
 */
xsm_status_t XSM_IsPeerReady(xsm_handle_t *handle);

/* ===== Memory =========================================================== */

/**
 * Reserve and back the application memory region with hugepages. Must be
 * called once per handle before any send/receive operation. Master blocks
 * until the slave has finished its own XSM_Alloc.
 *
 * @param handle  Open handle.
 * @param size    Size in bytes (caller's portion of the memzone).
 * @param region  On success, set to the base VA of the region.
 * @return XSM_OK on success.
 */
xsm_status_t XSM_Alloc(xsm_handle_t *handle, uint64_t size, void **region);

/**
 * Release the application memory region (slave only; master is a no-op).
 */
xsm_status_t XSM_Free(xsm_handle_t *handle, void *region);

/**
 * Convert a virtual address inside the application region to its IOVA.
 * Inline-fast-path candidate; for now, an out-of-line function.
 */
uint64_t XSM_VirtToPhys(xsm_handle_t *handle, const void *va);

/**
 * Convert an IOVA inside the application region back to a virtual address.
 */
void *XSM_PhysToVirt(xsm_handle_t *handle, uint64_t pa);

/* ===== Messaging ======================================================== */

/**
 * Enqueue one message for the peer. Non-blocking. Wakes the peer's
 * XSM_Wait via the configured wakeup mechanism.
 *
 * The buffer at `payload_pa` must lie entirely within one hugepage.
 *
 * @return XSM_OK on success, XSM_ERR_QUEUE_FULL if the peer's RX ring is
 *         full, XSM_ERR_BUFFER_OVERFLOW if the payload crosses a hugepage.
 */
xsm_status_t XSM_Put(xsm_handle_t *handle, const xsm_msg_t *msg);

/**
 * Dequeue one message. Non-blocking.
 *
 * @return XSM_OK and `*msg` populated on success, XSM_ERR_QUEUE_EMPTY if
 *         no messages are pending.
 */
xsm_status_t XSM_Get(xsm_handle_t *handle, xsm_msg_t *msg);

/**
 * Number of messages currently pending in the local RX ring.
 */
uint32_t XSM_Pending(xsm_handle_t *handle);

/**
 * Block until at least one message is pending or the timeout expires.
 *
 * @param handle      Open handle.
 * @param timeout_ms  Timeout in milliseconds. UINT32_MAX for infinite.
 * @return XSM_OK if a message arrived, XSM_ERR_PEER_NOT_READY on timeout.
 */
xsm_status_t XSM_Wait(xsm_handle_t *handle, uint32_t timeout_ms);

/**
 * Wake the peer's blocked XSM_Wait, if any.
 */
xsm_status_t XSM_Notify(xsm_handle_t *handle);

/**
 * Convenience: XSM_Get; if empty, XSM_Wait then XSM_Get again.
 *
 * @param timeout_ms  Wait timeout if the ring is initially empty.
 */
xsm_status_t XSM_WaitGet(xsm_handle_t *handle, uint32_t timeout_ms,
                         xsm_msg_t *msg);

/* ===== Buffer recycling (slave -> master flow) ========================== */

/**
 * (Master) Return a free buffer to the slave's pool. The slave will dequeue
 * it via XSM_AcquireBuffer the next time it needs one for an upstream
 * message. The buffer must have been allocated within the application
 * region of `handle`.
 */
xsm_status_t XSM_ReturnBuffer(xsm_handle_t *handle, uint64_t buffer_pa);

/**
 * (Slave) Acquire one of the buffers the master has returned. Non-blocking.
 *
 * @return XSM_OK and `*buffer_pa` populated on success, XSM_ERR_QUEUE_EMPTY
 *         if no buffers are available.
 */
xsm_status_t XSM_AcquireBuffer(xsm_handle_t *handle, uint64_t *buffer_pa);

/** Number of buffers currently waiting in the return queue. */
uint32_t XSM_AvailableBuffers(xsm_handle_t *handle);

/* ===== DPDK-Ethernet-specific helpers ================================= */

/**
 * (DPDK-Ethernet transport only) Return the rte_mempool that this handle
 * uses for RX mbufs.
 *
 * Because the caller (XFAPI) is responsible for setting up the NIC queues
 * — rte_eth_dev_configure, rte_eth_rx_queue_setup, rte_eth_tx_queue_setup,
 * rte_eth_dev_start — and rx_queue_setup requires a mempool, libxsm
 * publishes its internal RX pool through this helper. The intended flow:
 *
 *   1. XFAPI: rte_eth_dev_configure(port, 1, 1, &eth_conf);
 *   2. XFAPI: cfg.transport=XSM_TRANSPORT_DPDK_ETH; cfg.eth.local_port_id=port;
 *      XSM_Open(&cfg, &handle);            <- libxsm creates the RX pool
 *   3. XFAPI: pool = XSM_GetRxMempool(handle);
 *      rte_eth_rx_queue_setup(port, 0, ring_size, socket, NULL, pool);
 *      rte_eth_tx_queue_setup(port, 0, ring_size, socket, NULL);
 *      rte_eth_dev_start(port);
 *   4. XFAPI: XSM_Alloc(handle, size, &region);
 *
 * Returns NULL if the handle is not a DPDK-Ethernet handle, the pool has
 * not been created yet, or handle is invalid.
 */
struct rte_mempool *XSM_GetRxMempool(xsm_handle_t *handle);

/* ===== Diagnostics ====================================================== */

/**
 * Snapshot statistics counters. Counters are monotonic; subtract two
 * snapshots for rate calculations.
 */
xsm_status_t XSM_GetStats(xsm_handle_t *handle, xsm_stats_t *stats);

#ifdef __cplusplus
}
#endif

#endif /* OCUDU_XSM_XSM_XSM_H */
