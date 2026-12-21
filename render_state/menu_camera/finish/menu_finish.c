#include "menu_finish.h"

enum {
    PASS_IDLE, PASS_ACTIVE, PASS_WORK_STARTED, PASS_HELD,
    PASS_WAIT_LATE, PASS_WAIT_COPY, PASS_WAIT_SUBMIT
};

typedef struct {
    MenuFinishState *state;
    const McdCallbacks *callbacks;
} PrepareCall;

static int read_evidence(void *user, uint32_t camera, McdEvidence *out)
{
    const PrepareCall *prepare = user;
    return prepare->callbacks->read_evidence(prepare->callbacks->user, camera, out);
}

static int prepare_drain(void *user)
{
    const PrepareCall *prepare = user;
    if (!prepare->callbacks->drain) return -1;
    prepare->state->busy = PASS_WORK_STARTED;
    return prepare->callbacks->drain(prepare->callbacks->user);
}

static int prepare_restore(void *user, uint32_t completed)
{
    const PrepareCall *prepare = user;
    /* mcd_prepare_render reaches restore only after the tracked drain. */
    if (!prepare->callbacks->restore_fullscreen) return -1;
    return prepare->callbacks->restore_fullscreen(prepare->callbacks->user, completed);
}

static int still_current(const MenuFinishCallbacks *calls, const LateHudFrame *frame)
{
    LateHudFrame now = {0};
    return calls->current(calls->user, &now) == 1 &&
           now.frame_id == frame->frame_id &&
           now.identity_gen == frame->identity_gen &&
           now.lifecycle_published == frame->lifecycle_published;
}

static int split_views(MenuFinishState *state, const MenuFinishCallbacks *calls,
                       const LateHudFrame *frame, uint32_t camera, LateHudAttempt *attempts)
{
    state->busy = PASS_WORK_STARTED;
    uint32_t index;
    for (index = 0; index < 2u; ++index) {
        LateHudView view = {0};
        if (calls->draw_view(calls->user, frame, camera, index, &view) != 1 ||
            view.frame_id != frame->frame_id || view.identity_gen != frame->identity_gen ||
            view.view != index || view.finish_window_open != 0u ||
            !still_current(calls, frame) ||
            calls->finish_view(calls->user, &view) != 1 || !still_current(calls, frame)) {
            return 0;
        }
        view.finish_window_open = 1u;
        LateHudAttempt *attempt = attempts ? &attempts[index] : NULL;
        late_hud_draw_recording(&state->hud, &state->decision, frame, &view, calls->hud, attempt);
        const int hud_bound = state->hud.attempted_frame == frame->frame_id &&
                              (state->hud.attempted_views & (1u << index)) != 0u;
        /* Close a confirmed finish even after a HUD veto, but let drain_view
         * independently verify ownership before touching the active view. */
        if (!still_current(calls, frame) || calls->drain_view(calls->user, &view) != 1 ||
            !still_current(calls, frame) || !hud_bound ||
            (attempt && attempt->snapshot.outcome == HUD_SNAPSHOT_MISSING)) {
            return 0;
        }
    }
    return 1;
}

