/* SPDX-License-Identifier: MIT */
#include "view_history.h"

typedef struct {
    uint64_t frame, camera;
} CheckedHistorySample;

typedef struct {
    AccuracyFixture hud;
    ViewHistory history;
    MenuFinishSlots slots;
    VhBinding live[VH_VIEWS];
    CheckedHistorySample samples[VH_VIEWS][2];
    LateHudView drawn[VH_VIEWS];
    unsigned write[VH_VIEWS];
    uint64_t previous, ui_frame;
    unsigned owner_checks, submissions, confirmations;
} CheckedHistoryFixture;

static int checked_history_draw(void *user, const LateHudFrame *frame, uint32_t camera_in,
                                uint32_t view, LateHudView *out)
{
    CheckedHistoryFixture *h = user;
    if (!accuracy_draw(user, frame, camera_in, view, out)) return 0;
    unsigned previous;
    assert(vh_begin_view(&h->history, frame, out, &h->live[view], &previous, &h->write[view]));
    assert(h->write[view] == (h->history.slot ^ 1u));
    if (h->previous) {
        assert(previous == h->history.slot && previous != h->write[view]);
        const CheckedHistorySample sample = h->samples[view][previous];
        assert(sample.frame == h->previous && sample.camera == h->live[view].camera_incarnation);
    } else {
        assert(previous == VH_NO_SAMPLE);
    }
    h->drawn[view] = *out;
    return 1;
}

static int checked_history_finish(void *user, const LateHudView *view)
{
    CheckedHistoryFixture *h = user;
    const Fixture *base = &h->hud.early.finish;
    if (!finish_view(user, view)) return 0;
    const LateHudFrame frame = {base->evidence.frame_id, base->evidence.identity_gen,
                                base->evidence.lifecycle_published};
    const unsigned i = view->view;
    /* Snapshot the fixture's actual per-view camera after the last writer. */
    h->samples[i][h->write[i]] = (CheckedHistorySample){frame.frame_id, h->live[i].camera_incarnation};
    return vh_stage_view(&h->history, &frame, view, &h->live[i]);
}

static int checked_history_owner(void *user, const LateHudFrame *frame, MchBuildMode build,
                                 MenuFinishSlot step)
{
    CheckedHistoryFixture *h = user;
    const Fixture *base = &h->hud.early.finish;
    assert(!h->hud.attempts && !h->hud.exposed && (unsigned)step == h->owner_checks);
    ++h->owner_checks;
    assert(vh_slots_next(&h->history, frame->frame_id, step) == MENU_FINISH_REFUSED);
    return h->ui_frame == frame->frame_id && build == MCH_BUILD_SPLIT &&
           base->words[0x14c / 4] == UINT32_MAX;
}

static MchSubmitResult checked_history_submit(void *user, const MchSubmission *attempt,
                                              MchSubmission *actual)
{
    CheckedHistoryFixture *h = user;
    assert(h->ui_frame == attempt->frame_id && h->owner_checks == 3);
    ++h->submissions;
    return accuracy_submit(user, attempt, actual);
}

static int checked_history_bound(void *user, const MchSubmission *record,
                                 const VhBinding staged[VH_VIEWS])
{
    CheckedHistoryFixture *h = user;
    const Fixture *base = &h->hud.early.finish;
    assert(base->state.handoff.phase == MCH_PENDING_COPY && base->events[base->used - 1] == SUBMIT &&
           record->submission_id == base->submitted.submission_id && record->build == MCH_BUILD_SPLIT);
    ++h->confirmations;
    for (unsigned i = 0; i < VH_VIEWS; ++i) {
        const VhBinding *live = &h->live[i];
        if (staged[i].actor != base->words[0x140 / 4 + i] ||
            staged[i].actor_incarnation != live->actor_incarnation ||
            staged[i].camera_incarnation != live->camera_incarnation ||
            staged[i].continuity != live->continuity) return 0;
    }
    return record->frame_id == base->evidence.frame_id && record->identity_gen == base->evidence.identity_gen &&
           base->evidence.lifecycle_published == 1;
}

