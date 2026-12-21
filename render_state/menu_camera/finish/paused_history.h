#ifndef MENU_PAUSED_HISTORY_H
#define MENU_PAUSED_HISTORY_H

#include "fullscreen_pair.h"

/* Zero at a quiescent boundary for one serialized finish owner. Do not
 * copy live state or carry it across owner reinitialization. This is only
 * a receipt, with no sample storage, retention or completion rights. */
typedef struct {
    const MenuFinishState *owner;
    MchSubmission prior_pause;
} PausedHistory;

/* Call-local evidence, not a second continuation. Treat fields as private. */
typedef struct {
    PausedHistory *history;
    const MenuFinishState *owner;
    const MenuFinishSlots *slots;
    LateHudFrame frame;
    MchBuildMode build;
    uint64_t last_attempt;
} PausedSubmitCheck;

/* Immediately before the sole SUBMIT call, capture the live continuation
 * for this serialized owner. On 0 do not dispatch through this adapter. */
int paused_history_before_submit(PausedHistory *, const MenuFinishSlots *, uint64_t frame_id,
                                 PausedSubmitCheck *);
/* Consume the check using the real SUBMIT result, before another frame.
 * For ViewHistory call vh_slots_next(..., MENU_SLOT_SUBMIT) exactly once between the
 * two functions, with the ViewHistory and slots paired at begin. Neither
 * function dispatches or alters either finish continuation. */
void paused_history_after_submit(PausedSubmitCheck *, MenuFinishStatus);

/* Use once inside the actual late_packets callback in place of the general
 * pair call. Continue normal late processing on 1; return immediately on
 * 0. The pair's verifier still owes fresh pause, compatibility, continuity,
 * lifetime and closure evidence through actual last use. */
int paused_history_late(const PausedHistory *, const MenuFinishState *, const FullscreenPair *,
                        const LateHudFrame *, MchBuildMode);

#endif