static MchBuildMode build_frame(MenuFinishState *state, const MenuFinishCallbacks *calls,
                               const LateHudFrame *frame, uint32_t camera, uint32_t fade_skipped,
                               LateHudAttempt *attempts)
{
    McdState *decision = &state->decision;
    McdRenderAction action;

    if (fade_skipped) {
        return mcd_note_render_skipped(decision, frame->frame_id) == MCD_OK
                   ? MCH_BUILD_SKIPPED : MCH_BUILD_UNKNOWN;
    }

    PrepareCall context = {state, &calls->decision};
    const McdCallbacks prepare = {&context, calls->decision.read_evidence ? read_evidence : NULL,
                                  prepare_drain, prepare_restore};
    if (mcd_prepare_render(decision, frame->frame_id, camera, &prepare) != MCD_OK ||
        !still_current(calls, frame) ||
        mcd_consume_render(decision, frame->frame_id, camera, frame->lifecycle_published,
                           frame->identity_gen, &action) != MCD_OK) {
        return MCH_BUILD_UNKNOWN;
    }

    if (action == MCD_RENDER_SPLIT) {
        if (!calls->draw_view || !calls->finish_view || !calls->drain_view ||
            !calls->hud || !split_views(state, calls, frame, camera, attempts)) return MCH_BUILD_UNKNOWN;
    } else {
        if (action != MCD_RENDER_FULLSCREEN_ORIGINAL || !calls->draw_fullscreen)
            return MCH_BUILD_UNKNOWN;
        state->busy = PASS_WORK_STARTED;
        if (calls->draw_fullscreen(calls->user, frame, camera) != 1) return MCH_BUILD_UNKNOWN;
    }

    if (!still_current(calls, frame) ||
        mcd_finish_render(decision, frame->frame_id, frame->identity_gen, 1) != MCD_OK) {
        return MCH_BUILD_UNKNOWN;
    }
    return action == MCD_RENDER_SPLIT ? MCH_BUILD_SPLIT : MCH_BUILD_FULLSCREEN;
}

static int finish_late(MenuFinishState *state, const MenuFinishCallbacks *calls,
                       const LateHudFrame *frame, MchBuildMode build)
{
    if (build != MCH_BUILD_SPLIT && !calls->finish_outer) return 0;
    /* Even a fade-only pass may have staged packets by the late slot. */
    state->busy = PASS_WORK_STARTED;
    if (calls->late_packets(calls->user, frame, build) != 1 || !still_current(calls, frame))
        return 0;
    return build == MCH_BUILD_SPLIT ||
           (calls->finish_outer(calls->user, frame, build) == 1 && still_current(calls, frame));
}

static int copy_previous(MchState *handoff, const MenuFinishCallbacks *calls, uint64_t frame_id)
{
    MchCopyProof proof = {0};
    MchSubmission previous;
    if (handoff->phase == MCH_EMPTY) return 1;
    if (!calls->copy_proof || !calls->copy ||
        calls->copy_proof(calls->user, frame_id, &proof) != 1 ||
        mch_begin_copy(handoff, &proof, &previous) != MCH_OK) return 0;
    const uint32_t complete = calls->copy(calls->user, &previous, &proof.retained);
    return mch_ack_copy(handoff, frame_id, &proof.retained, complete) == MCH_OK;
}

static MenuFinishStatus copy_before_build(MenuFinishState *state, const MenuFinishCallbacks *calls,
                                          const LateHudFrame *frame, const MenuEarlyCopy *early)
{
    if (!early->grant || !early->verify || !early->copy) return MENU_FINISH_COPY_FAILED;
    const MchEarlyCopyGrant grant = *early->grant;
    MchEarlyCopyCheck check = {0};
    MchSubmission previous;
    if (grant.handoff_frame_id != frame->frame_id || grant.identity_gen != frame->identity_gen ||
        grant.lifecycle_published != frame->lifecycle_published ||
        early->verify(calls->user, &grant, &check) != 1 || !still_current(calls, frame) ||
        mch_begin_early_copy(&state->handoff, &grant, &check, &previous) != MCH_OK)
        return MENU_FINISH_COPY_FAILED;

    state->busy = PASS_WORK_STARTED;
    const uint32_t complete = early->copy(calls->user, &previous, &grant.retained,
                                          &check.destination);
    if (mch_ack_copy(&state->handoff, frame->frame_id, &grant.retained, complete) != MCH_OK)
        return MENU_FINISH_COPY_FAILED;
    if (!still_current(calls, frame)) {
        mcd_invalidate_frame(&state->decision, frame->frame_id, MCD_REASON_REJECTED);
        return MENU_FINISH_BUILD_FAILED;
    }
    return MENU_FINISH_OK;
}

