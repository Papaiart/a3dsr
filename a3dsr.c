/*
 * A3DSR audio engine
 * Copyright (c) 2026 PapaiArt. SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 OR LicenseRef-PapaiArt-Commercial (see LICENSE, COMMERCIAL.md)
 */
#include "a3dsr.h"
#include <math.h>
#include <string.h>

/* No contracted multiply-adds, whatever the build's flags: an FMA rounds a * b + c once where the C source rounds it
   twice, so the output would depend on the compiler and the CPU. (The CMake build also passes -ffp-contract=off.)
   Do not build this file with -ffast-math or /fp:fast either. */
#if defined(__clang__)
#pragma STDC FP_CONTRACT OFF
#elif defined(__GNUC__)
#pragma GCC optimize("fp-contract=off")
#elif defined(_MSC_VER)
#pragma fp_contract(off)
#endif

/* 32-bit x86 returns a float in the x87's ST0, and MSVC then does the caller's arithmetic on it there, at double
   precision, not rounded to float in between: another last bit. Its __vectorcall returns floats in an SSE register
   instead, so the mixer's own functions that return a float or a double are __vectorcall there. */
#if defined(_MSC_VER) && defined(_M_IX86)
#define A3_FLOATCALL __vectorcall
#else
#define A3_FLOATCALL
#endif

#define QUARTER_PI 0.785398163397448f
#define S16_SCALE 32768.0f /* an int16 sample s is s / 32768: one at gain 1 comes back exactly */
#define SQRT_HALF 0.707106781186548f
#define FIXED_ONE ((uint64_t)1 << 32) /* a step of one buffer frame, 32.32 */
#define PI_D 3.14159265358979323846

a3_vec3 a3_vec3_make(float x, float y, float z)
{
    a3_vec3 v;
    v.x = x;
    v.y = y;
    v.z = z;
    return v;
}

