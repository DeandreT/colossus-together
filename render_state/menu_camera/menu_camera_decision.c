#include "menu_camera_decision.h"

static void zero_bytes(void *ptr, size_t n) {
    unsigned char *p = (unsigned char *)ptr;
    size_t i;
    for (i = 0u; i < n; ++i) {
        p[i] = 0u;
    }
}

static int is_power_of_two(uint32_t v) {
    return v != 0u && (v & (v - 1u)) == 0u;
}

static int valid_bounds(const McdBounds *b) {
    if (!b) return 0;
    if (b->ram_lo == 0u || b->ram_lo >= b->ram_hi) return 0;
    if (b->camera_align < 4u || !is_power_of_two(b->camera_align)) return 0;
    if (b->owner_align < 4u || !is_power_of_two(b->owner_align)) return 0;
    if (b->camera_size < 4u || b->owner_size < 4u) return 0;
    if (b->camera_size > b->ram_hi - b->ram_lo) return 0;
    if (b->owner_size > b->ram_hi - b->ram_lo) return 0;
    if (b->max_owner_slots == 0u) return 0;
    return 1;
}

static int valid_policy(const McdPolicy *p) {
    if (!p) return 0;
    if (p->expected_target_group == 0u) return 0;
    if (p->min_gameplay_cam_mode > p->max_gameplay_cam_mode) return 0;
    return 1;
}

static int valid_span(const McdBounds *b, uint32_t addr, uint32_t align, uint32_t size) {
    if (!b || !size || !is_power_of_two(align)) return 0;
    if (addr < b->ram_lo || addr >= b->ram_hi) return 0;
    if ((addr & (align - 1u)) != 0u) return 0;
    if (size > b->ram_hi - addr) return 0;
    return 1;
}

static int ranges_overlap(uint32_t a, uint32_t an, uint32_t b, uint32_t bn) {
    uint64_t a0 = (uint64_t)a;
    uint64_t a1 = a0 + (uint64_t)an;
    uint64_t b0 = (uint64_t)b;
    uint64_t b1 = b0 + (uint64_t)bn;
    return a0 < b1 && b0 < a1;
}

static int overlaps_excluded(const McdEvidence *ev, uint32_t addr, uint32_t size) {
    uint32_t i;
    for (i = 0u; i < ev->excluded_count; ++i) {
        if (ranges_overlap(addr, size, ev->excluded[i].base, ev->excluded[i].size)) {
            return 1;
        }
    }
    return 0;
}

static int has_live_owner(const McdBounds *b, const McdEvidence *ev) {
    return ev->owner_retired == 0u &&
           ev->owner_slot_index < b->max_owner_slots &&
           ev->owner_ptr != 0u;
}

static int same_incarnation_and_bindings(
    const McdBounds *bounds,
    const McdEvidence *a,
    const McdEvidence *b) {
    int a_owner, b_owner;

    if (a->identity_gen == 0u || a->identity_gen != b->identity_gen) return 0;
    if (a->lifecycle_published != b->lifecycle_published) return 0;

    /* Exact incoming camera identity and object data must remain unchanged. */
    if (a->attested_camera != b->attested_camera) return 0;
    if (a->camera_type != b->camera_type) return 0;
    if (a->camera_raw != b->camera_raw) return 0;
    if (a->camera_aux0 != b->camera_aux0) return 0;
    if (a->camera_aux1 != b->camera_aux1) return 0;

    /* Exact owner presence/retirement and owner identity must remain unchanged. */
    if (a->owner_retired != b->owner_retired) return 0;
    a_owner = has_live_owner(bounds, a);
    b_owner = has_live_owner(bounds, b);
    if (a_owner != b_owner) return 0;
    if (a_owner) {
        if (a->owner_slot_index != b->owner_slot_index) return 0;
        if (a->owner_ptr != b->owner_ptr) return 0;
        if (a->authoritative_camera != b->authoritative_camera) return 0;
        if (a->owner_target_group != b->owner_target_group) return 0;
    }

    if ((a->flags & MCD_EV_INIT_CAM_VALID) != 0u &&
        (b->flags & MCD_EV_INIT_CAM_VALID) != 0u &&
        a->initial_main_camera != b->initial_main_camera) {
        return 0;
    }
    return 1;
}

