#include "fullscreen_pair.h"

int fullscreen_pair_late(const FullscreenPair *pair, const LateHudFrame *frame,
                         MchBuildMode build, const MchSubmission *prior)
{
    if (!pair || !frame || build != MCH_BUILD_FULLSCREEN ||
        frame->lifecycle_published != 1u || !frame->frame_id || !frame->identity_gen ||
        !prior || !prior->frame_id || prior->frame_id != frame->frame_id - 1u ||
        prior->identity_gen != frame->identity_gen || prior->build != MCH_BUILD_FULLSCREEN ||
        prior->copy.mode != MCD_MODE_FULLSCREEN || !prior->submission_id ||
        !prior->copy.layout_id || !prior->copy.source_id || !prior->copy.source_generation ||
        !pair->verify || !pair->begin || !pair->work || !pair->end) {
        return 1;
    }

    FullscreenPairScope scope = {0};
    if (pair->verify(pair->user, frame, prior, &scope) != 1 ||
        !scope.owner_id || !scope.current_binding_id || !scope.history_lease_id) {
        return 1;
    }
    if (pair->begin(pair->user, &scope) != 1) return 0;

    const int completed = pair->work(pair->user, &scope, prior);
    pair->end(pair->user, &scope);
    return completed == 1;
}
