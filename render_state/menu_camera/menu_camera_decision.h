/* Game-independent, freestanding per-frame menu/camera split-render decision.
 *
 * Source-only C11 component: no game addresses, no native calls, no dynamic
 * allocation, no mutable global state, and no writes to game memory or
 * unreserved caller tail bytes. The caller owns McdState and supplies
 * explicitly serialized, bounded evidence snapshots and callbacks.
 *
 * Separation of concerns & incarnation binding:
 * - Lifecycle publication is caller-owned and never mutated by this module.
 * - Fullscreen veto is distinct from lifecycle publication.
 * - Incarnation identity (identity_gen) is an affirmative, caller-supplied,
 *   non-reused monotonic generation (> 0) covering all camera, owner, and
 *   lifecycle publication changes and retirements. It is distinct from
 *   evidence_seq (per-read monotonic counter) and boolean lifecycle_published.
 *   Unknown identities (missing MCD_EV_IDENTITY_VALID or identity_gen == 0)
 *   always fail closed. Identity is never derived from numeric addresses,
 *   phase, frame_id, or read counts.
 * - Who must attest identity_gen: the caller's serialized runtime coordinator
 *   must supply the current coherent identity_gen in McdEvidence, consume,
 *   finish, and effective-mode queries (or supply 0 / omit the validity bit
 *   when incarnation continuity cannot be affirmatively attested).
 * - Who must invalidate (advance) identity_gen: every writer or observer of
 *   camera creation/replacement/deletion, owner creation/slot-change/
 *   replacement/retirement, or lifecycle withdrawal/publication/re-publication
 *   must strictly increment identity_gen before any subsequent decision call.
 * - Render approval is one-shot (at most one mcd_consume_render per prepared
 *   frame) and bound to frame_id, exact captured_camera, lifecycle_published,
 *   and identity_gen.
 * - Same-frame effective mode (FULLSCREEN vs SPLIT) is distinct from the
 *   consumed render token and bound to frame_id, current_lifecycle_published,
 *   and current_identity_gen so later same-frame consumers (presentation, HUD,
 *   post-processing/effects) observe a consistent mode after render begins
 *   while rejecting stale frames and superseded incarnations.
 */
#ifndef MENU_CAMERA_DECISION_H
#define MENU_CAMERA_DECISION_H

#include <stddef.h>
#include <stdint.h>

#define MCD_MAX_EXCLUDED 8u

typedef struct {
    uint32_t base;
    uint32_t size;
} McdRange;

typedef struct {
    uint32_t ram_lo;          /* inclusive lower bound (> 0) */
    uint32_t ram_hi;          /* exclusive upper bound (> ram_lo) */
    uint32_t camera_align;    /* power of two, >= 4 */
    uint32_t camera_size;     /* full live camera object extent in bytes */
    uint32_t owner_align;     /* power of two, >= 4 */
    uint32_t owner_size;      /* full live owner object extent in bytes */
    uint32_t max_owner_slots; /* exclusive upper bound on owner_slot_index (>= 1) */
} McdBounds;

typedef struct {
    uint32_t expected_camera_type;    /* required live camera object type tag */
    uint32_t require_camera_aux_ptrs; /* nonzero => require valid distinct aux0/aux1 */
    uint32_t expected_target_group;   /* required gameplay owner target group (!= 0) */
    uint32_t gameplay_owner_mode;     /* sole owner mode permitted for split */
    uint32_t gameplay_camera_state;   /* sole camera state permitted for split */
    uint32_t min_gameplay_cam_mode;   /* inclusive minimum split camera mode */
    uint32_t max_gameplay_cam_mode;   /* inclusive maximum split camera mode */
    uint32_t fixed_point_cam_mode;    /* explicit non-gameplay fixed-point mode to veto */
    uint32_t cutout_cam_mode;         /* camera mode where cutout flag vetoes split */
    uint32_t cutout_active_value;     /* cutout flag value that vetoes split */
} McdPolicy;

