#include "paused_history.h"

static int paused_presentation(const MenuFinishState *owner, const LateHudFrame *frame, MchBuildMode build)
{
    return owner && frame && build == MCH_BUILD_FULLSCREEN && frame->lifecycle_published == 1u &&
           owner->decision.phase == MCD_PHASE_PRESENTABLE &&
           owner->decision.last_reason == MCD_REASON_NATIVE_PAUSE &&
           mch_build_mode(&owner->decision, frame->frame_id, frame->lifecycle_published,
                          frame->identity_gen) == MCH_BUILD_FULLSCREEN;
}

int paused_history_before_submit(PausedHistory *history, const MenuFinishSlots *slots, uint64_t frame_id,
                                 PausedSubmitCheck *check)
{
    if (!check) return 0;
    check->history = NULL;
    const MenuFinishState *owner = slots ? slots->state : NULL;
    if (!history || !owner || (history->owner && history->owner != owner) ||
        slots->frame.frame_id != frame_id || owner->decision.frame_id != frame_id) return 0;

    *check = (PausedSubmitCheck){history, owner, slots, slots->frame, slots->build,
                                 owner->handoff.last_attempt_id};
    return 1;
}

void paused_history_after_submit(PausedSubmitCheck *check, MenuFinishStatus status)
{
    if (!check || !check->history) return;
    PausedHistory *history = check->history;
    check->history = NULL;
    const MenuFinishState *owner = check->owner;
    const uint64_t frame_id = check->frame.frame_id;
    if (status == MENU_FINISH_REFUSED || status == MENU_FINISH_MORE || status == MENU_FINISH_NOT_READY ||
        check->slots->state || owner->decision.frame_id != frame_id ||
        (history->owner && history->owner != owner)) return;

    history->prior_pause.frame_id = 0;
    if (status != MENU_FINISH_OK) return;

    const MchState *handoff = &owner->handoff;
    const MchSubmission *record = &handoff->record;
    if (handoff->phase != MCH_PENDING_COPY || handoff->last_submitted_frame != frame_id ||
        record->frame_id != frame_id || record->identity_gen != check->frame.identity_gen ||
        record->build != check->build || record->submission_id <= check->last_attempt ||
        record->submission_id != handoff->last_attempt_id) return;

    history->owner = owner;
    if (record->copy.mode == MCD_MODE_FULLSCREEN &&
        paused_presentation(owner, &check->frame, check->build))
        history->prior_pause = *record;
}

int paused_history_late(const PausedHistory *history, const MenuFinishState *owner,
                        const FullscreenPair *pair, const LateHudFrame *frame, MchBuildMode build)
{
    const MchSubmission *prior = NULL;
    if (history && history->owner == owner && paused_presentation(owner, frame, build) &&
        history->prior_pause.frame_id && history->prior_pause.frame_id == frame->frame_id - 1u &&
        history->prior_pause.identity_gen == frame->identity_gen &&
        history->prior_pause.frame_id == owner->handoff.last_submitted_frame &&
        history->prior_pause.submission_id == owner->handoff.last_attempt_id)
        prior = &history->prior_pause;
    return fullscreen_pair_late(pair, frame, build, prior);
}