static void fail_closed(McdState *st, McdPhase phase, McdReason reason) {
    st->render_approved = 0u;
    st->approved_camera = 0u;
    st->approved_lifecycle_published = 0u;
    st->approved_identity_gen = 0u;
    st->approved_mode = MCD_MODE_FULLSCREEN;
    st->effective_valid = 0u;
    st->veto = 1u;
    st->effective_identity_gen = 0u;
    st->effective_mode = MCD_MODE_FULLSCREEN;
    st->phase = phase;
    st->last_reason = reason;
}

static int can_enter_frame(const McdState *st, uint64_t frame_id) {
    if (frame_id == 0u) return 0;
    if (st->phase == MCD_PHASE_BEGUN && frame_id == st->frame_id) return 1;
    return frame_id > st->frame_id;
}

static McdStatus classify_fail(McdClassification *out, McdStatus status) {
    out->status = status;
    out->effective_mode = MCD_MODE_FULLSCREEN;
    out->veto = 1u;
    out->reason = MCD_REASON_REJECTED;
    return status;
}

static McdStatus classify_full(McdClassification *out, McdReason reason) {
    out->status = MCD_OK;
    out->effective_mode = MCD_MODE_FULLSCREEN;
    out->veto = 1u;
    out->reason = reason;
    return MCD_OK;
}

static McdStatus classify_split(McdClassification *out) {
    out->status = MCD_OK;
    out->effective_mode = MCD_MODE_SPLIT;
    out->veto = 0u;
    out->reason = MCD_REASON_GAMEPLAY_SPLIT;
    return MCD_OK;
}

static McdStatus validate_render_state(const McdEvidence *ev) {
    if ((ev->flags & MCD_EV_RENDER_STATE_OK) == 0u) {
        return MCD_ERR_MISSING_EVIDENCE;
    }
    if (ev->active_view_outside > 1u || ev->shadow_local_dirty > 1u) {
        return MCD_ERR_BAD_EVIDENCE;
    }
    if (ev->active_view_outside != 1u || ev->drain_error != 0u) {
        return MCD_ERR_RENDER_STATE;
    }
    return MCD_OK;
}

McdStatus mcd_init(McdState *st, const McdBounds *bounds, const McdPolicy *policy) {
    if (!st) return MCD_ERR_INVALID_STATE;
    zero_bytes(st, sizeof(*st));
    if (!valid_bounds(bounds) || !valid_policy(policy)) {
        return MCD_ERR_BAD_CONFIG;
    }
    st->bounds = *bounds;
    st->policy = *policy;
    st->initialized = 1u;
    st->phase = MCD_PHASE_IDLE;
    st->veto = 1u;
    st->effective_mode = MCD_MODE_FULLSCREEN;
    st->approved_mode = MCD_MODE_FULLSCREEN;
    st->last_reason = MCD_REASON_NONE;
    return MCD_OK;
}

McdStatus mcd_begin_frame(McdState *st, uint64_t frame_id) {
    if (!st || !st->initialized) return MCD_ERR_INVALID_STATE;
    if (st->in_prepare != 0u) {
        st->reentrant_fault = 1u;
        return MCD_ERR_REENTRANT;
    }
    if (frame_id == 0u || frame_id <= st->frame_id) {
        fail_closed(st, MCD_PHASE_FAILED, MCD_REASON_REJECTED);
        return MCD_ERR_STALE_FRAME;
    }
    st->frame_id = frame_id;
    st->render_approved = 0u;
    st->render_consumed = 0u;
    st->approved_camera = 0u;
    st->approved_lifecycle_published = 0u;
    st->approved_identity_gen = 0u;
    st->approved_mode = MCD_MODE_FULLSCREEN;
    st->effective_valid = 0u;
    st->veto = 1u;
    st->effective_identity_gen = 0u;
    st->effective_mode = MCD_MODE_FULLSCREEN;
    st->phase = MCD_PHASE_BEGUN;
    st->last_reason = MCD_REASON_NONE;
    return MCD_OK;
}

McdStatus mcd_note_render_skipped(McdState *st, uint64_t frame_id) {
    if (!st || !st->initialized) return MCD_ERR_INVALID_STATE;
    if (st->in_prepare != 0u) {
        st->reentrant_fault = 1u;
        return MCD_ERR_REENTRANT;
    }
    if (!can_enter_frame(st, frame_id)) {
        fail_closed(st, MCD_PHASE_FAILED, MCD_REASON_REJECTED);
        return MCD_ERR_STALE_FRAME;
    }
    st->frame_id = frame_id;
    st->render_approved = 0u;
    st->render_consumed = 0u;
    st->approved_camera = 0u;
    st->approved_lifecycle_published = 0u;
    st->approved_identity_gen = 0u;
    st->approved_mode = MCD_MODE_FULLSCREEN;
    st->effective_valid = 1u;
    st->veto = 1u;
    st->effective_identity_gen = 0u;
    st->effective_mode = MCD_MODE_FULLSCREEN;
    st->phase = MCD_PHASE_SKIPPED;
    st->last_reason = MCD_REASON_FADE_SKIPPED;
    return MCD_OK;
}

