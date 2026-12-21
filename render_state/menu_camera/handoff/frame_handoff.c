#include "frame_handoff.h"

static int same_binding(const MchCopyBinding *a, const MchCopyBinding *b)
{
    return a->layout_id == b->layout_id && a->source_id == b->source_id &&
           a->source_generation == b->source_generation && a->mode == b->mode;
}

static int same_submission(const MchSubmission *a, const MchSubmission *b)
{
    return a->frame_id == b->frame_id && a->identity_gen == b->identity_gen &&
           a->submission_id == b->submission_id && a->build == b->build &&
           same_binding(&a->copy, &b->copy);
}

static int matches_source(const MchSubmission *submission, const MchSourceLease *lease)
{
    return lease->submission_id == submission->submission_id &&
           same_binding(&submission->copy, &lease->copy);
}

MchBuildMode mch_build_mode(const McdState *decision, uint64_t frame_id,
                            uint32_t lifecycle_published, uint64_t identity_gen)
{
    if (!decision || !decision->initialized || decision->in_prepare ||
        !frame_id || frame_id != decision->frame_id || lifecycle_published > 1u ||
        !identity_gen || identity_gen < decision->max_identity_gen) {
        return MCH_BUILD_UNKNOWN;
    }
    if (decision->phase == MCD_PHASE_SKIPPED) return MCH_BUILD_SKIPPED;
    if (!decision->effective_valid || identity_gen != decision->effective_identity_gen ||
        (decision->phase != MCD_PHASE_RENDERING && decision->phase != MCD_PHASE_PRESENTABLE)) {
        return MCH_BUILD_UNKNOWN;
    }
    if (mcd_query_effective_mode(decision, frame_id, lifecycle_published, identity_gen) == MCD_MODE_SPLIT) {
        return MCH_BUILD_SPLIT;
    }
    return decision->effective_mode == MCD_MODE_FULLSCREEN
               ? MCH_BUILD_FULLSCREEN : MCH_BUILD_UNKNOWN;
}

int mch_split_draw_copy_clear(const MchState *state, const McdState *decision,
                              uint64_t frame_id, uint32_t lifecycle_published,
                              uint64_t identity_gen, const MchSubmission *prior)
{
    if (!state || !decision || !frame_id || frame_id == UINT64_MAX ||
        state->phase != MCH_EMPTY || state->issued_lease_id ||
        decision->phase != MCD_PHASE_RENDERING ||
        mch_build_mode(decision, frame_id, lifecycle_published, identity_gen) != MCH_BUILD_SPLIT)
        return 0;
    if (!prior) return !state->last_submitted_frame && !state->last_attempt_id;
    return prior != &state->record && state->last_submitted_frame &&
           prior->identity_gen <= identity_gen &&
           prior->frame_id == frame_id - 1u && prior->frame_id == state->last_submitted_frame &&
           prior->submission_id == state->last_attempt_id &&
           same_submission(prior, &state->record);
}

MchStatus mch_reserve_submission(MchState *state, const McdState *decision,
                                 uint32_t lifecycle_published,
                                 const MchSubmission *candidate)
{
    McdEffectiveMode mode;
    MchBuildMode build;
    if (!state || !decision || !candidate) return MCH_BAD_ARGUMENT;
    if (state->phase != MCH_EMPTY) return MCH_BLOCKED;
    if (!candidate->frame_id || candidate->frame_id == UINT64_MAX ||
        candidate->frame_id != decision->frame_id ||
        candidate->frame_id <= state->last_submitted_frame) return MCH_WRONG_FRAME;
    if (!candidate->submission_id || candidate->submission_id <= state->last_attempt_id ||
        !candidate->copy.layout_id || !candidate->copy.source_id ||
        !candidate->copy.source_generation) return MCH_BAD_ARGUMENT;

    build = mch_build_mode(decision, candidate->frame_id, lifecycle_published,
                          candidate->identity_gen);
    if (build == MCH_BUILD_UNKNOWN ||
        (decision->phase != MCD_PHASE_PRESENTABLE && decision->phase != MCD_PHASE_SKIPPED)) {
        return MCH_UNPROVEN;
    }
    mode = build == MCH_BUILD_SPLIT ? MCD_MODE_SPLIT : MCD_MODE_FULLSCREEN;
    if (candidate->build != build || candidate->copy.mode != mode) return MCH_MISMATCH;

    state->record = *candidate;
    state->last_attempt_id = candidate->submission_id;
    state->phase = MCH_AWAIT_SUBMIT;
    return MCH_OK;
}

