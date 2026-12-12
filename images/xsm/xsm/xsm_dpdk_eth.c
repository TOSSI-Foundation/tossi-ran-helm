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
 * @file xsm_dpdk_eth.c
 * @brief DPDK raw-Ethernet transport backend for xSM.
 *
 * Implements the second backend behind the xSM API surface. Exposed
 * externally only via the public XSM_* functions in xsm_lib.c — every
 * call from a caller goes through the per-handle vtable (struct xsm_ops),
 * so this file owns the implementations of the eth-side ops and the
 * constructor xsm_eth_open() that builds a handle bound to those ops.
 *
 * STEP D STATUS — skeleton:
 *   - Constructor allocates handle + state, validates config, returns OK.
 *   - All vtable ops are stubs that return either OK or a defined error.
 *   - No NIC interaction yet (no rte_eth_dev_*, no rte_memzone_reserve,
 *     no rte_eth_rx_burst, no eventfd).
 *   - Wire format, segmentation/reassembly, hello/keepalive land in Step E.
 *
 * Architecture references:
 *   - docs/xfapi_split_architecture.pdf — §3 (vtable), §4 (state), §5 (wire),
 *     §8 (lifecycle).
 *   - xsm.h — public xsm_eth_params_t the caller fills.
 *   - xsm_internal.h — xsm_ops, xsm_handle_t, xsm_eth_open() declaration.
 */

/* pthread_setaffinity_np + CPU_SET/CPU_ZERO require _GNU_SOURCE. Defining
 * before any include so feature-test macros are stable across the TU. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "xsm/xsm.h"
#include "xsm/xsm_internal.h"
#include "core/sm_spsc_ring.h"

#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <time.h>
#include <unistd.h>

#include <rte_cycles.h>
#include <rte_eal.h>
#include <rte_errno.h>
#include <rte_ethdev.h>
#include <rte_ether.h>
#include <rte_mbuf.h>
#include <rte_mempool.h>
#include <rte_memory.h>
#include <rte_memzone.h>

/* ====== Wire-protocol constants ========================================
 *
 * The DPDK-Ethernet transport carries xsm_msg_t messages between two
 * libxsm peers over raw L2 frames with a custom ethertype. Two layers of
 * framing on top of standard Ethernet:
 *
 *   [ rte_ether_hdr  ] 14 B  (dst MAC, src MAC, ethertype=XSM_ETH_ETHERTYPE)
 *   [ xsm_eth_l2_hdr ] 24 B  (magic, version, frame_kind, msg_id,
 *                             seg_id, seg_total, payload_len, reserved)
 *   [ xsm_eth_msg_hdr] 16 B  (present only on first DATA segment:
 *                             type_id, flags, total_len, seq)
 *   [ payload bytes  ] up to seg_payload bytes per frame
 *
 * Magic is "XSME" stored in network byte order (the on-wire bytes spell
 * "XSME" when dumped left-to-right). Version is 1; bumps require a new
 * frame parser path. Frame kinds are documented in xsm_eth_frame_kind_t.
 *
 * The custom ethertype 0x88B5 is the IEEE-allocated "Local Experimental
 * EtherType 1" — safe for private intra-link protocols on a dedicated
 * point-to-point cable. We are NOT IPv4/IPv6/MPLS; switches that snoop
 * by ethertype will pass our frames through opaquely.
 */
#define XSM_ETH_ETHERTYPE       0x88B5u
#define XSM_ETH_MAGIC           0x584D5345u  /* 'X','S','M','E' big-endian */
#define XSM_ETH_VERSION         1u

/* Frame kinds. Stored as u16 in xsm_eth_l2_hdr.frame_kind. */
typedef enum xsm_eth_frame_kind {
    XSM_ETH_KIND_HELLO      = 1,  /* sent to discover/learn peer MAC.    */
    XSM_ETH_KIND_HELLO_ACK  = 2,  /* response to HELLO.                  */
    XSM_ETH_KIND_DATA       = 3,  /* one segment of a user message.      */
    XSM_ETH_KIND_BUF_RETURN = 4,  /* master->slave buffer return.        */
    XSM_ETH_KIND_KEEPALIVE  = 5,  /* periodic liveness ping.             */
} xsm_eth_frame_kind_t;

/* L2 header that follows the Ethernet header on every xSM frame.
 * Wire bytes; packed; multibyte fields are in network byte order. */
#pragma pack(push, 1)
typedef struct xsm_eth_l2_hdr {
    uint32_t magic;        /* XSM_ETH_MAGIC */
    uint16_t version;      /* XSM_ETH_VERSION */
    uint16_t frame_kind;   /* xsm_eth_frame_kind_t cast to u16 */
    uint32_t msg_id;       /* per-direction monotonic; same across segments
                              of the same message */
    uint16_t seg_id;       /* 0-based segment index within msg_id */
    uint16_t seg_total;    /* total number of segments for this msg_id */
    uint32_t payload_len;  /* bytes of payload in THIS frame */
    uint32_t reserved;     /* must be 0 */
} xsm_eth_l2_hdr_t;
#pragma pack(pop)

/* Per-message header. Present only in the first DATA segment (seg_id == 0).
 * Carries the xsm_msg_t metadata that callers use on the other side. */
#pragma pack(push, 1)
typedef struct xsm_eth_msg_hdr {
    uint16_t type_id;     /* mirrors xsm_msg_t.type_id  (opaque to libxsm) */
    uint16_t flags;       /* mirrors xsm_msg_t.flags                       */
    uint32_t total_len;   /* total payload bytes across all segments       */
    uint64_t seq;         /* per-direction monotonic, for gap/dup metrics  */
} xsm_eth_msg_hdr_t;
#pragma pack(pop)

/* Compile-time guarantees: sizes are wire-stable.
 * 14 (Ethernet) + 24 (xSM L2) + 16 (xSM msg) = 54 byte first-segment
 * overhead; subsequent segments are 14 + 24 = 38 bytes. */
_Static_assert(sizeof(xsm_eth_l2_hdr_t)  == 24,
               "xsm_eth_l2_hdr_t must be 24 bytes on the wire");
_Static_assert(sizeof(xsm_eth_msg_hdr_t) == 16,
               "xsm_eth_msg_hdr_t must be 16 bytes on the wire");

/* ====== Segment-size math ==============================================
 *
 * Given the configured NIC MTU, compute the payload bytes available in
 * each frame. Two cases:
 *   - First segment of a message (seg_id == 0): xSM L2 hdr + xSM msg hdr
 *     = 24 + 16 = 40 bytes of overhead.
 *   - Subsequent segments (seg_id >= 1): xSM L2 hdr only = 24 bytes.
 *
 * MTU here means the L2 payload size (after the Ethernet header), as DPDK
 * conventionally reports it. The xSM L2 + msg headers count as part of
 * that L2 payload. */
#define XSM_ETH_OVERHEAD_FIRST_SEG \
    (sizeof(struct rte_ether_hdr) + sizeof(xsm_eth_l2_hdr_t) + sizeof(xsm_eth_msg_hdr_t))   /* 54 */
#define XSM_ETH_OVERHEAD_REST_SEG \
    (sizeof(struct rte_ether_hdr) + sizeof(xsm_eth_l2_hdr_t))                               /* 38 */

static inline uint32_t xsm_eth_payload_first(uint16_t mtu)
{
    return (uint32_t)mtu - (uint32_t)XSM_ETH_OVERHEAD_FIRST_SEG;
}

static inline uint32_t xsm_eth_payload_rest(uint16_t mtu)
{
    return (uint32_t)mtu - (uint32_t)XSM_ETH_OVERHEAD_REST_SEG;
}

/* ====== Pool / ring / reassembly sizing ================================
 *
 * All capacities are powers of two so the SPSC ring's bitmask wrap holds. */
#define XSM_ETH_RX_RING_CAPACITY 1024u  /* in-process xsm_msg_t ring */
#define XSM_ETH_RX_BURST_SIZE    32u    /* DPDK convention */

/* Receive-buffer pool: matches the memzone backend's 128 KB x 2048 geometry
 * so an OCUDU peer that already fits its FAPI messages in 128 KB has zero
 * change here. Buffer count is half — 1024 — because the network introduces
 * its own queueing on top. */
#define XSM_ETH_BUFFER_SIZE      (128u * 1024u)
#define XSM_ETH_BUFFER_COUNT     1024u

/* Reassembly table: 256 in-progress messages at once. Each entry survives
 * at most XSM_ETH_REASM_TTL_NS before being dropped. */
#define XSM_ETH_REASM_SLOTS      256u
#define XSM_ETH_REASM_TTL_NS     (100ull * 1000ull * 1000ull)   /* 100 ms */

/* Hello / keepalive subprotocol. The RX worker emits one HELLO every
 * XSM_ETH_HELLO_INTERVAL_NS while !peer_seen, and one KEEPALIVE at the
 * same cadence once peer_seen is true. If no frame from the peer
 * arrives within XSM_ETH_PEER_TIMEOUT_NS, peer_seen is cleared (link
 * declared dead). */
#define XSM_ETH_HELLO_INTERVAL_NS (100ull * 1000ull * 1000ull)         /* 100 ms */
#define XSM_ETH_PEER_TIMEOUT_NS   (5000ull * 1000ull * 1000ull)        /* 5 s */

/* TX back-pressure handling. rte_eth_tx_burst() accepts fewer frames
 * than offered when the NIC's TX descriptor ring is momentarily full —
 * on a bursty back-to-back link this happens in short spikes. Instead of
 * dropping the message on the first short send, retry the still-unsent
 * tail a bounded number of times: each tx_burst call also reaps
 * completed descriptors, and the short busy-wait pause lets the NIC
 * physically drain. 8 retries x 10 us bounds the worst-case stall at
 * ~80 us (well under any slot deadline) while absorbing the transient
 * saturation seen in the split-mode field logs. Sustained, true
 * line-rate overload still drops once the budget is spent. */
#define XSM_ETH_TX_BURST_RETRIES   8u
#define XSM_ETH_TX_RETRY_PAUSE_US  10u

/* Per-message metadata that fits alongside the rx ring's xsm_msg_t. We
 * store it in a parallel array indexed by ring tail to keep the ring's
 * element_size at a power of two (xsm_msg_t == 16 bytes). */