McdStatus mcd_invalidate_frame(McdState *st, uint64_t frame_id, McdReason reason) {
    McdReason r = (reason == MCD_REASON_NONE) ? MCD_REASON_REJECTED : reason;
    if (!st || !st->initialized) return MCD_ERR_INVALID_STATE;
    if (st->in_prepare != 0u) {
        st->reentrant_fault = 1u;
        return MCD_ERR_REENTRANT;
    }
    /* An old or zero invalidation must never erase a valid newer frame. */
    if (frame_id == 0u || frame_id < st->frame_id) {
        return MCD_ERR_STALE_FRAME;
    }
    if (frame_id > st->frame_id) {
        /* Advance frame_id so frame N cannot subsequently prepare/consume even
         * when optional mcd_begin_frame(N) was omitted. */
        st->frame_id = frame_id;
        st->render_consumed = 0u;
    }
    fail_closed(st, MCD_PHASE_FAILED, r);
    return MCD_OK;
}

McdStatus mcd_classify_evidence(
    const McdBounds *bounds,
    const McdPolicy *policy,
    const McdEvidence *ev,
    uint32_t captured_camera,
    McdClassification *out) {
    uint32_t i;
    int live_owner_present = 0;

    if (!out) return MCD_ERR_BAD_ARGUMENT;
    classify_fail(out, MCD_ERR_BAD_ARGUMENT);
    if (!valid_bounds(bounds) || !valid_policy(policy)) {
        return classify_fail(out, MCD_ERR_BAD_CONFIG);
    }
    if (!ev) {
        return classify_fail(out, MCD_ERR_BAD_ARGUMENT);
    }
    if ((ev->flags & ~MCD_EV_ALL_KNOWN_FLAGS) != 0u) {
        return classify_fail(out, MCD_ERR_BAD_EVIDENCE);
    }
    if ((ev->flags & MCD_EV_FRAME_VALID) == 0u || ev->frame_id == 0u) {
        return classify_fail(out, MCD_ERR_STALE_FRAME);
    }
    if (ev->evidence_seq == 0u) {
        return classify_fail(out, MCD_ERR_STALE_EVIDENCE);
    }
    if ((ev->flags & MCD_EV_FADE_SKIPPED) != 0u) {
        return classify_fail(out, MCD_ERR_RENDER_SKIPPED);
    }
    if ((ev->flags & MCD_EV_IDENTITY_VALID) == 0u) {
        return classify_fail(out, MCD_ERR_MISSING_EVIDENCE);
    }
    if (ev->identity_gen == 0u) {
        return classify_fail(out, MCD_ERR_BAD_EVIDENCE);
    }
    if ((ev->flags & MCD_EV_LIFECYCLE_VALID) == 0u) {
        return classify_fail(out, MCD_ERR_MISSING_EVIDENCE);
    }
    if (ev->lifecycle_published > 1u ||
        ev->camera_alive > 1u ||
        ev->camera_pending_delete > 1u ||
        ev->owner_retired > 1u) {
        return classify_fail(out, MCD_ERR_BAD_EVIDENCE);
    }

    /* Validate excluded storage range table before any alias check. */
    if (ev->excluded_count > MCD_MAX_EXCLUDED) {
        return classify_fail(out, MCD_ERR_BAD_EVIDENCE);
    }
    for (i = 0u; i < ev->excluded_count; ++i) {
        uint32_t eb = ev->excluded[i].base;
        uint32_t en = ev->excluded[i].size;
        if (en == 0u || en > UINT32_MAX - eb) {
            return classify_fail(out, MCD_ERR_BAD_EVIDENCE);
        }
    }

    /* Validate full camera extent and non-alias on ALL paths (gameplay, pause,
     * withdrawn, no-owner, and retired-owner). */
    if (!valid_span(bounds, captured_camera, bounds->camera_align, bounds->camera_size)) {
        return classify_fail(out, MCD_ERR_CAMERA_EXTENT);
    }
    if (overlaps_excluded(ev, captured_camera, bounds->camera_size)) {
        return classify_fail(out, MCD_ERR_CAMERA_ALIAS);
    }

    /* Require live incoming camera object identity attested for the EXACT
     * captured_camera on ALL paths, including when there is no live owner. */
    if ((ev->flags & MCD_EV_CAMERA_ID_VALID) == 0u) {
        return classify_fail(out, MCD_ERR_MISSING_EVIDENCE);
    }
    if (ev->attested_camera != captured_camera) {
        return classify_fail(out, MCD_ERR_CAMERA_MISMATCH);
    }
    if (ev->camera_alive != 1u || ev->camera_pending_delete != 0u ||
        ev->camera_type != policy->expected_camera_type ||
        !valid_span(bounds, ev->camera_raw, 4u, 4u)) {
        return classify_fail(out, MCD_ERR_CAMERA_IDENTITY);
    }
    if (policy->require_camera_aux_ptrs != 0u) {
        if (!valid_span(bounds, ev->camera_aux0, 4u, 4u) ||
            !valid_span(bounds, ev->camera_aux1, 4u, 4u) ||
            ev->camera_aux0 == ev->camera_aux1) {
            return classify_fail(out, MCD_ERR_CAMERA_IDENTITY);
        }
    }

    /* Owner/manager status must be explicitly attested. Never dereference or
     * trust retired owners; enforce owner extent, non-alias, and exact
     * authoritative_camera == captured_camera whenever a live owner is present
     * (including paused and withdrawn paths). */
    if ((ev->flags & MCD_EV_MANAGER_VALID) == 0u) {
        return classify_fail(out, MCD_ERR_MISSING_EVIDENCE);
    }
    if (ev->owner_retired == 1u) {
        if ((ev->flags & MCD_EV_OWNER_VALID) != 0u) {
            /* Contract violation: retired owner must never be dereferenced. */
            return classify_fail(out, MCD_ERR_BAD_EVIDENCE);
        }
    } else if (has_live_owner(bounds, ev)) {
        live_owner_present = 1;
        if ((ev->flags & MCD_EV_OWNER_VALID) == 0u) {
            return classify_fail(out, MCD_ERR_MISSING_EVIDENCE);
        }
        if (!valid_span(bounds, ev->owner_ptr, bounds->owner_align, bounds->owner_size)) {
            return classify_fail(out, MCD_ERR_OWNER_EXTENT);
        }
        if (ranges_overlap(ev->owner_ptr, bounds->owner_size,
                           captured_camera, bounds->camera_size) ||
            overlaps_excluded(ev, ev->owner_ptr, bounds->owner_size)) {
            return classify_fail(out, MCD_ERR_OWNER_ALIAS);
        }
        if (!valid_span(bounds, ev->authoritative_camera,
                        bounds->camera_align, bounds->camera_size)) {
            return classify_fail(out, MCD_ERR_CAMERA_EXTENT);
        }
        if (ev->authoritative_camera != captured_camera) {
            return classify_fail(out, MCD_ERR_CAMERA_MISMATCH);
        }
    } else if ((ev->flags & MCD_EV_OWNER_VALID) != 0u) {
        /* Contradictory evidence: owner marked valid despite absent slot/ptr. */
        return classify_fail(out, MCD_ERR_BAD_EVIDENCE);
    }

    /* Lifecycle withdrawn: fullscreen only, never re-enable split. */
    if (ev->lifecycle_published == 0u) {
        return classify_full(out, MCD_REASON_LIFECYCLE_WITHDRAWN);
    }

    /* Published lifecycle requires fresh pause evidence. */
    if ((ev->flags & MCD_EV_PAUSE_VALID) == 0u) {
        return classify_fail(out, MCD_ERR_MISSING_EVIDENCE);
    }
    if (ev->pause_flags != 0u) {
        return classify_full(out, MCD_REASON_NATIVE_PAUSE);
    }
    if (ev->owner_retired == 1u) {
        return classify_full(out, MCD_REASON_OWNER_RETIRED);
    }
    if (!live_owner_present) {
        return classify_full(out, MCD_REASON_NO_OWNER);
    }

    /* Split requires verified initial main camera equality. */
    if ((ev->flags & MCD_EV_INIT_CAM_VALID) == 0u) {
        return classify_fail(out, MCD_ERR_MISSING_EVIDENCE);
    }
    if (!valid_span(bounds, ev->initial_main_camera,
                    bounds->camera_align, bounds->camera_size)) {
        return classify_fail(out, MCD_ERR_CAMERA_EXTENT);
    }
    if (overlaps_excluded(ev, ev->initial_main_camera, bounds->camera_size)) {
        return classify_fail(out, MCD_ERR_CAMERA_ALIAS);
    }
    if (ev->initial_main_camera != captured_camera) {
        return classify_full(out, MCD_REASON_INIT_CAMERA_MISMATCH);
    }

    /* Gameplay classification gates: target group, owner mode, camera state,
     * fixed-point mode, gameplay mode bounds, and cutout. */
    if (ev->owner_target_group != policy->expected_target_group) {
        return classify_full(out, MCD_REASON_TARGET_GROUP);
    }
    if (ev->owner_mode != policy->gameplay_owner_mode) {
        return classify_full(out, MCD_REASON_OWNER_MODE);
    }
    if (ev->camera_state != policy->gameplay_camera_state) {
        return classify_full(out, MCD_REASON_CAMERA_STATE);
    }
    if (ev->camera_mode == policy->fixed_point_cam_mode) {
        return classify_full(out, MCD_REASON_FIXED_POINT_MODE);
    }
    if (ev->camera_mode < policy->min_gameplay_cam_mode ||
        ev->camera_mode > policy->max_gameplay_cam_mode) {
        return classify_full(out, MCD_REASON_CAMERA_MODE);
    }
    if (ev->camera_mode == policy->cutout_cam_mode &&
        ev->cutout == policy->cutout_active_value) {
        return classify_full(out, MCD_REASON_CUTOUT);
    }

    return classify_split(out);
}

