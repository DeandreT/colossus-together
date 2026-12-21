#include "view_history.h"

static int same_binding(const VhBinding *a, const VhBinding *b)
{
    return a->actor == b->actor && a->actor_incarnation == b->actor_incarnation &&
           a->camera_incarnation == b->camera_incarnation && a->continuity == b->continuity;
}

static int live_view(const ViewHistory *h, const LateHudFrame *frame, const LateHudView *view,
                     const VhBinding *key)
{
    return h->in_call && !h->interrupted && frame && view && key &&
           frame->frame_id == h->frame_id && view->frame_id == frame->frame_id &&
           view->identity_gen == frame->identity_gen && view->view < VH_VIEWS &&
           view->render_state && view->dc && view->actor && key->actor == view->actor &&
           key->actor_incarnation && key->camera_incarnation && key->continuity &&
           h->finish->decision.phase == MCD_PHASE_RENDERING &&
           mcd_query_effective_mode(&h->finish->decision, frame->frame_id,
                                    frame->lifecycle_published, frame->identity_gen) == MCD_MODE_SPLIT;
}

int vh_begin_view(ViewHistory *h, const LateHudFrame *frame, const LateHudView *view,
                  const VhBinding *key, unsigned *previous, unsigned *write_slot)
{
    if (!previous || !write_slot || previous == write_slot) return 0;
    *previous = *write_slot = VH_NO_SAMPLE;
    if (!h || !live_view(h, frame, view, key)) return 0;
    const unsigned bit = 1u << view->view;
    /* Refuse repeats and backwards view order, even if P1 lacked history. */
    if (h->begun >= bit) return 0;

    h->begun |= bit;
    h->active = *view;
    h->staged[view->view] = *key;
    if (h->committed_frame && h->committed_frame == frame->frame_id - 1u &&
        h->committed_identity == frame->identity_gen &&
        same_binding(&h->committed[view->view], key))
        *previous = h->slot;
    *write_slot = h->slot ^ 1u;
    return 1;
}

int vh_stage_view(ViewHistory *h, const LateHudFrame *frame, const LateHudView *view,
                  const VhBinding *key)
{
    if (!h || !live_view(h, frame, view, key) || h->active.view != view->view ||
        h->active.frame_id != view->frame_id ||
        h->active.identity_gen != view->identity_gen ||
        h->active.render_state != view->render_state ||
        h->active.render_state_bytes != view->render_state_bytes ||
        h->active.dc != view->dc || h->active.origin != view->origin ||
        !same_binding(&h->staged[view->view], key)) return 0;
    const unsigned bit = 1u << view->view;
    if (h->ready & bit) return 0;
    h->ready |= bit;
    return 1;
}

void vh_interrupt(ViewHistory *h)
{
    if (!h) return;
    h->committed_frame = 0;
    h->interrupted = 1;
}

static int start_history(ViewHistory *h, const MenuFinishState *finish, uint64_t frame_id,
                         const MenuFinishCallbacks *calls, VhStillBound still_bound)
{
    if (!h || !finish || !calls || h->in_call || h->slots || (h->finish && h->finish != finish))
        return 0;
    h->finish = finish;
    h->in_call = 1;
    h->interrupted = 0;
    h->frame_id = frame_id;
    h->begun = h->ready = 0;
    h->active.frame_id = 0;
    h->last_attempt = finish->handoff.last_attempt_id;
    h->still_bound = still_bound;
    h->user = calls->user;
    return 1;
}

static MenuFinishStatus end_history(ViewHistory *h, MenuFinishStatus result)
{
    const MchState *handoff = &h->finish->handoff;
    const MchSubmission *record = &handoff->record;
    if (result == MENU_FINISH_OK && !h->interrupted && h->ready == 3u && h->still_bound &&
        handoff->phase == MCH_PENDING_COPY && handoff->last_submitted_frame == h->frame_id &&
        record->frame_id == h->frame_id && record->submission_id > h->last_attempt &&
        record->submission_id == handoff->last_attempt_id && record->build == MCH_BUILD_SPLIT &&
        record->identity_gen == h->active.identity_gen &&
        h->still_bound(h->user, record, h->staged) == 1 && !h->interrupted) {
        for (unsigned i = 0; i < VH_VIEWS; ++i) h->committed[i] = h->staged[i];
        h->slot ^= 1u;
        h->committed_frame = h->frame_id;
        h->committed_identity = record->identity_gen;
    } else if (result != MENU_FINISH_NOT_READY) {
        h->committed_frame = 0;
    }
    h->active.render_state = NULL;
    h->slots = NULL;
    h->user = NULL;
    h->still_bound = NULL;
    h->in_call = 0;
    return result;
}

