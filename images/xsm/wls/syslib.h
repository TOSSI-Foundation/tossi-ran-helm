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
 * @file syslib.h
 * @brief Legacy WLS forwarder. The portability typedefs and queue primitives
 *        that used to live here have been moved into ocudu/wls_mod/core/.
 *        Existing WLS sources keep including "syslib.h" verbatim and pick up
 *        the same declarations through this forwarder.
 */

#ifndef __SYSLIB_H__
#define __SYSLIB_H__

#include "wls_mod/core/sm_types.h"
#include "wls_mod/core/sm_queue.h"

#endif /* __SYSLIB_H__ */
