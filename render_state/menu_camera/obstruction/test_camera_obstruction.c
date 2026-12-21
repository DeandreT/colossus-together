/* SPDX-License-Identifier: MIT */
#include "camera_obstruction.h"

#include <assert.h>
#include <float.h>
#include <math.h>
#include <stddef.h>

static const CameraPoint sentinel = {47.0f, -13.0f, 81.0f};

static CameraOrbitRequest requested(uint32_t view)
{
    return (CameraOrbitRequest){
        {220, 7, UINT64_C(0x100000021) + view, UINT64_C(0x200000040) + view, view},
        {{2, 4, -3}, {2, 4, 2}},
        0.25f
    };
}

static CameraObstructionEvidence checked(const CameraOrbitRequest *r, CameraSegmentResult result,
                                          float fraction)
{
    return (CameraObstructionEvidence){r->binding, r->segment, result, fraction};
}

static int same_point(CameraPoint a, CameraPoint b)
{
    return a.x == b.x && a.y == b.y && a.z == b.z;
}

static void refuse(const CameraOrbitRequest *r, const CameraObstructionEvidence *e)
{
    CameraPoint out = sentinel;
    assert(camera_obstruction_eye(r, e, &out) == CAMERA_EYE_UNAVAILABLE);
    assert(same_point(out, sentinel));
}

static void test_views_and_rays(void)
{
    for (uint32_t view = 0; view < 2; ++view) {
        CameraOrbitRequest r = requested(view);
        CameraObstructionEvidence e = checked(&r, CAMERA_SEGMENT_FIRST_HIT, 0.5f);
        CameraPoint eye = sentinel;
        assert(camera_obstruction_eye(&r, &e, &eye) == CAMERA_EYE_SHORTENED);
        assert(eye.x == 2 && eye.y == 4 && fabsf(eye.z + 0.6f) < 0.00001f);

        r.segment = (CameraOrbitSegment){{0, 0, -0.0f}, {3, 4, -0.0f}};
        e = checked(&r, CAMERA_SEGMENT_FIRST_HIT, 0.6f);
        assert(camera_obstruction_eye(&r, &e, &eye) == CAMERA_EYE_SHORTENED);
        assert(fabsf(eye.x - 1.74f) < 0.00001f && fabsf(eye.y - 2.32f) < 0.00001f);
        assert(fabsf(4 * eye.x - 3 * eye.y) < 0.00001f && eye.z == 0.0f);
        assert(r.segment.desired_eye.x == 3 && r.segment.desired_eye.y == 4);

        e = checked(&r, CAMERA_SEGMENT_CLEAR, 0.0f);
        assert(camera_obstruction_eye(&r, &e, &eye) == CAMERA_EYE_CLEAR);
        assert(same_point(eye, r.segment.desired_eye) && signbit(eye.z));
    }
}

static void test_bindings(void)
{
    const CameraOrbitRequest r = requested(1);
    CameraObstructionEvidence e = checked(&r, CAMERA_SEGMENT_CLEAR, 0.0f);
    --e.binding.frame_id;
    refuse(&r, &e);
    e.binding = r.binding;
    ++e.binding.identity_gen;
    refuse(&r, &e);
    e.binding = r.binding;
    e.binding.actor_incarnation -= UINT64_C(1) << 32;
    refuse(&r, &e);
    e.binding = r.binding;
    e.binding.camera_incarnation -= UINT64_C(1) << 32;
    refuse(&r, &e);
    e.binding = r.binding;
    e.binding.view = 0;
    refuse(&r, &e);
    e.binding = r.binding;
    e.segment.desired_eye.z += 1;
    refuse(&r, &e);
    e.segment = r.segment;
    e.segment.target.x += 1;
    refuse(&r, &e);
    refuse(&r, NULL);
    refuse(NULL, &e);
}

