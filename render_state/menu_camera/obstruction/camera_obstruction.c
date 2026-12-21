/* SPDX-License-Identifier: MIT */
#include "camera_obstruction.h"

#include <float.h>
#include <limits.h>

/* The little-endian R5900 single-float EABI keeps the ordinary normal
 * layout used below but has a finite exponent-255 range. Reject that
 * range here, just as we reject IEEE infinity and NaN encodings. */
#if defined(__mips__) && defined(_MIPS_ARCH_R5900) && defined(_MIPSEL) && \
    defined(__mips64) && defined(__mips_eabi) && defined(__mips_single_float)
enum { CAMERA_MAX_EXP = 129 };
#else
enum { CAMERA_MAX_EXP = 128 };
#endif
_Static_assert(CHAR_BIT == 8 && sizeof(float) == 4 && FLT_RADIX == 2 &&
               FLT_MANT_DIG == 24 && FLT_MIN_EXP == -125 &&
               FLT_MAX_EXP == CAMERA_MAX_EXP && FLT_EVAL_METHOD == 0,
               "unsupported camera float format");

typedef union {
    float value;
    uint32_t bits;
} CameraFloat;

static uint32_t bits(float value)
{
    return ((CameraFloat){.value = value}).bits;
}

static uint32_t magnitude_bits(float value)
{
    return bits(value) & UINT32_C(0x7fffffff);
}

static int supported_magnitude(uint32_t magnitude)
{
    return magnitude == 0 ||
           (magnitude >= UINT32_C(0x00800000) && magnitude < UINT32_C(0x7f800000));
}

static int coordinate(float value)
{
    /* Bound intermediate squares as well as rejecting unsupported encodings. */
    const uint32_t magnitude = magnitude_bits(value);
    return supported_magnitude(magnitude) && magnitude <= UINT32_C(0x4e800000); /* 2^30 */
}

static int valid_point(CameraPoint p)
{
    return coordinate(p.x) && coordinate(p.y) && coordinate(p.z);
}

static int same_endpoint(CameraPoint a, CameraPoint b)
{
    return bits(a.x) == bits(b.x) && bits(a.y) == bits(b.y) && bits(a.z) == bits(b.z);
}

static CameraPoint sub(CameraPoint a, CameraPoint b)
{
    return (CameraPoint){a.x - b.x, a.y - b.y, a.z - b.z};
}

static float dot(CameraPoint a, CameraPoint b)
{
    return (a.x * b.x + a.y * b.y) + a.z * b.z;
}

static uint32_t significand(uint32_t magnitude)
{
    return (magnitude & UINT32_C(0x007fffff)) | UINT32_C(0x00800000);
}

static uint64_t grid_units(uint32_t magnitude, int shift, int round_up)
{
    if (!magnitude) return 0;
    const uint32_t mantissa = significand(magnitude);
    if (shift >= 0) return (uint64_t)mantissa << shift;
    if (shift <= -24) return (unsigned)round_up;
    const uint32_t mask = (UINT32_C(1) << -shift) - 1;
    return (mantissa + (round_up ? mask : 0)) >> -shift;
}

static uint32_t lower_axis(float start, float end, int exponent, uint32_t limit)
{
    const uint32_t a = bits(start), b = bits(end);
    if (a == b) return 0;
    const uint32_t am = a & UINT32_C(0x7fffffff), bm = b & UINT32_C(0x7fffffff);
    const uint32_t hi = am > bm ? am : bm, lo = am > bm ? bm : am;
    const int hi_shift = (int)(hi >> 23) - exponent;
    /* A distinct value at this exponent is more than one minimum away,
     * even across a power-of-two boundary. This also bounds the left shifts. */
    if (hi_shift >= 25) return limit;
    const int lo_shift = (int)(lo >> 23) - exponent;
    const int same_sign = ((a ^ b) >> 31) == 0;
    const uint64_t hi_units = grid_units(hi, hi_shift, 0);
    const uint64_t lo_units = grid_units(lo, lo_shift, same_sign);
    const uint64_t lower = same_sign ?
        (hi_units > lo_units ? hi_units - lo_units : 0) : hi_units + lo_units;
    return lower >= limit ? limit : (uint32_t)lower;
}