/* Explicit presence/freshness bits for caller-supplied McdEvidence. */
#define MCD_EV_FRAME_VALID     ((uint32_t)(1u << 0)) /* frame_id and evidence_seq are fresh */
#define MCD_EV_LIFECYCLE_VALID ((uint32_t)(1u << 1)) /* lifecycle_published (0/1) was read coherently */
#define MCD_EV_PAUSE_VALID     ((uint32_t)(1u << 2)) /* pause_flags was read coherently */
#define MCD_EV_MANAGER_VALID   ((uint32_t)(1u << 3)) /* owner retirement / manager slot read coherently */
#define MCD_EV_OWNER_VALID     ((uint32_t)(1u << 4)) /* live owner fields read (forbidden when retired) */
#define MCD_EV_CAMERA_ID_VALID ((uint32_t)(1u << 5)) /* attested_camera header attested live */
#define MCD_EV_INIT_CAM_VALID  ((uint32_t)(1u << 6)) /* initial_main_camera read coherently */
#define MCD_EV_RENDER_STATE_OK ((uint32_t)(1u << 7)) /* outside-view / drain_error / dirty read coherently */
#define MCD_EV_FADE_SKIPPED    ((uint32_t)(1u << 8)) /* scene render was skipped this frame (e.g. full fade) */
#define MCD_EV_IDENTITY_VALID  ((uint32_t)(1u << 9)) /* identity_gen affirmatively attested (> 0) */

#define MCD_EV_ALL_KNOWN_FLAGS ((uint32_t)( \
    MCD_EV_FRAME_VALID | MCD_EV_LIFECYCLE_VALID | MCD_EV_PAUSE_VALID | \
    MCD_EV_MANAGER_VALID | MCD_EV_OWNER_VALID | MCD_EV_CAMERA_ID_VALID | \
    MCD_EV_INIT_CAM_VALID | MCD_EV_RENDER_STATE_OK | MCD_EV_FADE_SKIPPED | \
    MCD_EV_IDENTITY_VALID))

typedef struct {
    uint64_t frame_id;
    uint64_t evidence_seq;        /* strictly monotonic (> 0) per evidence read */
    uint64_t identity_gen;        /* non-reused monotonic (> 0) camera/owner/lifecycle incarnation */
    uint32_t flags;

    /* Lifecycle & render-state evidence (read-only; never mutated here). */
    uint32_t lifecycle_published; /* 0 = withdrawn, 1 = published; >1 invalid */
    uint32_t pause_flags;         /* 0 = unpaused; nonzero = paused */
    uint32_t active_view_outside; /* 1 = outside active view; 0 = nested/invalid */
    uint32_t drain_error;         /* 0 = healthy; nonzero = latched drain fault */
    uint32_t shadow_local_dirty;  /* 0 = no local-dirty flag, 1 = dirty split state */

    /* Incoming captured_camera object identity attestation (required on ALL
     * paths, including when owner_retired == 1 or no live owner is present).
     * attested_camera MUST equal the captured_camera passed to prepare/classify. */
    uint32_t attested_camera;       /* exact camera address attested by this read */
    uint32_t camera_alive;          /* 1 = live allocated object, 0 = not live */
    uint32_t camera_pending_delete; /* 0 = live, 1 = pending delete */
    uint32_t camera_type;           /* object type tag (must match policy) */
    uint32_t camera_raw;            /* backing allocation/raw identity pointer */
    uint32_t camera_aux0;           /* optional auxiliary sub-object pointer 0 */
    uint32_t camera_aux1;           /* optional auxiliary sub-object pointer 1 */

    /* Authoritative owner/manager evidence. When owner_retired == 1, caller MUST
     * NOT dereference the retired owner and MUST NOT set MCD_EV_OWNER_VALID. */
    uint32_t owner_retired;        /* 0 = not retired, 1 = retired/absent */
    uint32_t owner_slot_index;     /* selected slot index in manager */
    uint32_t owner_ptr;            /* selected owner address (0 if absent) */
    uint32_t authoritative_camera; /* camera address read from live owner */
    uint32_t owner_mode;           /* top-level owner mode */
    uint32_t owner_target_group;   /* owner target group address/id */
    uint32_t camera_state;         /* gameplay camera state */
    uint32_t camera_mode;          /* gameplay camera sub-mode */
    uint32_t cutout;               /* cutout flag */

    /* Initial main camera bound at split initialization (required match for split). */
    uint32_t initial_main_camera;

    /* Forbidden/non-main storage ranges that camera/owner must not overlap
     * (e.g., renderer state block, private per-view cameras, McdState). */
    uint32_t excluded_count;
    McdRange excluded[MCD_MAX_EXCLUDED];

    /* For each exact fullscreen shadow bank, set to this read's evidence_seq
     * only after independently verifying its binding, both drawing contexts,
     * full geometry and targets. Leave zero when unproved. A clear dirty flag,
     * restore return, or confirmation of the other bank is not evidence. */
    uint64_t fullscreen_bank_seq[2];
} McdEvidence;

typedef enum {
    MCD_MODE_FULLSCREEN = 0,
    MCD_MODE_SPLIT = 1
} McdEffectiveMode;

typedef enum {
    MCD_RENDER_REJECT = 0,
    MCD_RENDER_FULLSCREEN_ORIGINAL = 1,
    MCD_RENDER_SPLIT = 2
} McdRenderAction;