static void checked_history_no_access(CheckedHistoryFixture *h)
{
    const Fixture *base = &h->hud.early.finish;
    const LateHudFrame frame = {base->evidence.frame_id, base->evidence.identity_gen,
                                base->evidence.lifecycle_published};
    unsigned previous, write;
    assert(!vh_begin_view(&h->history, &frame, &h->drawn[1], &h->live[1], &previous, &write));
    assert(previous == VH_NO_SAMPLE && write == VH_NO_SAMPLE);
    assert(!vh_stage_view(&h->history, &frame, &h->drawn[1], &h->live[1]));
}

static MenuFinishStatus checked_history_begin(CheckedHistoryFixture *h, unsigned frame, int early)
{
    EarlyFixture *e = &h->hud.early;
    Fixture *base = &e->finish;
    base->evidence.frame_id = frame;
    h->previous = frame - 1u;
    base->used = e->copies = h->owner_checks = h->hud.exposed = 0;
    h->hud.sampled[0] = h->hud.sampled[1] = 0;
    if (early) {
        const MenuFinishCallbacks saved = e->calls;
        arm_early(e);
        e->calls = saved;
    }
    const MenuEarlyCopy grant = {&e->grant, early_verify, early_present};
    const MenuEarlyCopy *route = early ? &grant : NULL;
    LateHudAttempt records[VH_VIEWS] = {{.snapshot.outcome = HUD_SNAPSHOT_UNAVAILABLE},
                                        {.snapshot.outcome = HUD_SNAPSHOT_INVALID}};
    h->hud.attempts = records;
    if (frame == 2) {
        /* Neither refusal nor pending N+1 defer may consume the committed pair. */
        const unsigned reads = base->current_reads, slot = h->history.slot;
        unsigned char history[sizeof h->history], before[sizeof records];
        memcpy(history, &h->history, sizeof history);
        memcpy(before, records, sizeof before);
        assert(vh_slots_begin_checked_hud(&h->history, &h->slots, &base->state, frame, camera, 0,
                                         &e->calls, route, checked_history_owner, checked_history_bound,
                                         NULL) == MENU_FINISH_REFUSED);
        assert(!memcmp(history, &h->history, sizeof history) && base->current_reads == reads && !base->used);
        e->calls.current = controlled_current;
        current_fault = (CurrentReadFault){reads + 1, MENU_CURRENT_UNAVAILABLE, NULL, NULL};
        assert(vh_slots_begin_checked_hud(&h->history, &h->slots, &base->state, frame, camera, 0,
                                         &e->calls, route, checked_history_owner, checked_history_bound,
                                         records) == MENU_FINISH_NOT_READY);
        assert(!memcmp(before, records, sizeof before) && !base->used && !e->copies &&
               !h->slots.state && !h->history.slots && h->history.slot == slot &&
               h->history.committed_frame == 1 && base->state.handoff.phase == MCH_PENDING_COPY &&
               h->confirmations == 1 && h->submissions == 1);
        e->calls.current = current;
    }
    const MenuFinishStatus result = vh_slots_begin_checked_hud(
        &h->history, &h->slots, &base->state, frame, camera, 0, &e->calls, route,
        checked_history_owner, checked_history_bound, records);
    h->hud.attempts = NULL;
    return result;
}

static void checked_history_continue(CheckedHistoryFixture *h, unsigned frame, int rebind)
{
    const unsigned submits = h->submissions, confirmations = h->confirmations;
    assert(h->history.committed_frame == frame - 1u && !h->hud.exposed);
    checked_history_no_access(h);
    h->ui_frame = frame;
    assert(vh_slots_next(&h->history, frame + 1, MENU_SLOT_LATE) == MENU_FINISH_REFUSED);
    assert(vh_slots_next(&h->history, frame, MENU_SLOT_COPY) == MENU_FINISH_REFUSED);
    assert(vh_slots_next(&h->history, frame, MENU_SLOT_LATE) == MENU_FINISH_MORE);
    assert(vh_slots_next(&h->history, frame, MENU_SLOT_SUBMIT) == MENU_FINISH_REFUSED);
    assert(vh_slots_next(&h->history, frame, MENU_SLOT_COPY) == MENU_FINISH_MORE);
    assert(!h->hud.exposed && h->submissions == submits && h->confirmations == confirmations &&
           h->history.committed_frame == frame - 1u);
    const unsigned slot = h->history.slot;
    if (rebind) ++h->live[1].camera_incarnation;
    assert(vh_slots_next(&h->history, frame, MENU_SLOT_SUBMIT) == MENU_FINISH_OK);
    assert(vh_slots_next(&h->history, frame, MENU_SLOT_SUBMIT) == MENU_FINISH_REFUSED);
    assert(h->submissions == submits + 1 && h->confirmations == confirmations + 1);
    assert(h->history.committed_frame == (rebind ? 0u : frame));
    assert(h->history.slot == (rebind ? slot : slot ^ 1u));
}

