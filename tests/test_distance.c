/*
 * A3DSR audio engine
 * Copyright (c) 2026 PapaiArt. SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 OR LicenseRef-PapaiArt-Commercial (see LICENSE, COMMERCIAL.md)
 */
/*
 * Tests for the distance models: each one at distances where its gain works out on paper, the clamping to the
 * reference and the max distance, and the defaults of a3_source_init.
 *
 *   test_distance <output folder>   (the folder is not used)
 */
#include "test_util.h"

static a3_source source(a3_distance_model model, float ref, float max, float rolloff)
{
    a3_source s;
    a3_source_init(&s);
    s.distance_model = model;
    s.reference_distance = ref;
    s.max_distance = max;
    s.rolloff = rolloff;
    return s;
}

static void expect(const a3_source *s, float distance, float expected, int line)
{
    float gain = a3_distance_gain(s, distance);
    check(close_to(gain, expected, 1e-6f), __FILE__, line, "model %d at %g: %.7f, expected %.7f",
          (int)s->distance_model, distance, gain, expected);
}
#define EXPECT(s, d, g) expect(&(s), d, g, __LINE__)

int main(void)
{
    a3_source s;
    a3_source_init(&s);
    CHECK(s.gain == 1.0f && s.distance_model == A3_DISTANCE_INVERSE && s.reference_distance == 1.0f &&
          s.max_distance == 1000.0f && s.rolloff == 1.0f && s.play_count == 0 && !s.buffer && !s.looping,
          "a3_source_init defaults");

    /* Inverse, ref 1, rolloff 1: 1 / (1 + (d - 1)) = 1 / d past the reference. */
    s = source(A3_DISTANCE_INVERSE, 1, 4, 1);
    EXPECT(s, 0.0f, 1.0f);  /* inside the reference: clamped to it */
    EXPECT(s, 0.5f, 1.0f);
    EXPECT(s, 1.0f, 1.0f);
    EXPECT(s, 2.0f, 0.5f);
    EXPECT(s, 4.0f, 0.25f);
    EXPECT(s, 10.0f, 0.25f); /* past max (4): stays at max's gain */
    /* ref 2, rolloff 0.5: 2 / (2 + 0.5 * (6 - 2)) = 2 / 4 */
    s = source(A3_DISTANCE_INVERSE, 2, 100, 0.5f);
    EXPECT(s, 6.0f, 0.5f);
    /* rolloff 0: no fading */
    s = source(A3_DISTANCE_INVERSE, 1, 100, 0);
    EXPECT(s, 50.0f, 1.0f);

    /* Linear, ref 1, max 5, rolloff 1: 1 - (d - 1) / 4. */
    s = source(A3_DISTANCE_LINEAR, 1, 5, 1);
    EXPECT(s, 0.5f, 1.0f);
    EXPECT(s, 3.0f, 0.5f);
    EXPECT(s, 4.0f, 0.25f);
    EXPECT(s, 5.0f, 0.0f);
    EXPECT(s, 9.0f, 0.0f);
    /* rolloff 0.5: 1 - 0.5 * 4 / 4 at max */
    s = source(A3_DISTANCE_LINEAR, 1, 5, 0.5f);
    EXPECT(s, 5.0f, 0.5f);
    /* rolloff 2: 1 - 2 * 3 / 4 = -0.5, not below 0 */
    s = source(A3_DISTANCE_LINEAR, 1, 5, 2);
    EXPECT(s, 4.0f, 0.0f);
    EXPECT(s, 2.0f, 0.5f); /* 1 - 2 * 1 / 4 */
    /* max at the reference: nothing to fade over */
    s = source(A3_DISTANCE_LINEAR, 2, 2, 1);
    EXPECT(s, 3.0f, 1.0f);

    /* Exponential: (d / ref) ^ -rolloff. */
    s = source(A3_DISTANCE_EXPONENTIAL, 1, 100, 1);
    EXPECT(s, 0.25f, 1.0f);
    EXPECT(s, 2.0f, 0.5f);
    EXPECT(s, 4.0f, 0.25f);
    s = source(A3_DISTANCE_EXPONENTIAL, 1, 100, 2);
    EXPECT(s, 2.0f, 0.25f);
    s = source(A3_DISTANCE_EXPONENTIAL, 2, 4, 1);
    EXPECT(s, 8.0f, 0.5f); /* clamped to max 4: (4 / 2) ^ -1 */

    /* None: 1 everywhere. */
    s = source(A3_DISTANCE_NONE, 1, 5, 1);
    EXPECT(s, 100.0f, 1.0f);

    /* A reference distance of 0 (not allowed) does not divide by zero. */
    s = source(A3_DISTANCE_INVERSE, 0, 100, 1);
    EXPECT(s, 3.0f, 1.0f);

    return finish("test_distance");
}
