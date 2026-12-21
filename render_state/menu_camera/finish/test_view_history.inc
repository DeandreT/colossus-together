#include "view_history.h"

typedef struct {
    SplitBankFixture bank; /* Reuse the real bank adapters and finish fixture. */
    ViewHistory history;
    MenuFinishSlots slots;
    VhBinding live[VH_VIEWS];
    LateHudView drawn;
    uint32_t samples[VH_VIEWS][2], private_address[VH_VIEWS];
    unsigned expected[VH_VIEWS], write_slot[VH_VIEWS];
    unsigned stages, confirmations, dispatches;
    uint64_t ui_frame;
    int banked, staged, partial, packets_bad;
} HistoryFixture;

static uint32_t camera_sample(uint64_t frame, unsigned view)
{
    return 100u * (uint32_t)frame + 11u + 10u * view;
}

static int history_draw(void *user, const LateHudFrame *frame, uint32_t base,
                        uint32_t view, LateHudView *out)
{
    HistoryFixture *h = user;
    if (!(h->banked ? split_draw : draw_view)(user, frame, base, view, out)) return 0;
    assert(h->private_address[view] != base && h->private_address[0] != h->private_address[1]);
    unsigned previous;
    assert(vh_begin_view(&h->history, frame, out, &h->live[view], &previous, &h->write_slot[view]));
    if (h->expected[view]) {
        assert(previous < 2 && previous != h->write_slot[view]);
        assert(h->samples[view][previous] == camera_sample(h->expected[view], view));
    } else {
        assert(previous == VH_NO_SAMPLE);
    }
    h->drawn = *out;
    return 1;
}

static int history_finish(void *user, const LateHudView *view)
{
    HistoryFixture *h = user;
    Fixture *f = user;
    if (!finish_view(user, view)) return 0;
    const unsigned v = view->view;
    if (h->partial && v == 1) return 1;
    const LateHudFrame frame = {f->evidence.frame_id, f->evidence.identity_gen,
                               f->evidence.lifecycle_published};
    h->samples[v][h->write_slot[v]] = camera_sample(frame.frame_id, v); /* Last CPU writer. */
    assert(vh_stage_view(&h->history, &frame, view, &h->live[v]));
    ++h->stages;
    return 1;
}

static int history_owner(void *user, const LateHudFrame *frame, MchBuildMode build, MenuFinishSlot step)
{
    HistoryFixture *h = user;
    Fixture *f = user;
    assert(build != MCH_BUILD_UNKNOWN && f->words[0x14c / 4] == UINT32_MAX);
    assert(vh_slots_next(&h->history, frame->frame_id, step) == MENU_FINISH_REFUSED);
    assert(!vh_slots_abandon(&h->history, frame->frame_id));
    return h->ui_frame == frame->frame_id && (!h->banked || h->bank.bank.phase == RB_IDLE);
}

static int history_late(void *user, const LateHudFrame *frame, MchBuildMode build)
{
    HistoryFixture *h = user;
    assert(!h->staged || h->ui_frame == frame->frame_id);
    return early_late(user, frame, build) && !h->packets_bad;
}

static MchSubmitResult history_submit(void *user, const MchSubmission *attempt, MchSubmission *actual)
{
    HistoryFixture *h = user;
    ++h->dispatches;
    if (!h->bank.prior.copies) return submit(user, attempt, actual);
    return early_submit(user, attempt, actual);
}

static int history_bound(void *user, const MchSubmission *record, const VhBinding staged[VH_VIEWS])
{
    HistoryFixture *h = user;
    Fixture *f = user;
    assert(f->state.handoff.phase == MCH_PENDING_COPY && record->build == MCH_BUILD_SPLIT &&
           record->submission_id == f->submitted.submission_id && f->events[f->used - 1] == SUBMIT);
    ++h->confirmations;
    for (unsigned v = 0; v < VH_VIEWS; ++v) {
        const VhBinding *live = &h->live[v];
        if (staged[v].actor != f->words[0x140 / 4 + v] ||
            staged[v].actor_incarnation != live->actor_incarnation ||
            staged[v].camera_incarnation != live->camera_incarnation ||
            staged[v].continuity != live->continuity) return 0;
    }
    return f->evidence.frame_id == record->frame_id && f->evidence.identity_gen == record->identity_gen &&
           f->evidence.lifecycle_published == 1;
}

static void history_setup(HistoryFixture *h, int banked)
{
    *h = (HistoryFixture){0};
    Fixture *f = &h->bank.prior.finish;
    MenuFinishCallbacks *calls = &h->bank.prior.calls;
    *calls = setup(f);
    if (banked) install_adapters(&h->bank);
    h->banked = banked;
    f->verified_bank_mask = 3;
    calls->draw_view = history_draw;
    calls->finish_view = history_finish;
    calls->late_packets = history_late;
    calls->finish_outer = early_outer;
    calls->submit = history_submit;
    for (unsigned v = 0; v < VH_VIEWS; ++v) {
        h->live[v] = (VhBinding){100 + v, 200 + v, 1, f->words[0x140 / 4 + v]};
        h->private_address[v] = 0x3100 + 0x100 * v;
    }
}