static void test_distance_bounds(void)
{
    CameraOrbitRequest r = requested(0);
    r.segment = (CameraOrbitSegment){{0, 0, 0}, {1, 0, 0}};
    r.minimum_distance = 0.0625f;
    CameraObstructionEvidence e = checked(&r, CAMERA_SEGMENT_FIRST_HIT, 0.125f);
    CameraPoint eye = sentinel;
    assert(camera_obstruction_eye(&r, &e, &eye) == CAMERA_EYE_SHORTENED);
    assert(same_point(eye, (CameraPoint){0.0625f, 0, 0}));
    r.minimum_distance = 0x1.000002p-4f;
    refuse(&r, &e);
    e.hit_fraction = 1.0f;
    assert(camera_obstruction_eye(&r, &e, &eye) == CAMERA_EYE_SHORTENED);
    assert(fabsf(eye.x - 0.9f) < 0.00001f);
    e.hit_fraction = 0;
    refuse(&r, &e);
    e.hit_fraction = 0x1.000002p0f;
    refuse(&r, &e);

    r.minimum_distance = 0.15f;
    r.segment = (CameraOrbitSegment){{0x1p20f, 0, 0}, {0x1p20f + 1.0f, 0, 0}};
    e = checked(&r, CAMERA_SEGMENT_FIRST_HIT, 0.27f);
    refuse(&r, &e); /* Nominal 0.17, but the rounded eye is only 0.125 away. */

    r.minimum_distance = 0.01f;
    r.segment = (CameraOrbitSegment){{0x1p24f, 0, 0}, {0x1p24f + 4.0f, 0, 0}};
    e = checked(&r, CAMERA_SEGMENT_FIRST_HIT, 0.125f);
    refuse(&r, &e); /* Rounds to target. */
    e.hit_fraction = 0.55f;
    refuse(&r, &e); /* Rounds to the same point as the hit. */

    r.minimum_distance = 2;
    r.segment = (CameraOrbitSegment){{0, 0, 0}, {1, 0, 0}};
    e = checked(&r, CAMERA_SEGMENT_CLEAR, 0);
    refuse(&r, &e);
    r.minimum_distance = 1;
    assert(camera_obstruction_eye(&r, &e, &eye) == CAMERA_EYE_CLEAR);
    assert(same_point(eye, r.segment.desired_eye));
}

static void test_loss_and_recovery(void)
{
    CameraOrbitRequest r = requested(1);
    CameraObstructionEvidence e = checked(&r, CAMERA_SEGMENT_FIRST_HIT, 0.5f);
    CameraPoint out;
    assert(camera_obstruction_eye(&r, &e, &out) == CAMERA_EYE_SHORTENED);
    const CameraPoint previous = out;
    CameraOrbitRequest lost = r;
    lost.binding.camera_incarnation = 0;
    assert(camera_obstruction_eye(&lost, &e, &out) == CAMERA_EYE_UNAVAILABLE);
    assert(same_point(out, previous));
    r.binding.frame_id++;
    r.binding.camera_incarnation++;
    refuse(&r, &e);
    e = checked(&r, CAMERA_SEGMENT_UNKNOWN, 0);
    refuse(&r, &e);
    e.result = CAMERA_SEGMENT_CLEAR;
    assert(camera_obstruction_eye(&r, &e, &out) == CAMERA_EYE_CLEAR);
    assert(same_point(out, r.segment.desired_eye));
}

static void test_returned_minimum(void)
{
    const float targets[] = {0x1.000002p-3f, 0x1p-3f, 0x1.fffffep-4f};
    const CameraPoint boundary_eye = {0x1.2p+0f, 0, 0};
    for (unsigned hit = 0; hit < 2; ++hit) {
        for (unsigned i = 0; i < sizeof(targets) / sizeof(targets[0]); ++i) {
            CameraOrbitRequest r = requested(hit);
            r.segment.target = (CameraPoint){targets[i], 0, 0};
            r.segment.desired_eye = hit ? (CameraPoint){0x1.1p+1f, 0, 0} : boundary_eye;
            r.minimum_distance = 1;
            const CameraObstructionEvidence e = checked(&r, hit ? CAMERA_SEGMENT_FIRST_HIT :
                                                       CAMERA_SEGMENT_CLEAR, hit ? 0x1.19999ap-1f : 0);
            if (i == 0) {
                refuse(&r, &e); /* Stored eye would be exactly 1 - 2^-26 away. */
            } else {
                CameraPoint eye = sentinel;
                assert(camera_obstruction_eye(&r, &e, &eye) ==
                       (hit ? CAMERA_EYE_SHORTENED : CAMERA_EYE_CLEAR));
                assert(same_point(eye, boundary_eye)); /* Exact minimum and just above. */
            }
        }
    }

    CameraOrbitRequest r = requested(0);
    r.segment = (CameraOrbitSegment){{10, -2, 4}, {13, 2, 4}};
    r.minimum_distance = 5;
    CameraObstructionEvidence e = checked(&r, CAMERA_SEGMENT_CLEAR, 0);
    CameraPoint eye = sentinel;
    assert(camera_obstruction_eye(&r, &e, &eye) == CAMERA_EYE_CLEAR);
    assert(same_point(eye, r.segment.desired_eye));
    r.minimum_distance = 0x1.400002p+2f;
    refuse(&r, &e);

    r.segment = (CameraOrbitSegment){{1, 2, 3}, {1.75f, 3, 3}};
    r.minimum_distance = 0.078125f; /* An exactly representable 3-4-5 triangle. */
    e = checked(&r, CAMERA_SEGMENT_FIRST_HIT, 0.125f);
    assert(camera_obstruction_eye(&r, &e, &eye) == CAMERA_EYE_SHORTENED);
    assert(same_point(eye, (CameraPoint){1.046875f, 2.0625f, 3}));
}

