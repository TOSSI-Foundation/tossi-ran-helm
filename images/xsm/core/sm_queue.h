/******************************************************************************
*
*   Copyright (c) 2021 Intel.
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
 * @file sm_queue.h
 * @brief Lock-free shared-memory queue primitives used by both the legacy WLS
 *        API and the new XSM API.
 *
 * This header was extracted from the original wls_mod/syslib.h. The function
 * names (SFL_*, WLS_Msg*) keep their legacy spelling so existing WLS callers
 * continue to compile unchanged. A future phase will introduce sm_-prefixed
 * aliases for use by xsm/.
 *
 * Two queue flavors are provided:
 *
 *   FASTQUEUE       - holds raw 64-bit values (used for free-block PA
 *                     descriptors).
 *   WLS_MSG_QUEUE   - holds WLS_MSG_HANDLE entries (used for in-flight
 *                     message handles between MAC and PHY).
 *
 * Both are bounded SPSC (single producer / single consumer) ring buffers
 * synchronized via volatile head/tail indices and an x86 fence on every
 * producer commit. The pStorage pointer lives in shared memory and is
 * translated to local VA via the optional `wls_us_addr_conv` callback
 * before each access.
 */

#ifndef OCUDU_WLS_MOD_CORE_SM_QUEUE_H
#define OCUDU_WLS_MOD_CORE_SM_QUEUE_H

#include "wls_mod/core/sm_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Per-message handle stored in WLS_MSG_QUEUE slots.
 * 4 quad-words on x86_64.
 */
typedef struct tagWLS_MSG_HANDLE
{
    U64 pIaPaMsg;   /* IOVA / physical address of the message buffer. */
    U32 pWlsPaMsg;  /* Reserved. */
    U32 MsgSize;    /* Size of the message buffer in bytes. */
    U16 TypeID;     /* Application-specific message type. */
    U16 flags;      /* Scatter-gather / class-of-service flags. */
    U32 res1;
} WLS_MSG_HANDLE, *PWLS_MSG_HANDLE;

/**
 * Generic 64-bit-element ring buffer. Storage is held externally and
 * referenced by `pStorage` (treated as a U64[] of `size` slots).
 */
typedef struct tagFASTQUEUE
{
    U64 pStorage;
    U32 BlockSize;
    U32 sema;
    V32 get;
    V32 put;
    U32 size;
    U32 res;
} FASTQUEUE, *PFASTQUEUE;

/**
 * Ring buffer of WLS_MSG_HANDLE entries.
 */
typedef struct tagWLS_MSG_QUEUE
{
    U64 pStorage;
    U32 sema;
    V32 get;
    V32 put;
    U32 size;
} WLS_MSG_QUEUE, *PWLS_MSG_QUEUE;

/* ---- FASTQUEUE API ----------------------------------------------------- */

void SFL_DefQueue(PFASTQUEUE pq, void *pStorage, int StorageSize);

int  SFL_WlsEnqueue(PFASTQUEUE pq,
                    U64 pData,
                    wls_us_addr_conv change_addr,
                    void *hWls);

U64  SFL_WlsDequeue(PFASTQUEUE pq,
                    wls_us_addr_conv change_addr,
                    void *hWls);

U32  SFL_GetNumItemsInTheQueue(FASTQUEUE *fpq);

/* ---- WLS_MSG_QUEUE API ------------------------------------------------- */

void WLS_MsgDefineQueue(PWLS_MSG_QUEUE pq,
                        PWLS_MSG_HANDLE pStorage,
                        U32 size,
                        U32 sema);

U32  WLS_MsgEnqueue(PWLS_MSG_QUEUE pq,
                    U64 pIaPaMsg,
                    U32 MsgSize,
                    U16 TypeID,
                    U16 flags,
                    wls_us_addr_conv change_addr,
                    void *hWls);

int  WLS_MsgDequeue(PWLS_MSG_QUEUE pq,
                    PWLS_MSG_HANDLE pDestItem,
                    wls_us_addr_conv change_addr,
                    void *hWls);

U32  WLS_GetNumItemsInTheQueue(PWLS_MSG_QUEUE fpq);

#ifdef __cplusplus
}
#endif

#endif /* OCUDU_WLS_MOD_CORE_SM_QUEUE_H */
