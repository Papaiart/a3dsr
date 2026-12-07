/*
 * A3DSR audio engine
 * Copyright (c) 2026 PapaiArt. SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 OR LicenseRef-PapaiArt-Commercial (see LICENSE, COMMERCIAL.md)
 */
/*
 * Tests for the triple buffer that hands snapshots of the sound parameters to the audio thread: which slot each
 * side gets, the newest snapshot winning, the three slots never shared, and (on Windows) two threads at full speed
 * with every snapshot the reader sees whole and none older than the one before.
 *
 *   test_snapshot <output folder>   (the folder is not used)
 */
#include "test_util.h"
#include "a3dsr_snapshot.h"

static int distinct(int a, int b, int c) { return a != b && b != c && a != c && a >= 0 && b >= 0 && c >= 0 && a < 3 && b < 3 && c < 3; }

static void test_slots(void)
{
    a3_triple t;
    a3_triple_init(&t);
    int value[3] = { 0, 0, 0 };
    CHECK(a3_triple_back(&t) == 0 && a3_triple_front(&t) == 2, "the game starts on slot 0, the audio on slot 2");
    CHECK(a3_triple_front(&t) == 2, "nothing published: the audio keeps its slot");

    /* publish 1 from slot 0: the game gets the old middle (1), the audio takes slot 0 */
    value[a3_triple_back(&t)] = 1;
    a3_triple_publish(&t);
    CHECK(a3_triple_back(&t) == 1, "after publishing, the game writes the old middle slot: %d", a3_triple_back(&t));
    int front = a3_triple_front(&t);
    CHECK(front == 0 && value[front] == 1, "the audio takes the published slot: %d (value %d)", front, value[front]);
    CHECK(a3_triple_front(&t) == 0, "and keeps it while nothing new comes");

    /* two published before the audio looks: it gets the newer, the older slot goes back to the game */
    value[a3_triple_back(&t)] = 2;
    a3_triple_publish(&t);
    value[a3_triple_back(&t)] = 3;
    a3_triple_publish(&t);
    front = a3_triple_front(&t);
    CHECK(value[front] == 3, "the newest snapshot wins: %d", value[front]);
    CHECK(distinct(t.back, (int)(t.middle & 3), t.front), "three different slots: %d %ld %d", t.back, (long)t.middle,
          t.front);

    /* a long mixed sequence never hands one slot to both sides, and the reader never goes back in time */
    uint32_t seed = 5;
    int last = 3, newest = 3;
    for (int i = 0; i < 10000; i++) {
        seed = seed * 1664525u + 1013904223u;
        if (seed >> 31) {
            value[a3_triple_back(&t)] = ++newest;
            a3_triple_publish(&t);
        } else {
            int seen = value[a3_triple_front(&t)];
            if (seen < last) {
                CHECK(0, "step %d: read %d after %d", i, seen, last);
                break;
            }
            last = seen;
        }
        if (!distinct(t.back, (int)(t.middle & 3), t.front)) {
            CHECK(0, "step %d: slots %d %ld %d", i, t.back, (long)t.middle, t.front);
            break;
        }
    }
    CHECK(value[a3_triple_front(&t)] == newest, "in the end the reader has the newest: %d of %d",
          value[a3_triple_front(&t)], newest);
}

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#define WORDS 256
#define SNAPSHOTS 300000
typedef struct { uint32_t sequence, words[WORDS]; } snapshot;
static snapshot slots[3];
static a3_triple shared;
static volatile LONG done;

static DWORD WINAPI writer(LPVOID unused)
{
    (void)unused;
    for (uint32_t n = 1; n <= SNAPSHOTS; n++) {
        snapshot *s = &slots[a3_triple_back(&shared)];
        s->sequence = n;
        for (int w = 0; w < WORDS; w++) s->words[w] = n * 2654435761u + (uint32_t)w;
        a3_triple_publish(&shared);
    }
    InterlockedExchange(&done, 1);
    return 0;
}

static void test_threads(void)
{
    for (int i = 0; i < 3; i++) { /* the starting state in all three, as a3_triple_init asks: snapshot 0 */
        slots[i].sequence = 0;
        for (int w = 0; w < WORDS; w++) slots[i].words[w] = (uint32_t)w;
    }
    a3_triple_init(&shared);
    HANDLE thread = CreateThread(NULL, 0, writer, NULL, 0, NULL);
    uint32_t last = 0, reads = 0, torn = 0, backwards = 0, distinct_seen = 0;
    while (!done || last < SNAPSHOTS) {
        const snapshot *s = &slots[a3_triple_front(&shared)];
        uint32_t n = s->sequence;
        for (int w = 0; w < WORDS; w++)
            if (s->words[w] != n * 2654435761u + (uint32_t)w) {
                torn++;
                break;
            }
        if (n < last) backwards++;
        if (n > last) distinct_seen++;
        last = n;
        reads++;
        if (done && last < SNAPSHOTS && reads > 100000000) break; /* should never happen */
    }
    WaitForSingleObject(thread, INFINITE);
    CloseHandle(thread);
    CHECK(torn == 0, "two threads: no snapshot read half written (%u torn of %u reads)", torn, reads);
    CHECK(backwards == 0, "two threads: never an older snapshot after a newer one (%u)", backwards);
    CHECK(last == SNAPSHOTS, "two threads: the reader ends on the last snapshot (%u)", last);
    printf("  %u reads saw %u different snapshots of %u\n", reads, distinct_seen, SNAPSHOTS);
}
#endif

int main(void)
{
    test_slots();
#ifdef _WIN32
    test_threads();
#else
    printf("  (the two-thread test runs on Windows only)\n");
#endif
    return finish("test_snapshot");
}