static void test_invalid_numbers(void)
{
    CameraOrbitRequest r = requested(0);
    CameraObstructionEvidence e = checked(&r, CAMERA_SEGMENT_FIRST_HIT, NAN);
    refuse(&r, &e);
    e.hit_fraction = INFINITY;
    refuse(&r, &e);
    e.hit_fraction = -0.1f;
    refuse(&r, &e);
    e.result = CAMERA_SEGMENT_CLEAR;
    e.hit_fraction = 0x1p-149f;
    refuse(&r, &e);
    e.result = (CameraSegmentResult)9;
    e.hit_fraction = 0;
    refuse(&r, &e);

    e = checked(&r, CAMERA_SEGMENT_CLEAR, 0);
    r.minimum_distance = INFINITY;
    refuse(&r, &e);
    r.minimum_distance = NAN;
    refuse(&r, &e);
    r.minimum_distance = -1;
    refuse(&r, &e);
    r = requested(0);
    r.segment.desired_eye.x = INFINITY;
    e = checked(&r, CAMERA_SEGMENT_CLEAR, 0);
    refuse(&r, &e);
    r.segment.desired_eye.x = NAN;
    e = checked(&r, CAMERA_SEGMENT_CLEAR, 0);
    refuse(&r, &e);
    r.segment.desired_eye = r.segment.target;
    e = checked(&r, CAMERA_SEGMENT_CLEAR, 0);
    refuse(&r, &e);
    r.binding.view = 2;
    e = checked(&r, CAMERA_SEGMENT_CLEAR, 0);
    refuse(&r, &e);
}

static void test_common_float_domain(void)
{
    const float subnormals[] = {0x1p-149f, -0x1.fffffcp-127f};
    for (unsigned i = 0; i < sizeof(subnormals) / sizeof(subnormals[0]); ++i) {
        CameraOrbitRequest r = requested(i);
        r.segment.target.x = subnormals[i];
        CameraObstructionEvidence e = checked(&r, CAMERA_SEGMENT_CLEAR, 0.0f);
        refuse(&r, &e);
        r = requested(i);
        r.segment.desired_eye.y = subnormals[i];
        e = checked(&r, CAMERA_SEGMENT_FIRST_HIT, 0.5f);
        refuse(&r, &e);
        r = requested(i);
        e = checked(&r, CAMERA_SEGMENT_FIRST_HIT, subnormals[i]);
        refuse(&r, &e);
        r.minimum_distance = subnormals[i];
        e = checked(&r, CAMERA_SEGMENT_CLEAR, 0.0f);
        refuse(&r, &e);
    }

    CameraOrbitRequest r = requested(0);
    r.segment = (CameraOrbitSegment){{FLT_MIN, 0.0f, 0.0f}, {-0.0f, 0.0f, 1.0f}};
    r.minimum_distance = FLT_MIN;
    CameraObstructionEvidence e = checked(&r, CAMERA_SEGMENT_CLEAR, -0.0f);
    CameraPoint eye = sentinel;
    assert(camera_obstruction_eye(&r, &e, &eye) == CAMERA_EYE_CLEAR);
    assert(same_point(eye, r.segment.desired_eye) && signbit(eye.x) && !signbit(eye.y));
    e.segment.desired_eye.x = 0.0f;
    refuse(&r, &e);

    /* All inputs are supported, but the shortened eye would have a
     * nonzero subnormal x component. Refuse before writing it. */
    e = checked(&r, CAMERA_SEGMENT_FIRST_HIT, 0.125f);
    refuse(&r, &e);
}

int main(void)
{
    test_views_and_rays();
    test_bindings();
    test_distance_bounds();
    test_loss_and_recovery();
    test_returned_minimum();
    test_invalid_numbers();
    test_common_float_domain();
    return 0;
}