MenuFinishStatus vh_finish_frame(ViewHistory *h, MenuFinishState *finish, uint64_t frame_id,
                                 uint32_t camera, uint32_t fade_skipped,
                                 const MenuFinishCallbacks *calls, const MenuEarlyCopy *early,
                                 VhStillBound still_bound)
{
    if (!start_history(h, finish, frame_id, calls, still_bound)) return MENU_FINISH_REFUSED;
    return end_history(h, early ? menu_finish_frame_early_copy(finish, frame_id, camera,
                                                               fade_skipped, calls, early) :
                                menu_finish_frame(finish, frame_id, camera, fade_skipped, calls));
}

static MenuFinishStatus after_slots_begin(ViewHistory *h, MenuFinishSlots *slots,
                                          MenuFinishStatus result)
{
    if (result != MENU_FINISH_MORE) return end_history(h, result);
    h->active.render_state = NULL; /* Do not carry the scene's live pointer into UI. */
    h->slots = slots;
    h->in_call = 0;
    return result;
}

MenuFinishStatus vh_slots_begin(ViewHistory *h, MenuFinishSlots *slots, MenuFinishState *finish,
                                uint64_t frame_id, uint32_t camera, uint32_t fade_skipped,
                                const MenuFinishCallbacks *calls, const MenuEarlyCopy *early,
                                MenuSlotOwner owns, VhStillBound still_bound)
{
    if (!start_history(h, finish, frame_id, calls, still_bound)) return MENU_FINISH_REFUSED;
    return after_slots_begin(h, slots, menu_finish_slots_begin(
        slots, finish, frame_id, camera, fade_skipped, calls, early, owns));
}

#ifdef MENU_FINISH_HAS_CHECKED_HUD_SLOTS
MenuFinishStatus vh_slots_begin_checked_hud(
    ViewHistory *h, MenuFinishSlots *slots, MenuFinishState *finish, uint64_t frame_id,
    uint32_t camera, uint32_t fade_skipped, const MenuFinishCallbacks *calls, const MenuEarlyCopy *early,
    MenuSlotOwner owns, VhStillBound still_bound, LateHudAttempt attempts[VH_VIEWS])
{
    if (!attempts || !start_history(h, finish, frame_id, calls, still_bound)) return MENU_FINISH_REFUSED;
    return after_slots_begin(h, slots, menu_finish_slots_begin_checked_hud(
        slots, finish, frame_id, camera, fade_skipped, calls, early, owns, attempts));
}
#endif

static int waiting(const ViewHistory *h, uint64_t frame_id)
{
    return h && h->slots && !h->in_call && h->frame_id == frame_id;
}

MenuFinishStatus vh_slots_next(ViewHistory *h, uint64_t frame_id, MenuFinishSlot step)
{
    if (!waiting(h, frame_id)) return MENU_FINISH_REFUSED;
    h->in_call = 1;
    const MenuFinishStatus result = menu_finish_slots_next(h->slots, frame_id, step);
    /* An out-of-order call does not consume the underlying continuation. */
    if (result != MENU_FINISH_MORE && result != MENU_FINISH_REFUSED) return end_history(h, result);
    h->in_call = 0;
    return result;
}

int vh_slots_abandon(ViewHistory *h, uint64_t frame_id)
{
    if (!waiting(h, frame_id) || !menu_finish_slots_abandon(h->slots, frame_id)) return 0;
    end_history(h, MENU_FINISH_BUILD_FAILED);
    return 1;
}