static McdStatus publish_ready(
    McdState *st,
    uint32_t captured_camera,
    const McdEvidence *ev,
    const McdClassification *cls) {
    /* The final read already established a nonzero, fresh evidence sequence. */
    if (cls->effective_mode == MCD_MODE_FULLSCREEN &&
        (ev->fullscreen_bank_seq[0] != ev->evidence_seq ||
         ev->fullscreen_bank_seq[1] != ev->evidence_seq)) {
        fail_closed(st, MCD_PHASE_FAILED, MCD_REASON_REJECTED);
        return MCD_ERR_MISSING_EVIDENCE;
    }
    st->veto = cls->veto;
    st->effective_mode = cls->effective_mode;
    st->effective_valid = 1u;
    st->effective_identity_gen = ev->identity_gen;
    st->approved_mode = cls->effective_mode;
    st->approved_camera = captured_camera;
    st->approved_lifecycle_published = ev->lifecycle_published;
    st->approved_identity_gen = ev->identity_gen;
    st->render_approved = 1u;
    st->render_consumed = 0u;
    st->phase = MCD_PHASE_READY;
    st->last_reason = cls->reason;
    return MCD_OK;
}

static McdStatus read_and_validate_step(
    McdState *st,
    uint64_t frame_id,
    uint32_t captured_camera,
    const McdCallbacks *cb,
    McdEvidence *ev_out,
    McdClassification *cls_out) {
    McdStatus status;

    zero_bytes(ev_out, sizeof(*ev_out));
    if (!cb->read_evidence(cb->user, captured_camera, ev_out)) {
        if (st->reentrant_fault != 0u) return MCD_ERR_REENTRANT;
        return MCD_ERR_EVIDENCE_READ;
    }
    if (st->reentrant_fault != 0u) {
        return MCD_ERR_REENTRANT;
    }
    if ((ev_out->flags & ~MCD_EV_ALL_KNOWN_FLAGS) != 0u) {
        return MCD_ERR_BAD_EVIDENCE;
    }
    if ((ev_out->flags & MCD_EV_FRAME_VALID) == 0u || ev_out->frame_id != frame_id) {
        return MCD_ERR_STALE_FRAME;
    }
    if (ev_out->evidence_seq == 0u || ev_out->evidence_seq <= st->last_evidence_seq) {
        return MCD_ERR_STALE_EVIDENCE;
    }
    st->last_evidence_seq = ev_out->evidence_seq;

    if ((ev_out->flags & MCD_EV_FADE_SKIPPED) != 0u) {
        return MCD_ERR_RENDER_SKIPPED;
    }
    if ((ev_out->flags & MCD_EV_IDENTITY_VALID) == 0u) {
        return MCD_ERR_MISSING_EVIDENCE;
    }
    if (ev_out->identity_gen == 0u) {
        return MCD_ERR_BAD_EVIDENCE;
    }
    if (ev_out->identity_gen < st->max_identity_gen) {
        return MCD_ERR_IDENTITY_CHANGED;
    }

    status = mcd_classify_evidence(&st->bounds, &st->policy, ev_out, captured_camera, cls_out);
    if (status != MCD_OK) {
        return status;
    }
    status = validate_render_state(ev_out);
    if (status != MCD_OK) {
        return status;
    }
    if (ev_out->identity_gen > st->max_identity_gen) {
        st->max_identity_gen = ev_out->identity_gen;
    }
    return MCD_OK;
}