static MenuFinishStatus enter_frame(MenuFinishState *state, const MenuFinishCallbacks *calls,
                                    uint64_t frame_id, const MenuEarlyCopy *early, LateHudFrame *frame)
{
    const int pending_copy = state->handoff.phase == MCH_PENDING_COPY;
    if (early && !pending_copy && early->grant) return MENU_FINISH_REFUSED;
    if (!pending_copy && mcd_begin_frame(&state->decision, frame_id) != MCD_OK)
        return MENU_FINISH_REFUSED;

    const int current = calls->current(calls->user, frame);
    if (pending_copy) {
        /* The entry guard already checked the exact N+1 copy window. */
        if (current == MENU_CURRENT_UNAVAILABLE && frame->frame_id == 0u &&
            frame->identity_gen == 0u && frame->lifecycle_published == 0u)
            return MENU_FINISH_NOT_READY;
        if (mcd_begin_frame(&state->decision, frame_id) != MCD_OK)
            return MENU_FINISH_REFUSED;
    }

    /* Fade-only submission can advance ownership without a scene read. */
    if (current != 1 || frame->frame_id != frame_id ||
        frame->identity_gen == 0u || frame->lifecycle_published > 1u ||
        (pending_copy && frame->identity_gen < state->handoff.record.identity_gen) ||
        (early && frame->identity_gen < state->decision.max_identity_gen)) {
        return MENU_FINISH_BUILD_FAILED;
    }

    return early && pending_copy ? copy_before_build(state, calls, frame, early) : MENU_FINISH_OK;
}

static int build_matches(const MenuFinishState *state, const LateHudFrame *frame, MchBuildMode build)
{
    return build != MCH_BUILD_UNKNOWN &&
           mch_build_mode(&state->decision, frame->frame_id, frame->lifecycle_published,
                          frame->identity_gen) == build;
}

static MenuFinishStatus submit_frame(MenuFinishState *state, const MenuFinishCallbacks *calls,
                                     const LateHudFrame *frame, MchBuildMode build)
{
    MchSubmission candidate = {0}, actual = {0};
    if (!still_current(calls, frame) ||
        calls->submission(calls->user, frame, build, &candidate) != 1 ||
        candidate.identity_gen != frame->identity_gen || !still_current(calls, frame) ||
        mch_reserve_submission(&state->handoff, &state->decision, frame->lifecycle_published,
                               &candidate) != MCH_OK) {
        return MENU_FINISH_SUBMIT_FAILED;
    }

    const MchSubmitResult result = calls->submit(calls->user, &candidate, &actual);
    if (mch_ack_submission(&state->handoff, &actual, result) != MCH_OK ||
        result != MCH_SUBMITTED) return MENU_FINISH_SUBMIT_FAILED;
    return MENU_FINISH_OK;
}

static int can_start(const MenuFinishState *state, const MenuFinishCallbacks *calls,
                     uint64_t frame_id, uint32_t camera, uint32_t fade_skipped)
{
    if (!state || !calls || !calls->current || !calls->late_packets ||
        !calls->submission || !calls->submit || !state->decision.initialized ||
        state->busy || !frame_id || frame_id == UINT64_MAX || fade_skipped > 1u ||
        (!fade_skipped && !camera) ||
        (state->decision.frame_id && frame_id != state->decision.frame_id + 1u) ||
        (state->handoff.phase != MCH_EMPTY &&
         (state->handoff.phase != MCH_PENDING_COPY ||
          frame_id != state->handoff.record.frame_id + 1u))) {
        return 0;
    }
    return 1;
}

static MenuFinishStatus end_call(MenuFinishState *state, MenuFinishStatus status)
{
    state->busy = status != MENU_FINISH_OK && state->busy == PASS_WORK_STARTED
                      ? PASS_HELD : PASS_IDLE;
    return status;
}