static MenuFinishStatus history_begin(HistoryFixture *h, unsigned frame, unsigned fade,
                                      int staged, int early, unsigned p1, unsigned p2)
{
    EarlyFixture *e = &h->bank.prior;
    Fixture *f = &e->finish;
    f->used = h->stages = e->copies = 0;
    f->evidence.frame_id = frame;
    h->expected[0] = p1;
    h->expected[1] = p2;
    h->staged = staged;
    if (early) {
        const MenuFinishCallbacks calls = e->calls;
        arm_early(e);
        e->calls = calls;
    }
    const MenuEarlyCopy grant = {&e->grant, early_verify, early_present};
    const MenuEarlyCopy *route = early ? &grant : NULL;
    if (!staged)
        return vh_finish_frame(&h->history, &f->state, frame, fade ? 0 : camera, fade,
                               &e->calls, route, history_bound);
    return vh_slots_begin(&h->history, &h->slots, &f->state, frame, fade ? 0 : camera, fade,
                          &e->calls, route, history_owner, history_bound);
}

static void no_history_access(HistoryFixture *h)
{
    Fixture *f = &h->bank.prior.finish;
    const LateHudFrame frame = {f->evidence.frame_id, f->evidence.identity_gen,
                               f->evidence.lifecycle_published};
    unsigned previous, write;
    assert(!vh_begin_view(&h->history, &frame, &h->drawn, &h->live[1], &previous, &write));
    assert(previous == VH_NO_SAMPLE && write == VH_NO_SAMPLE);
    assert(!vh_stage_view(&h->history, &frame, &h->drawn, &h->live[1]));
}

static void history_ui(HistoryFixture *h, unsigned frame)
{
    no_history_access(h);
    h->ui_frame = frame;
    event(&h->bank.prior.finish, SLOTS_UI);
}

static void history_complete(HistoryFixture *h, unsigned frame)
{
    const uint64_t prior = h->history.committed_frame;
    const unsigned dispatches = h->dispatches;
    assert(vh_slots_next(&h->history, frame, MENU_SLOT_SUBMIT) == MENU_FINISH_REFUSED);
    assert(vh_slots_next(&h->history, frame, MENU_SLOT_LATE) == MENU_FINISH_MORE);
    assert(vh_slots_next(&h->history, frame, MENU_SLOT_COPY) == MENU_FINISH_MORE);
    assert(h->history.committed_frame == prior && h->dispatches == dispatches);
    assert(vh_slots_next(&h->history, frame, MENU_SLOT_SUBMIT) == MENU_FINISH_OK);
    assert(vh_slots_next(&h->history, frame, MENU_SLOT_SUBMIT) == MENU_FINISH_REFUSED);
    assert(h->dispatches == dispatches + 1);
}

static void history_consecutive(void)
{
    HistoryFixture h;
    history_setup(&h, 0);
    Fixture *f = &h.bank.prior.finish;
    assert(history_begin(&h, 1, 0, 0, 0, 0, 0) == MENU_FINISH_OK);
    h.bank.prior.calls.current = controlled_current;
    current_fault = (CurrentReadFault){f->current_reads + 1u, MENU_CURRENT_UNAVAILABLE, NULL, NULL};
    assert(history_begin(&h, 2, 0, 1, 0, 0, 0) == MENU_FINISH_NOT_READY);
    h.bank.prior.calls.current = current;
    assert(!h.stages && h.history.committed_frame == 1);
    assert(history_begin(&h, 2, 0, 1, 0, 1, 1) == MENU_FINISH_MORE);
    history_ui(&h, 2);
    history_complete(&h, 2);
    assert(history_begin(&h, 3, 0, 1, 1, 2, 2) == MENU_FINISH_MORE);
    assert(h.bank.prior.copies == 1 && f->state.handoff.phase == MCH_EMPTY);
    history_ui(&h, 3);
    history_complete(&h, 3);
    ++h.live[1].camera_incarnation; /* Actual P2 camera replaced at the same address. */
    assert(history_begin(&h, 4, 0, 1, 0, 3, 0) == MENU_FINISH_MORE);
    history_ui(&h, 4);
    vh_interrupt(&h.history); /* A cut during independent UI. */
    history_complete(&h, 4);
    assert(!h.history.committed_frame && h.confirmations == 3);
    assert(history_begin(&h, 5, 0, 1, 0, 0, 0) == MENU_FINISH_MORE);
    history_ui(&h, 5);
    history_complete(&h, 5);
    f->evidence.pause_flags = 1;
    assert(history_begin(&h, 6, 0, 1, 0, 0, 0) == MENU_FINISH_MORE && !h.stages);
    history_ui(&h, 6);
    history_complete(&h, 6);
    assert(!h.history.committed_frame);
    f->evidence.pause_flags = 0;
    assert(history_begin(&h, 7, 0, 0, 0, 0, 0) == MENU_FINISH_OK);
    assert(history_begin(&h, 8, 1, 1, 0, 0, 0) == MENU_FINISH_MORE && !h.stages);
    history_ui(&h, 8);
    history_complete(&h, 8);
    assert(history_begin(&h, 9, 0, 0, 0, 0, 0) == MENU_FINISH_OK);
}

