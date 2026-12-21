#ifndef MENU_FULLSCREEN_PAIR_H
#define MENU_FULLSCREEN_PAIR_H

#include "menu_finish.h"

typedef struct {
    uint64_t owner_id;
    uint64_t current_binding_id;
    uint64_t history_lease_id;
} FullscreenPairScope;

typedef struct {
    void *user;
    /* Read-only check of already held rights. Verify the published pause,
     * exact live current binding, completion and compatible retained history,
     * and the non-yielding scope through its guaranteed close. */
    int (*verify)(void *, const LateHudFrame *, const MchSubmission *, FullscreenPairScope *);
    /* Only 1 opens the local pair. Any other result must leave no local
     * scope needing a close and is fatal to this pass. */
    int (*begin)(void *, const FullscreenPairScope *);
    int (*work)(void *, const FullscreenPairScope *, const MchSubmission *);
    /* Infallibly close a confirmed begin, even after uncertain work. Do not
     * infer completion, do additional work or release retained history. */
    void (*end)(void *, const FullscreenPairScope *);
} FullscreenPair;

/* Call once from the existing late_packets callback. prior is the immediate
 * previous acknowledged submission, of any build, or NULL. NULL pair opts
 * out. Return 1 to continue normal late work, 0 to return from late_packets
 * immediately and let the staged caller hold the pass. */
int fullscreen_pair_late(const FullscreenPair *, const LateHudFrame *,
                         MchBuildMode, const MchSubmission *prior);

#endif