typedef enum {
    MCD_PHASE_IDLE = 0,
    MCD_PHASE_BEGUN = 1,
    MCD_PHASE_PREPARING = 2,
    MCD_PHASE_DRAINING = 3,
    MCD_PHASE_READY = 4,
    MCD_PHASE_RENDERING = 5,
    MCD_PHASE_PRESENTABLE = 6,
    MCD_PHASE_SKIPPED = 7,
    MCD_PHASE_FAILED = 8
} McdPhase;

typedef enum {
    MCD_OK = 0,
    MCD_ERR_INVALID_STATE = -1,
    MCD_ERR_BAD_CONFIG = -2,
    MCD_ERR_BAD_ARGUMENT = -3,
    MCD_ERR_STALE_FRAME = -4,
    MCD_ERR_STALE_EVIDENCE = -5,
    MCD_ERR_EVIDENCE_READ = -6,
    MCD_ERR_MISSING_EVIDENCE = -7,
    MCD_ERR_BAD_EVIDENCE = -8,
    MCD_ERR_CAMERA_EXTENT = -9,
    MCD_ERR_CAMERA_ALIAS = -10,
    MCD_ERR_CAMERA_IDENTITY = -11,
    MCD_ERR_OWNER_EXTENT = -12,
    MCD_ERR_OWNER_ALIAS = -13,
    MCD_ERR_CAMERA_MISMATCH = -14,
    MCD_ERR_RENDER_STATE = -15,
    MCD_ERR_RENDER_SKIPPED = -16,
    MCD_ERR_DRAIN_FAILED = -17,
    MCD_ERR_RESTORE_FAILED = -18,
    MCD_ERR_NOT_APPROVED = -19,
    MCD_ERR_ALREADY_CONSUMED = -20,
    MCD_ERR_LIFECYCLE_CHANGED = -21,
    MCD_ERR_REENTRANT = -22,
    MCD_ERR_IDENTITY_CHANGED = -23
} McdStatus;

typedef enum {
    MCD_REASON_NONE = 0,
    MCD_REASON_GAMEPLAY_SPLIT = 1,
    MCD_REASON_LIFECYCLE_WITHDRAWN = 2,
    MCD_REASON_NATIVE_PAUSE = 3,
    MCD_REASON_OWNER_RETIRED = 4,
    MCD_REASON_NO_OWNER = 5,
    MCD_REASON_INIT_CAMERA_MISMATCH = 6,
    MCD_REASON_TARGET_GROUP = 7,
    MCD_REASON_OWNER_MODE = 8,
    MCD_REASON_CAMERA_STATE = 9,
    MCD_REASON_FIXED_POINT_MODE = 10,
    MCD_REASON_CAMERA_MODE = 11,
    MCD_REASON_CUTOUT = 12,
    MCD_REASON_FADE_SKIPPED = 13,
    MCD_REASON_DRAIN_FAILED = 14,
    MCD_REASON_RESTORE_FAILED = 15,
    MCD_REASON_REJECTED = 16
} McdReason;

typedef struct {
    McdStatus status;
    McdEffectiveMode effective_mode;
    uint32_t veto; /* 1 = fullscreen veto active, 0 = split permitted */
    McdReason reason;
} McdClassification;

typedef struct {
    void *user;
    /* Synchronous, bounded, non-yielding read of current evidence snapshot.
     * MUST attest the precise captured_camera argument (setting
     * out->attested_camera = captured_camera with MCD_EV_CAMERA_ID_VALID),
     * including when owner_retired == 1 or no live owner exists, and MUST
     * produce a strictly increasing evidence_seq on every call.
     * Return nonzero on complete coherent read, 0 on failure. */
    int (*read_evidence)(void *user, uint32_t captured_camera, McdEvidence *out);
    /* May yield. Drains outstanding split work. Return 0 on success. */
    int (*drain)(void *user);
    /* Called ONLY with prior_split_fence_completed == 1 after verified drain
     * and post-drain fullscreen reclassification with unchanged incarnation.
     * Must not re-enter McdState and on success (return 0) must leave
     * fullscreen state clean (shadow_local_dirty == 0). Because a general
     * caller callback may yield, mcd_prepare_render re-reads fresh evidence
     * and re-verifies exact camera/owner/lifecycle/incarnation identity and
     * clean shadow state after restore_fullscreen returns. That result does
     * not attest either bank; the subsequent read must verify each. A native
     * implementation must still separately prove non-reentrancy and shadow
     * re-init safety. Return 0 on success. */
    int (*restore_fullscreen)(void *user, uint32_t prior_split_fence_completed);
} McdCallbacks;

