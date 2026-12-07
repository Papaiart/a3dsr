/*
 * A3DSR audio engine
 * Copyright (c) 2026 PapaiArt. SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 OR LicenseRef-PapaiArt-Commercial (see LICENSE, COMMERCIAL.md)
 */
#ifndef A3DSR_THREADS_H
#define A3DSR_THREADS_H

/*
 * A tiny thread pool for the benchmark and the tests (not part of the engine, which has no threads): workers - 1
 * threads that wait, and pool_run, which runs job(arg, w) for every worker w at once (w 0 on the calling thread) and
 * returns when they are all done. A block of mixing is a fraction of a millisecond of work, about what it takes to
 * wake a sleeping thread, so the threads spin a while (POOL_SPINS) before they sleep, and so does pool_run while it
 * waits. Win32 or POSIX threads; and a wall clock. Header-only.
 */

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <pthread.h>
#include <time.h>
#endif

#define POOL_MAX_WORKERS 64
#define POOL_SPINS 20000 /* checks before sleeping: a few hundred microseconds */

typedef void (*pool_job)(void *arg, int worker);

typedef struct pool pool;
typedef struct {
    pool *owner;
    int worker;
} pool_seat;

struct pool {
    int workers;
    long generation, pending, quit; /* read while spinning, so atomically */
    pool_job job;
    void *arg;
    pool_seat seats[POOL_MAX_WORKERS];
#ifdef _WIN32
    CRITICAL_SECTION lock;
    CONDITION_VARIABLE start, done;
    HANDLE threads[POOL_MAX_WORKERS];
#else
    pthread_mutex_t lock;
    pthread_cond_t start, done;
    pthread_t threads[POOL_MAX_WORKERS];
#endif
};

#ifdef _WIN32
#define POOL_LOCK(p) EnterCriticalSection(&(p)->lock)
#define POOL_UNLOCK(p) LeaveCriticalSection(&(p)->lock)
#define POOL_WAIT(p, c) SleepConditionVariableCS(&(p)->c, &(p)->lock, INFINITE)
#define POOL_WAKE_ALL(p, c) WakeAllConditionVariable(&(p)->c)
#define POOL_LOAD(x) InterlockedCompareExchange((volatile LONG *)&(x), 0, 0)
#define POOL_STORE(x, v) InterlockedExchange((volatile LONG *)&(x), (v))
#define POOL_DECREMENT(x) InterlockedDecrement((volatile LONG *)&(x))
#define POOL_PAUSE() YieldProcessor()
#else
#define POOL_LOCK(p) pthread_mutex_lock(&(p)->lock)
#define POOL_UNLOCK(p) pthread_mutex_unlock(&(p)->lock)
#define POOL_WAIT(p, c) pthread_cond_wait(&(p)->c, &(p)->lock)
#define POOL_WAKE_ALL(p, c) pthread_cond_broadcast(&(p)->c)
#define POOL_LOAD(x) __atomic_load_n(&(x), __ATOMIC_SEQ_CST)
#define POOL_STORE(x, v) __atomic_store_n(&(x), (v), __ATOMIC_SEQ_CST)
#define POOL_DECREMENT(x) __atomic_sub_fetch(&(x), 1, __ATOMIC_SEQ_CST)
#if defined(__i386__) || defined(__x86_64__)
#define POOL_PAUSE() __builtin_ia32_pause()
#else
#define POOL_PAUSE() ((void)0)
#endif
#endif