static void init_attempts(LateHudAttempt *attempts)
{
    if (!attempts) return;
    attempts[0] = (LateHudAttempt){0};
    attempts[1] = (LateHudAttempt){0};
}

static MenuFinishStatus finish_frame(MenuFinishState *state, uint64_t frame_id,
                                     uint32_t camera, uint32_t fade_skipped,
                                     const MenuFinishCallbacks *calls,
                                     const MenuEarlyCopy *early, LateHudAttempt *attempts)
{
    if (!can_start(state, calls, frame_id, camera, fade_skipped)) return MENU_FINISH_REFUSED;
    init_attempts(attempts);
    state->busy = PASS_ACTIVE;
    LateHudFrame frame = {0};
    const MenuFinishStatus status = enter_frame(state, calls, frame_id, early, &frame);
    if (status != MENU_FINISH_OK) return end_call(state, status);
    const MchBuildMode build = build_frame(state, calls, &frame, camera, fade_skipped, attempts);
    if (!build_matches(state, &frame, build) || !finish_late(state, calls, &frame, build)) {
        if (state->decision.phase != MCD_PHASE_FAILED)
            mcd_invalidate_frame(&state->decision, frame_id, MCD_REASON_REJECTED);
        return end_call(state, MENU_FINISH_BUILD_FAILED);
    }
    if (!early && !copy_previous(&state->handoff, calls, frame_id))
        return end_call(state, MENU_FINISH_COPY_FAILED);
    return end_call(state, submit_frame(state, calls, &frame, build));
}

MenuFinishStatus menu_finish_frame(MenuFinishState *state, uint64_t frame_id,
                                   uint32_t camera, uint32_t fade_skipped,
                                   const MenuFinishCallbacks *calls)
{
    return finish_frame(state, frame_id, camera, fade_skipped, calls, NULL, NULL);
}

MenuFinishStatus menu_finish_frame_checked_hud(MenuFinishState *state, uint64_t frame_id,
                                               uint32_t camera, uint32_t fade_skipped,
                                               const MenuFinishCallbacks *calls,
                                               LateHudAttempt attempts[2])
{
    if (!attempts) return MENU_FINISH_REFUSED;
    return finish_frame(state, frame_id, camera, fade_skipped, calls, NULL, attempts);
}

MenuFinishStatus menu_finish_frame_early_copy(MenuFinishState *state, uint64_t frame_id,
                                             uint32_t camera, uint32_t fade_skipped,
                                             const MenuFinishCallbacks *calls,
                                             const MenuEarlyCopy *early)
{
    if (!early) return MENU_FINISH_REFUSED;
    return finish_frame(state, frame_id, camera, fade_skipped, calls, early, NULL);
}

static MenuFinishStatus slots_begin(MenuFinishSlots *slots, MenuFinishState *state,
                                    uint64_t frame_id, uint32_t camera, uint32_t fade_skipped,
                                    const MenuFinishCallbacks *calls, const MenuEarlyCopy *early,
                                    MenuSlotOwner owns, LateHudAttempt *attempts)
{
    if (!slots || slots->state || !owns || !can_start(state, calls, frame_id, camera, fade_skipped))
        return MENU_FINISH_REFUSED;
    state->busy = PASS_ACTIVE;
    slots->state = state; /* Reserve the continuation against callback reentry. */
    LateHudFrame frame = {0};
    MenuFinishStatus status = enter_frame(state, calls, frame_id, early, &frame);
    if (status == MENU_FINISH_OK) {
        init_attempts(attempts);
        const MchBuildMode build = build_frame(state, calls, &frame, camera, fade_skipped, attempts);
        if (build_matches(state, &frame, build)) {
            slots->calls = calls;
            slots->owns = owns;
            slots->frame = frame;
            slots->build = build;
            slots->early = early != NULL;
            state->busy = PASS_WAIT_LATE;
            return MENU_FINISH_MORE;
        }
        if (state->decision.phase != MCD_PHASE_FAILED)
            mcd_invalidate_frame(&state->decision, frame_id, MCD_REASON_REJECTED);
        status = MENU_FINISH_BUILD_FAILED;
    }
    slots->state = NULL;
    return end_call(state, status);
}

