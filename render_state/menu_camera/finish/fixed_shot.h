#ifndef MENU_FIXED_SHOT_H
#define MENU_FIXED_SHOT_H

#include "fullscreen_pair.h"

/* Zero with the finish owner at quiescence. Treat fields as private. This
 * tracks one LATE observation, with no submission, storage or lease authority. */
typedef struct {
    const MenuFinishState *owner;
    uint64_t frame_id, identity_gen, shot_id;
} FixedShotHistory;

typedef struct {
    uint64_t shot_id;
    FullscreenPairScope scope;
} FixedShotCheck;

typedef struct {
    void *user;
    /* Read-only, coherent, non-yielding observation of the exact rendered
     * fixed shot and owner for this frame. Return 1 with a nonzero ID only for
     * an independently identified shot: no pause, cutout, menu or fallback
     * (including decision drain/restore). Keep the same ID inside a shot,
     * assign a never-reused ID on each cut, even if camera and identity stay
     * the same. A known cut can give a new ID; unknown/broken evidence gives 0.
     *
     * prior (when nonnull) is the exact acknowledged candidate, not a right
     * to read it. Only for a verified adjacent pair in the same shot, fill
     * scope with independent current binding/owner rights and compatible
     * prior contents, completion and retention of the exact submission.
     * The rights and guaranteed close must hold through actual last use,
     * regardless of display-copy timing. Leave scope empty if unproved. */
    int (*verify_fixed)(void *, const MenuFinishState *, const LateHudFrame *,
                        const MchSubmission *prior, uint64_t prior_shot_id, FixedShotCheck *);
    /* Same local begin/work/infallible-close contract as FullscreenPair;
     * no yield, reentry, outer finish, submit, or release of retained rights. */
    int (*begin)(void *, const FullscreenPairScope *);
    int (*work)(void *, const FullscreenPairScope *, const MchSubmission *);
    void (*end)(void *, const FullscreenPairScope *);
} FixedShotPair;

/* Call once in the actual late_packets callback with its own active slots,
 * frame and build. NULL pair skips and breaks continuity. Return 1 for
 * ordinary late processing (including proof unavailable); 0 to return
 * immediately and let the original scheduler hold. An observation is only
 * eligible at the next LATE if the original SUBMIT acknowledged that exact
 * frame. No extra processing is needed at COPY or SUBMIT. */
int fixed_shot_late(FixedShotHistory *, const MenuFinishSlots *, const FixedShotPair *,
                    const LateHudFrame *, MchBuildMode);

#endif
