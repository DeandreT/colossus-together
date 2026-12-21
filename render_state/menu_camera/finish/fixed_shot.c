#include "fixed_shot.h"
#include "fullscreen_pair_internal.h"

int fixed_shot_late(FixedShotHistory *history, const MenuFinishSlots *slots,
                    const FixedShotPair *pair, const LateHudFrame *frame, MchBuildMode build)
{
    const MenuFinishState *owner = slots ? slots->state : NULL;
    if (!history || !owner || frame != &slots->frame || build != slots->build ||
        (history->owner && history->owner != owner)) return 1;
    if (frame->frame_id <= history->frame_id) return 0;

    const MchState *handoff = &owner->handoff;
    const MchSubmission *prior = &handoff->record;
    /* Copy consumes the display slot, but preserves the acknowledgment.
     * Require it even after early COPY, and never take it as source rights. */
    if (!fullscreen_pair_matches(frame, build, prior) ||
        (handoff->phase != MCH_PENDING_COPY && handoff->phase != MCH_EMPTY) ||
        !history->shot_id || history->frame_id != prior->frame_id ||
        history->identity_gen != prior->identity_gen ||
        prior->frame_id != handoff->last_submitted_frame ||
        prior->submission_id != handoff->last_attempt_id)
        prior = NULL;

    const uint64_t prior_shot = prior ? history->shot_id : 0;
    *history = (FixedShotHistory){owner, frame->frame_id, frame->identity_gen, 0};
    if (!pair || !pair->verify_fixed || !pair->begin || !pair->work || !pair->end ||
        build != MCH_BUILD_FULLSCREEN || frame->lifecycle_published != 1u ||
        owner->decision.phase != MCD_PHASE_PRESENTABLE ||
        owner->decision.last_reason != MCD_REASON_FIXED_POINT_MODE ||
        mch_build_mode(&owner->decision, frame->frame_id, frame->lifecycle_published,
                       frame->identity_gen) != MCH_BUILD_FULLSCREEN) return 1;

    FixedShotCheck check = {0};
    if (pair->verify_fixed(pair->user, owner, frame, prior, prior_shot, &check) != 1 ||
        !check.shot_id) return 1;
    if (prior && prior_shot == check.shot_id) {
        if (!fullscreen_scope_ready(&check.scope)) return 1;
        if (!fullscreen_pair_run(pair->user, &check.scope, prior,
                                 pair->begin, pair->work, pair->end)) return 0;
    }
    history->shot_id = check.shot_id;
    return 1;
}
