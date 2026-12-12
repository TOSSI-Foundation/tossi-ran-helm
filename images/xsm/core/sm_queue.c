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
 * @file sm_queue.c
 * @brief Implementation of the lock-free shared-memory queue primitives
 *        declared in sm_queue.h. Extracted from the original
 *        wls_mod/syslib.c.
 *
 * Ordering rule: producer writes the slot data, executes a full fence
 * (DSB / mfence), then advances the volatile `put` index. Consumer reads
 * `put`, executes a full fence, then reads the slot. Cross-process visibility
 * is provided by the fact that both processes mmap the same memzone.
 */

#ifdef __KERNEL__
#include <linux/slab.h>
#include <linux/kernel.h>
#else
#include <stdio.h>
#include <string.h>
#endif

#include "wls_mod/core/sm_queue.h"

#ifdef __KERNEL__
#ifdef _DEBUG_
#define PRINT_DEBUG(format, args...) \
    do { printk(KERN_INFO "wls debug: " format, ## args); } while (0)
#else
#define PRINT_DEBUG(x, args...)  do { } while (0)
#endif
#else
#ifdef _DEBUG_
#define PRINT_DEBUG(x, args...)  printf("sm_queue debug: " x, ## args)
#else
#define PRINT_DEBUG(x, args...)  do { } while (0)
#endif
#endif

/* ---- FASTQUEUE --------------------------------------------------------- */

void SFL_DefQueue(PFASTQUEUE pq, void *pStorage, int StorageSize)
{
    memset((void *)pq, 0x00, sizeof(FASTQUEUE));
    /* Storage is laid out as U64[]. Convert byte size to slot count. */
    pq->size     = StorageSize >> 3;
    pq->pStorage = (U64)pStorage;

    PRINT_DEBUG("put %d get %d size %d pq->pStorage %lx\n",
                pq->put, pq->get, pq->size, pq->pStorage);
}

int SFL_WlsEnqueue(PFASTQUEUE pq,
                   U64 pData,
                   wls_us_addr_conv change_addr,
                   void *hWls)
{
    U32 put     = pq->put;
    U32 new_put = put + 1;

    PRINT_DEBUG("off %lx put %d get %d size %d storage %lx\n",
                (unsigned long)pq - (unsigned long)hWls,
                pq->put, pq->get, pq->size, pq->pStorage);

    if (new_put >= pq->size) {
        new_put = 0;
    }

    if (new_put != pq->get) {
        /* Queue is not full. Resolve storage VA, write the slot, fence,
         * and publish the new put index. */
        U64 *pLocalStorage = (U64 *)pq->pStorage;
        if (change_addr) {
            pLocalStorage = (U64 *)change_addr(hWls, (U64)pq->pStorage);
        }

        PRINT_DEBUG("pLocalStorage %lx\n", (U64)pLocalStorage);

        pLocalStorage[put] = pData;

        DSB();
        pq->put = new_put;
        return TRUE;
    }
    return FALSE;
}

U64 SFL_WlsDequeue(PFASTQUEUE pq,
                   wls_us_addr_conv change_addr,
                   void *hWls)
{
    U64 p;
    U32 get = pq->get;

    if ((pq->put - get) != 0) {
        U64 *pLocalStorage = (U64 *)pq->pStorage;

        DSB();
        if (change_addr) {
            pLocalStorage = (U64 *)change_addr(hWls, (U64)pLocalStorage);
        }

        p = pLocalStorage[get++];
        if (get >= pq->size) {
            get = 0;
        }

        pq->get = get;
        return p;
    }
    return 0;
}

/* ---- Helpers ----------------------------------------------------------- */

static U32 sfl_SafeQueueLevel(U32 put, U32 get, U32 size)
{
    if (put >= get) {
        return put - get;
    }
    return size + put - get;
}

U32 SFL_GetNumItemsInTheQueue(FASTQUEUE *fpq)
{
    return sfl_SafeQueueLevel(fpq->put, fpq->get, fpq->size);
}

U32 WLS_GetNumItemsInTheQueue(PWLS_MSG_QUEUE fpq)
{
    return sfl_SafeQueueLevel(fpq->put, fpq->get, fpq->size);
}

/* ---- WLS_MSG_QUEUE ----------------------------------------------------- */

void WLS_MsgDefineQueue(PWLS_MSG_QUEUE pq,
                        PWLS_MSG_HANDLE pStorage,
                        U32 size,
                        U32 sema)
{
    memset(pq, 0x00, sizeof(WLS_MSG_QUEUE));
    pq->pStorage = (U64)pStorage;
    pq->get      = 0;
    pq->put      = 0;
    pq->size     = size;
    pq->sema     = sema;
}

U32 WLS_MsgEnqueue(PWLS_MSG_QUEUE pq,
                   U64 pIaPaMsg,
                   U32 MsgSize,
                   U16 TypeID,
                   U16 flags,
                   wls_us_addr_conv change_addr,
                   void *hWls)
{
    U32 rc      = 0;
    U32 put     = pq->put;
    U32 put_new = put + 1;

    if (put_new >= pq->size) {
        put_new = 0;
    }

    if (put_new != pq->get) {
        PWLS_MSG_HANDLE pLocalStorage = (PWLS_MSG_HANDLE)pq->pStorage;
        PWLS_MSG_HANDLE pItem;

        PRINT_DEBUG("Kernel VA pq->pStorage %lx put [%d] %d %d\n",
                    pq->pStorage, put_new, pq->get, pq->size);

        if (change_addr) {
            pLocalStorage = (PWLS_MSG_HANDLE)change_addr(hWls, (U64)pq->pStorage);
        }

        pItem            = &pLocalStorage[put];
        pItem->pIaPaMsg  = pIaPaMsg;
        pItem->MsgSize   = MsgSize;
        pItem->TypeID    = TypeID;
        pItem->flags     = flags;

        DSB();
        pq->put = put_new;
        rc = 1;
    }

    return rc;
}

int WLS_MsgDequeue(PWLS_MSG_QUEUE pq,
                   PWLS_MSG_HANDLE pDestItem,
                   wls_us_addr_conv change_addr,
                   void *hWls)
{
    int retval = FALSE;
    U32 get    = pq->get;
    PWLS_MSG_HANDLE pLocalStorage;

    if (!pDestItem) {
        return retval;
    }

    if (get >= pq->size) {
        PRINT_DEBUG("error WLS_MsgDequeue get %d size %d\n", get, pq->size);
        return retval;
    }

    pLocalStorage = (PWLS_MSG_HANDLE)pq->pStorage;

    if (pq->put != get) {
        DSB();
        if (change_addr) {
            pLocalStorage = (PWLS_MSG_HANDLE)change_addr(hWls, (U64)pq->pStorage);
        }

        *pDestItem = pLocalStorage[get];

        if (++get == pq->size) {
            get = 0;
        }

        pq->get = get;
        retval  = TRUE;
    }

    return retval;
}