typedef struct xsm_eth_reasm {
    uint32_t in_use;       /* 1 if this slot is tracking an in-progress msg */
    uint32_t msg_id;       /* wire msg_id we are reassembling                */
    uint16_t seg_total;    /* total segments expected                        */
    uint16_t seg_received; /* segments received so far                       */
    uint16_t type_id;      /* from the first segment                         */
    uint16_t flags;
    uint32_t total_len;    /* from the first segment                         */
    uint32_t bytes_written;/* running count of payload bytes copied so far    */
    uint64_t seq;          /* from the first segment                         */
    uint64_t first_seen_ns;/* CLOCK_MONOTONIC of first segment arrival       */
    uint32_t buffer_idx;   /* index into rx_buffer_pool[] of the destination */
    uint64_t bitmap[4];    /* 256-bit bitmap of which segments arrived       */
} xsm_eth_reasm_t;
_Static_assert(sizeof(((xsm_eth_reasm_t *)0)->bitmap) * 8 >= 256,
               "reasm bitmap must cover up to 256 segments");

/* ====== Per-handle state ==============================================
 *
 * Hung off xsm_handle_t::backend_state by xsm_eth_open(). All references to
 * NIC, memzone, peer MAC, pools, and the eventfd live here so they do not
 * pollute the public handle layout. Step D populates only the fields known
 * at construction time; Step E fills in the rest. */
typedef struct xsm_eth_state {
    /* Caller-supplied port id of an already-configured DPDK NIC port. */
    uint16_t port_id;

    /* Negotiated MTU and derived per-segment payload size. mtu_eff_payload
     * is set in Step E once the wire-header constants are pinned down. */
    uint16_t mtu;
    uint16_t mtu_eff_payload;

    /* Logical role (mirrors handle->role). The wire is symmetric, but per-
     * host pool ownership (master-side slot rotation vs slave-side bump pool)
     * still depends on this. */
    xsm_role_t role;

    /* Peer MAC discovery state. Initially copied from cfg->eth.peer_mac;
     * may be overwritten by a HELLO frame's source MAC once that traffic
     * lands. Until peer_seen is non-zero, this is the configured peer;
     * afterwards, it is the learned peer.
     *
     * peer_seen is written only by the RX worker (atomic 8-bit store) and
     * read by both XSM_IsPeerReady (caller thread) and the worker itself.
     * Use __atomic_*_n for portable single-byte atomicity. */
    uint8_t  peer_mac[6];
    uint8_t  peer_seen;
    uint8_t  _pad0;

    /* Last-time bookkeeping for the hello/keepalive subprotocol. Both
     * are CLOCK_MONOTONIC ns timestamps written only by the RX worker. */
    uint64_t last_hello_sent_ns;
    uint64_t last_peer_seen_ns;

    /* Local NIC MAC, read once from the configured port at construction
     * time. Used as the source MAC in every outgoing xSM frame. */
    uint8_t  local_mac[6];

    /* Outgoing-message sequence number. Incremented per call to
     * xsm_eth_put. Guarded by handle->put_mutex (already serialised by
     * the dispatcher). Per-handle, per-direction monotonic; the peer
     * uses it for gap/dup detection. msg_id is the low 32 bits (the
     * wire only carries 32 bits in xsm_eth_l2_hdr.msg_id). */
    uint64_t tx_seq;

    /* CPU affinity for the busy-poll RX worker. Step E creates the thread;
     * Step D just stores the configured value. -1 means "no affinity". */
    int32_t  rx_lcore_id;

    /* Name + size of the local rte_memzone that backs this handle's
     * application region. Reserved on first XSM_Alloc. */
    char     local_memzone_name[XSM_DEVICE_NAME_MAX];
    uint64_t local_memzone_size;

    /* When non-zero, attach to PRIMARY-created memzone + mempools (DPDK
     * SECONDARY case) instead of creating them. Mirrors
     * cfg->eth.attach_existing. */
    uint8_t  attach_existing;

    /* The reserved rte_memzone (NULL until xsm_eth_alloc succeeds). The
     * memzone is owned by this handle: freed when XSM_Close is called. */
    const struct rte_memzone *local_memzone;

    /* Base VA of the application region inside the memzone, and its size.
     * region_va == local_memzone->addr; cached for fast lookup in the
     * hot paths (XSM_PhysToVirt / XSM_VirtToPhys).  region_size <=
     * local_memzone_size. */
    void    *region_va;
    uint64_t region_size;

    /* Per-handle hugepage VA<->PA table covering region_va. Populated by
     * xsm_internal_build_hugepage_table() during xsm_eth_alloc. */
    xsm_hugepage_table_t hugepage_table;

    /* DPDK mbuf pools used by this handle's NIC queues.
     *
     * tx_pool backs egress mbufs allocated inside xsm_eth_put when it
     * segments an outgoing message into one-or-more Ethernet frames.
     * rx_pool is published to the caller via XSM_GetRxMempool so that
     * XFAPI can pass it to rte_eth_rx_queue_setup.
     *
     * Both pools are created in xsm_eth_open and freed in xsm_eth_close.
     * Names are derived from cfg.eth.local_memzone_name so two parallel
     * xsm_handle_t in the same process do not collide on pool names. */
    struct rte_mempool *tx_pool;
    struct rte_mempool *rx_pool;

    /* In-process SPSC ring of reassembled xsm_msg_t entries. Producer is
     * the RX worker; consumer is the caller's XSM_Get / XSM_WaitGet. */
    sm_spsc_ring_t *rx_ring;
    void           *rx_ring_alloc;   /* backing memory, freed on close */

    /* eventfd used by the RX worker to wake XSM_Wait. Counted semantics
     * (no EFD_SEMAPHORE): each completed reassembly writes 1; XSM_Wait
     * does a single read that drains the accumulated count. -1 before
     * the worker is running. */
    int      rx_eventfd;
    int      _pad1;

    /* RX worker thread + stop flag. The thread busy-polls
     * rte_eth_rx_burst() on (port_id, queue 0) and posts completed
     * messages onto rx_ring. */
    pthread_t   rx_thread;
    atomic_int  rx_thread_running;   /* 1 while the worker should run */

    /* Local buffer pool for received messages. Buffers live in
     * region_va[0 .. XSM_ETH_BUFFER_COUNT * XSM_ETH_BUFFER_SIZE]. The
     * free list is a LIFO stack of buffer indices guarded by
     * pool_mutex; pa table is computed once at alloc time. */
    uint32_t    rx_buffer_count;     /* == XSM_ETH_BUFFER_COUNT when ready */
    uint32_t    rx_free_top;         /* stack-top index in free_stack[] */
    uint32_t   *rx_free_stack;       /* heap-allocated array of indices */
    uint64_t   *rx_buffer_pa;        /* per-buffer physical address */
    pthread_mutex_t pool_mutex;

    /* Reassembly table. Linear-search-by-msg_id; capacity is
     * XSM_ETH_REASM_SLOTS, which dwarfs realistic in-flight message
     * counts for FAPI traffic. */
    xsm_eth_reasm_t reasm[XSM_ETH_REASM_SLOTS];

    /* Counters surfaced via xsm_stats_t (counters that don't fit there are
     * kept here for future xSM stat-API extensions). All updated only by
     * the RX worker so no fences needed for monotonic reads from elsewhere. */
    uint64_t rx_seq_gaps;
    uint64_t rx_seq_dups;
    uint64_t rx_reasm_drops;       /* TTL-expired partials */
    uint64_t rx_oldest_drops;      /* ring-full evictions */
    uint64_t rx_bad_frames;        /* magic/version/ethertype mismatch */
    uint64_t rx_total_frames;      /* every rte_eth_rx_burst arrival     */
    uint64_t rx_peer_frames;       /* arrivals whose src MAC == peer_mac */
    uint64_t last_rx_log_ns;       /* throttles the periodic RX log      */

    /* Last-seen-seq per direction; used by the RX worker to detect gaps
     * and duplicates as it dequeues DATA frames. Init to UINT64_MAX
     * "no message yet". */
    uint64_t rx_last_seq;

    /* Local mutex protecting state mutations not covered by the per-handle
     * put_mutex/get_mutex (e.g. peer-MAC learning, eventfd reset). */
    pthread_mutex_t state_mutex;

    /* Back-pointer to the owning xsm_handle_t. Used by the RX worker
     * when it needs the handle's put_mutex (for serialising control-
     * frame TX with concurrent xsm_eth_put). Set once at construction
     * time and never reassigned. */
    xsm_handle_t *owner_handle;
} xsm_eth_state_t;

/* ====== Forward declarations of the eth ops ===========================
 * The vtable is initialized below; each function is defined further down. */
static xsm_status_t xsm_eth_close(xsm_handle_t *handle);
static xsm_status_t xsm_eth_is_peer_ready(xsm_handle_t *handle);
static xsm_status_t xsm_eth_alloc(xsm_handle_t *handle, uint64_t size,
                                  void **region_out);
static xsm_status_t xsm_eth_free(xsm_handle_t *handle, void *region);
static uint64_t     xsm_eth_virt_to_phys(xsm_handle_t *handle, const void *va);
static void *       xsm_eth_phys_to_virt(xsm_handle_t *handle, uint64_t pa);
static xsm_status_t xsm_eth_put(xsm_handle_t *handle, const xsm_msg_t *msg);
static xsm_status_t xsm_eth_get(xsm_handle_t *handle, xsm_msg_t *msg);
static uint32_t     xsm_eth_pending(xsm_handle_t *handle);
static xsm_status_t xsm_eth_wait(xsm_handle_t *handle, uint32_t timeout_ms);
static xsm_status_t xsm_eth_notify(xsm_handle_t *handle);
static xsm_status_t xsm_eth_return_buffer(xsm_handle_t *handle,
                                          uint64_t buffer_pa);
static xsm_status_t xsm_eth_acquire_buffer(xsm_handle_t *handle,
                                           uint64_t *buffer_pa);
static uint32_t     xsm_eth_available_buffers(xsm_handle_t *handle);

/* Forward declaration of the control-frame sender (used by the RX worker
 * for periodic HELLO/KEEPALIVE emission). Defined alongside the TX-side
 * frame builders. xsm_eth_state_t is typedef'd above; no extra struct
 * forward decl needed. */
static int xsm_eth_send_ctrl_frame(xsm_eth_state_t *state,
                                   uint16_t frame_kind);

/* ====== DPDK-Ethernet vtable ========================================== */
static const xsm_ops_t g_eth_ops = {
    .close             = xsm_eth_close,
    .is_peer_ready     = xsm_eth_is_peer_ready,
    .alloc             = xsm_eth_alloc,
    .free              = xsm_eth_free,
    .virt_to_phys      = xsm_eth_virt_to_phys,
    .phys_to_virt      = xsm_eth_phys_to_virt,
    .put               = xsm_eth_put,
    .get               = xsm_eth_get,
    .pending           = xsm_eth_pending,
    .wait              = xsm_eth_wait,
    .notify            = xsm_eth_notify,
    .return_buffer     = xsm_eth_return_buffer,
    .acquire_buffer    = xsm_eth_acquire_buffer,
    .available_buffers = xsm_eth_available_buffers,
};

