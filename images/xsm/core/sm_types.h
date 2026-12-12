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
 * @file sm_types.h
 * @brief Shared portability typedefs and platform glue for the SM (shared
 *        memory) library family. Both the legacy WLS API and the new XSM
 *        API consume these definitions.
 *
 * This header was extracted from the original wls_mod/syslib.h. The fixed-
 * width integer typedefs, volatile-qualified variants, memory barrier macros,
 * and small portability constants live here so neither wls/ nor xsm/ has to
 * duplicate them.
 */

#ifndef OCUDU_WLS_MOD_CORE_SM_TYPES_H
#define OCUDU_WLS_MOD_CORE_SM_TYPES_H

/* Fixed-width unsigned integer typedefs.
 *
 * The legacy wls/ttypes.h uses per-type guard macros (`_U8_`, `_U16_`, ...)
 * to coexist with other vendor headers that define the same names. We honor
 * the same scheme here so any inclusion order between sm_types.h and
 * ttypes.h is safe. */
#ifndef _U8_
typedef unsigned char  U8;      /* unsigned 8-bit  integer */
#define _U8_
#endif

#ifndef _U16_
typedef unsigned short U16;     /* unsigned 16-bit integer */
#define _U16_
#endif

#ifndef _U32_
typedef unsigned int   U32;     /* unsigned 32-bit integer */
#define _U32_
#endif

#ifndef _U64_
#ifdef __x86_64__
typedef unsigned long  U64;     /* unsigned 64-bit integer */
#else
typedef unsigned long long  U64;
#endif
#define _U64_
#endif

/* Volatile-qualified variants used for shared-memory ring indices. */
#ifndef _V8_
typedef volatile unsigned char  V8;
#define _V8_
#endif

#ifndef _V16_
typedef volatile unsigned short V16;
#define _V16_
#endif

#ifndef _V32_
typedef volatile unsigned int   V32;
#define _V32_
#endif

typedef volatile unsigned long  V4;

/* Fixed-width signed integer typedefs. */
#ifndef _S8_
typedef signed char  S8;        /* 8-bit  signed integer */
#define _S8_
#endif

#ifndef _S16_
typedef signed short S16;       /* 16-bit signed integer */
#define _S16_
#endif

#ifndef _S32_
typedef signed int   S32;       /* 32-bit signed integer */
#define _S32_
#endif

#ifndef _S64_
#ifdef __x86_64__
typedef signed long  S64;
#else
typedef signed long long  S64;
#endif
#define _S64_
#endif

#ifndef _PVOID_
#define _PVOID_
typedef void *PVOID;
#endif

/* Address-conversion callback used by the queue primitives to translate the
 * shared-memory storage pointer (kernel/owner VA) into the local user-space VA
 * before reading/writing slots. NULL means "addresses are already local". */
typedef U64 (*wls_us_addr_conv)(void *, U64);

#define K       1024
#define M       (K * K)
#define KHZ     1000
#define MHZ     (KHZ * KHZ)

#ifndef TRUE
#define TRUE (1)
#endif

#ifndef FALSE
#define FALSE (0)
#endif

#ifndef NULL
#define NULL ((PVOID)(0))
#endif

#define HANDLE  PVOID

/* Memory barriers. DSB() = full fence (mfence), DMB() = store fence (sfence).
 * Required because the queues are written by one process and read by another
 * via the shared memzone. */
#ifdef __KERNEL__
#define DSB()  smp_mb()
#define DMB()  smp_wmb()
#elif defined(__x86_64__)
#define DSB()  __asm__ __volatile__("mfence" : : : "memory")
#define DMB()  __asm__ __volatile__("sfence" : : : "memory")
#else
/* TOSSI (arm64 build): the compiler's fences, dmb ish on aarch64 (both processes share the inner domain) */
#define DSB()  __atomic_thread_fence(__ATOMIC_SEQ_CST)
#define DMB()  __atomic_thread_fence(__ATOMIC_RELEASE)
#endif

#define COUNT(some_array) (sizeof(some_array) / sizeof((some_array)[0]))

#endif /* OCUDU_WLS_MOD_CORE_SM_TYPES_H */