typedef struct {
    uint32_t initialized;
    McdBounds bounds;
    McdPolicy policy;

    uint64_t frame_id;
    uint64_t last_evidence_seq;
    uint64_t max_identity_gen;
    McdPhase phase;
    uint32_t in_prepare;
    uint32_t reentrant_fault;

    /* One-shot render approval (cleared on consume, fade-skip, or any error). */
    uint32_t render_approved;
    uint32_t render_consumed;
    uint32_t approved_camera;
    uint32_t approved_lifecycle_published;
    uint64_t approved_identity_gen;
    McdEffectiveMode approved_mode;

    /* Distinct same-frame effective mode for post-render consumers (present,
     * HUD, effects), strictly bound to frame_id and effective_identity_gen,
     * and separate from lifecycle publication. */
    uint32_t effective_valid;
    uint32_t veto;
    uint64_t effective_identity_gen;
    McdEffectiveMode effective_mode;
    McdReason last_reason;
} McdState;

McdStatus mcd_init(McdState *st, const McdBounds *bounds, const McdPolicy *policy);

/* Optional frame-start fence: advances frame_id strictly monotonically,
 * invalidates any prior frame's approval, and fails closed to FULLSCREEN until
 * mcd_prepare_render and mcd_consume_render succeed for this frame_id. */
McdStatus mcd_begin_frame(McdState *st, uint64_t frame_id);

/* Explicitly record a skipped scene render (e.g. full-fade frame): advances
 * frame_id, clears any render approval, sets veto=1/FULLSCREEN for same-frame
 * later consumers, and prevents reusing any prior split approval. */
McdStatus mcd_note_render_skipped(McdState *st, uint64_t frame_id);

/* Frame-bound invalidation on a caller-observed fault:
 * - frame_id == 0 or frame_id < st->frame_id: stale; returns MCD_ERR_STALE_FRAME
 *   without erasing a valid newer frame's state/presentation.
 * - frame_id == st->frame_id: fails closed the current frame.
 * - frame_id > st->frame_id: advances st->frame_id to frame_id and marks it
 *   FAILED so subsequent prepare/consume/query for frame_id fail closed even
 *   when optional mcd_begin_frame was omitted. */
McdStatus mcd_invalidate_frame(McdState *st, uint64_t frame_id, McdReason reason);

/* Pure classification of one bounded evidence snapshot for captured_camera. */
McdStatus mcd_classify_evidence(
    const McdBounds *bounds,
    const McdPolicy *policy,
    const McdEvidence *ev,
    uint32_t captured_camera,
    McdClassification *out);

/* Pre-render preparation: validates fresh evidence, drains if dirty fullscreen,
 * re-reads strictly newer evidence after drain and after restore_fullscreen,
 * and verifies identical camera, owner, lifecycle, and incarnation across
 * yields. Fullscreen approval requires both bank confirmations on the final
 * clean read. Publishes a one-shot approval and same-frame decision state. */
McdStatus mcd_prepare_render(
    McdState *st,
    uint64_t frame_id,
    uint32_t captured_camera,
    const McdCallbacks *cb);

/* At-most-once render consumption: verifies exact frame_id, exact incoming
 * camera, exact current_lifecycle_published, and exact current_identity_gen;
 * clears the render approval immediately while exposing same-frame
 * effective_mode for later consumers. A rejected duplicate consume after
 * successful render -> finish (MCD_PHASE_PRESENTABLE) returns
 * MCD_ERR_ALREADY_CONSUMED with MCD_RENDER_REJECT while preserving the
 * successful same-frame presentation; mid-render duplicates fail closed. */
McdStatus mcd_consume_render(
    McdState *st,
    uint64_t frame_id,
    uint32_t incoming_camera,
    uint32_t current_lifecycle_published,
    uint64_t current_identity_gen,
    McdRenderAction *out_action);

/* Record completion of the consumed render pass, verifying exact frame_id and
 * current_identity_gen. render_ok == 0 or identity mismatch fails closed. */
McdStatus mcd_finish_render(
    McdState *st,
    uint64_t frame_id,
    uint64_t current_identity_gen,
    int render_ok);

/* Read-only query for later same-frame consumers (presentation, HUD, effects).
 * Always fails closed to MCD_MODE_FULLSCREEN if frame_id differs, state is not
 * in RENDERING/PRESENTABLE, veto is set, current_lifecycle_published != 1, or
 * current_identity_gen is 0 or differs from st->effective_identity_gen. */
McdEffectiveMode mcd_query_effective_mode(
    const McdState *st,
    uint64_t current_frame_id,
    uint32_t current_lifecycle_published,
    uint64_t current_identity_gen);

#endif