/* ====== Helper: minimal validation of cfg->eth ========================
 *
 * Step D only sanity-checks the fields needed to safely build the state
 * object. Step E will add deeper checks (port_id is configured, MTU is
 * achievable, memzone name is unique, etc.) once we actually touch DPDK. */
static xsm_status_t xsm_eth_validate_cfg(const xsm_config_t *cfg)
{
    if (cfg->role != XSM_ROLE_SLAVE && cfg->role != XSM_ROLE_MASTER) {
        return XSM_ERR_INVALID_ARGUMENT;
    }
    if (cfg->eth.local_memzone_name[0] == '\0') {
        return XSM_ERR_INVALID_ARGUMENT;
    }
    if (cfg->eth.local_memzone_size == 0u) {
        return XSM_ERR_INVALID_ARGUMENT;
    }
    /* Peer MAC must be non-zero (multicast/broadcast still accepted; we
     * only reject the all-zeros sentinel as obviously uninitialised). */
    uint8_t any = 0;
    for (int i = 0; i < 6; ++i) {
        any |= cfg->eth.peer_mac[i];
    }
    if (any == 0u) {
        return XSM_ERR_INVALID_ARGUMENT;
    }
    return XSM_OK;
}

/* ====== Pool creation =================================================
 *
 * Each handle owns its own TX and RX mbuf pools. Sizes are tuned for the
 * configured MTU and a fixed number of in-flight mbufs.
 *
 *   data_room_size: holds one full Ethernet frame + DPDK headroom. For
 *     our 8192-byte jumbo MTU plus 128 bytes of RTE_PKTMBUF_HEADROOM
 *     the per-mbuf data area is mtu + RTE_PKTMBUF_HEADROOM.
 *
 *   pool_size: 16384 mbufs each direction. Must exceed the NIC's RX
 *     descriptor ring depth (default 4096) + TX ring depth (4096) +
 *     burst headroom, otherwise the NIC starves the pool just sitting
 *     idle and silently drops on RX. Formula: ~2x (nb_rxd + nb_txd) +
 *     headroom = 16384 covers up to 4096-deep rings on both directions
 *     plus 4096 mbufs of in-flight + freed-but-not-yet-returned buffers.
 *
 *   cache_size: 256 per-core local cache to keep pool ops lock-free for
 *     the busy-poll RX worker and the caller's TX context.
 *
 * Pool names are derived from cfg->eth.local_memzone_name (which the
 * caller already guarantees unique across handles in the same process)
 * to avoid name collisions inside DPDK's pool namespace. */
#define XSM_ETH_POOL_SIZE       16384u
#define XSM_ETH_POOL_CACHE_SIZE 256u

static xsm_status_t xsm_eth_create_pools(xsm_eth_state_t *state)
{
    char tx_name[64], rx_name[64];

    int n = snprintf(tx_name, sizeof(tx_name), "%s_tx",
                     state->local_memzone_name);
    if (n <= 0 || (size_t)n >= sizeof(tx_name)) {
        return XSM_ERR_INVALID_ARGUMENT;
    }
    n = snprintf(rx_name, sizeof(rx_name), "%s_rx",
                 state->local_memzone_name);
    if (n <= 0 || (size_t)n >= sizeof(rx_name)) {
        return XSM_ERR_INVALID_ARGUMENT;
    }

    if (state->attach_existing) {
        /* DPDK SECONDARY path: the PRIMARY (e.g. OCUDU-L1's
         * xfapi_split_nic_setup) created both pools with these exact
         * names. We just look them up — SECONDARY is forbidden from
         * calling rte_pktmbuf_pool_create. */
        state->tx_pool = rte_mempool_lookup(tx_name);
        if (!state->tx_pool) {
            return XSM_ERR_DPDK_FAILURE;
        }
        state->rx_pool = rte_mempool_lookup(rx_name);
        if (!state->rx_pool) {
            state->tx_pool = NULL;
            return XSM_ERR_DPDK_FAILURE;
        }
        return XSM_OK;
    }

    /* PRIMARY path: create our own. */
    state->tx_pool = rte_pktmbuf_pool_create(tx_name,
                                             XSM_ETH_POOL_SIZE,
                                             XSM_ETH_POOL_CACHE_SIZE,
                                             /*priv_size=*/0,
                                             (uint16_t)(state->mtu + RTE_PKTMBUF_HEADROOM),
                                             SOCKET_ID_ANY);
    if (!state->tx_pool) {
        return XSM_ERR_DPDK_FAILURE;
    }
    state->rx_pool = rte_pktmbuf_pool_create(rx_name,
                                             XSM_ETH_POOL_SIZE,
                                             XSM_ETH_POOL_CACHE_SIZE,
                                             /*priv_size=*/0,
                                             (uint16_t)(state->mtu + RTE_PKTMBUF_HEADROOM),
                                             SOCKET_ID_ANY);
    if (!state->rx_pool) {
        rte_mempool_free(state->tx_pool);
        state->tx_pool = NULL;
        return XSM_ERR_DPDK_FAILURE;
    }
    return XSM_OK;
}

/* ====== Constructor ===================================================
 *
 * Called by XSM_Open when cfg->transport == XSM_TRANSPORT_DPDK_ETH.
 * Step D builds the handle and binds the vtable; the heavy lifting
 * (NIC bring-up, memzone reservation, RX worker, peer hello) lives in
 * the corresponding ops, which Step E will fill in. */
xsm_status_t xsm_eth_open(const xsm_config_t *cfg, xsm_handle_t **handle_out)
{
    if (!handle_out) {
        return XSM_ERR_INVALID_ARGUMENT;
    }
    *handle_out = NULL;

    if (!cfg) {
        return XSM_ERR_INVALID_ARGUMENT;
    }
    xsm_status_t st = xsm_eth_validate_cfg(cfg);
    if (st != XSM_OK) {
        return st;
    }

    xsm_handle_t *handle = calloc(1, sizeof(*handle));
    if (!handle) {
        return XSM_ERR_NO_MEMORY;
    }
    if (pthread_mutex_init(&handle->put_mutex, NULL) != 0 ||
        pthread_mutex_init(&handle->get_mutex, NULL) != 0) {
        free(handle);
        return XSM_ERR_INTERNAL;
    }

    xsm_eth_state_t *state = calloc(1, sizeof(*state));
    if (!state) {
        pthread_mutex_destroy(&handle->put_mutex);
        pthread_mutex_destroy(&handle->get_mutex);
        free(handle);
        return XSM_ERR_NO_MEMORY;
    }
    if (pthread_mutex_init(&state->state_mutex, NULL) != 0) {
        free(state);
        pthread_mutex_destroy(&handle->put_mutex);
        pthread_mutex_destroy(&handle->get_mutex);
        free(handle);
        return XSM_ERR_INTERNAL;
    }
    if (pthread_mutex_init(&state->pool_mutex, NULL) != 0) {
        pthread_mutex_destroy(&state->state_mutex);
        free(state);
        pthread_mutex_destroy(&handle->put_mutex);
        pthread_mutex_destroy(&handle->get_mutex);
        free(handle);
        return XSM_ERR_INTERNAL;
    }
    atomic_init(&state->rx_thread_running, 0);
    state->rx_last_seq = UINT64_MAX;

    /* Populate handle. */
    handle->ops          = &g_eth_ops;
    handle->transport    = XSM_TRANSPORT_DPDK_ETH;
    handle->backend_state = state;
    state->owner_handle  = handle;  /* back-pointer for the RX worker */
    handle->role         = cfg->role;
    handle->pair_index   = 0u;
    size_t name_len = strnlen(cfg->device_name, XSM_DEVICE_NAME_MAX - 1u);
    memcpy(handle->device_name, cfg->device_name, name_len);
    handle->device_name[name_len] = '\0';
    handle->queue_capacity        = cfg->queue_capacity;
    handle->return_queue_capacity = cfg->return_queue_capacity;

    /* Populate state from cfg->eth. */
    state->port_id     = cfg->eth.local_port_id;
    state->mtu         = cfg->eth.mtu ? cfg->eth.mtu : 8192u;
    state->role        = cfg->role;
    state->rx_lcore_id = cfg->eth.rx_lcore_id;
    memcpy(state->peer_mac, cfg->eth.peer_mac, 6);
    size_t mz_len = strnlen(cfg->eth.local_memzone_name,
                            XSM_DEVICE_NAME_MAX - 1u);
    memcpy(state->local_memzone_name, cfg->eth.local_memzone_name, mz_len);
    state->local_memzone_name[mz_len] = '\0';
    state->local_memzone_size = cfg->eth.local_memzone_size;
    state->attach_existing    = cfg->eth.attach_existing;
    state->rx_eventfd         = -1;
    state->tx_seq             = 0u;

    /* Read the local NIC MAC. The caller must have probed/configured the
     * port already (XSM_Open is called after rte_eth_dev_configure in the
     * canonical bring-up flow). rte_eth_macaddr_get works as soon as the
     * port id is valid. */
    struct rte_ether_addr local_addr;
    int mac_rc = rte_eth_macaddr_get(state->port_id, &local_addr);
    if (mac_rc != 0) {
        pthread_mutex_destroy(&state->pool_mutex);
        pthread_mutex_destroy(&state->state_mutex);
        free(state);
        pthread_mutex_destroy(&handle->put_mutex);
        pthread_mutex_destroy(&handle->get_mutex);
        free(handle);
        return XSM_ERR_DPDK_FAILURE;
    }
    memcpy(state->local_mac, local_addr.addr_bytes, 6);

    /* Create the TX and RX mbuf pools. XFAPI will read state->rx_pool via
     * XSM_GetRxMempool and pass it to rte_eth_rx_queue_setup. The TX pool
     * is used internally by xsm_eth_put when it segments outgoing
     * messages into Ethernet frames. */
    xsm_status_t pool_st = xsm_eth_create_pools(state);
    if (pool_st != XSM_OK) {
        pthread_mutex_destroy(&state->pool_mutex);
        pthread_mutex_destroy(&state->state_mutex);
        free(state);
        pthread_mutex_destroy(&handle->put_mutex);
        pthread_mutex_destroy(&handle->get_mutex);
        free(handle);
        return pool_st;
    }

    *handle_out = handle;
    return XSM_OK;
}