static void pool_serve(pool_seat *seat)
{
    pool *p = seat->owner;
    long seen = 0;
    for (;;) {
        long now = POOL_LOAD(p->generation);
        for (int spin = 0; spin < POOL_SPINS && now == seen && !POOL_LOAD(p->quit); spin++) {
            POOL_PAUSE();
            now = POOL_LOAD(p->generation);
        }
        if (now == seen) { /* nothing yet: sleep until there is */
            POOL_LOCK(p);
            while (POOL_LOAD(p->generation) == seen && !POOL_LOAD(p->quit)) POOL_WAIT(p, start);
            now = POOL_LOAD(p->generation);
            POOL_UNLOCK(p);
        }
        if (POOL_LOAD(p->quit)) break;
        seen = now;
        p->job(p->arg, seat->worker);
        if (POOL_DECREMENT(p->pending) == 0) { /* the last one: pool_run may be asleep */
            POOL_LOCK(p);
            POOL_WAKE_ALL(p, done);
            POOL_UNLOCK(p);
        }
    }
}

#ifdef _WIN32
static DWORD WINAPI pool_thread(LPVOID seat)
{
    pool_serve((pool_seat *)seat);
    return 0;
}
#else
static void *pool_thread(void *seat)
{
    pool_serve((pool_seat *)seat);
    return NULL;
}
#endif

/* Starts workers - 1 threads (workers from 1 to POOL_MAX_WORKERS) that will run job; returns 1, or 0 on failure. */
static int pool_start(pool *p, int workers, pool_job job, void *arg)
{
    p->workers = workers;
    p->generation = p->pending = p->quit = 0;
    p->job = job;
    p->arg = arg;
#ifdef _WIN32
    InitializeCriticalSection(&p->lock);
    InitializeConditionVariable(&p->start);
    InitializeConditionVariable(&p->done);
#else
    pthread_mutex_init(&p->lock, NULL);
    pthread_cond_init(&p->start, NULL);
    pthread_cond_init(&p->done, NULL);
#endif
    for (int w = 1; w < workers; w++) {
        p->seats[w].owner = p;
        p->seats[w].worker = w;
#ifdef _WIN32
        p->threads[w] = CreateThread(NULL, 0, pool_thread, &p->seats[w], 0, NULL);
        if (!p->threads[w]) return 0;
#else
        if (pthread_create(&p->threads[w], NULL, pool_thread, &p->seats[w]) != 0) return 0;
#endif
    }
    return 1;
}

/* Runs the job on every worker at once and waits for them all. */
static void pool_run(pool *p)
{
    POOL_LOCK(p);
    POOL_STORE(p->pending, p->workers - 1);
    POOL_STORE(p->generation, p->generation + 1);
    POOL_WAKE_ALL(p, start);
    POOL_UNLOCK(p);
    p->job(p->arg, 0);
    for (int spin = 0; spin < POOL_SPINS; spin++) {
        if (POOL_LOAD(p->pending) == 0) return;
        POOL_PAUSE();
    }
    POOL_LOCK(p);
    while (POOL_LOAD(p->pending) > 0) POOL_WAIT(p, done);
    POOL_UNLOCK(p);
}

static void pool_stop(pool *p)
{
    POOL_LOCK(p);
    POOL_STORE(p->quit, 1);
    POOL_WAKE_ALL(p, start);
    POOL_UNLOCK(p);
    for (int w = 1; w < p->workers; w++) {
#ifdef _WIN32
        WaitForSingleObject(p->threads[w], INFINITE);
        CloseHandle(p->threads[w]);
#else
        pthread_join(p->threads[w], NULL);
#endif
    }
#ifdef _WIN32
    DeleteCriticalSection(&p->lock);
#else
    pthread_mutex_destroy(&p->lock);
    pthread_cond_destroy(&p->start);
    pthread_cond_destroy(&p->done);
#endif
}

/* Seconds on a wall clock (not the CPU time of one thread). */
#if defined(__GNUC__)
__attribute__((unused)) /* the tests do not time anything */
#endif
static double wall_seconds(void)
{
#ifdef _WIN32
    LARGE_INTEGER now, rate;
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&rate);
    return (double)now.QuadPart / (double)rate.QuadPart;
#else
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (double)now.tv_sec + (double)now.tv_nsec * 1e-9;
#endif
}

#endif