static void history_failures(void)
{
    enum { PACKETS, EARLY_PACKETS, COPY_LOST, SUBMIT_LOST, MISSED, PARTIAL, REBIND };
    for (int fault = PACKETS; fault <= REBIND; ++fault) {
        HistoryFixture h;
        history_setup(&h, 0);
        Fixture *f = &h.bank.prior.finish;
        assert(history_begin(&h, 1, 0, 0, 0, 0, 0) == MENU_FINISH_OK);
        h.partial = fault == PARTIAL;
        assert(history_begin(&h, 2, 0, 1, fault == EARLY_PACKETS, 1, 1) == MENU_FINISH_MORE);
        assert(h.stages == (fault == PARTIAL ? 1u : 2u) && h.history.committed_frame == 1);
        history_ui(&h, 2);
        if (fault == REBIND) ++h.live[1].camera_incarnation; /* Recheck after exact ack. */
        h.packets_bad = fault == PACKETS || fault == EARLY_PACKETS;
        if (h.packets_bad) {
            assert(vh_slots_next(&h.history, 2, MENU_SLOT_LATE) == MENU_FINISH_BUILD_FAILED);
            assert(f->state.handoff.phase == (fault == EARLY_PACKETS ? MCH_EMPTY : MCH_PENDING_COPY));
        } else if (fault == MISSED) {
            assert(!vh_slots_abandon(&h.history, 3));
            assert(vh_slots_abandon(&h.history, 2));
        } else if (fault < MISSED) {
            assert(vh_slots_next(&h.history, 2, MENU_SLOT_LATE) == MENU_FINISH_MORE);
            f->fault = fault == COPY_LOST ? COPY_UNKNOWN : SUBMIT_UNKNOWN;
            if (fault == COPY_LOST) {
                assert(vh_slots_next(&h.history, 2, MENU_SLOT_COPY) == MENU_FINISH_COPY_FAILED);
                assert(f->state.handoff.phase == MCH_AWAIT_COPY);
            } else {
                assert(vh_slots_next(&h.history, 2, MENU_SLOT_COPY) == MENU_FINISH_MORE);
                assert(vh_slots_next(&h.history, 2, MENU_SLOT_SUBMIT) == MENU_FINISH_SUBMIT_FAILED);
                assert(f->state.handoff.phase == MCH_AWAIT_SUBMIT);
            }
        } else {
            history_complete(&h, 2);
        }
        assert(!h.history.committed_frame && h.confirmations == (fault == REBIND ? 2u : 1u));
        no_history_access(&h);
        assert(vh_slots_next(&h.history, 2, MENU_SLOT_SUBMIT) == MENU_FINISH_REFUSED);
        assert(h.dispatches == (fault == SUBMIT_LOST || fault >= PARTIAL ? 2u : 1u));
        if (fault < PARTIAL) {
            f->used = 0;
            expect_next_held(f, &h.bank.prior.calls);
        } else {
            assert(history_begin(&h, 3, 0, 0, 0, 0, 0) == MENU_FINISH_OK);
        }
    }
}

static void history_bank(void)
{
    HistoryFixture h;
    history_setup(&h, 1);
    for (unsigned frame = 1; frame <= 2; ++frame) {
        memcpy(h.bank.values, base_values, sizeof h.bank.values); /* Post-maintenance base. */
        assert(history_begin(&h, frame, 0, 1, 0, frame - 1, frame - 1) == MENU_FINISH_MORE);
        assert(menu_split_bank_before_late(&h.bank.bank, MCH_BUILD_SPLIT) == RB_OK);
        history_ui(&h, frame);
        assert(memcmp(h.bank.values, result_values[0], sizeof h.bank.values) == 0);
        h.bank.values[0] = 53;
        history_complete(&h, frame);
        assert(h.bank.fences == frame * 5 && h.bank.values[0] == 53);
    }
}

static void view_history_cases(void)
{
    history_consecutive();
    history_failures();
    history_bank();
}
