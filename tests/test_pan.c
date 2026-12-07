/*
 * A3DSR audio engine
 * Copyright (c) 2026 PapaiArt. SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 OR LicenseRef-PapaiArt-Commercial (see LICENSE, COMMERCIAL.md)
 */
/*
 * Tests for equal-power panning and for where the listener hears a point: the ends, the centre, a point between,
 * exact mirroring, constant power, and the listener moved and turned.
 *
 *   test_pan <output folder>   (the folder is not used)
 */
#include "test_util.h"

#define SQRT_HALF 0.70710678f

static void expect_gains(float pan, float left, float right, int line)
{
    float l, r;
    a3_pan_gains(pan, &l, &r);
    check(close_to(l, left, 1e-6f) && close_to(r, right, 1e-6f), __FILE__, line,
          "pan %g: (%.7f, %.7f), expected (%.7f, %.7f)", pan, l, r, left, right);
}

static void expect_pan(const a3_listener *listener, a3_vec3 point, float expected, int line)
{
    float pan = a3_listener_pan(listener, point);
    check(close_to(pan, expected, 1e-6f), __FILE__, line, "point (%g, %g, %g): pan %.7f, expected %.7f",
          point.x, point.y, point.z, pan, expected);
}
#define EXPECT_GAINS(pan, l, r) expect_gains(pan, l, r, __LINE__)
#define EXPECT_PAN(listener, x, y, z, p) expect_pan(&(listener), a3_vec3_make(x, y, z), p, __LINE__)

int main(void)
{
    /* theta = (pan + 1) pi / 4; left = cos theta, right = sin theta */
    EXPECT_GAINS(-1.0f, 1.0f, 0.0f);       /* theta 0 */
    EXPECT_GAINS(1.0f, 0.0f, 1.0f);        /* theta pi/2: cos is a hair below 0 in float, clamped to 0 */
    EXPECT_GAINS(0.0f, SQRT_HALF, SQRT_HALF); /* theta pi/4: -3 dB on both sides */
    EXPECT_GAINS(0.5f, 0.38268343f, 0.92387953f); /* theta 3pi/8: cos 67.5 and sin 67.5 degrees */
    EXPECT_GAINS(-0.5f, 0.92387953f, 0.38268343f);
    EXPECT_GAINS(-3.0f, 1.0f, 0.0f);       /* clamped to -1 */
    EXPECT_GAINS(2.0f, 0.0f, 1.0f);

    float l, r, ml, mr;
    a3_pan_gains(0.0f, &l, &r);
    CHECK(l == r, "the centre is exactly even: %.9f %.9f", l, r);
    for (int i = 0; i <= 20; i++) {
        float pan = -1.0f + (float)i * 0.1f;
        a3_pan_gains(pan, &l, &r);
        a3_pan_gains(-pan, &ml, &mr);
        CHECK(l == mr && r == ml, "pan %g mirrors exactly: (%.9f, %.9f) and (%.9f, %.9f)", pan, l, r, ml, mr);
        CHECK(close_to(l * l + r * r, 1.0f, 1e-6f), "pan %g keeps the power: %.7f", pan, l * l + r * r);
    }
    a3_pan_gains(1.0f, &l, &r);
    CHECK(l == 0.0f && r == 1.0f, "all right is exactly (0, 1): (%.9g, %.9g)", l, r);

    /* The default listener: at the origin, looking down -Z, up +Y, so right is +X. */
    a3_context ctx;
    a3_init(&ctx, 48000, NULL, NULL, 0);
    a3_listener listener = ctx.listener;
    EXPECT_PAN(listener, 1, 0, 0, 1.0f);
    EXPECT_PAN(listener, -3, 0, 0, -1.0f);
    EXPECT_PAN(listener, 0, 0, -1, 0.0f);   /* ahead */
    EXPECT_PAN(listener, 0, 0, 4, 0.0f);    /* behind: the same as ahead, for now */
    EXPECT_PAN(listener, 0, 5, 0, 0.0f);    /* above */
    EXPECT_PAN(listener, 0, 0, 0, 0.0f);    /* at the listener */
    EXPECT_PAN(listener, 1, 0, -1, SQRT_HALF); /* 45 degrees right: cos 45 */
    EXPECT_PAN(listener, -2, 0, 2, -SQRT_HALF); /* 45 degrees left, behind */
    EXPECT_PAN(listener, 3, 4, 0, 0.6f);    /* (3, 4, 0) / 5 . (1, 0, 0) */

    /* Moved to (10, 0, 0): what counts is the point's direction from there. */
    listener.position = a3_vec3_make(10, 0, 0);
    EXPECT_PAN(listener, 10, 0, -3, 0.0f);
    EXPECT_PAN(listener, 12, 0, 0, 1.0f);
    EXPECT_PAN(listener, 0, 0, 0, -1.0f);

    /* Turned to look down +X: right = (1, 0, 0) x (0, 1, 0) = (0, 0, 1). */
    listener.position = a3_vec3_make(0, 0, 0);
    listener.forward = a3_vec3_make(1, 0, 0);
    EXPECT_PAN(listener, 0, 0, 5, 1.0f);
    EXPECT_PAN(listener, 0, 0, -5, -1.0f);
    EXPECT_PAN(listener, 5, 0, 0, 0.0f);

    /* forward and up need not be unit length */
    listener.forward = a3_vec3_make(0, 0, -7);
    listener.up = a3_vec3_make(0, 3, 0);
    EXPECT_PAN(listener, 1, 0, -1, SQRT_HALF);

    /* a degenerate listener (forward along up) has no right: centre */
    listener.forward = a3_vec3_make(0, 1, 0);
    EXPECT_PAN(listener, 1, 0, 0, 0.0f);

    return finish("test_pan");
}