/* ====== Helpers: time, buffer pool, reassembly, RX worker =============
 *
 * Setup is split across two functions: pools/rings are built once the
 * memzone is reserved (inside xsm_eth_alloc); teardown happens in
 * xsm_eth_close. The RX worker thread is the last thing started and the
 * first thing stopped. */

static uint64_t xsm_eth_now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

/* Buffer pool: laid out at the front of state->region_va as
 *   buffer[0]: region_va + 0
 *   buffer[1]: region_va + XSM_ETH_BUFFER_SIZE
 *   ...
 *   buffer[N-1]: region_va + (N-1) * XSM_ETH_BUFFER_SIZE
 *
 * rx_buffer_pa[i] caches the per-buffer IOVA so the hot path doesn't have
 * to walk the hugepage table. rx_free_stack is a LIFO of free indices;
 * rx_free_top is the next-write index. Initial state: all indices pushed.
 * Mutex: pool_mutex. */
static xsm_status_t xsm_eth_pool_init(xsm_eth_state_t *state)
{
    /* The pool consumes XSM_ETH_BUFFER_COUNT * XSM_ETH_BUFFER_SIZE bytes
     * at the front of the application region. Verify the region is big
     * enough; if not, return an explicit error rather than silently
     * sharing buffer #0 with header state. */
    uint64_t pool_bytes = (uint64_t)XSM_ETH_BUFFER_COUNT *
                          (uint64_t)XSM_ETH_BUFFER_SIZE;
    if (state->region_size < pool_bytes) {
        return XSM_ERR_NO_MEMORY;
    }

    state->rx_buffer_count = XSM_ETH_BUFFER_COUNT;
    state->rx_free_stack   = calloc(XSM_ETH_BUFFER_COUNT,
                                    sizeof(*state->rx_free_stack));
    state->rx_buffer_pa    = calloc(XSM_ETH_BUFFER_COUNT,
                                    sizeof(*state->rx_buffer_pa));
    if (!state->rx_free_stack || !state->rx_buffer_pa) {
        free(state->rx_free_stack);
        free(state->rx_buffer_pa);
        state->rx_free_stack = NULL;
        state->rx_buffer_pa  = NULL;
        return XSM_ERR_NO_MEMORY;
    }

    /* Cache each buffer's PA. xsm_eth_virt_to_phys uses the hugepage
     * table that was just populated. */
    for (uint32_t i = 0; i < XSM_ETH_BUFFER_COUNT; ++i) {
        void *buf_va = (uint8_t *)state->region_va +
                       (uint64_t)i * XSM_ETH_BUFFER_SIZE;
        uint64_t pa = 0;
        /* Inline the table walk to avoid taking the handle path that
         * would loop through the dispatcher. */
        xsm_hugepage_table_t *t = &state->hugepage_table;
        uint64_t addr = (uint64_t)buf_va;
        uint64_t mask = (uint64_t)t->page_size - 1u;
        uint64_t base = addr & ~mask;
        uint64_t off  = addr & mask;
        for (uint32_t k = 0; k < t->page_count; ++k) {
            if (t->pages_va[k] == base) {
                pa = t->pages_pa[k] + off;
                break;
            }
        }
        if (pa == 0u) {
            free(state->rx_free_stack);
            free(state->rx_buffer_pa);
            state->rx_free_stack = NULL;
            state->rx_buffer_pa  = NULL;
            return XSM_ERR_HUGEPAGE_FAILURE;
        }
        state->rx_buffer_pa[i] = pa;
        state->rx_free_stack[i] = i;  /* push every index onto free list */
    }
    state->rx_free_top = XSM_ETH_BUFFER_COUNT;  /* fully populated */
    return XSM_OK;
}

static void xsm_eth_pool_free(xsm_eth_state_t *state)
{
    if (state->rx_free_stack) {
        free(state->rx_free_stack);
        state->rx_free_stack = NULL;
    }
    if (state->rx_buffer_pa) {
        free(state->rx_buffer_pa);
        state->rx_buffer_pa = NULL;
    }
    state->rx_buffer_count = 0;
    state->rx_free_top     = 0;
}

/* Pool acquire: pop a free index. Returns true and sets *out_idx / *out_pa
 * on success, false if pool is exhausted. */
static bool xsm_eth_pool_acquire(xsm_eth_state_t *state,
                                 uint32_t *out_idx,
                                 uint64_t *out_pa)
{
    pthread_mutex_lock(&state->pool_mutex);
    if (state->rx_free_top == 0u) {
        pthread_mutex_unlock(&state->pool_mutex);
        return false;
    }
    state->rx_free_top--;
    uint32_t idx = state->rx_free_stack[state->rx_free_top];
    pthread_mutex_unlock(&state->pool_mutex);
    *out_idx = idx;
    *out_pa  = state->rx_buffer_pa[idx];
    return true;
}

/* Pool return: push an index back onto the free list. No-op if idx is
 * out of range (defensive). */
static void xsm_eth_pool_return_idx(xsm_eth_state_t *state, uint32_t idx)
{
    if (idx >= state->rx_buffer_count) {
        return;
    }
    pthread_mutex_lock(&state->pool_mutex);
    if (state->rx_free_top < state->rx_buffer_count) {
        state->rx_free_stack[state->rx_free_top++] = idx;
    }
    pthread_mutex_unlock(&state->pool_mutex);
}

/* Recover buffer index from a physical address. Returns
 * XSM_ETH_BUFFER_COUNT (== invalid) if the pa doesn't match any buffer. */
static uint32_t xsm_eth_pool_idx_from_pa(xsm_eth_state_t *state, uint64_t pa)
{
    /* Pas are not necessarily contiguous (hugepages can be discontiguous),
     * so we have to scan. With 1024 buffers this is < 4 KB of cache-friendly
     * linear search; acceptable on the return path which is not as hot as
     * push/pop. */
    for (uint32_t i = 0; i < state->rx_buffer_count; ++i) {
        if (state->rx_buffer_pa[i] == pa) {
            return i;
        }
    }
    return state->rx_buffer_count;
}

/* Reassembly: linear search the table for an existing entry with this
 * msg_id, or fall back to the first idle slot. Returns NULL if every
 * slot is busy (the caller drops the frame and increments rx_reasm_drops). */
static xsm_eth_reasm_t *xsm_eth_reasm_find_or_insert(xsm_eth_state_t *state,
                                                    uint32_t msg_id,
                                                    uint64_t now_ns)
{
    xsm_eth_reasm_t *first_free = NULL;
    for (uint32_t i = 0; i < XSM_ETH_REASM_SLOTS; ++i) {
        xsm_eth_reasm_t *e = &state->reasm[i];
        if (e->in_use && e->msg_id == msg_id) {
            return e;
        }
        if (!e->in_use && first_free == NULL) {
            first_free = e;
        }
    }
    if (first_free) {
        memset(first_free, 0, sizeof(*first_free));
        first_free->in_use        = 1;
        first_free->msg_id        = msg_id;
        first_free->first_seen_ns = now_ns;
        return first_free;
    }
    return NULL;
}

/* Sweep TTL-expired reassembly entries. Returns each expired entry's
 * destination buffer to the pool and counts the drop. */
static void xsm_eth_reasm_expire(xsm_eth_state_t *state, uint64_t now_ns)
{
    for (uint32_t i = 0; i < XSM_ETH_REASM_SLOTS; ++i) {
        xsm_eth_reasm_t *e = &state->reasm[i];
        if (!e->in_use) continue;
        if (now_ns - e->first_seen_ns < XSM_ETH_REASM_TTL_NS) continue;
        /* Expired. Return the buffer and mark free. */
        xsm_eth_pool_return_idx(state, e->buffer_idx);
        state->rx_reasm_drops++;
        memset(e, 0, sizeof(*e));
    }
}

/* Push a completed xsm_msg_t into the in-process RX ring. If the ring is
 * full, evict the OLDEST entry (per locked design decision: drop-oldest
 * favours latency over preserving stale data). The evicted buffer is
 * returned to the local pool. Bumps rx_oldest_drops on eviction. */
static void xsm_eth_rx_ring_push(xsm_eth_state_t *state, const xsm_msg_t *msg)
{
    if (!sm_spsc_ring_push(state->rx_ring, msg)) {
        /* Drop the oldest. Pop one entry, return its buffer to the pool,
         * then retry the push. (This is safe to do from the producer
         * side: we are the only producer, so we control the head; the
         * consumer's tail may move forward but never backward, so the
         * post-pop push will always succeed.) */
        xsm_msg_t evicted;
        if (sm_spsc_ring_pop(state->rx_ring, &evicted)) {
            uint32_t idx = xsm_eth_pool_idx_from_pa(state, evicted.payload_pa);
            if (idx < state->rx_buffer_count) {
                xsm_eth_pool_return_idx(state, idx);
            }
            state->rx_oldest_drops++;
        }
        (void)sm_spsc_ring_push(state->rx_ring, msg);
    }
}

/* RX worker thread. Busy-polls rte_eth_rx_burst on (port_id, queue 0).
 * For each frame:
 *   - Validate ethertype, magic, version. Bad frames are counted and
 *     dropped.
 *   - HELLO / HELLO_ACK / KEEPALIVE / BUF_RETURN are stub-handled in
 *     Step E4 (counted only); E6 will give them real behaviour.
 *   - DATA frames feed the reassembly path. On a completed message, the
 *     entry is pushed to rx_ring and one byte is written to rx_eventfd
 *     to wake XSM_Wait.
 *
 * Reassembly TTL expiry is done at the start of every burst tick. */
