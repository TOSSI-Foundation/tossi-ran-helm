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
 * @file sm_wakeup.c
 * @brief Cross-process wakeup over a process-shared POSIX semaphore.
 */

#include "wls_mod/core/sm_wakeup.h"

#include <errno.h>
#include <limits.h>
#include <time.h>

bool sm_wakeup_init(sm_wakeup_t *w)
{
    if (!w) {
        return false;
    }
    /* pshared = 1: the sem_t lives in shared memory and is usable from any
     * process that maps it. Initial count 0: a wait blocks until the first
     * notify. */
    return sem_init(&w->sem, 1, 0) == 0;
}

void sm_wakeup_destroy(sm_wakeup_t *w)
{
    if (w) {
        sem_destroy(&w->sem);
    }
}

bool sm_wakeup_notify(sm_wakeup_t *w)
{
    if (!w) {
        return false;
    }

    int rc = sem_post(&w->sem);
    if (rc == 0) {
        return true;
    }

    /* Saturated counter is fine for our use case: the consumer will drain
     * everything pending in one Wait()->Get() pass, so one or two pending
     * "notify" tokens is enough. */
    if (errno == EOVERFLOW) {
        return true;
    }
    return false;
}

bool sm_wakeup_wait(sm_wakeup_t *w)
{
    if (!w) {
        return false;
    }
    /* Restart on EINTR; any other error is real. */
    for (;;) {
        int rc = sem_wait(&w->sem);
        if (rc == 0) {
            return true;
        }
        if (errno != EINTR) {
            return false;
        }
    }
}

bool sm_wakeup_wait_timed(sm_wakeup_t *w, uint32_t timeout_ms)
{
    if (!w) {
        return false;
    }

    struct timespec deadline;
    if (clock_gettime(CLOCK_REALTIME, &deadline) != 0) {
        return false;
    }
    /* Add timeout_ms to deadline. */
    uint64_t add_nsec = (uint64_t)(timeout_ms % 1000u) * 1000000ull;
    deadline.tv_sec  += (time_t)(timeout_ms / 1000u);
    deadline.tv_nsec += (long)add_nsec;
    if (deadline.tv_nsec >= 1000000000L) {
        deadline.tv_sec  += 1;
        deadline.tv_nsec -= 1000000000L;
    }

    for (;;) {
        int rc = sem_timedwait(&w->sem, &deadline);
        if (rc == 0) {
            return true;
        }
        if (errno == EINTR) {
            continue;
        }
        /* ETIMEDOUT or other error. */
        return false;
    }
}
