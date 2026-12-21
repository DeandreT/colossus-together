#include "fullscreen_pair_internal.h"

int fullscreen_pair_late(const FullscreenPair *pair, const LateHudFrame *frame,
                         MchBuildMode build, const MchSubmission *prior)
{
    if (!pair || !fullscreen_pair_matches(frame, build, prior) ||
        !pair->verify || !pair->begin || !pair->work || !pair->end) {
        return 1;
    }

    FullscreenPairScope scope = {0};
    if (pair->verify(pair->user, frame, prior, &scope) != 1 ||
        !fullscreen_scope_ready(&scope)) {
        return 1;
    }
    return fullscreen_pair_run(pair->user, &scope, prior, pair->begin, pair->work, pair->end);
}