static void *xsm_eth_rx_worker(void *arg)
{
    xsm_eth_state_t *state = (xsm_eth_state_t *)arg;

    /* Optional CPU pin. */
    if (state->rx_lcore_id >= 0) {
        cpu_set_t set;
        CPU_ZERO(&set);
        CPU_SET(state->rx_lcore_id, &set);
        (void)pthread_setaffinity_np(pthread_self(), sizeof(set), &set);
    }

    struct rte_mbuf *mbufs[XSM_ETH_RX_BURST_SIZE];

    while (atomic_load_explicit(&state->rx_thread_running, memory_order_acquire)) {
        uint64_t now_ns = xsm_eth_now_ns();
        xsm_eth_reasm_expire(state, now_ns);

        /* Hello / keepalive subprotocol tick. Every
         * XSM_ETH_HELLO_INTERVAL_NS, emit one HELLO (if peer not yet
         * seen) or KEEPALIVE (if peer is established). The send shares
         * the data path's TX pool and tx_burst, with put_mutex held
         * inside xsm_eth_send_ctrl_frame to serialise against
         * concurrent xsm_eth_put callers. */
        if (now_ns - state->last_hello_sent_ns >= XSM_ETH_HELLO_INTERVAL_NS) {
            uint16_t kind = state->peer_seen ?
                XSM_ETH_KIND_KEEPALIVE : XSM_ETH_KIND_HELLO;
            (void)xsm_eth_send_ctrl_frame(state, kind);
            state->last_hello_sent_ns = now_ns;
        }

        /* Peer liveness timeout. If we have not heard ANY frame from the
         * peer within XSM_ETH_PEER_TIMEOUT_NS, declare the link dead;
         * subsequent XSM_IsPeerReady will report PEER_NOT_READY until a
         * fresh HELLO arrives. */
        if (state->peer_seen &&
            now_ns - state->last_peer_seen_ns > XSM_ETH_PEER_TIMEOUT_NS) {
            __atomic_store_n(&state->peer_seen, 0, __ATOMIC_RELEASE);
        }

        uint16_t nb = rte_eth_rx_burst(state->port_id, 0,
                                       mbufs, XSM_ETH_RX_BURST_SIZE);
        if (nb == 0) {
            /* Idle. Tiny yield to reduce wasted SMT pressure but keep
             * latency tight; no syscall. */
            continue;
        }
        state->rx_total_frames += nb;

        /* Periodic RX diagnostic (once per second). Useful during
         * split-mode bring-up to confirm whether frames are arriving
         * at all from the peer NIC and how many pass the source-MAC
         * check. Goes via fprintf to avoid pulling SM_Logs into libxsm. */
        if (now_ns - state->last_rx_log_ns >= 1000000000ull) {
            fprintf(stderr,
                    "[xsm_eth RX] total=%lu peer=%lu bad=%lu peer_seen=%u\n",
                    (unsigned long)state->rx_total_frames,
                    (unsigned long)state->rx_peer_frames,
                    (unsigned long)state->rx_bad_frames,
                    (unsigned)state->peer_seen);
            state->last_rx_log_ns = now_ns;
        }

        for (uint16_t i = 0; i < nb; ++i) {
            struct rte_mbuf *mb = mbufs[i];
            const uint8_t *base = rte_pktmbuf_mtod(mb, const uint8_t *);
            uint32_t len = rte_pktmbuf_pkt_len(mb);

            /* Need at least Ethernet hdr + xSM L2 hdr to even parse. */
            if (len < sizeof(struct rte_ether_hdr) + sizeof(xsm_eth_l2_hdr_t)) {
                state->rx_bad_frames++;
                rte_pktmbuf_free(mb);
                continue;
            }
            const struct rte_ether_hdr *eh = (const struct rte_ether_hdr *)base;
            if (rte_be_to_cpu_16(eh->ether_type) != XSM_ETH_ETHERTYPE) {
                /* Not for us. Frame may have arrived because the NIC
                 * isn't filtering on ethertype; just count and drop. */
                state->rx_bad_frames++;
                rte_pktmbuf_free(mb);
                continue;
            }
            const xsm_eth_l2_hdr_t *l2h =
                (const xsm_eth_l2_hdr_t *)(base + sizeof(struct rte_ether_hdr));
            if (rte_be_to_cpu_32(l2h->magic) != XSM_ETH_MAGIC ||
                rte_be_to_cpu_16(l2h->version) != XSM_ETH_VERSION) {
                state->rx_bad_frames++;
                rte_pktmbuf_free(mb);
                continue;
            }

            /* Frame is well-formed xSM. If the source MAC matches our
             * configured peer (or matches a previously-learned peer),
             * refresh the liveness timestamp. This drives both
             * XSM_IsPeerReady and the timeout path above. */
            if (memcmp(eh->src_addr.addr_bytes, state->peer_mac, 6) == 0) {
                state->last_peer_seen_ns = now_ns;
                state->rx_peer_frames++;
            }

            uint16_t kind = rte_be_to_cpu_16(l2h->frame_kind);
            if (kind == XSM_ETH_KIND_DATA) {
                uint32_t msg_id     = rte_be_to_cpu_32(l2h->msg_id);
                uint16_t seg_id     = rte_be_to_cpu_16(l2h->seg_id);
                uint16_t seg_total  = rte_be_to_cpu_16(l2h->seg_total);
                uint32_t payload_len = rte_be_to_cpu_32(l2h->payload_len);

                /* Reasonableness checks. */
                if (seg_total == 0 || seg_id >= seg_total ||
                    seg_total > 256) {
                    state->rx_bad_frames++;
                    rte_pktmbuf_free(mb);
                    continue;
                }

                xsm_eth_reasm_t *e = xsm_eth_reasm_find_or_insert(state,
                                                                 msg_id,
                                                                 now_ns);
                if (!e) {
                    state->rx_reasm_drops++;
                    rte_pktmbuf_free(mb);
                    continue;
                }

                /* First segment establishes total length / type / flags
                 * and acquires the destination buffer. */
                if (seg_id == 0) {
                    if (len < sizeof(struct rte_ether_hdr) +
                              sizeof(xsm_eth_l2_hdr_t) +
                              sizeof(xsm_eth_msg_hdr_t) + payload_len) {
                        state->rx_bad_frames++;
                        rte_pktmbuf_free(mb);
                        continue;
                    }
                    const xsm_eth_msg_hdr_t *mh =
                        (const xsm_eth_msg_hdr_t *)(base +
                            sizeof(struct rte_ether_hdr) +
                            sizeof(xsm_eth_l2_hdr_t));
                    e->type_id   = rte_be_to_cpu_16(mh->type_id);
                    e->flags     = rte_be_to_cpu_16(mh->flags);
                    e->total_len = rte_be_to_cpu_32(mh->total_len);
                    e->seq       = rte_be_to_cpu_64(mh->seq);
                    e->seg_total = seg_total;

                    /* Acquire a destination buffer if not already. */
                    if (e->seg_received == 0) {
                        uint64_t pa = 0;
                        if (!xsm_eth_pool_acquire(state, &e->buffer_idx, &pa)) {
                            /* Pool empty. Drop the whole message. */
                            state->rx_reasm_drops++;
                            memset(e, 0, sizeof(*e));
                            rte_pktmbuf_free(mb);
                            continue;
                        }
                    }
                }

                /* Locate destination buffer VA. */
                void *dst_va = (uint8_t *)state->region_va +
                               (uint64_t)e->buffer_idx * XSM_ETH_BUFFER_SIZE;

                /* Payload starts after eth + l2 + (if seg 0) msg headers. */
                size_t fixed_off = sizeof(struct rte_ether_hdr) +
                                   sizeof(xsm_eth_l2_hdr_t) +
                                   (seg_id == 0 ? sizeof(xsm_eth_msg_hdr_t) : 0u);
                if (len < fixed_off + payload_len) {
                    state->rx_bad_frames++;
                    rte_pktmbuf_free(mb);
                    continue;
                }
                const uint8_t *seg_payload = base + fixed_off;

                /* Compute offset into the destination buffer.
                 * seg 0 starts at 0; seg N starts at the cumulative length
                 * of the FIRST segment's payload + (N-1)*subsequent payload
                 * sizes. But we don't know the per-segment lengths up
                 * front; we know each segment carries payload_len, and
                 * the first segment carries (mtu - first_overhead) while
                 * subsequent carry (mtu - rest_overhead). Use that. */
                uint64_t dst_off;
                if (seg_id == 0) {
                    dst_off = 0;
                } else {
                    uint32_t first_pl = xsm_eth_payload_first(state->mtu);
                    uint32_t rest_pl  = xsm_eth_payload_rest(state->mtu);
                    dst_off = (uint64_t)first_pl +
                              (uint64_t)(seg_id - 1) * (uint64_t)rest_pl;
                }
                if (dst_off + payload_len > XSM_ETH_BUFFER_SIZE) {
                    state->rx_bad_frames++;
                    rte_pktmbuf_free(mb);
                    continue;
                }

                /* Duplicate-segment check via bitmap. */
                uint32_t w = (uint32_t)seg_id >> 6;
                uint64_t b = 1ull << ((uint32_t)seg_id & 63u);
                if (e->bitmap[w] & b) {
                    /* Already have this segment; drop. */
                    rte_pktmbuf_free(mb);
                    continue;
                }
                e->bitmap[w]    |= b;
                e->seg_received++;
                e->bytes_written += payload_len;
                memcpy((uint8_t *)dst_va + dst_off, seg_payload, payload_len);

                /* Done? */
                if (e->seg_received >= e->seg_total) {
                    /* Sequence-number bookkeeping. */
                    if (state->rx_last_seq != UINT64_MAX) {
                        if (e->seq == state->rx_last_seq) {
                            state->rx_seq_dups++;
                            xsm_eth_pool_return_idx(state, e->buffer_idx);
                            memset(e, 0, sizeof(*e));
                            rte_pktmbuf_free(mb);
                            continue;
                        }
                        if (e->seq > state->rx_last_seq + 1) {
                            state->rx_seq_gaps++;
                        }
                    }
                    state->rx_last_seq = e->seq;

                    /* Push to ring, post eventfd. */
                    xsm_msg_t out_msg = {
                        .payload_pa   = state->rx_buffer_pa[e->buffer_idx],
                        .payload_size = e->bytes_written,
                        .type_id      = e->type_id,
                        .flags        = e->flags,
                    };
                    xsm_eth_rx_ring_push(state, &out_msg);

                    uint64_t one = 1;
                    (void)!write(state->rx_eventfd, &one, sizeof(one));

                    /* Free the reassembly slot. The destination buffer is
                     * now owned by the consumer; it returns it via
                     * XSM_ReturnBuffer when done. */
                    memset(e, 0, sizeof(*e));
                }
            } else if (kind == XSM_ETH_KIND_HELLO) {
                /* Peer announced itself. If we did not have a learned
                 * peer MAC yet, adopt the source MAC; on a dedicated
                 * point-to-point link the configured peer_mac and the
                 * arriving src MAC are the same anyway. Mark peer_seen
                 * and reply with HELLO_ACK so the symmetric handshake
                 * completes whichever side spoke first. */
                if (!state->peer_seen) {
                    memcpy(state->peer_mac, eh->src_addr.addr_bytes, 6);
                }
                __atomic_store_n(&state->peer_seen, 1, __ATOMIC_RELEASE);
                state->last_peer_seen_ns = now_ns;
                (void)xsm_eth_send_ctrl_frame(state, XSM_ETH_KIND_HELLO_ACK);
            } else if (kind == XSM_ETH_KIND_HELLO_ACK) {
                /* Our peer acknowledged our HELLO; we are connected. */
                if (!state->peer_seen) {
                    memcpy(state->peer_mac, eh->src_addr.addr_bytes, 6);
                }
                __atomic_store_n(&state->peer_seen, 1, __ATOMIC_RELEASE);
                state->last_peer_seen_ns = now_ns;
            } else if (kind == XSM_ETH_KIND_KEEPALIVE) {
                /* Pure liveness tick. last_peer_seen_ns was already
                 * refreshed above; nothing else to do. */
            } else {
                /* BUF_RETURN and any future kinds: count and drop. */
                state->rx_bad_frames++;
            }

            rte_pktmbuf_free(mb);
        }
    }
    return NULL;
}