static void checked_history_cases(void)
{
    const HudCallbacks hud_calls = {accuracy_snapshot, get_layer, set_layer, accuracy_chain,
                                    accuracy_begin, accuracy_reg, accuracy_end};
    const AccuracyCase draw = {{{32, 128, 96, 128}, 30, 90, 1}, 1};
    const AccuracyCase skip = {{{32, 128, 96, 128}, 0, 0, 0}, 0};
    for (int early = 0; early < 2; ++early) {
        CheckedHistoryFixture h = {0};
        EarlyFixture *e = &h.hud.early;
        Fixture *base = &e->finish;
        e->calls = setup(base);
        e->calls.hud = &hud_calls;
        e->calls.draw_view = checked_history_draw;
        e->calls.finish_view = checked_history_finish;
        e->calls.drain_view = accuracy_drain;
        e->calls.late_packets = early_late;
        e->calls.submit = checked_history_submit;
        base->words[0x14 / 4] = 512;
        for (unsigned i = 0; i < VH_VIEWS; ++i) {
            h.live[i] = (VhBinding){100 + i, 200 + i, 1, base->words[0x140 / 4 + i]};
            h.hud.context[i] = (i ^ (unsigned)early) + 1u;
            h.hud.cases[i] = draw;
        }
        assert(checked_history_begin(&h, 1, 0) == MENU_FINISH_MORE);
        checked_history_continue(&h, 1, 0);
        TRACE(base, SPLIT_EVENTS, LATE, SUBMIT);
        h.hud.cases[1] = skip;
        assert(checked_history_begin(&h, 2, early) == MENU_FINISH_MORE);
        assert(h.hud.words[0] == 39 && h.hud.words[1] == 0 && h.history.ready == 3);
        checked_history_continue(&h, 2, 0);
        if (early) TRACE(base, EARLY_VERIFY, COPY, SPLIT_EVENTS, LATE, SUBMIT);
        else TRACE(base, SPLIT_EVENTS, LATE, PROOF, COPY, SUBMIT);
        h.hud.cases[1] = draw;
        if (early) {
            assert(checked_history_begin(&h, 3, 0) == MENU_FINISH_MORE);
            checked_history_continue(&h, 3, 1); /* Exact ack, but the live P2 camera changed. */
            continue;
        }
        const unsigned slot = h.history.slot;
        h.hud.fault = ACC_LOST_HP;
        assert(checked_history_begin(&h, 3, 0) == MENU_FINISH_BUILD_FAILED);
        TRACE(base, SPLIT_EVENTS);
        assert(h.hud.words[0] == 39 && h.hud.words[1] == -1 && !h.hud.exposed &&
               !h.history.committed_frame && h.history.slot == slot && !h.history.slots &&
               !h.slots.state && base->state.handoff.phase == MCH_PENDING_COPY &&
               base->submitted.frame_id == 2 && h.confirmations == 2 && h.submissions == 2);
        checked_history_no_access(&h);
        for (MenuFinishSlot step = MENU_SLOT_LATE; step <= MENU_SLOT_SUBMIT; ++step)
            assert(vh_slots_next(&h.history, 3, step) == MENU_FINISH_REFUSED);
        assert(!vh_slots_abandon(&h.history, 3));
        LateHudAttempt records[VH_VIEWS];
        const unsigned reads = base->current_reads;
        assert(vh_slots_begin_checked_hud(&h.history, &h.slots, &base->state, 3, camera, 0,
                                         &e->calls, NULL, checked_history_owner, checked_history_bound,
                                         records) == MENU_FINISH_REFUSED);
        assert(vh_slots_begin(&h.history, &h.slots, &base->state, 4, camera, 0, &e->calls, NULL,
                              checked_history_owner, checked_history_bound) == MENU_FINISH_REFUSED);
        assert(base->current_reads == reads && !base->used && h.submissions == 2 && h.confirmations == 2);
    }
}
