#pragma once
#include <stdlib.h>

#ifdef _MSC_VER
#include <intrin.h>
typedef volatile long HostCounter;
static inline unsigned host_counter_read(HostCounter *value) {
    return (unsigned)_InterlockedCompareExchange(value, 0, 0);
}
static inline void host_counter_set(HostCounter *value, unsigned next) {
    _InterlockedExchange(value, (long)next);
}
static inline int host_random(unsigned *value) { return rand_s(value); }
#else
#include <stdatomic.h>
typedef atomic_uint HostCounter;
static inline unsigned host_counter_read(HostCounter *value) { return atomic_load(value); }
static inline void host_counter_set(HostCounter *value, unsigned next) { atomic_store(value, next); }
static inline int host_random(unsigned *value) {
#if defined(__APPLE__)
    *value = arc4random();
#else
    *value = (unsigned)rand();
#endif
    return 0;
}
#endif
