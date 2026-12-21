#ifndef FRAME_HANDOFF_H
#define FRAME_HANDOFF_H

#include "menu_camera_decision.h"

typedef enum {
    MCH_BUILD_UNKNOWN = 0,
    MCH_BUILD_FULLSCREEN,
    MCH_BUILD_SPLIT,
    MCH_BUILD_SKIPPED
} MchBuildMode;

/* Opaque, nonzero IDs, never dereferenced. The layout ID names immutable
 * copy geometry and format. The source ID names the complete ordered source
 * set; its generation changes on replacement or reuse of any backing. */
typedef struct {
    uint64_t layout_id;
    uint64_t source_id;
    uint64_t source_generation;
    McdEffectiveMode mode;
} MchCopyBinding;

typedef struct {
    uint64_t frame_id;
    uint64_t identity_gen;
    uint64_t submission_id;
    MchBuildMode build;
    MchCopyBinding copy;
} MchSubmission;

/* The authority must retain the exact submitted image and binding, including
 * its contents, until this copy is known complete. A current lifecycle or a
 * still-mapped address is not this evidence. */
typedef struct {
    uint64_t submission_id;
    uint64_t lease_id;
    MchCopyBinding copy;
} MchSourceLease;

typedef struct {
    uint64_t handoff_frame_id;
    uint64_t completed_submission_id; /* Exact GPU completion; 0 if unproved. */
    MchSourceLease retained;
    uint32_t ordinary_copy;           /* 1 at the verified ordinary copy call. */
} MchCopyProof;

/* Opaque binding of the exact destination (including its extent and format)
 * and the specific display window. All three IDs must be nonzero. */
typedef struct {
    uint64_t binding_id;
    uint64_t incarnation;
    uint64_t window_id;
} MchDisplayWindow;

typedef struct {
    uint64_t handoff_frame_id;
    uint64_t identity_gen;            /* current N+1, not the retained frame's */
    uint64_t completed_submission_id;
    MchSourceLease retained;
    MchDisplayWindow destination;
    uint32_t lifecycle_published;
} MchEarlyCopyGrant;

/* Independent current attestation for this specific grant. The scheduler
 * must keep the destination exclusive, the scanout window safe through
 * copy, and the other display slot suppressed for this operation. */
typedef struct {
    MchDisplayWindow destination;
    uint32_t exclusive;
    uint32_t scanout_safe;
    uint32_t later_copy_suppressed;
} MchEarlyCopyCheck;

typedef enum {
    MCH_EMPTY = 0,
    MCH_AWAIT_SUBMIT,
    MCH_PENDING_COPY,
    MCH_AWAIT_COPY
} MchPhase;

/* Caller-owned. Start with {0} at a proven quiescent boundary. Treat fields
 * as read-only outside this module. Use one serialized owner; arguments and
 * outputs must not alias state. There is no live reset or release operation. */
typedef struct {
    MchSubmission record;
    uint64_t last_attempt_id;
    uint64_t last_submitted_frame;
    uint64_t issued_lease_id;
    MchPhase phase;
} MchState;

typedef enum {
    MCH_OK = 0,
    MCH_BAD_ARGUMENT = -1,
    MCH_BLOCKED = -2,
    MCH_UNPROVEN = -3,
    MCH_MISMATCH = -4,
    MCH_WRONG_FRAME = -5
} MchStatus;

typedef enum {
    MCH_SUBMIT_UNKNOWN = 0,
    MCH_SUBMITTED,
    MCH_PROVED_NOT_SUBMITTED
} MchSubmitResult;

/* Current CPU build only. Before consume, early HUD gets UNKNOWN, not a
 * fullscreen decision. This does not gate the early control helper.
 * SKIPPED is not a rendered scene. */
MchBuildMode mch_build_mode(const McdState *decision, uint64_t frame_id,
                            uint32_t lifecycle_published, uint64_t identity_gen);

/* Optional numeric gate inside each actual split draw, before reusing prior
 * source pages. Repeatable; no state change. Pass a separate frozen, actually
 * submitted prior (never &state->record), or NULL only at initial quiescence.
 * Caller verifies the live serialized state/decision pair and current bindings,
 * no intervening work, the actual copy lease and last read, allocation and
 * fresh scanout exclusion. This grants no rights and checks no packet bytes. */
int mch_split_draw_copy_clear(const MchState *, const McdState *, uint64_t frame_id,
                              uint32_t lifecycle_published, uint64_t identity_gen,
                              const MchSubmission *prior);

/* Reserve before the actual ordinary-path submission, after final packets and
 * source layout are known. Only a finished scene or an attested fade-only
 * output for a skipped scene may be reserved. Sample candidate.identity_gen
 * and lifecycle_published freshly together at reservation for the exact
 * current frame; never reuse cached build identity. Protect that frame and
 * its evidence through submission. This does not change the binding of an
 * older submitted frame. IDs must be non-reused and increasing; frame IDs
 * count consecutive scheduler passes, including skips. */
MchStatus mch_reserve_submission(MchState *state, const McdState *decision,
                                 uint32_t lifecycle_published,
                                 const MchSubmission *candidate);

/* Exact, authoritative result for the reserved attempt. Unknown keeps the
 * reservation blocked. A proved non-submission clears only that reservation. */
MchStatus mch_ack_submission(MchState *state, const MchSubmission *actual,
                             MchSubmitResult result);

/* Issue at most one copy at the following ordinary scheduler handoff,
 * requiring independent, matching GPU completion and retention evidence.
 * On success out names the immutable copy binding and frame; otherwise it
 * is untouched. The caller must keep the retention guarantee through copy. */
MchStatus mch_begin_copy(MchState *state, const MchCopyProof *proof,
                         MchSubmission *out);

/* Same source, completion, lease and one-copy rules as mch_begin_copy.
 * Only for a verified pre-build display slot, with the grant tied to fresh
 * N+1 identity/publication. Reject a grant older than the pending image's
 * identity. The caller enforces freshness and all exclusion; comparing the
 * grant and independent check cannot establish them. */
MchStatus mch_begin_early_copy(MchState *state, const MchEarlyCopyGrant *grant,
                              const MchEarlyCopyCheck *check, MchSubmission *out);

/* Record confirmed completion of that issued copy, including its last source
 * read. Any other result leaves the issued copy blocked; never retry a copy
 * on an unknown outcome. The record and acknowledgment IDs remain readable
 * after copy, until the next reservation. They confer no retention, access
 * or resource release rights. */
MchStatus mch_ack_copy(MchState *state, uint64_t handoff_frame_id,
                       const MchSourceLease *retained, uint32_t copy_complete);

#endif
