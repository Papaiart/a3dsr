/*
 * A3DSR audio engine
 * Copyright (c) 2026 PapaiArt. SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 OR LicenseRef-PapaiArt-Commercial (see LICENSE, COMMERCIAL.md)
 */
#ifndef A3DSR_SNAPSHOT_H
#define A3DSR_SNAPSHOT_H

/*
 * Handing the game's sound parameters to the audio thread without locks: a triple buffer. Keep three copies of
 * whatever the mixer needs (typically the listener and an array of a3_source); a3_triple says which one each
 * side may touch.
 *
 * - The game thread fills slot a3_triple_back(), then calls a3_triple_publish(): one atomic exchange swaps it
 *   with the middle slot and marks it new. It may publish as often as it likes; a snapshot the audio thread
 *   never took is simply replaced.
 * - The audio thread calls a3_triple_front() at the start of each mix: if a new snapshot is waiting, one atomic
 *   exchange swaps it in. It then points the context at that slot (ctx.sources = slots[i].sources; ctx.listener
 *   = slots[i].listener) and mixes. Neither side ever waits, and neither ever sees a slot the other is writing.
 * - The voices stay with the context: only the audio thread touches them, so nothing else needs handing over.
 *
 * Header-only, outside the a3dsr.c core (which needs only libc): the exchange uses the compiler's atomics (MSVC
 * _InterlockedExchange, GCC / Clang __atomic, or C11 <stdatomic.h>).
 */

#if defined(_MSC_VER)
#define A3_SNAPSHOT_FUNCTION static __inline
#else
#define A3_SNAPSHOT_FUNCTION static inline
#endif

#if defined(_MSC_VER)
#include <intrin.h>
typedef volatile long a3_atomic;
A3_SNAPSHOT_FUNCTION long a3_atomic_exchange(a3_atomic *a, long value) { return _InterlockedExchange(a, value); }
A3_SNAPSHOT_FUNCTION long a3_atomic_load(a3_atomic *a) { return _InterlockedOr(a, 0); }
#elif defined(__GNUC__) || defined(__clang__)
typedef long a3_atomic;
A3_SNAPSHOT_FUNCTION long a3_atomic_exchange(a3_atomic *a, long value)
{
    return __atomic_exchange_n(a, value, __ATOMIC_ACQ_REL);
}
A3_SNAPSHOT_FUNCTION long a3_atomic_load(a3_atomic *a) { return __atomic_load_n(a, __ATOMIC_ACQUIRE); }
#elif defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L && !defined(__STDC_NO_ATOMICS__)
#include <stdatomic.h>
typedef _Atomic long a3_atomic;
A3_SNAPSHOT_FUNCTION long a3_atomic_exchange(a3_atomic *a, long value) { return atomic_exchange(a, value); }
A3_SNAPSHOT_FUNCTION long a3_atomic_load(a3_atomic *a) { return atomic_load(a); }
#else
#error "a3dsr_snapshot.h needs MSVC, GCC, Clang or C11 atomics"
#endif

#define A3_TRIPLE_NEW 4 /* in middle: the slot there has been published and not taken yet */

typedef struct {
    int back;         /* the game thread's slot */
    a3_atomic middle; /* the slot in between, and A3_TRIPLE_NEW */
    int front;        /* the audio thread's slot */
} a3_triple;

/* Slot 0 to the game, 1 in the middle, 2 to the audio thread; nothing published yet. Fill all three slots with
   the starting state before the audio thread starts, so whichever it reads first is valid. */
A3_SNAPSHOT_FUNCTION void a3_triple_init(a3_triple *t)
{
    t->back = 0;
    t->middle = 1;
    t->front = 2;
}

/* The slot the game thread may write now. */
A3_SNAPSHOT_FUNCTION int a3_triple_back(const a3_triple *t) { return t->back; }

/* Hands the back slot over and takes the middle one as the new back slot. */
A3_SNAPSHOT_FUNCTION void a3_triple_publish(a3_triple *t)
{
    t->back = (int)(a3_atomic_exchange(&t->middle, t->back | A3_TRIPLE_NEW) & 3);
}

/* The slot the audio thread may read now: the newest published one, or the one it had. */
A3_SNAPSHOT_FUNCTION int a3_triple_front(a3_triple *t)
{
    if (a3_atomic_load(&t->middle) & A3_TRIPLE_NEW) t->front = (int)(a3_atomic_exchange(&t->middle, t->front) & 3);
    return t->front;
}

#endif
