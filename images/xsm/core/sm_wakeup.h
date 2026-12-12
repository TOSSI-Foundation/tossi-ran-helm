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
 * @file sm_wakeup.h
 * @brief Cross-process wakeup primitive built on a process-shared POSIX
 *        semaphore that lives in the shared memzone.
 *
 * Compared with the legacy WLS wakeup path (sem_t + a 1024-slot wls_wait_req
 * userspace FIFO + atomic16 IRQ counter), this primitive is just the
 * semaphore. Each successful XSM_Notify is one sem_post; each XSM_Wait is
 * one sem_wait (or sem_timedwait for the bounded-blocking case).
 *
 * The semaphore object itself is embedded in the memzone control block so
 * both processes see the same sem_t. sem_init must be called with
 * `pshared = 1`.
 */

#ifndef OCUDU_WLS_MOD_CORE_SM_WAKEUP_H
#define OCUDU_WLS_MOD_CORE_SM_WAKEUP_H

#include <semaphore.h>
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Wakeup primitive. Stored in shared memory; both peers reference the same
 * instance.
 */
typedef struct sm_wakeup
{
    sem_t sem;
} sm_wakeup_t;

/**
 * Initialize the semaphore as process-shared with initial count 0. Must be
 * called exactly once by the slave (the memzone owner) before the master
 * attaches. Returns true on success.
 */
bool sm_wakeup_init(sm_wakeup_t *w);

/**
 * Destroy the semaphore. Called by whichever process is tearing down the
 * memzone (last-to-detach).
 */
void sm_wakeup_destroy(sm_wakeup_t *w);

/**
 * Wake one waiter. Non-blocking; returns true on success. If no waiter is
 * blocked, the post increments the count and the next sem_wait returns
 * immediately.
 *
 * Saturation: if the kernel-level count would exceed SEM_VALUE_MAX, the
 * call is a no-op (returns true) — having more pending notifications than
 * the consumer can drain in one wake is fine.
 */
bool sm_wakeup_notify(sm_wakeup_t *w);

/**
 * Block until a notification is delivered. Returns true on wake, false on
 * EINTR or other error.
 */
bool sm_wakeup_wait(sm_wakeup_t *w);

/**
 * Block until a notification arrives or `timeout_ms` elapses.
 *
 * @return true if woken by a notification, false on timeout or error. Errno
 *         is set on error.
 */
bool sm_wakeup_wait_timed(sm_wakeup_t *w, uint32_t timeout_ms);

#ifdef __cplusplus
}
#endif

#endif /* OCUDU_WLS_MOD_CORE_SM_WAKEUP_H */