static int meets_minimum(CameraPoint target, CameraPoint eye, float minimum)
{
    /* Use one ULP of minimum as the grid unit. Round each axis separation
     * inward and cap it at the exact 24-bit minimum. Squaring and summing
     * the three lower bounds stays below 2^50, without float rounding. */
    const uint32_t word = bits(minimum), limit = significand(word);
    const int exponent = (int)(word >> 23);
    const uint32_t x = lower_axis(target.x, eye.x, exponent, limit);
    const uint32_t y = lower_axis(target.y, eye.y, exponent, limit);
    const uint32_t z = lower_axis(target.z, eye.z, exponent, limit);
    return (uint64_t)x * x + (uint64_t)y * y + (uint64_t)z * z >= (uint64_t)limit * limit;
}

static CameraPoint along(CameraPoint start, CameraPoint ray, float fraction)
{
    return (CameraPoint){start.x + ray.x * fraction,
                         start.y + ray.y * fraction,
                         start.z + ray.z * fraction};
}

static float segment_length(float squared)
{
    /* Binary32 exponent-halving seed, then refine using only scalar floats. */
    const CameraFloat seed = {.bits = (bits(squared) >> 1) + UINT32_C(0x1fc00000)};
    float length = seed.value;
    for (unsigned i = 0; i < 4; ++i)
        length = 0.5f * (length + squared / length);
    return length;
}

CameraEyeResult camera_obstruction_eye(const CameraOrbitRequest *request,
                                       const CameraObstructionEvidence *evidence,
                                       CameraPoint *out)
{
    if (!request || !evidence || !out) return CAMERA_EYE_UNAVAILABLE;
    const CameraOrbitBinding *want = &request->binding;
    const CameraOrbitBinding *seen = &evidence->binding;
    if (!want->frame_id || !want->identity_gen || !want->actor_incarnation ||
        !want->camera_incarnation || want->view > 1 ||
        seen->frame_id != want->frame_id || seen->identity_gen != want->identity_gen ||
        seen->actor_incarnation != want->actor_incarnation ||
        seen->camera_incarnation != want->camera_incarnation || seen->view != want->view)
        return CAMERA_EYE_UNAVAILABLE;

    const CameraPoint target = request->segment.target, desired = request->segment.desired_eye;
    const float minimum = request->minimum_distance, hit_fraction = evidence->hit_fraction;
    const uint32_t hit_magnitude = magnitude_bits(hit_fraction);
    if (!valid_point(target) || !valid_point(desired) ||
        !same_endpoint(target, evidence->segment.target) ||
        !same_endpoint(desired, evidence->segment.desired_eye) ||
        !supported_magnitude(magnitude_bits(minimum)) ||
        !(minimum >= FLT_MIN && minimum <= 0x1p32f) ||
        !supported_magnitude(hit_magnitude))
        return CAMERA_EYE_UNAVAILABLE;

    const CameraPoint ray = sub(desired, target);
    const float squared = dot(ray, ray);
    if (squared < FLT_MIN) return CAMERA_EYE_UNAVAILABLE;
    if (evidence->result == CAMERA_SEGMENT_CLEAR && hit_magnitude == 0) {
        if (!meets_minimum(target, desired, minimum)) return CAMERA_EYE_UNAVAILABLE;
        *out = desired;
        return CAMERA_EYE_CLEAR;
    }
    if (evidence->result != CAMERA_SEGMENT_FIRST_HIT ||
        !(hit_fraction >= FLT_MIN && hit_fraction <= 1.0f))
        return CAMERA_EYE_UNAVAILABLE;

    const float length = segment_length(squared);
    const float hit_distance = hit_fraction * length;
    const float half_hit = 0.5f * hit_distance;
    const float clearance = half_hit < 0.1f ? half_hit : 0.1f;
    const float distance = hit_distance - clearance;
    const float fraction = distance / length;
    if (!(fraction > 0.0f && fraction < hit_fraction))
        return CAMERA_EYE_UNAVAILABLE;

    const CameraPoint eye = along(target, ray, fraction);
    const CameraPoint hit = along(target, ray, hit_fraction);
    const CameraPoint travel = sub(eye, target);
    const float progress = dot(travel, ray);
    /* Refuse near the hit plane rather than granting a forward epsilon.
     * This margin only covers roundoff in the projection comparison. */
    if (!valid_point(eye) ||
        !(progress > 0.0f && progress < (hit_fraction * squared) * (1.0f - 16.0f * FLT_EPSILON)) ||
        !meets_minimum(target, eye, minimum) ||
        (eye.x == hit.x && eye.y == hit.y && eye.z == hit.z))
        return CAMERA_EYE_UNAVAILABLE;

    *out = eye;
    return CAMERA_EYE_SHORTENED;
}