static McdStatus record_fade_skip(McdState *st) {
    st->in_prepare = 0u;
    st->effective_valid = 1u;
    st->veto = 1u;
    st->effective_identity_gen = 0u;
    st->effective_mode = MCD_MODE_FULLSCREEN;
    st->phase = MCD_PHASE_SKIPPED;
    st->last_reason = MCD_REASON_FADE_SKIPPED;
    return MCD_ERR_RENDER_SKIPPED;
}

McdStatus mcd_prepare_render(
    McdState *st,
    uint64_t frame_id,
    uint32_t captured_camera,
    const McdCallbacks *cb) {
    McdEvidence ev1, ev2, ev3;
    McdClassification cls1, cls2, cls3;
    McdStatus status;
    int rc;

    if (!st || !st->initialized) return MCD_ERR_INVALID_STATE;
    if (st->in_prepare != 0u) {
        st->reentrant_fault = 1u;
        return MCD_ERR_REENTRANT;
    }

    /* Immediately invalidate any prior render approval before touching callbacks. */
    st->render_approved = 0u;
    st->render_consumed = 0u;
    st->approved_camera = 0u;
    st->approved_lifecycle_published = 0u;
    st->approved_identity_gen = 0u;
    st->approved_mode = MCD_MODE_FULLSCREEN;

    if (!can_enter_frame(st, frame_id)) {
        fail_closed(st, MCD_PHASE_FAILED, MCD_REASON_REJECTED);
        return MCD_ERR_STALE_FRAME;
    }
    st->frame_id = frame_id;
    st->effective_valid = 0u;
    st->veto = 1u;
    st->effective_identity_gen = 0u;
    st->effective_mode = MCD_MODE_FULLSCREEN;
    st->phase = MCD_PHASE_PREPARING;
    st->last_reason = MCD_REASON_NONE;
    st->reentrant_fault = 0u;

    if (!cb || !cb->read_evidence || !cb->drain || !cb->restore_fullscreen) {
        fail_closed(st, MCD_PHASE_FAILED, MCD_REASON_REJECTED);
        return MCD_ERR_BAD_ARGUMENT;
    }

    st->in_prepare = 1u;

    status = read_and_validate_step(st, frame_id, captured_camera, cb, &ev1, &cls1);
    if (status == MCD_ERR_RENDER_SKIPPED) return record_fade_skip(st);
    if (status != MCD_OK) {
        st->in_prepare = 0u;
        fail_closed(st, MCD_PHASE_FAILED, MCD_REASON_REJECTED);
        return status;
    }

    /* Split gameplay or clean fullscreen requires no drain/restore yield. */
    if (cls1.effective_mode == MCD_MODE_SPLIT || ev1.shadow_local_dirty == 0u) {
        st->in_prepare = 0u;
        return publish_ready(st, captured_camera, &ev1, &cls1);
    }

    /* Dirty fullscreen: drain (may yield), then mandatory post-yield re-read
     * with strictly newer evidence_seq and exact camera/owner/lifecycle/
     * incarnation binding checks against ev1. */
    st->phase = MCD_PHASE_DRAINING;
    rc = cb->drain(cb->user);
    if (st->reentrant_fault != 0u) {
        st->in_prepare = 0u;
        fail_closed(st, MCD_PHASE_FAILED, MCD_REASON_REJECTED);
        return MCD_ERR_REENTRANT;
    }
    if (rc != 0) {
        st->in_prepare = 0u;
        fail_closed(st, MCD_PHASE_FAILED, MCD_REASON_DRAIN_FAILED);
        return MCD_ERR_DRAIN_FAILED;
    }

    status = read_and_validate_step(st, frame_id, captured_camera, cb, &ev2, &cls2);
    if (status == MCD_ERR_RENDER_SKIPPED) return record_fade_skip(st);
    if (status != MCD_OK) {
        st->in_prepare = 0u;
        fail_closed(st, MCD_PHASE_FAILED, MCD_REASON_REJECTED);
        return status;
    }
    if (!same_incarnation_and_bindings(&st->bounds, &ev1, &ev2)) {
        st->in_prepare = 0u;
        fail_closed(st, MCD_PHASE_FAILED, MCD_REASON_REJECTED);
        return MCD_ERR_IDENTITY_CHANGED;
    }

    if (cls2.effective_mode == MCD_MODE_SPLIT) {
        /* Gameplay resumed during drain with unchanged incarnation & bindings:
         * skip fullscreen restore and approve SPLIT. */
        st->in_prepare = 0u;
        return publish_ready(st, captured_camera, &ev2, &cls2);
    }

    if (ev2.shadow_local_dirty != 0u) {
        rc = cb->restore_fullscreen(cb->user, 1u);
        if (st->reentrant_fault != 0u) {
            st->in_prepare = 0u;
            fail_closed(st, MCD_PHASE_FAILED, MCD_REASON_REJECTED);
            return MCD_ERR_REENTRANT;
        }
        if (rc != 0) {
            st->in_prepare = 0u;
            fail_closed(st, MCD_PHASE_FAILED, MCD_REASON_RESTORE_FAILED);
            return MCD_ERR_RESTORE_FAILED;
        }

        /* Re-verify identities, camera/owner bindings, lifecycle, render state,
         * and clean fullscreen banks afresh after restore_fullscreen returns. */
        status = read_and_validate_step(st, frame_id, captured_camera, cb, &ev3, &cls3);
        if (status == MCD_ERR_RENDER_SKIPPED) return record_fade_skip(st);
        if (status != MCD_OK) {
            st->in_prepare = 0u;
            fail_closed(st, MCD_PHASE_FAILED, MCD_REASON_REJECTED);
            return status;
        }
        if (!same_incarnation_and_bindings(&st->bounds, &ev1, &ev3)) {
            st->in_prepare = 0u;
            fail_closed(st, MCD_PHASE_FAILED, MCD_REASON_REJECTED);
            return MCD_ERR_IDENTITY_CHANGED;
        }
        if (cls3.effective_mode == MCD_MODE_FULLSCREEN && ev3.shadow_local_dirty != 0u) {
            st->in_prepare = 0u;
            fail_closed(st, MCD_PHASE_FAILED, MCD_REASON_RESTORE_FAILED);
            return MCD_ERR_RESTORE_FAILED;
        }

        st->in_prepare = 0u;
        return publish_ready(st, captured_camera, &ev3, &cls3);
    }

    st->in_prepare = 0u;
    return publish_ready(st, captured_camera, &ev2, &cls2);
}