static a3_vec3 sub(a3_vec3 a, a3_vec3 b) { return a3_vec3_make(a.x - b.x, a.y - b.y, a.z - b.z); }
static float A3_FLOATCALL dot(a3_vec3 a, a3_vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
static a3_vec3 cross(a3_vec3 a, a3_vec3 b)
{
    return a3_vec3_make(a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x);
}

/*
 * The mixer's own cos, asin, acos and pow. The C libraries' (MSVC's, glibc's, Apple's, newlib's) differ from one
 * another by an ulp on a few percent of their inputs, so with them the output would be the same bytes only with the
 * same library. These use only +, -, *, /, sqrt and exact conversions, which IEEE 754 makes the same everywhere,
 * so the output is the same bytes on every platform whose float and double are IEEE single and double, evaluated
 * at their own precision (FLT_EVAL_METHOD 0: x64, SSE2, ARM, RISC-V; not the x87). They run once per voice per mix
 * call, not per sample. The float ones are Cephes' (Stephen L. Moshier), within an ulp or two.
 */
#define PI_F 3.14159265358979f
#define HALF_PI_F 1.57079632679490f

/* cos x for |x| up to a few thousand (the mixer's are below 4): x less a multiple of pi/4, taken off in three parts
   so it stays exact, then the sine or the cosine polynomial on [-pi/4, pi/4]. NaN and infinity give NaN. */
static float A3_FLOATCALL cos_f(float x)
{
    if (x < 0.0f) x = -x;
    if (!(x < 8192.0f)) return x - x;
    int j = (int)(x * 1.27323954473516f), negative = 0; /* x / (pi/4) */
    float y = (float)j;
    if (j & 1) {
        j++;
        y += 1.0f;
    }
    j &= 7;
    if (j > 3) {
        j -= 4;
        negative = 1;
    }
    if (j > 1) negative = !negative;
    x = ((x - y * 0.78515625f) - y * 2.4187564849853515625e-4f) - y * 3.77489497744594108e-8f;
    float z = x * x;
    if (j == 1 || j == 2)
        y = ((-1.9515295891e-4f * z + 8.3321608736e-3f) * z - 1.6666654611e-1f) * z * x + x;
    else
        y = ((2.443315711809948e-5f * z - 1.388731625493765e-3f) * z + 4.166664568298827e-2f) * z * z - 0.5f * z + 1.0f;
    return negative ? -y : y;
}

/* asin x for |x| <= 1 (NaN gives NaN): a polynomial up to 1/2, above it asin x = pi/2 - 2 asin sqrt((1 - x) / 2) */
static float A3_FLOATCALL asin_f(float x)
{
    float a = x < 0.0f ? -x : x, z, s;
    int upper = a > 0.5f;
    if (upper) {
        z = 0.5f * (1.0f - a);
        s = sqrtf(z);
    } else {
        s = a;
        z = a * a;
    }
    z = ((((4.2163199048e-2f * z + 2.4181311049e-2f) * z + 4.5470025998e-2f) * z + 7.4953002686e-2f) * z +
         1.6666752422e-1f) * z * s + s;
    if (upper) z = HALF_PI_F - (z + z);
    return x < 0.0f ? -z : z;
}

/* acos x for |x| <= 1 */
static float A3_FLOATCALL acos_f(float x)
{
    if (x < -0.5f) return PI_F - 2.0f * asin_f(sqrtf(0.5f * (1.0f + x)));
    if (x > 0.5f) return 2.0f * asin_f(sqrtf(0.5f * (1.0f - x)));
    return HALF_PI_F - asin_f(x);
}

/* The series' coefficients, so that no term divides: 1 / (2n + 1) for ln, 1 / n! for e^x, and (-1)^n / (2n)! and
   (-1)^n / (2n + 1)! for cos and sin. */
static const double odd_inverse[11] = {
    0.33333333333333331, 0.20000000000000001, 0.14285714285714285, 0.1111111111111111, 0.090909090909090912,
    0.076923076923076927, 0.066666666666666666, 0.058823529411764705, 0.052631578947368418, 0.047619047619047616,
    0.043478260869565216,
};
static const double factorial_inverse[15] = {
    1, 1, 0.5, 0.16666666666666666, 0.041666666666666664, 0.0083333333333333332, 0.0013888888888888889,
    0.00019841269841269841, 2.4801587301587302e-05, 2.7557319223985893e-06, 2.7557319223985888e-07,
    2.505210838544172e-08, 2.08767569878681e-09, 1.6059043836821613e-10, 1.1470745597729725e-11,
};
static const double cos_series[10] = {
    1, -0.5, 0.041666666666666664, -0.0013888888888888889, 2.4801587301587302e-05, -2.7557319223985888e-07,
    2.08767569878681e-09, -1.1470745597729725e-11, 4.7794773323873853e-14, -1.5619206968586225e-16,
};
static const double sin_series[10] = {
    1, -0.16666666666666666, 0.0083333333333333332, -0.00019841269841269841, 2.7557319223985893e-06,
    -2.505210838544172e-08, 1.6059043836821613e-10, -7.6471637318198164e-13, 2.8114572543455206e-15,
    -8.2206352466243295e-18,
};

/* The exponent and the mantissa of a double, as frexp and ldexp would give them but without a library call (both are
   exact): bits 52 to 62 hold the exponent plus 1023. */
static uint64_t double_bits(double x)
{
    uint64_t u;
    memcpy(&u, &x, sizeof u);
    return u;
}
static double bits_double(uint64_t u)
{
    double x;
    memcpy(&x, &u, sizeof x);
    return x;
}

/* ln x for a normal x > 0 (a positive float's is): x = m 2^k with m in [sqrt 1/2, sqrt 2), ln m = 2 atanh s with
   s = (m - 1) / (m + 1), |s| <= 0.172, by its series to s^23 */
static double A3_FLOATCALL log_d(double x)
{
    uint64_t u = double_bits(x);
    int k = (int)((u >> 52) & 0x7FF) - 1023;
    double m = bits_double((u & 0x000FFFFFFFFFFFFFull) | 0x3FF0000000000000ull); /* x / 2^k, in [1, 2) */
    if (m > 1.41421356237309504880) {
        m *= 0.5;
        k++;
    }
    double s = (m - 1.0) / (m + 1.0), s2 = s * s, sum = odd_inverse[10];
    for (int n = 9; n >= 0; n--) sum = sum * s2 + odd_inverse[n];
    return 2.0 * s * (sum * s2 + 1.0) + (double)k * 0.69314718055994530942;
}

/* e^t: t = k ln 2 + r with |r| <= ln 2 / 2 (ln 2 in two parts, so k ln 2 is exact), e^r by its series to r^14 */
static double A3_FLOATCALL exp_d(double t)
{
    if (t < -120.0) return 0.0; /* below the smallest float */
    if (t > 120.0) t = 120.0;   /* above the largest: infinity once made a float */
    double y = t * 1.44269504088896340736 + 0.5; /* t / ln 2, rounded down below */
    int n = (int)y;
    if ((double)n > y) n--;
    double k = (double)n, r = (t - k * 6.93147180369123816490e-1) - k * 1.90821492927058770002e-10;
    double sum = factorial_inverse[14];
    for (int i = 13; i >= 0; i--) sum = sum * r + factorial_inverse[i];
    return sum * bits_double((uint64_t)(n + 1023) << 52); /* times 2^n, |n| <= 174: exact */
}

/* b^e as e^(e ln b) in double, so the float is the correctly rounded one but in the rarest cases. The mixer's bases
   are positive and finite; others get what the C library's powf gives (0, infinity or NaN, the same everywhere). */
static float A3_FLOATCALL pow_f(float b, float e)
{
    if (e == 0.0f || b == 1.0f) return 1.0f;
    if (e == 1.0f) return b;
    if (!(b > 0.0f) || !(b <= 3.402823466e38f) || !(e - e == 0.0f)) return powf(b, e);
    return (float)exp_d((double)e * log_d((double)b));
}

/* cos w for 0 <= w <= pi, in double: w less a multiple of pi/2 (in two parts), then the series to r^18 or r^19 */
static double A3_FLOATCALL cos_d(double w)
{
    int quadrant = (int)(w * 0.63661977236758134308 + 0.5); /* w / (pi/2), rounded (w >= 0) */
    double k = (double)quadrant;
    double r = (w - k * 1.57079632673412561417) - k * 6.07710050650619224932e-11, r2 = r * r;
    quadrant &= 3;
    const double *series = quadrant & 1 ? sin_series : cos_series; /* cos(r + pi/2) = -sin r */
    double sum = series[9];
    for (int n = 8; n >= 0; n--) sum = sum * r2 + series[n];
    if (quadrant & 1) sum *= r;
    return quadrant == 1 || quadrant == 2 ? -sum : sum; /* cos(r + pi) = -cos r */
}

void a3_init(a3_context *ctx, uint32_t sample_rate, a3_source *sources, a3_voice *voices, int source_count)
{
    memset(ctx, 0, sizeof *ctx);
    ctx->sample_rate = sample_rate;
    ctx->ramp_frames = sample_rate / 200;
    ctx->speed_of_sound = 343.0f;
    ctx->doppler_factor = 1.0f;
    ctx->occlusion_gain = 0.5f;
    ctx->occlusion_hf = 0.1f;
    ctx->air_hf_per_metre = 1.0f;
    ctx->listener.forward = a3_vec3_make(0, 0, -1);
    ctx->listener.up = a3_vec3_make(0, 1, 0);
    ctx->listener.gain = 1.0f;
    ctx->listener.head_radius = 0.0875f;
    ctx->sources = sources;
    ctx->voices = voices;
    ctx->source_count = source_count;
    if (voices && source_count > 0) memset(voices, 0, sizeof *voices * (size_t)source_count);
}

void a3_source_init(a3_source *source)
{
    memset(source, 0, sizeof *source);
    source->gain = 1.0f;
    source->distance_model = A3_DISTANCE_INVERSE;
    source->reference_distance = 1.0f;
    source->max_distance = 1000.0f;
    source->rolloff = 1.0f;
    source->pitch = 1.0f;
    source->priority = 1.0f;
}

static float A3_FLOATCALL distance_gain(const a3_source *source, float distance)
{
    float ref = source->reference_distance, max = source->max_distance;
    if (source->distance_model == A3_DISTANCE_NONE || !(ref > 0.0f)) return 1.0f;
    float d = distance;
    if (d > max) d = max;
    if (d < ref) d = ref;
    switch (source->distance_model) {
    case A3_DISTANCE_LINEAR: {
        if (!(max > ref)) return 1.0f;
        float gain = 1.0f - source->rolloff * (d - ref) / (max - ref);
        return gain > 0.0f ? gain : 0.0f;
    }
    case A3_DISTANCE_EXPONENTIAL:
        return pow_f(d / ref, -source->rolloff);
    default: /* A3_DISTANCE_INVERSE */
        return ref / (ref + source->rolloff * (d - ref));
    }
}

float a3_distance_gain(const a3_source *source, float distance) { return distance_gain(source, distance); }

/* left = cos((pan + 1) pi/4), right = sin of the same = cos((1 - pan) pi/4): written that way, a source mirrored
   to the other side gets exactly the mirrored gains. */
void a3_pan_gains(float pan, float *left, float *right)
{
    if (pan < -1.0f) pan = -1.0f;
    if (pan > 1.0f) pan = 1.0f;
    float l = cos_f((1.0f + pan) * QUARTER_PI), r = cos_f((1.0f - pan) * QUARTER_PI);
    *left = l > 0.0f ? l : 0.0f; /* cos of pi/2 in float is a hair below 0 */
    *right = r > 0.0f ? r : 0.0f;
}

static float A3_FLOATCALL listener_pan(const a3_listener *listener, a3_vec3 point)
{
    a3_vec3 to = sub(point, listener->position), right = cross(listener->forward, listener->up);
    float lengths = sqrtf(dot(to, to) * dot(right, right));
    if (!(lengths > 0.0f)) return 0.0f;
    float pan = dot(to, right) / lengths;
    return pan < -1.0f ? -1.0f : pan > 1.0f ? 1.0f : pan;
}

float a3_listener_pan(const a3_listener *listener, a3_vec3 point) { return listener_pan(listener, point); }

int a3_voice_finished(const a3_context *ctx, int i)
{
    const a3_voice *voice = &ctx->voices[i];
    return voice->play_count != 0 && voice->play_count == ctx->sources[i].play_count && voice->finished;
}

int a3_voice_state(const a3_context *ctx, int i)
{
    const a3_voice *voice = &ctx->voices[i];
    if (voice->play_count == 0 || voice->finished) return A3_VOICE_STOPPED;
    if (voice->state == A3_VOICE_FADING && voice->ramp_done < ctx->ramp_frames) return A3_VOICE_FADING;
    return voice->state ? A3_VOICE_VIRTUAL : A3_VOICE_PLAYING;
}

static float A3_FLOATCALL itd_frames(const a3_context *ctx, float pan)
{
    float side = fabsf(pan) < 1.0f ? fabsf(pan) : 1.0f; /* sin theta */
    float frames = ctx->listener.head_radius / ctx->speed_of_sound * (asin_f(side) + side) * (float)ctx->sample_rate;
    return frames < (float)A3_MAX_DELAY_FRAMES ? frames : (float)A3_MAX_DELAY_FRAMES;
}

float a3_itd_frames(const a3_context *ctx, float pan) { return itd_frames(ctx, pan); }

static float A3_FLOATCALL shadow_gain(float ear_cosine)
{
    if (ear_cosine < -1.0f) ear_cosine = -1.0f;
    if (ear_cosine > 1.0f) ear_cosine = 1.0f;
    return 1.05f + 0.95f * cos_f(1.2f * acos_f(ear_cosine)); /* alpha_min 0.1 at theta_min 150 degrees */
}

float a3_shadow_gain(float ear_cosine) { return shadow_gain(ear_cosine); }

static int stereo(const a3_buffer *buffer) { return buffer->channels == 2; }

static float A3_FLOATCALL clamp_unit(float x) { return x > 0.0f ? (x < 1.0f ? x : 1.0f) : 0.0f; } /* NaN: 0 */

/* The listener a source is placed around: the context's, or for a relative source one at the origin looking down -Z,
   still, with the context listener's gain and head. */
static a3_listener placed_listener(const a3_context *ctx, const a3_source *source)
{
    a3_listener listener = ctx->listener;
    if (source->relative) {
        listener.position = listener.velocity = a3_vec3_make(0, 0, 0);
        listener.forward = a3_vec3_make(0, 0, -1);
        listener.up = a3_vec3_make(0, 1, 0);
    }
    return listener;
}

static float A3_FLOATCALL doppler(const a3_context *ctx, const a3_listener *listener, const a3_source *source)
{
    float c = ctx->speed_of_sound, f = ctx->doppler_factor;
    a3_vec3 u = sub(listener->position, source->position); /* from the source to the listener */
    float length = sqrtf(dot(u, u));
    if (!(f > 0.0f) || !(c > 0.0f) || !(length > 0.0f)) return 1.0f;
    float limit = c / f;
    float source_speed = dot(source->velocity, u) / length, listener_speed = dot(listener->velocity, u) / length;
    if (source_speed > limit) source_speed = limit;
    if (listener_speed > limit) listener_speed = limit;
    float below = c - f * source_speed;
    if (!(below > 0.0f)) return (float)A3_MAX_STEP; /* coming at the speed of sound */
    return (c - f * listener_speed) / below;
}

float a3_doppler(const a3_context *ctx, const a3_source *source)
{
    a3_listener listener = placed_listener(ctx, source);
    return doppler(ctx, &listener, source);
}

/* The occlusion's share times the air's over distance (up to max_distance), at least A3_MIN_HF_GAIN. */
static float A3_FLOATCALL hf_gain(const a3_context *ctx, const a3_source *source, float distance)
{
    float gain = 1.0f, occlusion = clamp_unit(source->occlusion);
    if (occlusion > 0.0f) gain *= pow_f(ctx->occlusion_hf, occlusion);
    if (ctx->air_hf_per_metre != 1.0f) {
        float d = distance < source->max_distance ? distance : source->max_distance;
        if (d > 0.0f) gain *= pow_f(ctx->air_hf_per_metre, d);
    }
    return gain >= A3_MIN_HF_GAIN ? gain : A3_MIN_HF_GAIN; /* and NaN */
}

float a3_source_hf_gain(const a3_context *ctx, const a3_source *source)
{
    a3_listener listener = placed_listener(ctx, source);
    a3_vec3 to = sub(source->position, listener.position);
    return hf_gain(ctx, source, sqrtf(dot(to, to)));
}

/*
 * One pole, H = a / (1 - b z^-1), b = 1 - a: |H(w)|^2 = a^2 / (1 - 2 b cos w + b^2). Setting that to g^2 and solving
 * for b gives b^2 - 2 c b + 1 = 0 with c = (1 - g^2 cos w) / (1 - g^2) >= 1, so b = c - sqrt(c^2 - 1), worked out as
 * 1 / (c + sqrt(c^2 - 1)) so it keeps its precision as g nears 1. At DC the gain is 1 whatever a is.
 */
static float A3_FLOATCALL lowpass_coefficient(uint32_t sample_rate, float hf_gain)
{
    if (!(hf_gain < 1.0f)) return 1.0f;
    if (!(hf_gain >= A3_MIN_HF_GAIN)) hf_gain = A3_MIN_HF_GAIN;
    double w = sample_rate ? 2.0 * PI_D * (double)A3_HF_REFERENCE / (double)sample_rate : PI_D;
    if (w > PI_D) w = PI_D;
    double g2 = (double)hf_gain * (double)hf_gain;
    double c = (1.0 - g2 * cos_d(w)) / (1.0 - g2);
    return (float)(1.0 - 1.0 / (c + sqrt(c * c - 1.0)));
}

float a3_lowpass_coefficient(uint32_t sample_rate, float hf_gain)
{
    return lowpass_coefficient(sample_rate, hf_gain);
}

/*
 * The reverb. Freeverb's lengths, in frames at 44.1 kHz: the combs, the allpasses, and how much longer the right ear's
 * lines are. The early reflections: their times (milliseconds), gains and pans, from the closest wall to the farthest.
 */
static const float comb_tuning[A3_REVERB_COMBS] = { 1116, 1188, 1277, 1356, 1422, 1491, 1557, 1617 };
static const float allpass_tuning[A3_REVERB_ALLPASSES] = { 556, 441, 341, 225 };
#define STEREO_SPREAD 23
static const float tap_ms[A3_REVERB_TAPS] = { 4.3f, 8.9f, 13.7f, 19.1f, 24.7f, 31.3f };
static const float tap_gain[A3_REVERB_TAPS] = { 0.5f, 0.42f, 0.35f, 0.3f, 0.25f, 0.2f };
static const float tap_pan[A3_REVERB_TAPS] = { -0.6f, 0.7f, -0.3f, 0.4f, -0.8f, 0.5f };
#define ALLPASS_FEEDBACK 0.5f
#define LATE_INPUT (1.0f / A3_REVERB_COMBS) /* so a comb's first echo comes out as loud as it went in */

static uint32_t reverb_frames(double frames_at_44k, uint32_t rate, float room)
{
    double frames = frames_at_44k * (double)rate / 44100.0 * (double)room + 0.5;
    return frames >= 1.0 ? (uint32_t)frames : 1;
}

/* Works out the lengths of a reverb's lines; returns the floats they take, or 0 for a rate or room it cannot use. */
static size_t reverb_layout(a3_reverb *reverb, uint32_t rate, float room)
{
    if (rate == 0 || !(room > 0.0f) || room > 64.0f) return 0;
    size_t total = 0;
    for (int ch = 0; ch < 2; ch++) {
        float spread = (float)(ch * STEREO_SPREAD);
        for (int j = 0; j < A3_REVERB_COMBS; j++)
            total += reverb->comb_length[ch][j] = reverb_frames(comb_tuning[j] + spread, rate, room);
        for (int j = 0; j < A3_REVERB_ALLPASSES; j++)
            total += reverb->allpass_length[ch][j] = reverb_frames(allpass_tuning[j] + spread, rate, room);
    }
    uint32_t longest = 0;
    for (int k = 0; k < A3_REVERB_TAPS; k++) {
        double frames = (double)tap_ms[k] * (double)rate * (double)room / 1000.0 + 0.5;
        reverb->tap_delay[k] = (uint32_t)frames;
        if (reverb->tap_delay[k] > longest) longest = reverb->tap_delay[k];
    }
    reverb->early_length = longest + 1; /* the frame just written and the longest delay behind it */
    return total + reverb->early_length;
}

size_t a3_reverb_memory(uint32_t sample_rate, float room)
{
    a3_reverb layout;
    return reverb_layout(&layout, sample_rate, room);
}

int a3_reverb_init(a3_reverb *reverb, uint32_t sample_rate, float room, float *memory, size_t floats)
{
    size_t need = a3_reverb_memory(sample_rate, room);
    if (need == 0 || !memory || floats < need) return 0;
    memset(reverb, 0, sizeof *reverb);
    reverb_layout(reverb, sample_rate, room);
    reverb->sample_rate = sample_rate;
    reverb->ramp_frames = sample_rate / 200;
    reverb->decay = 1.5f;
    reverb->damping = 0.2f;
    reverb->gain = 0.3f;
    reverb->early_gain = 0.5f;
    float *at = memory;
    for (int ch = 0; ch < 2; ch++) {
        for (int j = 0; j < A3_REVERB_COMBS; j++) {
            reverb->comb[ch][j] = at;
            at += reverb->comb_length[ch][j];
        }
        for (int j = 0; j < A3_REVERB_ALLPASSES; j++) {
            reverb->allpass[ch][j] = at;
            at += reverb->allpass_length[ch][j];
        }
    }
    reverb->early = at;
    for (int k = 0; k < A3_REVERB_TAPS; k++) {
        float left, right;
        a3_pan_gains(tap_pan[k], &left, &right);
        reverb->tap_left[k] = tap_gain[k] * left;
        reverb->tap_right[k] = tap_gain[k] * right;
    }
    memset(memory, 0, need * sizeof(float));
    return 1;
}

void a3_reverb_clear(a3_reverb *reverb)
{
    for (int ch = 0; ch < 2; ch++) {
        for (int j = 0; j < A3_REVERB_COMBS; j++)
            memset(reverb->comb[ch][j], 0, reverb->comb_length[ch][j] * sizeof(float));
        for (int j = 0; j < A3_REVERB_ALLPASSES; j++)
            memset(reverb->allpass[ch][j], 0, reverb->allpass_length[ch][j] * sizeof(float));
    }
    memset(reverb->early, 0, reverb->early_length * sizeof(float));
    memset(reverb->comb_store, 0, sizeof reverb->comb_store);
}

/*
 * Each frame: the input goes into the early line; the taps read it back, each into both ears at its own gains; the
 * last tap's sample, scaled by LATE_INPUT, feeds the combs of both ears. A comb plays its line's oldest frame o, runs
 * it through the damping low-pass (s = o (1 - damping) + s1 damping, so the low frequencies keep the full feedback)
 * and writes back input + s * feedback. Freeverb's allpass: with b its line's oldest frame and x what comes in, it
 * plays b - x and writes back x + b * 0.5.
 */
void a3_reverb_process(a3_reverb *reverb, const float *in, float *out, int frames)
{
    float feedback[2][A3_REVERB_COMBS];
    for (int ch = 0; ch < 2; ch++)
        for (int j = 0; j < A3_REVERB_COMBS; j++)
            feedback[ch][j] = reverb->comb_feedback[ch][j] = reverb->decay > 0.0f
                ? pow_f(10.0f, -3.0f * (float)reverb->comb_length[ch][j] / (reverb->decay * (float)reverb->sample_rate))
                : 0.0f;
    float damp = reverb->damping > 0.0f ? (reverb->damping < 0.95f ? reverb->damping : 0.95f) : 0.0f;
    float keep = 1.0f - damp;

    /* the levels: the first call starts where they are, later changes ramp from where the ramp is */
    uint32_t ramp = reverb->ramp_frames;
    if (!reverb->started) {
        reverb->started = 1;
        reverb->gain_start = reverb->gain_target = reverb->gain;
        reverb->early_start = reverb->early_target = reverb->early_gain;
        reverb->ramp_done = ramp;
    } else if (reverb->gain != reverb->gain_target || reverb->early_gain != reverb->early_target) {
        if (reverb->ramp_done < ramp) {
            float t = (float)reverb->ramp_done * (1.0f / (float)ramp);
            reverb->gain_start += (reverb->gain_target - reverb->gain_start) * t;
            reverb->early_start += (reverb->early_target - reverb->early_start) * t;
        } else {
            reverb->gain_start = reverb->gain_target;
            reverb->early_start = reverb->early_target;
        }
        reverb->gain_target = reverb->gain;
        reverb->early_target = reverb->early_gain;
        reverb->ramp_done = 0;
    }
    float inv_ramp = ramp ? 1.0f / (float)ramp : 0.0f;

    uint32_t length = reverb->early_length;
    for (int i = 0; i < frames; i++) {
        uint32_t now = reverb->early_at;
        reverb->early[now] = in[i];
        float early_left = 0.0f, early_right = 0.0f, last = 0.0f;
        for (int k = 0; k < A3_REVERB_TAPS; k++) {
            uint32_t delay = reverb->tap_delay[k];
            last = reverb->early[now >= delay ? now - delay : now + length - delay];
            early_left += last * reverb->tap_left[k];
            early_right += last * reverb->tap_right[k];
        }
        float late_in = last * LATE_INPUT, late[2];
        for (int ch = 0; ch < 2; ch++) {
            float sum = 0.0f;
            for (int j = 0; j < A3_REVERB_COMBS; j++) {
                float *line = reverb->comb[ch][j];
                uint32_t at = reverb->comb_at[ch][j];
                float o = line[at];
                float store = o * keep + reverb->comb_store[ch][j] * damp;
                reverb->comb_store[ch][j] = store;
                line[at] = late_in + store * feedback[ch][j];
                reverb->comb_at[ch][j] = at + 1 == reverb->comb_length[ch][j] ? 0 : at + 1;
                sum += o;
            }
            for (int j = 0; j < A3_REVERB_ALLPASSES; j++) {
                float *line = reverb->allpass[ch][j];
                uint32_t at = reverb->allpass_at[ch][j];
                float b = line[at], o = b - sum;
                line[at] = sum + b * ALLPASS_FEEDBACK;
                reverb->allpass_at[ch][j] = at + 1 == reverb->allpass_length[ch][j] ? 0 : at + 1;
                sum = o;
            }
            late[ch] = sum;
        }
        float gain = reverb->gain_target, early = reverb->early_target;
        if (reverb->ramp_done < ramp) {
            float t = (float)(++reverb->ramp_done) * inv_ramp;
            gain = reverb->gain_start + (reverb->gain_target - reverb->gain_start) * t;
            early = reverb->early_start + (reverb->early_target - reverb->early_start) * t;
        }
        out[i * 2] += early * early_left + gain * late[0];
        out[i * 2 + 1] += early * early_right + gain * late[1];
        reverb->early_at = now + 1 == length ? 0 : now + 1;
    }
}

/* The step after k frames of the voice's ramp, 32.32. */
static uint64_t ramp_step(const a3_context *ctx, const a3_voice *voice, uint32_t k)
{
    if (k >= ctx->ramp_frames || voice->step_start == voice->step_target) return voice->step_target;
    int64_t delta = (int64_t)voice->step_target - (int64_t)voice->step_start;
    return (uint64_t)((int64_t)voice->step_start + delta * (int64_t)k / (int64_t)ctx->ramp_frames);
}

/* Where the voice's ramp is now (the values of the last frame it mixed). */
static void current_params(const a3_context *ctx, const a3_voice *voice, float *params)
{
    if (voice->ramp_done >= ctx->ramp_frames) {
        memcpy(params, voice->target, sizeof voice->target);
        return;
    }
    float t = (float)voice->ramp_done * (1.0f / (float)ctx->ramp_frames); /* as the mixing works it out */
    for (int k = 0; k < A3_PARAM_COUNT; k++) params[k] = voice->start[k] + (voice->target[k] - voice->start[k]) * t;
}

/* What the source asks for now: the gains, delays and head shadows of both ears, the low-pass coefficient, the
   send, and the step; and its importance to the voice limit. */
static void source_params(const a3_context *ctx, const a3_source *source, float *params, uint64_t *step,
                          float *importance)
{
    a3_listener placed = placed_listener(ctx, source);
    const a3_listener *listener = &placed;
    a3_vec3 to = sub(source->position, listener->position);
    float distance = sqrtf(dot(to, to));
    float gain = source->gain * listener->gain * distance_gain(source, distance);
    float occlusion = clamp_unit(source->occlusion);
    if (occlusion > 0.0f) gain *= pow_f(ctx->occlusion_gain, occlusion);
    params[A3_PARAM_LOWPASS] = lowpass_coefficient(ctx->sample_rate, hf_gain(ctx, source, distance));
    params[A3_PARAM_SEND] = 0.0f;
    if (ctx->reverb && source->reverb_send > 0.0f) { /* not faded by occlusion: the wall is between, the room is not */
        float room = 1.0f;
        if (ctx->reverb_rolloff != 0.0f) {
            a3_source fading = *source;
            fading.rolloff *= ctx->reverb_rolloff;
            room = distance_gain(&fading, distance);
        }
        params[A3_PARAM_SEND] = source->gain * listener->gain * source->reverb_send * room;
    }
    float loudest = fabsf(gain) > fabsf(params[A3_PARAM_SEND]) ? fabsf(gain) : fabsf(params[A3_PARAM_SEND]);
    float worth = (source->priority > 0.0f ? source->priority : 1.0f) * loudest;
    *importance = worth > 0.0f ? worth : 0.0f; /* NaN (infinity times 0) counts as silent */

    uint32_t rate = source->buffer->sample_rate ? source->buffer->sample_rate : ctx->sample_rate;
    double speed = (double)rate / (double)ctx->sample_rate * (source->pitch > 0.0f ? source->pitch : 1.0f) *
                   doppler(ctx, listener, source);
    if (!(speed >= A3_MIN_STEP)) speed = A3_MIN_STEP;
    if (speed > A3_MAX_STEP) speed = A3_MAX_STEP;
    *step = (uint64_t)(speed * 4294967296.0 + 0.5);

    params[A3_PARAM_DELAY_LEFT] = params[A3_PARAM_DELAY_RIGHT] = 0.0f;
    params[A3_PARAM_SHADOW_LEFT] = params[A3_PARAM_SHADOW_RIGHT] = 1.0f;
    if (stereo(source->buffer)) { /* each channel to its own side, not panned */
        params[A3_PARAM_GAIN_LEFT] = params[A3_PARAM_GAIN_RIGHT] = gain;
        return;
    }
    float pan = listener_pan(listener, source->position), behind = 0.0f;
    if (source->head_cues & A3_HEAD_SHADOW) {
        float lengths = sqrtf(dot(to, to) * dot(listener->forward, listener->forward));
        float ahead = lengths > 0.0f ? dot(to, listener->forward) / lengths : 0.0f;
        behind = ahead < 0.0f ? (ahead < -1.0f ? 1.0f : -ahead) : 0.0f;
    }
    if (distance < source->radius) { /* inside the source: its direction fades to the centre */
        pan *= distance / source->radius;
        behind *= distance / source->radius;
    }
    if (!source->head_cues) {
        float left, right;
        a3_pan_gains(pan, &left, &right);
        params[A3_PARAM_GAIN_LEFT] = gain * left;
        params[A3_PARAM_GAIN_RIGHT] = gain * right;
        return;
    }
    params[A3_PARAM_GAIN_LEFT] = params[A3_PARAM_GAIN_RIGHT] = gain * SQRT_HALF; /* as loud as panned ahead */
    if (source->head_cues & A3_HEAD_ITD) {
        float delay = itd_frames(ctx, pan);
        if (pan > 0.0f) params[A3_PARAM_DELAY_LEFT] = delay; /* on the right: the left ear hears it later */
        if (pan < 0.0f) params[A3_PARAM_DELAY_RIGHT] = delay;
    }
    if (source->head_cues & A3_HEAD_SHADOW) {
        float rear = 1.0f - A3_REAR_SHADOW * behind;
        params[A3_PARAM_SHADOW_LEFT] = shadow_gain(-pan) * rear; /* the left ear's axis is -right */
        params[A3_PARAM_SHADOW_RIGHT] = shadow_gain(pan) * rear;
    }
}

/* Starts the voice's ramp from where it is now towards params and step. */
static void aim(const a3_context *ctx, a3_voice *voice, const float *params, uint64_t step)
{
    current_params(ctx, voice, voice->start);
    /* The low-pass filter switching on: it has not been running, so it starts from the next frame (a sound that
       starts with it on starts from silence, which its zeroed state is). */
    if (voice->start[A3_PARAM_LOWPASS] == 1.0f && params[A3_PARAM_LOWPASS] != 1.0f) voice->prime = 1;
    voice->step_start = ramp_step(ctx, voice, voice->ramp_done);
    memcpy(voice->target, params, sizeof voice->target);
    voice->step_target = step;
    voice->ramp_done = 0;
}

/* What a voice without a place aims at: the source's parameters, silent. */
static void silence(float *params)
{
    params[A3_PARAM_GAIN_LEFT] = params[A3_PARAM_GAIN_RIGHT] = params[A3_PARAM_SEND] = 0.0f;
}

/* Once per mix call: (re)start, stop, and aim the ramp at what the source asks for now. */
static void prepare_voice(a3_context *ctx, int i)
{
    const a3_source *source = &ctx->sources[i];
    a3_voice *voice = &ctx->voices[i];
    if (source->play_count == 0 || !source->buffer || source->buffer->frame_count == 0) {
        memset(voice, 0, sizeof *voice);
        return;
    }
    if (voice->play_count != source->play_count) {
        memset(voice, 0, sizeof *voice);
        voice->play_count = source->play_count;
    }
    if (voice->finished) return;
    uint8_t cues = stereo(source->buffer) ? 0 : source->head_cues;
    if ((cues & A3_HEAD_SHADOW) && !(voice->head_cues & A3_HEAD_SHADOW))
        memset(voice->filter, 0, sizeof(float) * 4); /* the head shadow filters start from silence */
    voice->head_cues = cues;

    float params[A3_PARAM_COUNT];
    uint64_t step;
    source_params(ctx, source, voice->asked, &step, &voice->importance);
    memcpy(params, voice->asked, sizeof params);
    if (voice->state) silence(params); /* fading or virtual: only its delays, filters and step move on */
    if (!voice->started) { /* a sound that starts now starts where it is: no ramp up from silence */
        voice->started = 1;
        memcpy(voice->start, params, sizeof params);
        memcpy(voice->target, params, sizeof params);
        voice->step_start = voice->step_target = step;
        voice->ramp_done = ctx->ramp_frames;
    } else if (memcmp(params, voice->target, sizeof params) != 0 || step != voice->step_target) {
        aim(ctx, voice, params, step);
    }
}

/* Not heard in this block: virtual, or fading and already silent. */
static int silent(const a3_context *ctx, const a3_voice *voice)
{
    return voice->state == A3_VOICE_VIRTUAL || (voice->state == A3_VOICE_FADING && voice->ramp_done >= ctx->ramp_frames);
}

/* A voice that gets a place. One fading out turns back from where it is; one not heard fades in from silence at its
   delays, filters and step as they are, its filters starting afresh, or, if it has not played a frame yet, starts
   where it is, as any sound does. */
static void enter(const a3_context *ctx, a3_voice *voice)
{
    if (!voice->state) return;
    if (!silent(ctx, voice)) {
        voice->state = 0;
        aim(ctx, voice, voice->asked, voice->step_target);
        return;
    }
    voice->state = 0;
    memcpy(voice->start, voice->asked, sizeof voice->start);
    memcpy(voice->target, voice->asked, sizeof voice->target);
    if (voice->position == 0) {
        voice->step_start = voice->step_target;
        voice->ramp_done = ctx->ramp_frames;
        return;
    }
    silence(voice->start);
    voice->step_start = ramp_step(ctx, voice, voice->ramp_done);
    memset(voice->filter, 0, sizeof voice->filter);
    voice->prime = 1;
    voice->ramp_done = 0;
}

/* A voice that loses its place: it fades out, or, if it has not played a frame yet, goes quiet at once. */
static void leave(const a3_context *ctx, a3_voice *voice)
{
    if (voice->state) return;
    if (voice->position == 0) {
        voice->state = A3_VOICE_VIRTUAL;
        silence(voice->start);
        silence(voice->target);
        return;
    }
    float params[A3_PARAM_COUNT];
    memcpy(params, voice->asked, sizeof params);
    silence(params);
    voice->state = A3_VOICE_FADING;
    aim(ctx, voice, params, voice->step_target);
}

/* Whether voice a is worth more than voice b: more important, or as important and first. */
static int better(const a3_voice *voices, int32_t a, int32_t b)
{
    return voices[a].importance > voices[b].importance || (voices[a].importance == voices[b].importance && a < b);
}

/* Restores the heap (of count voices, the least worth at the root) below the place at. */
static void sift(a3_context *ctx, int count, int at)
{
    int32_t *heap = ctx->heap;
    for (;;) {
        int least = at, left = 2 * at + 1, right = left + 1;
        if (left < count && better(ctx->voices, heap[least], heap[left])) least = left;
        if (right < count && better(ctx->voices, heap[least], heap[right])) least = right;
        if (least == at) return;
        int32_t swap = heap[at];
        heap[at] = heap[least];
        heap[least] = swap;
        at = least;
    }
}

/* The voice limit's choice: the last_limit voices worth most get a place, the others lose theirs. */
static void choose(a3_context *ctx)
{
    int limit = ctx->last_limit, count = 0;
    for (int i = 0; i < ctx->source_count; i++) {
        a3_voice *voice = &ctx->voices[i];
        voice->chosen = 0;
        voice->chosen_importance = voice->importance;
        if (voice->play_count == 0 || voice->finished || !(voice->importance > 0.0f)) continue;
        if (count < limit) {
            ctx->heap[count++] = i;
            if (count == limit)
                for (int at = limit / 2 - 1; at >= 0; at--) sift(ctx, limit, at);
        } else if (better(ctx->voices, i, ctx->heap[0])) {
            ctx->heap[0] = i;
            sift(ctx, limit, 0);
        }
    }
    for (int j = 0; j < count; j++) ctx->voices[ctx->heap[j]].chosen = 1;
    for (int i = 0; i < ctx->source_count; i++) {
        a3_voice *voice = &ctx->voices[i];
        if (voice->play_count == 0 || voice->finished) continue;
        if (voice->chosen)
            enter(ctx, voice);
        else
            leave(ctx, voice);
    }
    ctx->reselect = 0;
}

/* frames frames of the buffer from the voice's cursor, sliding the gains along their ramp. */
static void mix_ramped(const a3_context *ctx, a3_voice *voice, const int16_t *samples, float *mix, int frames)
{
    float inv_ramp = 1.0f / (float)ctx->ramp_frames;
    float start_left = voice->start[A3_PARAM_GAIN_LEFT], start_right = voice->start[A3_PARAM_GAIN_RIGHT];
    float delta_left = voice->target[A3_PARAM_GAIN_LEFT] - start_left;
    float delta_right = voice->target[A3_PARAM_GAIN_RIGHT] - start_right;
    for (int i = 0; i < frames; i++) {
        float t = (float)(voice->ramp_done + 1 + (uint32_t)i) * inv_ramp;
        float s = (float)samples[i] * (1.0f / S16_SCALE);
        mix[i * 2] += s * (start_left + delta_left * t);
        mix[i * 2 + 1] += s * (start_right + delta_right * t);
    }
    voice->ramp_done += (uint32_t)frames;
}

static void mix_constant(const int16_t *samples, float left, float right, float *mix, int frames)
{
    for (int i = 0; i < frames; i++) {
        float s = (float)samples[i] * (1.0f / S16_SCALE);
        mix[i * 2] += s * left;
        mix[i * 2 + 1] += s * right;
    }
}

/* The same two for a stereo buffer: each channel at its own gain. */
static void mix_ramped_stereo(const a3_context *ctx, a3_voice *voice, const int16_t *samples, float *mix, int frames)
{
    float inv_ramp = 1.0f / (float)ctx->ramp_frames;
    float start_left = voice->start[A3_PARAM_GAIN_LEFT], start_right = voice->start[A3_PARAM_GAIN_RIGHT];
    float delta_left = voice->target[A3_PARAM_GAIN_LEFT] - start_left;
    float delta_right = voice->target[A3_PARAM_GAIN_RIGHT] - start_right;
    for (int i = 0; i < frames; i++) {
        float t = (float)(voice->ramp_done + 1 + (uint32_t)i) * inv_ramp;
        mix[i * 2] += (float)samples[i * 2] * (1.0f / S16_SCALE) * (start_left + delta_left * t);
        mix[i * 2 + 1] += (float)samples[i * 2 + 1] * (1.0f / S16_SCALE) * (start_right + delta_right * t);
    }
    voice->ramp_done += (uint32_t)frames;
}

static void mix_constant_stereo(const int16_t *samples, float left, float right, float *mix, int frames)
{
    for (int i = 0; i < frames; i++) {
        mix[i * 2] += (float)samples[i * 2] * (1.0f / S16_SCALE) * left;
        mix[i * 2 + 1] += (float)samples[i * 2 + 1] * (1.0f / S16_SCALE) * right;
    }
}

/* Mixes frames (up to A3_BLOCK_FRAMES) of one panned (or stereo) voice playing one buffer frame per output frame
   into the accumulator, advancing, looping or finishing it. */
static void mix_panned(const a3_context *ctx, const a3_source *source, a3_voice *voice, float *mix, int frames)
{
    const a3_buffer *buffer = source->buffer;
    int two = stereo(buffer);
    uint64_t cursor = voice->position >> 32;
    int done = 0;
    while (done < frames) {
        if (cursor >= buffer->frame_count) { /* the end, past it from the reading path, or a shorter buffer */
            if (!source->looping) {
                voice->finished = 1;
                break;
            }
            cursor %= buffer->frame_count;
            voice->wrapped = 1;
        }
        uint32_t left_in_buffer = buffer->frame_count - (uint32_t)cursor;
        int run = frames - done;
        if ((uint32_t)run > left_in_buffer) run = (int)left_in_buffer;
        const int16_t *samples = buffer->samples + (two ? cursor * 2 : cursor);
        float *out = mix + done * 2;

        int ramped = 0;
        if (voice->ramp_done < ctx->ramp_frames) {
            uint32_t ramp_left = ctx->ramp_frames - voice->ramp_done;
            ramped = (uint32_t)run < ramp_left ? run : (int)ramp_left;
            if (two)
                mix_ramped_stereo(ctx, voice, samples, out, ramped);
            else
                mix_ramped(ctx, voice, samples, out, ramped);
        }
        float left = voice->target[A3_PARAM_GAIN_LEFT], right = voice->target[A3_PARAM_GAIN_RIGHT];
        if (run > ramped && (left != 0.0f || right != 0.0f)) {
            if (two)
                mix_constant_stereo(samples + ramped * 2, left, right, out + ramped * 2, run - ramped);
            else
                mix_constant(samples + ramped, left, right, out + ramped * 2, run - ramped);
        }

        cursor += (uint32_t)run;
        done += run;
    }
    if (cursor >= buffer->frame_count && !source->looping) voice->finished = 1;
    voice->position = cursor << 32;
}

/* Fills a window with `frames` of the buffer's frames from frame `first` on: silence before the first frame
   (unless a loop has gone round) and after the last (unless it loops). A stereo buffer's right channel goes to the
   second half of the window. */
static void fill_window(float *window, const a3_source *source, const a3_voice *voice, int64_t first, int frames)
{
    const a3_buffer *buffer = source->buffer;
    int64_t count = buffer->frame_count, at = first;
    if (source->looping && (at >= count || (at < 0 && voice->wrapped))) at = (at % count + count) % count;
    if (stereo(buffer)) {
        float *right = window + A3_WINDOW_FRAMES;
        for (int i = 0; i < frames;) {
            if (at < 0 || at >= count) {
                window[i] = right[i] = 0.0f;
                i++;
                if (++at == count && source->looping) at = 0;
                continue;
            }
            int run = frames - i;
            if (run > count - at) run = (int)(count - at);
            const int16_t *samples = buffer->samples + at * 2;
            for (int j = 0; j < run; j++) {
                window[i + j] = (float)samples[j * 2] * (1.0f / S16_SCALE);
                right[i + j] = (float)samples[j * 2 + 1] * (1.0f / S16_SCALE);
            }
            i += run;
            at += run;
            if (at == count && source->looping) at = 0;
        }
        return;
    }
    for (int i = 0; i < frames;) {
        if (at < 0 || at >= count) { /* silence before the first frame, or after the last */
            window[i++] = 0.0f;
            if (++at == count && source->looping) at = 0;
            continue;
        }
        int run = frames - i; /* the frames up to the buffer's end, converted in one go */
        if (run > count - at) run = (int)(count - at);
        const int16_t *samples = buffer->samples + at;
        for (int j = 0; j < run; j++) window[i + j] = (float)samples[j] * (1.0f / S16_SCALE);
        i += run;
        at += run;
        if (at == count && source->looping) at = 0;
    }
}

/* The window read at offset (32.32 frames from its first), between two frames. The fraction is taken from the
   fixed-point offset, so it does not depend on where the window starts. */
static float A3_FLOATCALL read_window(const float *window, uint64_t offset)
{
    const float *at = window + (offset >> 32);
    float part = (float)((uint32_t)offset >> 8) * (1.0f / 16777216.0f);
    return at[0] + (at[1] - at[0]) * part;
}

/* A delay of `frames` output frames at a step, in buffer frames, 32.32. */
static uint64_t delay_at_step(float frames, uint64_t step)
{
    if (!(frames > 0.0f)) return 0;
    if (frames > (float)A3_MAX_DELAY_FRAMES) frames = (float)A3_MAX_DELAY_FRAMES;
    return (uint64_t)(int64_t)((double)frames * (double)step); /* below 2^41: as an int64, which converts faster */
}

/* One frame i of a general voice, inside GENERAL_VARIANT: reads the window (each ear at its delay with ITD), sends,
   filters and mixes, with the frame's parameters in the variables the loop around it sets. */
#define GENERAL_FRAME(ITD, SHADOW, LOWPASS, STEREO, SEND)                                                            \
    {                                                                                                                \
        uint64_t at = (uint64_t)((int64_t)positions[i] - origin);                                                    \
        float left, right, dry = 0.0f;                                                                               \
        if (ITD) {                                                                                                   \
            left = read_window(window, at - delay_left);                                                             \
            right = read_window(window, at - delay_right);                                                           \
            if (SEND) dry = whole ? window[base + i] : read_window(window, at);                                      \
        } else if (STEREO) {                                                                                         \
            left = whole ? window[base + i] : read_window(window, at);                                               \
            right = whole ? window_right[base + i] : read_window(window_right, at);                                  \
            dry = 0.5f * (left + right);                                                                             \
        } else {                                                                                                     \
            dry = left = right = whole ? window[base + i] : read_window(window, at);                                 \
        }                                                                                                            \
        if (SEND) send[i] += dry * send_gain;                                                                        \
        (void)dry;                                                                                                   \
        if (SHADOW) {                                                                                                \
            float y_left = shelf_left * left + tilt_left * in_left - a1 * out_left;                                  \
            float y_right = shelf_right * right + tilt_right * in_right - a1 * out_right;                            \
            in_left = left;                                                                                          \
            in_right = right;                                                                                        \
            left = out_left = y_left;                                                                                \
            right = out_right = y_right;                                                                             \
        }                                                                                                            \
        if (LOWPASS) { /* y = a x + (1 - a) y1: exactly x when a is 1 */                                             \
            if (prime) { /* switching on: from this frame, as if it had been running open */                         \
                low_left = left;                                                                                     \
                low_right = right;                                                                                   \
                prime = 0;                                                                                           \
            }                                                                                                        \
            if (separate) {                                                                                          \
                left = low_left = a * left + rest * low_left;                                                        \
                right = low_right = a * right + rest * low_right;                                                    \
            } else {                                                                                                 \
                left = right = low_left = low_right = a * left + rest * low_left;                                    \
            }                                                                                                        \
        }                                                                                                            \
        mix[i * 2] += left * gain_left;                                                                              \
        mix[i * 2 + 1] += right * gain_right;                                                                        \
    }

/*
 * The voices that read between frames: a step other than 1, head cues, the low-pass filter or the send. One variant
 * per set of them: ITD reads each ear at its own delay (times the step, in buffer frames), SHADOW runs each ear
 * through its head shadow filter, LOWPASS through the low-pass filter (just one for a mono voice without head cues,
 * whose ears hear the same), STEREO reads the two channels of a stereo buffer, one for each ear, and SEND adds the
 * sound as it is read (not delayed, not filtered; a stereo buffer's two channels averaged) to the reverb bus. The
 * head shadow filter is Brown and Duda's (1 + alpha s / 2w) / (1 + s / 2w), w = c / a, through the bilinear
 * transform: y = b0 x + b1 x1 - a1 y1 with g = rate a / c, b0 = (1 + alpha g) / (1 + g), b1 = (1 - alpha g) /
 * (1 + g), a1 = (1 - g) / (1 + g). Its gain is 1 at DC and alpha at Nyquist; b0 and b1 are linear in alpha, so
 * alpha ramps like the gains. Frame i plays at the worker's positions[i]; origin is where its window starts, 32.32;
 * whole: every frame is at a whole buffer frame, one after another, so the window is read without interpolating
 * (which would give the same). The frames still ramping work out the parameters they use; the rest use the targets,
 * worked out once.
 */
#define GENERAL_VARIANT(name, ITD, SHADOW, LOWPASS, STEREO, SEND)                                                    \
    static void name(const a3_context *ctx, a3_worker *worker, a3_voice *voice, float *mix, float *send, int frames,    \
                     int64_t origin, int whole)                                                                    \
    {                                                                                                              \
        float inv_ramp = ctx->ramp_frames ? 1.0f / (float)ctx->ramp_frames : 0.0f;                                 \
        float g = (float)ctx->sample_rate * ctx->listener.head_radius / ctx->speed_of_sound;                       \
        float b_one = 1.0f / (1.0f + g), b_alpha = g / (1.0f + g), a1 = (1.0f - g) / (1.0f + g);                   \
        float in_left = voice->filter[0], out_left = voice->filter[1];                                             \
        float in_right = voice->filter[2], out_right = voice->filter[3];                                           \
        float low_left = voice->filter[4], low_right = voice->filter[5];                                           \
        int prime = voice->prime, separate = ITD || SHADOW || STEREO; /* the ears may hear differently */          \
        const float *window = worker->window, *window_right = worker->window + A3_WINDOW_FRAMES;                   \
        const uint64_t *positions = worker->positions;                                                             \
        uint64_t base = (uint64_t)((int64_t)positions[0] - origin) >> 32; /* where a whole voice's frame 0 reads */ \
        const float *start = voice->start, *target = voice->target;                                                \
        float delta[A3_PARAM_COUNT];                                                                               \
        for (int j = 0; j < A3_PARAM_COUNT; j++) delta[j] = target[j] - start[j];                                  \
        uint32_t k = voice->ramp_done;                                                                             \
        int ramping = k < ctx->ramp_frames ? (ctx->ramp_frames - k < (uint32_t)frames ? (int)(ctx->ramp_frames - k)  \
                                                                                      : frames)                    \
                                           : 0;                                                                    \
        float gain_left, gain_right, send_gain = 0.0f, shelf_left = 0.0f, shelf_right = 0.0f, tilt_left = 0.0f;    \
        float tilt_right = 0.0f, a = 1.0f, rest = 0.0f;                                                            \
        uint64_t delay_left = 0, delay_right = 0;                                                                  \
        (void)b_one; (void)b_alpha; (void)a1; (void)window_right; (void)separate; (void)send; (void)base;          \
        (void)send_gain; (void)shelf_left; (void)shelf_right; (void)tilt_left; (void)tilt_right; (void)a;          \
        (void)rest; (void)delay_left; (void)delay_right;                                                           \
        int i = 0;                                                                                                 \
        for (; i < ramping; i++) {                                                                                 \
            float t = (float)(++k) * inv_ramp;                                                                     \
            gain_left = start[A3_PARAM_GAIN_LEFT] + delta[A3_PARAM_GAIN_LEFT] * t;                                 \
            gain_right = start[A3_PARAM_GAIN_RIGHT] + delta[A3_PARAM_GAIN_RIGHT] * t;                              \
            if (ITD) {                                                                                             \
                uint64_t step = positions[i + 1] - positions[i]; /* this frame's step */                           \
                delay_left = delay_at_step(start[A3_PARAM_DELAY_LEFT] + delta[A3_PARAM_DELAY_LEFT] * t, step);     \
                delay_right = delay_at_step(start[A3_PARAM_DELAY_RIGHT] + delta[A3_PARAM_DELAY_RIGHT] * t, step);  \
            }                                                                                                      \
            if (SHADOW) {                                                                                          \
                float shadow_l = (start[A3_PARAM_SHADOW_LEFT] + delta[A3_PARAM_SHADOW_LEFT] * t) * b_alpha;        \
                float shadow_r = (start[A3_PARAM_SHADOW_RIGHT] + delta[A3_PARAM_SHADOW_RIGHT] * t) * b_alpha;      \
                shelf_left = b_one + shadow_l;                                                                     \
                tilt_left = b_one - shadow_l;                                                                      \
                shelf_right = b_one + shadow_r;                                                                    \
                tilt_right = b_one - shadow_r;                                                                     \
            }                                                                                                      \
            if (LOWPASS) {                                                                                         \
                a = start[A3_PARAM_LOWPASS] + delta[A3_PARAM_LOWPASS] * t;                                         \
                rest = 1.0f - a;                                                                                   \
            }                                                                                                      \
            if (SEND) send_gain = start[A3_PARAM_SEND] + delta[A3_PARAM_SEND] * t;                                 \
            GENERAL_FRAME(ITD, SHADOW, LOWPASS, STEREO, SEND)                                                      \
        }                                                                                                          \
        gain_left = target[A3_PARAM_GAIN_LEFT];                                                                    \
        gain_right = target[A3_PARAM_GAIN_RIGHT];                                                                  \
        if (ITD) {                                                                                                 \
            delay_left = delay_at_step(target[A3_PARAM_DELAY_LEFT], voice->step_target);                           \
            delay_right = delay_at_step(target[A3_PARAM_DELAY_RIGHT], voice->step_target);                         \
        }                                                                                                          \
        if (SHADOW) {                                                                                              \
            float shadow_l = target[A3_PARAM_SHADOW_LEFT] * b_alpha, shadow_r = target[A3_PARAM_SHADOW_RIGHT] * b_alpha; \
            shelf_left = b_one + shadow_l;                                                                         \
            tilt_left = b_one - shadow_l;                                                                          \
            shelf_right = b_one + shadow_r;                                                                        \
            tilt_right = b_one - shadow_r;                                                                         \
        }                                                                                                          \
        if (LOWPASS) {                                                                                             \
            a = target[A3_PARAM_LOWPASS];                                                                          \
            rest = 1.0f - a;                                                                                       \
        }                                                                                                          \
        if (SEND) send_gain = target[A3_PARAM_SEND];                                                               \
        for (; i < frames; i++) GENERAL_FRAME(ITD, SHADOW, LOWPASS, STEREO, SEND)                                  \
        voice->ramp_done = k;                                                                                      \
        if (SHADOW) {                                                                                              \
            voice->filter[0] = in_left;                                                                            \
            voice->filter[1] = out_left;                                                                           \
            voice->filter[2] = in_right;                                                                           \
            voice->filter[3] = out_right;                                                                          \
        }                                                                                                          \
        if (LOWPASS) {                                                                                             \
            voice->filter[4] = low_left;                                                                           \
            voice->filter[5] = low_right;                                                                          \
            voice->prime = (uint8_t)prime;                                                                         \
        }                                                                                                          \
    }
GENERAL_VARIANT(mix_read, 0, 0, 0, 0, 0)
GENERAL_VARIANT(mix_read_itd, 1, 0, 0, 0, 0)
GENERAL_VARIANT(mix_read_shadow, 0, 1, 0, 0, 0)
GENERAL_VARIANT(mix_read_all, 1, 1, 0, 0, 0)
GENERAL_VARIANT(mix_read_lowpass, 0, 0, 1, 0, 0)
GENERAL_VARIANT(mix_read_itd_lowpass, 1, 0, 1, 0, 0)
GENERAL_VARIANT(mix_read_shadow_lowpass, 0, 1, 1, 0, 0)
GENERAL_VARIANT(mix_read_all_lowpass, 1, 1, 1, 0, 0)
GENERAL_VARIANT(mix_read_send, 0, 0, 0, 0, 1)
GENERAL_VARIANT(mix_read_itd_send, 1, 0, 0, 0, 1)
GENERAL_VARIANT(mix_read_shadow_send, 0, 1, 0, 0, 1)
GENERAL_VARIANT(mix_read_all_send, 1, 1, 0, 0, 1)
GENERAL_VARIANT(mix_read_lowpass_send, 0, 0, 1, 0, 1)
GENERAL_VARIANT(mix_read_itd_lowpass_send, 1, 0, 1, 0, 1)
GENERAL_VARIANT(mix_read_shadow_lowpass_send, 0, 1, 1, 0, 1)
GENERAL_VARIANT(mix_read_all_lowpass_send, 1, 1, 1, 0, 1)
GENERAL_VARIANT(mix_read_stereo, 0, 0, 0, 1, 0)
GENERAL_VARIANT(mix_read_stereo_lowpass, 0, 0, 1, 1, 0)
GENERAL_VARIANT(mix_read_stereo_send, 0, 0, 0, 1, 1)
GENERAL_VARIANT(mix_read_stereo_lowpass_send, 0, 0, 1, 1, 1)
#undef GENERAL_VARIANT
#undef GENERAL_FRAME

typedef void (*general_mixer)(const a3_context *ctx, a3_worker *worker, a3_voice *voice, float *mix, float *send,
                              int frames, int64_t origin, int whole);
/* by head cues (A3_HEAD_ITD 1, A3_HEAD_SHADOW 2), plus 4 with the low-pass filter, plus 8 with the send */
static const general_mixer mono_mixers[16] = {
    mix_read, mix_read_itd, mix_read_shadow, mix_read_all,
    mix_read_lowpass, mix_read_itd_lowpass, mix_read_shadow_lowpass, mix_read_all_lowpass,
    mix_read_send, mix_read_itd_send, mix_read_shadow_send, mix_read_all_send,
    mix_read_lowpass_send, mix_read_itd_lowpass_send, mix_read_shadow_lowpass_send, mix_read_all_lowpass_send
};
/* plus 1 with the low-pass filter, plus 2 with the send */
static const general_mixer stereo_mixers[4] = {
    mix_read_stereo, mix_read_stereo_lowpass, mix_read_stereo_send, mix_read_stereo_lowpass_send
};

/* Whether the low-pass filter runs in this block: it is closed, or opening. Once it is open again it stops (a
   filter that is open passes each frame exactly, so where in a block that happens does not change the output). */
static int lowpass_on(const a3_context *ctx, const a3_voice *voice)
{
    if (voice->target[A3_PARAM_LOWPASS] != 1.0f) return 1;
    return voice->ramp_done < ctx->ramp_frames && voice->start[A3_PARAM_LOWPASS] != 1.0f;
}

/* Whether the voice sends to the reverb in this block: it does, or its send is fading out. Once the send is 0 it
   stops (adding 0 to the bus changes nothing). */
static int send_on(const a3_context *ctx, const a3_voice *voice)
{
    if (voice->target[A3_PARAM_SEND] != 0.0f) return 1;
    return voice->ramp_done < ctx->ramp_frames && voice->start[A3_PARAM_SEND] != 0.0f;
}

/*
 * Works out where each of the next frames (up to A3_BLOCK_FRAMES) of a voice plays (positions) and how many
 * there are to play, which it returns, with the position after them and how far the ramp will have gone: a
 * non-looping voice stops right after its last buffer frame, or with head cues after exactly A3_HEAD_TAIL_FRAMES more
 * output frames, so where it stops does not depend on how the mixing is split.
 */
static int walk(const a3_context *ctx, uint64_t *positions, const a3_source *source, a3_voice *voice, int frames,
                uint64_t *next, uint32_t *ramped)
{
    uint64_t end = (uint64_t)source->buffer->frame_count << 32;
    if (source->looping && voice->position >= end) { /* gone round in the last block, or a shorter buffer swapped in */
        voice->position %= end;
        voice->wrapped = 1;
    }
    int head = (voice->head_cues & A3_HEAD_ALL) != 0;
    uint64_t position = voice->position;
    uint32_t k = voice->ramp_done, ramp = ctx->ramp_frames;

    /* The step ramp, step(k) = start + delta * k / ramp as ramp_step has it (rounded towards zero), walked frame by
       frame without dividing: the quotient and remainder of |delta| * k / ramp grow by those of |delta| / ramp. */
    uint64_t step = voice->step_target, magnitude = 0, quotient = 0, remainder = 0, add_quotient = 0, add_remainder = 0;
    int walking = k < ramp && voice->step_start != voice->step_target;
    int down = voice->step_target < voice->step_start;
    if (walking) {
        magnitude = down ? voice->step_start - voice->step_target : voice->step_target - voice->step_start;
        quotient = magnitude * k / ramp;
        remainder = magnitude * k % ramp;
        add_quotient = magnitude / ramp;
        add_remainder = magnitude % ramp;
    }
    int n = 0;
    /* A step that does not change, and every frame before the end (or looping): one add a frame. */
    if (!walking && (source->looping ||
                     (position < end && (end - 1 - position) / voice->step_target >= (uint64_t)(frames - 1)))) {
        step = voice->step_target;
        for (; n < frames; n++) {
            positions[n] = position;
            position += step;
        }
        k = k < ramp ? (ramp - k < (uint32_t)frames ? ramp : k + (uint32_t)frames) : k;
    }
    for (; n < frames; n++) {
        if (!source->looping && position >= end) {
            /* past the end: only silence is left (stopping here saves the work), or the head cues' tail */
            if (!head || voice->tail >= A3_HEAD_TAIL_FRAMES) break;
            voice->tail++;
        }
        positions[n] = position;
        if (k < ramp) {
            k++;
            if (walking) {
                quotient += add_quotient;
                remainder += add_remainder;
                if (remainder >= ramp) {
                    remainder -= ramp;
                    quotient++;
                }
                step = down ? voice->step_start - quotient : voice->step_start + quotient;
            }
        } else {
            step = voice->step_target;
        }
        position += step;
    }
    positions[n] = position;
    *next = position;
    *ramped = k;
    return n;
}

/* After walk: where the voice is now, and whether it has finished. */
static void walked(const a3_source *source, a3_voice *voice, uint64_t position, uint32_t k)
{
    uint64_t end = (uint64_t)source->buffer->frame_count << 32;
    voice->ramp_done = k;
    voice->position = position; /* a loop's position comes back round at the start of the next block */
    if (!source->looping && ((voice->head_cues & A3_HEAD_ALL) ? voice->tail >= A3_HEAD_TAIL_FRAMES : position >= end))
        voice->finished = 1;
}

/* A virtual voice: through the buffer as mix_general would take it, without a sound. While its step is not
   ramping, the whole block in one go, to the same position (the steps are whole numbers, 32.32), except in a
   head-cue tail. */
static void mix_virtual(const a3_context *ctx, a3_worker *worker, const a3_source *source, a3_voice *voice, int frames)
{
    uint64_t end = (uint64_t)source->buffer->frame_count << 32, step = voice->step_target;
    if (voice->ramp_done >= ctx->ramp_frames && source->looping) {
        if (voice->position >= end) {
            voice->position %= end;
            voice->wrapped = 1;
        }
        voice->position += step * (uint64_t)frames;
        return;
    }
    if (voice->ramp_done >= ctx->ramp_frames && !(voice->head_cues & A3_HEAD_ALL)) {
        if (voice->position < end) {
            uint64_t before_end = (end - voice->position + step - 1) / step; /* the frames it has left to play */
            voice->position += step * (before_end < (uint64_t)frames ? before_end : (uint64_t)frames);
        }
        if (voice->position >= end) voice->finished = 1;
        return;
    }
    uint64_t position;
    uint32_t k;
    walk(ctx, worker->positions, source, voice, frames, &position, &k);
    walked(source, voice, position, k);
}

/* Mixes frames (up to A3_BLOCK_FRAMES) of one voice that reads between frames: walks it, fills the window with the
   buffer frames its positions (and the delayed ear) read, and mixes. */
static void mix_general(const a3_context *ctx, a3_worker *worker, const a3_source *source, a3_voice *voice, float *mix,
                        float *send, int frames)
{
    uint64_t position;
    uint32_t k;
    int n = walk(ctx, worker->positions, source, voice, frames, &position, &k);
    if (n > 0) {
        /* the window: from the longest delay before the first frame to a frame after the last */
        uint64_t longest = 0;
        if (voice->head_cues & A3_HEAD_ITD) {
            float most = 0.0f;
            for (int j = A3_PARAM_DELAY_LEFT; j <= A3_PARAM_DELAY_RIGHT; j++) {
                if (voice->start[j] > most) most = voice->start[j];
                if (voice->target[j] > most) most = voice->target[j];
            }
            uint64_t fastest = voice->step_start > voice->step_target ? voice->step_start : voice->step_target;
            longest = (delay_at_step(most, fastest) >> 32) + 1;
        }
        int64_t first = (int64_t)(worker->positions[0] >> 32) - (int64_t)longest;
        int64_t last = (int64_t)(worker->positions[n - 1] >> 32) + 1;
        fill_window(worker->window, source, voice, first, (int)(last - first + 1));
        int64_t origin = first * (int64_t)FIXED_ONE;
        int lowpass = lowpass_on(ctx, voice), sending = send_on(ctx, voice);
        /* at whole frames one after another: a step of exactly 1 all through, from a whole frame */
        int whole = (uint32_t)worker->positions[0] == 0 && voice->step_target == FIXED_ONE &&
                    (voice->step_start == FIXED_ONE || voice->ramp_done >= ctx->ramp_frames);
        if (stereo(source->buffer))
            stereo_mixers[(lowpass ? 1 : 0) | (sending ? 2 : 0)](ctx, worker, voice, mix, send, n, origin, whole);
        else
            mono_mixers[(voice->head_cues & A3_HEAD_ALL) | (lowpass ? 4 : 0) | (sending ? 8 : 0)](ctx, worker, voice, mix,
                                                                                                 send, n, origin, whole);
    }

    walked(source, voice, position, k);
}

/* A voice plays the plain way while its step is exactly 1 for the whole block, it is at a whole frame, and it has no
   head cues, no low-pass filter and no reverb send. */
static int plain(const a3_context *ctx, const a3_voice *voice)
{
    int one = voice->step_target == FIXED_ONE && (voice->step_start == FIXED_ONE || voice->ramp_done >= ctx->ramp_frames);
    return one && (uint32_t)voice->position == 0 && !(voice->head_cues & A3_HEAD_ALL) && !lowpass_on(ctx, voice) &&
           !send_on(ctx, voice);
}

/* Mixes the block of voices first to first + count - 1 in voice order: into the block if the range starts at 0, into
   their lanes if not (and the context has them). */
void a3_block_mix(a3_context *ctx, a3_worker *worker, int first, int count)
{
    int frames = ctx->block, laned = first != 0 && ctx->lanes;
    for (int i = first; i < first + count && i < ctx->source_count; i++) {
        a3_voice *voice = &ctx->voices[i];
        const a3_source *source = &ctx->sources[i];
        if (voice->play_count == 0 || voice->finished) continue;
        if (voice->state && silent(ctx, voice)) {
            voice->state = A3_VOICE_VIRTUAL;
            mix_virtual(ctx, worker, source, voice, frames);
            continue;
        }
        float *mix = ctx->mix, *send = ctx->send;
        if (laned) { /* its lane starts silent: the sum of the lanes in order is the sum on one thread */
            mix = ctx->lanes + (size_t)i * A3_LANE_FLOATS;
            send = mix + A3_BLOCK_FRAMES * 2;
            memset(mix, 0, sizeof(float) * 2 * (size_t)frames);
            voice->lane = 1;
        }
        if (plain(ctx, voice)) {
            mix_panned(ctx, source, voice, mix, frames);
        } else {
            if (laned && send_on(ctx, voice)) {
                memset(send, 0, sizeof(float) * (size_t)frames);
                voice->lane = 3;
            }
            mix_general(ctx, worker, source, voice, mix, send, frames);
        }
    }
}

/* The next block: up to the next multiple of A3_BLOCK_FRAMES frames since a3_init, where the voice limit chooses
   again. */
int a3_block_begin(a3_context *ctx)
{
    int left = ctx->call_frames - ctx->call_done, room = A3_BLOCK_FRAMES - (int)(ctx->frame % A3_BLOCK_FRAMES);
    ctx->block = left < room ? left : room;
    if (ctx->block <= 0) return ctx->block = 0;
    if (ctx->last_limit && ctx->frame % A3_BLOCK_FRAMES == 0) choose(ctx);
    memset(ctx->mix, 0, sizeof(float) * 2 * (size_t)ctx->block);
    if (ctx->reverb) memset(ctx->send, 0, sizeof(float) * (size_t)ctx->block);
    return ctx->block;
}

/* The block's end: the lanes added in voice order, then the reverb bus. */
static void end_block(a3_context *ctx)
{
    int frames = ctx->block;
    if (ctx->lanes) {
        for (int i = 0; i < ctx->source_count; i++) {
            a3_voice *voice = &ctx->voices[i];
            if (!voice->lane) continue;
            const float *lane = ctx->lanes + (size_t)i * A3_LANE_FLOATS;
            for (int j = 0; j < frames * 2; j++) ctx->mix[j] += lane[j];
            if (voice->lane & 2)
                for (int j = 0; j < frames; j++) ctx->send[j] += lane[A3_BLOCK_FRAMES * 2 + j];
            voice->lane = 0;
        }
    }
    if (ctx->reverb) a3_reverb_process(ctx->reverb, ctx->send, ctx->mix, frames);
    ctx->frame += (uint64_t)frames;
}

void a3_block_end_float(a3_context *ctx, float *out)
{
    end_block(ctx);
    memcpy(out + (size_t)ctx->call_done * 2, ctx->mix, sizeof(float) * 2 * (size_t)ctx->block);
    ctx->call_done += ctx->block;
}

void a3_block_end_s16(a3_context *ctx, int16_t *out)
{
    end_block(ctx);
    int16_t *dst = out + (size_t)ctx->call_done * 2;
    for (int i = 0; i < ctx->block * 2; i++) {
        float v = floorf(ctx->mix[i] * S16_SCALE + 0.5f);
        dst[i] = (int16_t)(v >= 32767.0f ? 32767 : v <= -32768.0f ? -32768 : (int)v);
    }
    ctx->call_done += ctx->block;
}

/* Once per mix call: every voice aimed at what its source asks for, then the voice limit's choice if anything it
   depends on has changed (without a limit every voice plays). */
static void prepare(a3_context *ctx)
{
    if (ctx->ramp_frames > A3_MAX_RAMP_FRAMES) ctx->ramp_frames = A3_MAX_RAMP_FRAMES;
    int limit = ctx->max_voices > 0 && ctx->max_voices <= A3_MAX_VOICE_LIMIT ? ctx->max_voices : 0;
    if (limit != ctx->last_limit) {
        ctx->last_limit = limit;
        ctx->reselect = 1;
    }
    for (int i = 0; i < ctx->source_count; i++) {
        a3_voice *voice = &ctx->voices[i];
        uint32_t playing = voice->play_count;
        prepare_voice(ctx, i);
        if (voice->play_count != playing || voice->importance != voice->chosen_importance) ctx->reselect = 1;
        if (!limit) enter(ctx, voice);
    }
    if (!limit)
        ctx->reselect = 0;
    else if (ctx->reselect)
        choose(ctx);
}

void a3_mix_begin(a3_context *ctx, int frames)
{
    prepare(ctx);
    ctx->call_frames = frames > 0 ? frames : 0;
    ctx->call_done = 0;
    ctx->block = 0;
}

void a3_mix_float(a3_context *ctx, float *out, int frames)
{
    a3_mix_begin(ctx, frames);
    while (a3_block_begin(ctx) > 0) {
        a3_block_mix(ctx, &ctx->worker, 0, ctx->source_count);
        a3_block_end_float(ctx, out);
    }
}

void a3_mix_s16(a3_context *ctx, int16_t *out, int frames)
{
    a3_mix_begin(ctx, frames);
    while (a3_block_begin(ctx) > 0) {
        a3_block_mix(ctx, &ctx->worker, 0, ctx->source_count);
        a3_block_end_s16(ctx, out);
    }
}
