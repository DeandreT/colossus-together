#ifndef MENU_VIEW_HISTORY_H
#define MENU_VIEW_HISTORY_H

#include "menu_finish.h"

enum { VH_VIEWS = 2, VH_NO_SAMPLE = 2 };

/* Authoritative actual view, not the incoming base camera. The two
 * incarnation IDs name live objects and must not be reused. continuity
 * attests uninterrupted history; advance on cut/reset or any unknown gap. */
typedef struct {
    uint64_t actor_incarnation, camera_incarnation, continuity;
    uint32_t actor;
} VhBinding;

/* After exact split acknowledgment, independently revalidate current frame,
 * identity and publication, both actual bindings, and continuity through
 * this submission. Return exactly 1. Read-only, non-yielding, no reentry. */
typedef int (*VhStillBound)(void *, const MchSubmission *, const VhBinding views[VH_VIEWS]);

/* Zero once for a new, quiescent finish owner. Caller owns sample[2][2],
 * indexed by view and slot, with distinct storage of its own sample type.
 * Treat fields as private. Serialize calls, without reentry. */
typedef struct {
    const MenuFinishState *finish;
    MenuFinishSlots *slots;
    VhStillBound still_bound;
    void *user;
    uint64_t frame_id, last_attempt, committed_frame, committed_identity;
    VhBinding committed[VH_VIEWS], staged[VH_VIEWS];
    LateHudView active;
    unsigned slot, begun, ready, in_call, interrupted;
} ViewHistory;

/* In the real draw_view callback, after binding the view but before the
 * first CPU history read. Check actual live bindings and continuity before
 * calling. Returns 1 with a write slot and either its own previous slot or
 * VH_NO_SAMPLE. On refusal, valid distinct outputs are VH_NO_SAMPLE. Do not
 * retain the slot as authority to read after this view's verified use. */
int vh_begin_view(ViewHistory *, const LateHudFrame *, const LateHudView *,
                  const VhBinding *, unsigned *previous, unsigned *write_slot);

/* After the last CPU writer is finished, snapshot into the write slot,
 * then stage exactly once with the same freshly verified bindings. The
 * caller protects the sample from that point through promotion or discard. */
int vh_stage_view(ViewHistory *, const LateHudFrame *, const LateHudView *,
                  const VhBinding *);

/* Reject old history immediately and cancel staging for an in-flight pass.
 * Call on a reset, cut, or loss of continuity; this never resets #21. */
void vh_interrupt(ViewHistory *);

/* early == NULL selects the ordinary entry, otherwise use the early entry
 * as documented by #21. Pass its result through unchanged; unavailable
 * history does not turn a successful render into a render error.
 * A non-null still_bound is required to promote samples. */
MenuFinishStatus vh_finish_frame(ViewHistory *, MenuFinishState *, uint64_t frame_id,
                                 uint32_t camera, uint32_t fade_skipped,
                                 const MenuFinishCallbacks *, const MenuEarlyCopy *early,
                                 VhStillBound still_bound);

/* Use these in place of the raw slots calls for a history-managed pass.
 * Same frame, ownership, lifetime and scheduling rules as menu_finish_slots.
 * MORE retains staging, not sample access. NOT_READY permits the same
 * initial retry. If UI breaks continuity, call vh_interrupt before resuming.
 * If the pass cannot continue (including failure to close a bank before UI),
 * use vh_slots_abandon; never finish or abandon behind the wrapper. */
MenuFinishStatus vh_slots_begin(ViewHistory *, MenuFinishSlots *, MenuFinishState *,
                                uint64_t frame_id, uint32_t camera, uint32_t fade_skipped,
                                const MenuFinishCallbacks *, const MenuEarlyCopy *,
                                MenuSlotOwner, VhStillBound);
#ifdef MENU_FINISH_HAS_CHECKED_HUD_SLOTS
/* In a build with checked HUD, use the same history and slot lifecycle with
 * menu_finish_slots_begin_checked_hud. The two required records are used
 * only within begin and its drains. Withhold both groups until the owned
 * SUBMIT slot; a refused drain grants no continuation or history promotion. */
MenuFinishStatus vh_slots_begin_checked_hud(
    ViewHistory *, MenuFinishSlots *, MenuFinishState *, uint64_t frame_id, uint32_t camera,
    uint32_t fade_skipped, const MenuFinishCallbacks *, const MenuEarlyCopy *,
    MenuSlotOwner, VhStillBound, LateHudAttempt attempts[VH_VIEWS]);
#endif

MenuFinishStatus vh_slots_next(ViewHistory *, uint64_t frame_id, MenuFinishSlot);
int vh_slots_abandon(ViewHistory *, uint64_t frame_id);

#endif