MchStatus mch_ack_submission(MchState *state, const MchSubmission *actual,
                             MchSubmitResult result)
{
    if (!state || !actual) return MCH_BAD_ARGUMENT;
    if (state->phase != MCH_AWAIT_SUBMIT) return MCH_BLOCKED;
    if (!same_submission(&state->record, actual)) return MCH_MISMATCH;
    switch (result) {
    case MCH_SUBMITTED:
        state->last_submitted_frame = state->record.frame_id;
        state->phase = MCH_PENDING_COPY;
        return MCH_OK;
    case MCH_PROVED_NOT_SUBMITTED:
        state->phase = MCH_EMPTY;
        return MCH_OK;
    case MCH_SUBMIT_UNKNOWN:
        return MCH_UNPROVEN;
    default:
        return MCH_BAD_ARGUMENT;
    }
}

static MchStatus begin_copy(MchState *state, uint64_t frame, uint64_t completed,
                             const MchSourceLease *retained, int slot_verified,
                             MchSubmission *out)
{
    if (state->phase != MCH_PENDING_COPY) return MCH_BLOCKED;
    if (!slot_verified || !completed || !retained->lease_id) return MCH_UNPROVEN;
    if (frame != state->record.frame_id + 1u) return MCH_WRONG_FRAME;
    if (completed != state->record.submission_id ||
        !matches_source(&state->record, retained)) return MCH_MISMATCH;

    *out = state->record;
    state->issued_lease_id = retained->lease_id;
    state->phase = MCH_AWAIT_COPY;
    return MCH_OK;
}

MchStatus mch_begin_copy(MchState *state, const MchCopyProof *proof,
                         MchSubmission *out)
{
    if (!state || !proof || !out) return MCH_BAD_ARGUMENT;
    return begin_copy(state, proof->handoff_frame_id, proof->completed_submission_id,
                      &proof->retained, proof->ordinary_copy == 1u, out);
}

MchStatus mch_begin_early_copy(MchState *state, const MchEarlyCopyGrant *grant,
                              const MchEarlyCopyCheck *check, MchSubmission *out)
{
    if (!state || !grant || !check || !out) return MCH_BAD_ARGUMENT;
    if (state->phase == MCH_PENDING_COPY && grant->identity_gen < state->record.identity_gen)
        return MCH_MISMATCH;
    const MchDisplayWindow *want = &grant->destination;
    const MchDisplayWindow *live = &check->destination;
    const int verified = grant->identity_gen != 0u && grant->lifecycle_published <= 1u &&
                         check->exclusive == 1u && check->scanout_safe == 1u &&
                         check->later_copy_suppressed == 1u && want->binding_id != 0u &&
                         want->incarnation != 0u && want->window_id != 0u &&
                         want->binding_id == live->binding_id &&
                         want->incarnation == live->incarnation && want->window_id == live->window_id;
    return begin_copy(state, grant->handoff_frame_id, grant->completed_submission_id,
                      &grant->retained, verified, out);
}

MchStatus mch_ack_copy(MchState *state, uint64_t handoff_frame_id,
                       const MchSourceLease *retained, uint32_t copy_complete)
{
    if (!state || !retained) return MCH_BAD_ARGUMENT;
    if (state->phase != MCH_AWAIT_COPY) return MCH_BLOCKED;
    if (handoff_frame_id != state->record.frame_id + 1u) return MCH_WRONG_FRAME;
    if (retained->lease_id != state->issued_lease_id ||
        !matches_source(&state->record, retained)) return MCH_MISMATCH;
    if (copy_complete != 1u) return MCH_UNPROVEN;

    state->issued_lease_id = 0u;
    state->phase = MCH_EMPTY;
    return MCH_OK;
}