McdStatus mcd_consume_render(
    McdState *st,
    uint64_t frame_id,
    uint32_t incoming_camera,
    uint32_t current_lifecycle_published,
    uint64_t current_identity_gen,
    McdRenderAction *out_action) {
    McdEffectiveMode mode;

    if (out_action) *out_action = MCD_RENDER_REJECT;
    if (!st || !st->initialized) return MCD_ERR_INVALID_STATE;
    if (st->in_prepare != 0u) {
        st->reentrant_fault = 1u;
        return MCD_ERR_REENTRANT;
    }
    if (!out_action) {
        if (st->phase != MCD_PHASE_PRESENTABLE) {
            fail_closed(st, MCD_PHASE_FAILED, MCD_REASON_REJECTED);
        }
        return MCD_ERR_BAD_ARGUMENT;
    }
    if (frame_id == 0u || frame_id != st->frame_id) {
        if (st->phase != MCD_PHASE_PRESENTABLE || frame_id > st->frame_id) {
            fail_closed(st, MCD_PHASE_FAILED, MCD_REASON_REJECTED);
        }
        return MCD_ERR_STALE_FRAME;
    }
    if (st->render_consumed != 0u) {
        /* Preserve valid same-frame presentation after render -> finish while
         * rejecting any second draw; fail closed on mid-render duplicate. */
        if (st->phase == MCD_PHASE_PRESENTABLE) {
            return MCD_ERR_ALREADY_CONSUMED;
        }
        fail_closed(st, MCD_PHASE_FAILED, MCD_REASON_REJECTED);
        return MCD_ERR_ALREADY_CONSUMED;
    }
    if (st->phase != MCD_PHASE_READY || st->render_approved == 0u) {
        fail_closed(st, MCD_PHASE_FAILED, MCD_REASON_REJECTED);
        return MCD_ERR_NOT_APPROVED;
    }
    if (current_lifecycle_published > 1u || current_identity_gen == 0u) {
        fail_closed(st, MCD_PHASE_FAILED, MCD_REASON_REJECTED);
        return MCD_ERR_BAD_EVIDENCE;
    }
    if (current_identity_gen != st->approved_identity_gen) {
        fail_closed(st, MCD_PHASE_FAILED, MCD_REASON_REJECTED);
        return MCD_ERR_IDENTITY_CHANGED;
    }
    if (current_lifecycle_published != st->approved_lifecycle_published) {
        fail_closed(st, MCD_PHASE_FAILED,
                    (current_lifecycle_published == 0u) ? MCD_REASON_LIFECYCLE_WITHDRAWN
                                                        : MCD_REASON_REJECTED);
        return MCD_ERR_LIFECYCLE_CHANGED;
    }
    if (incoming_camera == 0u || incoming_camera != st->approved_camera) {
        fail_closed(st, MCD_PHASE_FAILED, MCD_REASON_REJECTED);
        return MCD_ERR_CAMERA_MISMATCH;
    }

    mode = st->approved_mode;
    /* Consume the one-shot render token while exposing incarnation-bound
     * same-frame effective_mode for presentation, HUD, and effects. */
    st->render_approved = 0u;
    st->render_consumed = 1u;
    st->approved_camera = 0u;
    st->approved_lifecycle_published = 0u;
    st->approved_identity_gen = 0u;
    st->phase = MCD_PHASE_RENDERING;
    *out_action = (mode == MCD_MODE_SPLIT) ? MCD_RENDER_SPLIT
                                           : MCD_RENDER_FULLSCREEN_ORIGINAL;
    return MCD_OK;
}

