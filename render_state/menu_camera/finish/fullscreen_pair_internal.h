#ifndef MENU_FULLSCREEN_PAIR_INTERNAL_H
#define MENU_FULLSCREEN_PAIR_INTERNAL_H

#include "fullscreen_pair.h"

static inline int fullscreen_pair_matches(const LateHudFrame *frame, MchBuildMode build,
                                          const MchSubmission *prior)
{
    return frame && build == MCH_BUILD_FULLSCREEN && frame->lifecycle_published == 1u &&
           frame->frame_id && frame->identity_gen && prior && prior->frame_id &&
           prior->frame_id == frame->frame_id - 1u && prior->identity_gen == frame->identity_gen &&
           prior->build == MCH_BUILD_FULLSCREEN && prior->copy.mode == MCD_MODE_FULLSCREEN &&
           prior->submission_id && prior->copy.layout_id && prior->copy.source_id &&
           prior->copy.source_generation;
}

static inline int fullscreen_scope_ready(const FullscreenPairScope *scope)
{
    return scope->owner_id && scope->current_binding_id && scope->history_lease_id;
}

/* Only call with verified rights and nonnull callbacks. Scope is call-local. */
static inline int fullscreen_pair_run(void *user, const FullscreenPairScope *scope,
                                     const MchSubmission *prior,
                                     int (*begin)(void *, const FullscreenPairScope *),
                                     int (*work)(void *, const FullscreenPairScope *, const MchSubmission *),
                                     void (*end)(void *, const FullscreenPairScope *))
{
    if (begin(user, scope) != 1) return 0;
    const int completed = work(user, scope, prior);
    end(user, scope);
    return completed == 1;
}

#endif