/* Set up the eventfd, allocate and init the in-process RX ring, then
 * spawn the RX worker. Called once from xsm_eth_alloc after pools are
 * populated and the local memzone is reserved. */
static xsm_status_t xsm_eth_setup_rx(xsm_eth_state_t *state)
{
    /* Eventfd: counted (no EFD_SEMAPHORE), close-on-exec. */
    state->rx_eventfd = eventfd(0, EFD_CLOEXEC);
    if (state->rx_eventfd < 0) {
        return XSM_ERR_INTERNAL;
    }

    /* SPSC ring: capacity XSM_ETH_RX_RING_CAPACITY, element size 16
     * (sizeof(xsm_msg_t)). Allocate cache-line-aligned backing memory. */
    size_t ring_bytes = sm_spsc_ring_size(XSM_ETH_RX_RING_CAPACITY,
                                          (uint32_t)sizeof(xsm_msg_t));
    void *ring_mem = NULL;
    if (posix_memalign(&ring_mem, 64, ring_bytes) != 0 || !ring_mem) {
        close(state->rx_eventfd);
        state->rx_eventfd = -1;
        return XSM_ERR_NO_MEMORY;
    }
    state->rx_ring_alloc = ring_mem;
    state->rx_ring = (sm_spsc_ring_t *)ring_mem;
    if (!sm_spsc_ring_init(state->rx_ring,
                           XSM_ETH_RX_RING_CAPACITY,
                           (uint32_t)sizeof(xsm_msg_t))) {
        free(ring_mem);
        state->rx_ring_alloc = NULL;
        state->rx_ring = NULL;
        close(state->rx_eventfd);
        state->rx_eventfd = -1;
        return XSM_ERR_INTERNAL;
    }

    /* Spawn the RX worker. */
    atomic_store_explicit(&state->rx_thread_running, 1, memory_order_release);
    int rc = pthread_create(&state->rx_thread, NULL,
                            xsm_eth_rx_worker, state);
    if (rc != 0) {
        atomic_store_explicit(&state->rx_thread_running, 0,
                              memory_order_release);
        free(state->rx_ring_alloc);
        state->rx_ring_alloc = NULL;
        state->rx_ring = NULL;
        close(state->rx_eventfd);
        state->rx_eventfd = -1;
        return XSM_ERR_INTERNAL;
    }
    return XSM_OK;
}

/* Stop the RX worker, drain its resources. Safe to call even if setup
 * never succeeded (each step is gated on the per-resource init flag). */
static void xsm_eth_teardown_rx(xsm_eth_state_t *state)
{
    if (atomic_load_explicit(&state->rx_thread_running,
                             memory_order_acquire)) {
        atomic_store_explicit(&state->rx_thread_running, 0,
                              memory_order_release);
        /* The worker busy-polls; this signal will be seen on its next
         * loop iteration (typically < 1us at line rate). Joining gives
         * us a clean shutdown without races against ring free. */
        pthread_join(state->rx_thread, NULL);
    }
    if (state->rx_ring_alloc) {
        free(state->rx_ring_alloc);
        state->rx_ring_alloc = NULL;
        state->rx_ring = NULL;
    }
    if (state->rx_eventfd >= 0) {
        close(state->rx_eventfd);
        state->rx_eventfd = -1;
    }
}

/* ====== Vtable op stubs ===============================================
 * Step E replaces these one by one. For now each returns a safe defined
 * value so that any caller invoking them prematurely surfaces clearly. */

static xsm_status_t xsm_eth_close(xsm_handle_t *handle)
{
    if (!handle) {
        return XSM_ERR_INVALID_HANDLE;
    }
    xsm_eth_state_t *state = (xsm_eth_state_t *)handle->backend_state;
    if (state) {
        /* Order matters: stop RX worker first so it stops touching the
         * ring/pool/memzone, then free in reverse order of allocation. */
        xsm_eth_teardown_rx(state);
        xsm_eth_pool_free(state);

        /* Free the per-handle mbuf pools and memzone — but ONLY if we
         * owned them (created them). When attach_existing is true the
         * PRIMARY created them and is responsible for tearing them down;
         * a SECONDARY calling rte_mempool_free / rte_memzone_free on
         * PRIMARY-owned objects would crash or corrupt state. */
        if (!state->attach_existing) {
            if (state->rx_pool) {
                rte_mempool_free(state->rx_pool);
            }
            if (state->tx_pool) {
                rte_mempool_free(state->tx_pool);
            }
            if (state->local_memzone) {
                rte_memzone_free(state->local_memzone);
            }
        }
        state->rx_pool       = NULL;
        state->tx_pool       = NULL;
        state->local_memzone = NULL;
        pthread_mutex_destroy(&state->pool_mutex);
        pthread_mutex_destroy(&state->state_mutex);
        free(state);
    }
    pthread_mutex_destroy(&handle->put_mutex);
    pthread_mutex_destroy(&handle->get_mutex);
    free(handle);
    return XSM_OK;
}

static xsm_status_t xsm_eth_is_peer_ready(xsm_handle_t *handle)
{
    if (!handle || !handle->backend_state) {
        return XSM_ERR_INVALID_HANDLE;
    }
    xsm_eth_state_t *state = (xsm_eth_state_t *)handle->backend_state;
    /* peer_seen is written by the RX worker; load with ACQUIRE so we
     * observe the matching last_peer_seen_ns update too. */
    uint8_t seen = __atomic_load_n(&state->peer_seen, __ATOMIC_ACQUIRE);
    return seen ? XSM_OK : XSM_ERR_PEER_NOT_READY;
}

static xsm_status_t xsm_eth_alloc(xsm_handle_t *handle, uint64_t size,
                                  void **region_out)
{
    if (!handle || !handle->backend_state) {
        return XSM_ERR_INVALID_HANDLE;
    }
    if (!region_out) {
        return XSM_ERR_INVALID_ARGUMENT;
    }
    *region_out = NULL;

    xsm_eth_state_t *state = (xsm_eth_state_t *)handle->backend_state;

    /* Double-alloc guard: XSM_Alloc must be called once per handle. */
    if (state->local_memzone != NULL) {
        return XSM_ERR_ALREADY_INITIALIZED;
    }

    /* Pick the actual size to reserve. The caller may pass 0 to mean
     * "use the size in cfg.eth.local_memzone_size", which is the
     * canonical path (mirrors how the memzone backend treats
     * master-side: inherits from slave's cfg). */
    uint64_t reserve_size = size ? size : state->local_memzone_size;
    if (reserve_size == 0u) {
        return XSM_ERR_INVALID_ARGUMENT;
    }

    const struct rte_memzone *mz = NULL;
    if (state->attach_existing) {
        /* DPDK SECONDARY path: the PRIMARY pre-created this memzone with
         * the agreed name. We just look it up; SECONDARY is forbidden
         * from calling rte_memzone_reserve_*. */
        mz = rte_memzone_lookup(state->local_memzone_name);
        if (!mz) {
            return XSM_ERR_DPDK_FAILURE;
        }
        /* Trust the PRIMARY's size for the region we walk; ignore the
         * caller-passed reserve_size mismatch. */
        if (mz->len < reserve_size) {
            /* PRIMARY reserved less than we asked for. Treat as error so
             * the caller can re-tune split.local_memzone_size. */
            return XSM_ERR_NO_MEMORY;
        }
    } else {
        /* PRIMARY path: reserve the memzone ourselves. SOCKET_ID_ANY
         * lets DPDK pick the NUMA node. */
        mz = rte_memzone_reserve_aligned(
            state->local_memzone_name,
            reserve_size,
            SOCKET_ID_ANY,
            RTE_MEMZONE_1GB | RTE_MEMZONE_SIZE_HINT_ONLY,
            RTE_CACHE_LINE_SIZE);
        if (!mz) {
            /* Fall back to 2 MB hugepages if 1 GB are unavailable. */
            mz = rte_memzone_reserve_aligned(
                state->local_memzone_name,
                reserve_size,
                SOCKET_ID_ANY,
                RTE_MEMZONE_2MB | RTE_MEMZONE_SIZE_HINT_ONLY,
                RTE_CACHE_LINE_SIZE);
        }
        if (!mz) {
            return XSM_ERR_DPDK_FAILURE;
        }
    }

    /* Helper: free the memzone if and only if WE reserved it. When we
     * attached to a PRIMARY-created memzone, the PRIMARY owns it; a
     * SECONDARY calling rte_memzone_free would corrupt the PRIMARY's
     * bookkeeping (same rule as xsm_eth_close). */
#define XSM_ETH_MZ_FREE_IF_OWNED(p_mz) do {        \
        if ((p_mz) && !state->attach_existing) {   \
            rte_memzone_free(p_mz);                \
        }                                          \
    } while (0)

    /* Build the hugepage VA<->PA table covering this region. Required
     * before XSM_VirtToPhys / XSM_PhysToVirt can serve any caller. */
    xsm_status_t st = xsm_internal_build_hugepage_table(&state->hugepage_table,
                                                       mz->addr,
                                                       reserve_size);
    if (st != XSM_OK) {
        XSM_ETH_MZ_FREE_IF_OWNED(mz);
        return st;
    }

    state->local_memzone = mz;
    state->region_va     = mz->addr;
    state->region_size   = reserve_size;

    /* Build the buffer pool inside the front of the region. */
    st = xsm_eth_pool_init(state);
    if (st != XSM_OK) {
        XSM_ETH_MZ_FREE_IF_OWNED(mz);
        state->local_memzone = NULL;
        state->region_va     = NULL;
        state->region_size   = 0;
        return st;
    }

    /* Bring up the in-process RX ring, eventfd, and the busy-poll worker.
     * The NIC RX queue must already be set up and the port started by the
     * caller before this point (see XSM_GetRxMempool documentation in
     * xsm.h for the canonical bring-up order). */
    st = xsm_eth_setup_rx(state);
    if (st != XSM_OK) {
        xsm_eth_pool_free(state);
        XSM_ETH_MZ_FREE_IF_OWNED(mz);
        state->local_memzone = NULL;
        state->region_va     = NULL;
        state->region_size   = 0;
        return st;
    }