McdStatus mcd_finish_render(
    McdState *st,
    uint64_t frame_id,
    uint64_t current_identity_gen,
    int render_ok) {
    if (!st || !st->initialized) return MCD_ERR_INVALID_STATE;
    if (st->in_prepare != 0u) {
        st->reentrant_fault = 1u;
        return MCD_ERR_REENTRANT;
    }
    if (frame_id == 0u || frame_id != st->frame_id || st->phase != MCD_PHASE_RENDERING) {
        if (st->phase != MCD_PHASE_PRESENTABLE || frame_id >= st->frame_id) {
            fail_closed(st, MCD_PHASE_FAILED, MCD_REASON_REJECTED);
        }
        return MCD_ERR_STALE_FRAME;
    }
    if (current_identity_gen == 0u) {
        fail_closed(st, MCD_PHASE_FAILED, MCD_REASON_REJECTED);
        return MCD_ERR_BAD_EVIDENCE;
    }
    if (current_identity_gen != st->effective_identity_gen) {
        fail_closed(st, MCD_PHASE_FAILED, MCD_REASON_REJECTED);
        return MCD_ERR_IDENTITY_CHANGED;
    }
    if (!render_ok) {
        fail_closed(st, MCD_PHASE_FAILED, MCD_REASON_DRAIN_FAILED);
        return MCD_ERR_RENDER_STATE;
    }
    st->phase = MCD_PHASE_PRESENTABLE;
    return MCD_OK;
}

McdEffectiveMode mcd_query_effective_mode(
    const McdState *st,
    uint64_t current_frame_id,
    uint32_t current_lifecycle_published,
    uint64_t current_identity_gen) {
    if (!st || !st->initialized || st->in_prepare != 0u) return MCD_MODE_FULLSCREEN;
    if (current_frame_id == 0u || current_frame_id != st->frame_id) return MCD_MODE_FULLSCREEN;
    if (st->effective_valid == 0u) return MCD_MODE_FULLSCREEN;
    if (st->phase != MCD_PHASE_RENDERING && st->phase != MCD_PHASE_PRESENTABLE) {
        return MCD_MODE_FULLSCREEN;
    }
    if (current_identity_gen == 0u || current_identity_gen != st->effective_identity_gen) {
        return MCD_MODE_FULLSCREEN;
    }
    if (st->veto != 0u || st->effective_mode != MCD_MODE_SPLIT) {
        return MCD_MODE_FULLSCREEN;
    }
    if (current_lifecycle_published != 1u) {
        return MCD_MODE_FULLSCREEN;
    }
    return MCD_MODE_SPLIT;
}
