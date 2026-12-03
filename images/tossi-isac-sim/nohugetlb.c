// SPDX-FileCopyrightText: 2026 TOSSI Foundation
// SPDX-License-Identifier: Apache-2.0

/* nohugetlb.so: removes MAP_HUGETLB from every mmap() of the process (LD_PRELOAD).
 * Why: drjit 1.5 (Sionna's CPU backend) maps its memory with MAP_HUGETLB. On a host with huge pages (a DPDK/RAN
 * server: 1 GiB pages) every 4 MB block then takes a whole huge page: outside Kubernetes it eats the pages the RAN
 * needs, inside a pod the pod's huge-page limit kills it with SIGBUS ("Bus error") at the first touch.
 * Without the flag drjit gets ordinary memory; nothing else changes. */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <sys/mman.h>
#include <sys/types.h>

static void *(*real_mmap)(void *, size_t, int, int, int, off_t);

void *mmap(void *addr, size_t len, int prot, int flags, int fd, off_t off) {
    if (!real_mmap)
        real_mmap = (void *(*)(void *, size_t, int, int, int, off_t)) dlsym(RTLD_NEXT, "mmap");
    return real_mmap(addr, len, prot, flags & ~MAP_HUGETLB, fd, off);
}

void *mmap64(void *addr, size_t len, int prot, int flags, int fd, off_t off) {
    return mmap(addr, len, prot, flags, fd, off);
}