#undef XSM_ETH_MZ_FREE_IF_OWNED

    *region_out = mz->addr;
    return XSM_OK;
}

static xsm_status_t xsm_eth_free(xsm_handle_t *handle, void *region)
{
    if (!handle || !handle->backend_state) {
        return XSM_ERR_INVALID_HANDLE;
    }
    /* The region is the memzone's addr; we don't free it here — XSM_Close
     * will release the memzone. Validate the caller is freeing what they
     * actually got from XSM_Alloc, then clear the cached pointer. */
    xsm_eth_state_t *state = (xsm_eth_state_t *)handle->backend_state;
    if (region != state->region_va) {
        return XSM_ERR_INVALID_ARGUMENT;
    }
    state->region_va = NULL;
    return XSM_OK;
}

static uint64_t xsm_eth_virt_to_phys(xsm_handle_t *handle, const void *va)
{
    if (!handle || !handle->backend_state) {
        return 0u;
    }
    xsm_eth_state_t *state = (xsm_eth_state_t *)handle->backend_state;
    xsm_hugepage_table_t *t = &state->hugepage_table;
    if (t->page_count == 0u) {
        return 0u;
    }
    uint64_t addr = (uint64_t)va;
    uint64_t mask = (uint64_t)t->page_size - 1u;
    uint64_t base = addr & ~mask;
    uint64_t off  = addr & mask;

    for (uint32_t i = 0; i < t->page_count; ++i) {
        if (t->pages_va[i] == base) {
            return t->pages_pa[i] + off;
        }
    }
    return 0u;
}

