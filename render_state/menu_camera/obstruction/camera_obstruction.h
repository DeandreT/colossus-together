/* SPDX-License-Identifier: MIT */
#ifndef COOP_CAMERA_OBSTRUCTION_H
#define COOP_CAMERA_OBSTRUCTION_H

#include <stdint.h>

typedef struct {
    float x, y, z;
} CameraPoint;

typedef struct {
    uint64_t frame_id, identity_gen;
    uint64_t actor_incarnation, camera_incarnation;
    uint32_t view;
} CameraOrbitBinding;

typedef struct {
    CameraPoint target, desired_eye;
} CameraOrbitSegment;

typedef struct {
    CameraOrbitBinding binding;
    CameraOrbitSegment segment;
    float minimum_distance;
} CameraOrbitRequest;

typedef enum {
    CAMERA_SEGMENT_UNKNOWN = 0,
    CAMERA_SEGMENT_CLEAR,
    CAMERA_SEGMENT_FIRST_HIT
} CameraSegmentResult;

typedef struct {
    CameraOrbitBinding binding;
    CameraOrbitSegment segment;
    CameraSegmentResult result;
    float hit_fraction; /* FIRST_HIT: positive normal distance / length, <=1; CLEAR: zero. */
} CameraObstructionEvidence;

typedef enum {
    CAMERA_EYE_UNAVAILABLE = 0,
    CAMERA_EYE_CLEAR,
    CAMERA_EYE_SHORTENED
} CameraEyeResult;

/* The caller owns the current, valid requested orbit. Supply nonzero frame,
 * generation and never-reused actor/camera incarnation IDs for the actual
 * view (0 or 1). Keep them and the current orbit valid through use of the eye.
 * Evidence must come from a fresh check of the exact finite segment, with
 * its endpoints copied unchanged and the same independently verified
 * binding. CLEAR means the whole segment was positively cleared. FIRST_HIT
 * means the first verified obstruction on that segment from the target;
 * its reported fraction must not round past that obstruction.
 * A missing, uncertain or stale result never grants either. The helper does
 * not query scenery or prove the source, freshness or ownership of evidence.
 *
 * Coordinates use the ordinary normal/zero encodings common to IEEE binary32
 * and the little-endian R5900 single-float EABI. Reject nonzero subnormals and
 * exponent-255 inputs. Coordinates are bounded by +/-2^30; the squared
 * segment length must be normal. minimum_distance is a positive normal float
 * in world units. Both success paths must prove that minimum on the stored
 * eye coordinates, using a conservative bound. Unsupported eyes and those
 * whose distance cannot be certified are refused.
 * out must be separate writable eye storage. On refusal it is untouched;
 * do not update the camera or draw using it. On success use only this eye,
 * keeping the requested orbit, direction and up as supplied. */
CameraEyeResult camera_obstruction_eye(const CameraOrbitRequest *,
                                       const CameraObstructionEvidence *,
                                       CameraPoint *out);

#endif