MenuFinishStatus menu_finish_slots_begin(MenuFinishSlots *slots, MenuFinishState *state,
                                         uint64_t frame_id, uint32_t camera, uint32_t fade_skipped,
                                         const MenuFinishCallbacks *calls, const MenuEarlyCopy *early,
                                         MenuSlotOwner owns)
{
    return slots_begin(slots, state, frame_id, camera, fade_skipped, calls, early, owns, NULL);
}

MenuFinishStatus menu_finish_slots_begin_checked_hud(
    MenuFinishSlots *slots, MenuFinishState *state, uint64_t frame_id, uint32_t camera,
    uint32_t fade_skipped, const MenuFinishCallbacks *calls, const MenuEarlyCopy *early,
    MenuSlotOwner owns, LateHudAttempt attempts[2])
{
    if (!attempts) return MENU_FINISH_REFUSED;
    return slots_begin(slots, state, frame_id, camera, fade_skipped, calls, early, owns, attempts);
}

static int waiting(const MenuFinishSlots *slots, uint64_t frame_id)
{
    return slots && slots->state && slots->state->busy >= PASS_WAIT_LATE &&
           slots->state->busy <= PASS_WAIT_SUBMIT && slots->frame.frame_id == frame_id;
}

static void hold_slots(MenuFinishSlots *slots)
{
    MenuFinishState *state = slots->state;
    mcd_invalidate_frame(&state->decision, slots->frame.frame_id, MCD_REASON_REJECTED);
    slots->state = NULL;
    state->busy = PASS_HELD;
}

int menu_finish_slots_abandon(MenuFinishSlots *slots, uint64_t frame_id)
{
    if (!waiting(slots, frame_id)) return 0;
    hold_slots(slots);
    return 1;
}

MenuFinishStatus menu_finish_slots_next(MenuFinishSlots *slots, uint64_t frame_id, MenuFinishSlot step)
{
    if (!waiting(slots, frame_id) || (unsigned)step > MENU_SLOT_SUBMIT ||
        slots->state->busy != PASS_WAIT_LATE + (unsigned)step) return MENU_FINISH_REFUSED;
    MenuFinishState *state = slots->state;
    const MenuFinishCallbacks *calls = slots->calls;
    const LateHudFrame *frame = &slots->frame;
    const MchBuildMode build = slots->build;
    /* UI may have staged packets since the initial return, even on a skip. */
    state->busy = PASS_WORK_STARTED;
    MenuFinishStatus status = MENU_FINISH_BUILD_FAILED;
    if (still_current(calls, frame) && build_matches(state, frame, build) &&
        slots->owns(calls->user, frame, build, step) == 1 && still_current(calls, frame)) {
        if (step == MENU_SLOT_LATE && finish_late(state, calls, frame, build)) {
            state->busy = PASS_WAIT_COPY;
            return MENU_FINISH_MORE;
        }
        if (step == MENU_SLOT_COPY) {
            status = MENU_FINISH_COPY_FAILED;
            if ((slots->early ? state->handoff.phase == MCH_EMPTY :
                                copy_previous(&state->handoff, calls, frame_id)) &&
                still_current(calls, frame)) {
                state->busy = PASS_WAIT_SUBMIT;
                return MENU_FINISH_MORE;
            }
        }
        if (step == MENU_SLOT_SUBMIT) {
            status = submit_frame(state, calls, frame, build);
            if (status == MENU_FINISH_OK) {
                slots->state = NULL;
                return end_call(state, status);
            }
        }
    }
    hold_slots(slots);
    return status;
}