static void *xsm_eth_phys_to_virt(xsm_handle_t *handle, uint64_t pa)
{
    if (!handle || !handle->backend_state) {
        return NULL;
    }
    xsm_eth_state_t *state = (xsm_eth_state_t *)handle->backend_state;
    xsm_hugepage_table_t *t = &state->hugepage_table;
    if (t->page_count == 0u) {
        return NULL;
    }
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

/* Build one egress frame for segment `seg_id` of a message identified by
 * `msg_id`. The mbuf is allocated from state->tx_pool, fully populated
 * (Ethernet header, xSM L2 header, optional xSM msg header, payload),
 * and returned. NULL on failure (pool exhausted or layout overflow). */
static struct rte_mbuf *xsm_eth_build_seg(xsm_eth_state_t *state,
                                          uint32_t msg_id,
                                          uint16_t seg_id,
                                          uint16_t seg_total,
                                          uint16_t msg_type_id,
                                          uint16_t msg_flags,
                                          uint32_t msg_total_len,
                                          uint64_t msg_seq,
                                          const uint8_t *seg_payload,
                                          uint32_t seg_payload_len)
{
    struct rte_mbuf *mb = rte_pktmbuf_alloc(state->tx_pool);
    if (!mb) {
        return NULL;
    }

    /* Total bytes to append: eth hdr + l2 hdr + (seg 0 only: msg hdr) +
     * payload. The mbuf data_room_size was sized to mtu + headroom, so
     * mtu bytes always fit. */
    size_t fixed = sizeof(struct rte_ether_hdr) +
                   sizeof(xsm_eth_l2_hdr_t) +
                   (seg_id == 0 ? sizeof(xsm_eth_msg_hdr_t) : 0u);
    size_t total_bytes = fixed + seg_payload_len;

    char *p = rte_pktmbuf_append(mb, (uint16_t)total_bytes);
    if (!p) {
        rte_pktmbuf_free(mb);
        return NULL;
    }

    /* Ethernet header. */
    struct rte_ether_hdr *eh = (struct rte_ether_hdr *)p;
    memcpy(eh->dst_addr.addr_bytes, state->peer_mac, 6);
    memcpy(eh->src_addr.addr_bytes, state->local_mac, 6);
    eh->ether_type = rte_cpu_to_be_16(XSM_ETH_ETHERTYPE);

    /* xSM L2 header. */
    xsm_eth_l2_hdr_t *l2h = (xsm_eth_l2_hdr_t *)(p + sizeof(*eh));
    l2h->magic       = rte_cpu_to_be_32(XSM_ETH_MAGIC);
    l2h->version     = rte_cpu_to_be_16(XSM_ETH_VERSION);
    l2h->frame_kind  = rte_cpu_to_be_16(XSM_ETH_KIND_DATA);
    l2h->msg_id      = rte_cpu_to_be_32(msg_id);
    l2h->seg_id      = rte_cpu_to_be_16(seg_id);
    l2h->seg_total   = rte_cpu_to_be_16(seg_total);
    l2h->payload_len = rte_cpu_to_be_32(seg_payload_len);
    l2h->reserved    = 0;

    /* xSM msg header (only on segment 0). */
    uint8_t *after_l2 = (uint8_t *)p + sizeof(*eh) + sizeof(*l2h);
    if (seg_id == 0) {
        xsm_eth_msg_hdr_t *mh = (xsm_eth_msg_hdr_t *)after_l2;
        mh->type_id   = rte_cpu_to_be_16(msg_type_id);
        mh->flags     = rte_cpu_to_be_16(msg_flags);
        mh->total_len = rte_cpu_to_be_32(msg_total_len);
        mh->seq       = rte_cpu_to_be_64(msg_seq);
        after_l2 += sizeof(*mh);
    }

    /* Payload. */
    if (seg_payload_len > 0) {
        memcpy(after_l2, seg_payload, seg_payload_len);
    }
    return mb;
}

/* Forward declaration so we can find the owning handle from inside
 * xsm_eth_send_ctrl_frame. The RX worker holds a pointer to state, not
 * to the handle, but it needs handle->put_mutex to serialise tx_burst
 * with concurrent XSM_Put callers. Solved by storing a back-pointer to
 * the handle in the state at construction time. */

/* Send a single control-plane frame (HELLO / HELLO_ACK / KEEPALIVE) with
 * empty payload. Takes put_mutex via state->owner_handle to serialise
 * with concurrent xsm_eth_put callers on the same NIC queue.
 * Returns 0 on success, -1 on failure. */
static int xsm_eth_send_ctrl_frame(xsm_eth_state_t *state, uint16_t frame_kind)
{
    if (!state || !state->tx_pool || !state->owner_handle) {
        return -1;
    }
    struct rte_mbuf *mb = rte_pktmbuf_alloc(state->tx_pool);
    if (!mb) {
        return -1;
    }
    size_t total = sizeof(struct rte_ether_hdr) + sizeof(xsm_eth_l2_hdr_t);
    char *p = rte_pktmbuf_append(mb, (uint16_t)total);
    if (!p) {
        rte_pktmbuf_free(mb);
        return -1;
    }
    struct rte_ether_hdr *eh = (struct rte_ether_hdr *)p;
    memcpy(eh->dst_addr.addr_bytes, state->peer_mac, 6);
    memcpy(eh->src_addr.addr_bytes, state->local_mac, 6);
    eh->ether_type = rte_cpu_to_be_16(XSM_ETH_ETHERTYPE);

    xsm_eth_l2_hdr_t *l2h = (xsm_eth_l2_hdr_t *)((uint8_t *)p +
                                                  sizeof(*eh));
    l2h->magic       = rte_cpu_to_be_32(XSM_ETH_MAGIC);
    l2h->version     = rte_cpu_to_be_16(XSM_ETH_VERSION);
    l2h->frame_kind  = rte_cpu_to_be_16(frame_kind);
    l2h->msg_id      = 0;
    l2h->seg_id      = 0;
    l2h->seg_total   = 0;
    l2h->payload_len = 0;
    l2h->reserved    = 0;

    /* Serialise tx_burst with any concurrent caller of xsm_eth_put on
     * the same NIC queue. The owner handle's put_mutex is the right
     * mutex (xsm_eth_put already holds it during its own tx_burst). */
    pthread_mutex_lock(&state->owner_handle->put_mutex);
    uint16_t sent = rte_eth_tx_burst(state->port_id, 0, &mb, 1);
    pthread_mutex_unlock(&state->owner_handle->put_mutex);
    if (sent != 1) {
        rte_pktmbuf_free(mb);
        return -1;
    }
    return 0;
}

static xsm_status_t xsm_eth_put(xsm_handle_t *handle, const xsm_msg_t *msg)
{
    if (!handle || !handle->backend_state) {
        return XSM_ERR_INVALID_HANDLE;
    }
    if (!msg || msg->payload_size == 0u) {
        return XSM_ERR_INVALID_ARGUMENT;
    }

    xsm_eth_state_t *state = (xsm_eth_state_t *)handle->backend_state;
    if (!state->tx_pool || state->region_va == NULL) {
        return XSM_ERR_NOT_INITIALIZED;
    }

    /* Resolve payload VA via the hugepage table. The caller passed us a
     * PA (xsm_msg_t.payload_pa) that must point inside our local region. */
    void *src_va = xsm_eth_phys_to_virt(handle, msg->payload_pa);
    if (!src_va) {
        return XSM_ERR_INVALID_ARGUMENT;
    }

    /* Segmentation math. */
    uint32_t first_pl = xsm_eth_payload_first(state->mtu);
    uint32_t rest_pl  = xsm_eth_payload_rest(state->mtu);
    uint32_t total    = msg->payload_size;
    uint16_t seg_total = 1u;
    if (total > first_pl) {
        uint32_t remaining = total - first_pl;
        seg_total = (uint16_t)(1u + (remaining + rest_pl - 1u) / rest_pl);
    }
    /* Wire format caps seg_total at 256 (see reasm bitmap). */
    if (seg_total > 256u) {
        return XSM_ERR_BUFFER_OVERFLOW;
    }

    /* Serialize concurrent producers in this process. The seq counter
     * advances exactly once per message, atomically with the burst send,
     * so the wire ordering matches the seq order. */
    pthread_mutex_lock(&handle->put_mutex);

    /* Explicit TX completion reaping. The i40e/ICE PMDs only reclaim
     * completed TX descriptors (and free their mbufs back to tx_pool)
     * inside rte_eth_tx_burst, in batches of tx_rs_thresh (32). XFAPI's
     * call pattern — one tx_burst per message of variable size, usually
     * well below 32 segments — does not naturally drive that reclaim
     * cadence, so completed-but-unreclaimed descriptors creep up in the
     * ring (and freed mbufs creep down in the pool) until one of them
     * overflows. rte_eth_tx_done_cleanup is the documented DPDK API for
     * exactly this case: it walks the ring, frees completed mbufs, and
     * marks descriptors available, decoupled from tx_burst's reclaim
     * cadence. Cheap to call (early-exit if nothing to reap), idempotent,
     * and safe under put_mutex (it operates on the same (port,queue) pair
     * as tx_burst, so the existing serialisation already covers it). */
    (void)rte_eth_tx_done_cleanup(state->port_id, 0, 0);

    uint64_t this_seq = state->tx_seq + 1u;
    uint32_t msg_id   = (uint32_t)(this_seq & 0xFFFFFFFFu);

    /* Allocate every segment up front; if any allocation fails, free
     * what we already have and return QUEUE_FULL so the caller can drop
     * cleanly. */
    struct rte_mbuf *segs[256];
    uint32_t offset = 0;
    bool alloc_ok = true;
    for (uint16_t s = 0; s < seg_total; ++s) {
        uint32_t seg_bytes = (s == 0) ?
            ((total < first_pl) ? total : first_pl) :
            ((total - offset < rest_pl) ? (total - offset) : rest_pl);

        struct rte_mbuf *mb = xsm_eth_build_seg(state,
                                                msg_id, s, seg_total,
                                                msg->type_id, msg->flags,
                                                total, this_seq,
                                                (const uint8_t *)src_va + offset,
                                                seg_bytes);
        if (!mb) {
            alloc_ok = false;
            /* Free what we already built. */
            for (uint16_t k = 0; k < s; ++k) {
                rte_pktmbuf_free(segs[k]);
            }
            break;
        }
        segs[s] = mb;
        offset += seg_bytes;
    }

    if (!alloc_ok) {
        /* Mode A: TX mbuf pool exhausted. Bump the split counter as well
         * as the legacy total, and emit a rate-limited stderr line so
         * the operator can see which failure mode dominates without
         * having to inspect XSM_GetStats. */
        handle->stats.tx_full_drops++;
        handle->stats.tx_alloc_fail_drops++;
        uint64_t n = handle->stats.tx_alloc_fail_drops;
        if (n <= 16u || (n & 1023u) == 0u) {
            fprintf(stderr,
                    "[xsm_eth TX] drop kind=alloc_fail (tx_pool empty) "
                    "total=%lu pool_avail=%u\n",
                    (unsigned long)n,
                    (unsigned)rte_mempool_avail_count(state->tx_pool));
        }
        pthread_mutex_unlock(&handle->put_mutex);
        return XSM_ERR_QUEUE_FULL;
    }

    /* Burst-send. rte_eth_tx_burst is thread-safe ONLY when each thread
     * uses a distinct (port, queue) pair. We are single-queue per port,
     * so the put_mutex above also serialises tx_burst.
     *
     * Retry the still-unsent tail a bounded number of times before
     * giving up (see XSM_ETH_TX_* above). Only segs[sent..] is re-offered
     * on each attempt, so frames already accepted by the driver are
     * never re-transmitted. */
    uint16_t sent = 0;
    for (uint16_t attempt = 0; ; ++attempt) {
        sent += rte_eth_tx_burst(state->port_id, 0,
                                 &segs[sent],
                                 (uint16_t)(seg_total - sent));
        if (sent >= seg_total) break;
        if (attempt >= XSM_ETH_TX_BURST_RETRIES) break;
        rte_delay_us_block(XSM_ETH_TX_RETRY_PAUSE_US);
    }
    if (sent != seg_total) {
        /* Mode B: NIC TX descriptor ring genuinely full — driver refused
         * the unsent tail even after retries. Free those mbufs (the
         * already-sent head is on the wire; receiver TTLs out the
         * partial reassembly). Bump the split counter and the legacy
         * total, and emit a rate-limited stderr line. */
        for (uint16_t k = sent; k < seg_total; ++k) {
            rte_pktmbuf_free(segs[k]);
        }
        handle->stats.tx_full_drops++;
        handle->stats.tx_burst_short_drops++;
        uint64_t n = handle->stats.tx_burst_short_drops;
        if (n <= 16u || (n & 1023u) == 0u) {
            fprintf(stderr,
                    "[xsm_eth TX] drop kind=burst_short (NIC ring full) "
                    "total=%lu sent=%u/%u pool_avail=%u\n",
                    (unsigned long)n,
                    (unsigned)sent, (unsigned)seg_total,
                    (unsigned)rte_mempool_avail_count(state->tx_pool));
        }
        pthread_mutex_unlock(&handle->put_mutex);
        return XSM_ERR_QUEUE_FULL;
    }

    state->tx_seq = this_seq;
    handle->stats.tx_msgs++;
    pthread_mutex_unlock(&handle->put_mutex);
    return XSM_OK;
}

static xsm_status_t xsm_eth_get(xsm_handle_t *handle, xsm_msg_t *msg)
{
    if (!handle || !handle->backend_state) {
        return XSM_ERR_INVALID_HANDLE;
    }
    if (!msg) {
        return XSM_ERR_INVALID_ARGUMENT;
    }
    xsm_eth_state_t *state = (xsm_eth_state_t *)handle->backend_state;
    if (!state->rx_ring) {
        return XSM_ERR_NOT_INITIALIZED;
    }

    /* Multi-threaded consumers serialize on get_mutex (same guard as the
     * memzone backend). */
    pthread_mutex_lock(&handle->get_mutex);
    bool ok = sm_spsc_ring_pop(state->rx_ring, msg);
    if (ok) {
        handle->stats.rx_msgs++;
    }
    pthread_mutex_unlock(&handle->get_mutex);
    return ok ? XSM_OK : XSM_ERR_QUEUE_EMPTY;
}

static uint32_t xsm_eth_pending(xsm_handle_t *handle)
{
    if (!handle || !handle->backend_state) {
        return 0u;
    }
    xsm_eth_state_t *state = (xsm_eth_state_t *)handle->backend_state;
    if (!state->rx_ring) {
        return 0u;
    }
    return sm_spsc_ring_count(state->rx_ring);
}

static xsm_status_t xsm_eth_wait(xsm_handle_t *handle, uint32_t timeout_ms)
{
    if (!handle || !handle->backend_state) {
        return XSM_ERR_INVALID_HANDLE;
    }
    xsm_eth_state_t *state = (xsm_eth_state_t *)handle->backend_state;
    if (state->rx_eventfd < 0) {
        return XSM_ERR_NOT_INITIALIZED;
    }
    handle->stats.wait_count++;

    /* Fast path: if something is already pending, return immediately
     * without touching the eventfd. */
    if (state->rx_ring && !sm_spsc_ring_is_empty(state->rx_ring)) {
        return XSM_OK;
    }

    /* Block on the eventfd via poll. Drain the eventfd counter on wake;
     * the actual messages are popped via XSM_Get. */
    struct pollfd pfd = { .fd = state->rx_eventfd, .events = POLLIN };
    int t = (timeout_ms == UINT32_MAX) ? -1 : (int)timeout_ms;
    int prc = poll(&pfd, 1, t);
    if (prc < 0) {
        return XSM_ERR_INTERNAL;
    }
    if (prc == 0) {
        return XSM_ERR_PEER_NOT_READY;  /* timeout */
    }
    /* Drain the counter so subsequent waits block properly. */
    uint64_t drain;
    (void)!read(state->rx_eventfd, &drain, sizeof(drain));
    return XSM_OK;
}

static xsm_status_t xsm_eth_notify(xsm_handle_t *handle)
{
    /* For DPDK-Eth, peer notification is implicit in the wire send
     * (rte_eth_tx_burst delivers the frame; the peer's RX worker wakes
     * its eventfd). Callers may still call XSM_Notify after XSM_Put to
     * keep the memzone-backend pattern; here it is a counted no-op. */
    if (!handle) {
        return XSM_ERR_INVALID_HANDLE;
    }
    handle->stats.notify_count++;
    return XSM_OK;
}

static xsm_status_t xsm_eth_return_buffer(xsm_handle_t *handle,
                                          uint64_t buffer_pa)
{
    if (!handle || !handle->backend_state) {
        return XSM_ERR_INVALID_HANDLE;
    }
    xsm_eth_state_t *state = (xsm_eth_state_t *)handle->backend_state;
    if (state->rx_buffer_count == 0u) {
        return XSM_ERR_NOT_INITIALIZED;
    }
    uint32_t idx = xsm_eth_pool_idx_from_pa(state, buffer_pa);
    if (idx >= state->rx_buffer_count) {
        return XSM_ERR_INVALID_ARGUMENT;
    }
    xsm_eth_pool_return_idx(state, idx);
    handle->stats.buffers_returned++;
    return XSM_OK;
}

static xsm_status_t xsm_eth_acquire_buffer(xsm_handle_t *handle,
                                           uint64_t *buffer_pa)
{
    if (!handle || !handle->backend_state) {
        return XSM_ERR_INVALID_HANDLE;
    }
    if (!buffer_pa) {
        return XSM_ERR_INVALID_ARGUMENT;
    }
    xsm_eth_state_t *state = (xsm_eth_state_t *)handle->backend_state;
    if (state->rx_buffer_count == 0u) {
        *buffer_pa = 0u;
        return XSM_ERR_NOT_INITIALIZED;
    }
    uint32_t idx = 0;
    uint64_t pa  = 0;
    if (!xsm_eth_pool_acquire(state, &idx, &pa)) {
        *buffer_pa = 0u;
        return XSM_ERR_QUEUE_EMPTY;
    }
    *buffer_pa = pa;
    handle->stats.buffers_acquired++;
    return XSM_OK;
}

static uint32_t xsm_eth_available_buffers(xsm_handle_t *handle)
{
    if (!handle || !handle->backend_state) {
        return 0u;
    }
    xsm_eth_state_t *state = (xsm_eth_state_t *)handle->backend_state;
    pthread_mutex_lock(&state->pool_mutex);
    uint32_t avail = state->rx_free_top;
    pthread_mutex_unlock(&state->pool_mutex);
    return avail;
}

/* ====== Non-vtable backend helpers ====================================
 * These are not part of the xsm_ops vtable but are still part of the
 * backend's contract; declared in xsm_internal.h for cross-file callers
 * inside libxsm itself. */

struct rte_mempool *xsm_eth_get_rx_pool(xsm_handle_t *handle)
{
    if (!handle || !handle->backend_state) {
        return NULL;
    }
    xsm_eth_state_t *state = (xsm_eth_state_t *)handle->backend_state;
    return state->rx_pool;
}
