/* SPDX-License-Identifier: MIT */
#include "staged_intervals.h"

enum {
    MST_TEST_OFF, MST_TEST_CLOCKED, MST_TEST_NO_CLOCK, MST_TEST_READ_FAILURE,
    MST_TEST_REGRESSION, MST_TEST_MISSING_COPY
};

typedef struct {
    MstRecord *record;
    uint64_t tick;
    unsigned mode, reads;
} MstTestMeter;

static MstTestMeter *mst_test_meter;

static int mst_test_clock(void *user, uint64_t *out)
{
    MstTestMeter *m = user;
    if (++m->reads == 4) {
        if (m->mode == MST_TEST_READ_FAILURE) return 0;
        if (m->mode == MST_TEST_REGRESSION) { *out = 0; return 1; }
    }
    *out = m->tick;
    return 1;
}

static int mst_test_draw(void *user, const LateHudFrame *frame, uint32_t base,
                         uint32_t view, LateHudView *out)
{
    mst_view_begin(mst_test_meter->record, view);
    mst_test_meter->tick += view ? 19 : 11;
    return draw_view(user, frame, base, view, out);
}

static int mst_test_drain(void *user, const LateHudView *view)
{
    mst_drain_begin(mst_test_meter->record, view->view);
    mst_test_meter->tick += view->view ? 13 : 7;
    const int result = drain_view(user, view);
    mst_drain_end(mst_test_meter->record, view->view);
    return result;
}

static uint32_t mst_test_copy(void *user, const MchSubmission *prior, const MchSourceLease *lease)
{
    MstTestMeter *m = mst_test_meter;
    MstRecord *record = m->mode == MST_TEST_MISSING_COPY ? NULL : m->record;
    mst_copy_begin(record, prior->frame_id, prior->submission_id);
    m->tick += 19;
    const uint32_t result = copy(user, prior, lease);
    mst_copy_end(record, result);
    return result;
}

static uint32_t mst_test_early(void *user, const MchSubmission *prior, const MchSourceLease *lease,
                              const MchDisplayWindow *destination)
{
    MstTestMeter *m = mst_test_meter;
    mst_copy_begin(m->record, prior->frame_id, prior->submission_id);
    m->tick += 19;
    const uint32_t result = early_present(user, prior, lease, destination);
    mst_copy_end(m->record, result);
    return result;
}

static MenuFinishStatus mst_test_call(SlotsFixture *s, MstInterval interval, const MenuEarlyCopy *early)
{
    MstTestMeter *m = mst_test_meter;
    mst_call_begin(m->record, 2, interval);
    m->tick += 2;
    const MenuFinishStatus result = interval == MST_SCENE
        ? menu_finish_slots_begin(&s->slots, &s->early.finish.state, 2, camera, 0,
                                  &s->early.calls, early, slot_owner)
        : menu_finish_slots_next(&s->slots, 2, (MenuFinishSlot)(interval - MST_LATE));
    m->tick += 3;
    mst_call_end(m->record, result,
                 interval == MST_SCENE && result == MENU_FINISH_MORE ? s->slots.build : MCH_BUILD_UNKNOWN);
    return result;
}

static void mst_test_invalid(const MstRecord *record)
{
    const MstTotals sentinel = {1, 2, 3, {4, 5, 6}, 7, 8};
    MstTotals out = sentinel;
    assert(!mst_totals(record, &out));
    assert(memcmp(&out, &sentinel, sizeof out) == 0);
}

static void mst_test_numbers(const MstRecord *r, MstCopy route)
{
    const uint64_t spans[] = {route == MST_EARLY_COPY ? 74u : 55u, 5,
                              route == MST_EARLY_COPY ? 5u : 24u, 5, 11, 7, 19, 13, 19};
    MstTotals out;
    assert(mst_totals(r, &out));
    for (unsigned i = 0; i < MST_SPAN_COUNT; ++i)
        assert(r->spans[i].end - r->spans[i].begin == spans[i]);
    assert(out.elapsed == 115 && out.scheduler_elapsed == 89 && out.gap_elapsed == 26);
    assert(out.gaps[0] == 16 && out.gaps[1] == 3 && out.gaps[2] == 7);
    assert(out.scene_other == 5 && out.copy_slot_other == 5);
    assert(r->saw_refusal && r->copy == route && r->copy_result == 1);
    assert(r->copy_frame_id == 1 && r->copy_submission_id == 101);
}

static void mst_test_pass(Fixture *out, MstCopy route, unsigned mode, int copy_fails)
{
    SlotsFixture s;
    slot_setup(&s);
    EarlyFixture *e = &s.early;
    Fixture *f = &e->finish;
    assert(run(f, &e->calls, 1, 0) == MENU_FINISH_OK);
    f->used = 0;
    f->evidence.frame_id = 2;
    if (route == MST_EARLY_COPY) {
        const MenuFinishCallbacks saved = e->calls;
        arm_early(e);
        e->calls = saved;
    }
    e->calls.draw_view = mst_test_draw;
    e->calls.drain_view = mst_test_drain;
    e->calls.copy = mst_test_copy;
    e->calls.late_packets = slot_late;
    e->calls.submit = slot_submit;
    e->unknown_copy = copy_fails;
    const MenuEarlyCopy early = {&e->grant, early_verify, mst_test_early};
    const MenuEarlyCopy *option = route == MST_EARLY_COPY ? &early : NULL;

    MstRecord initial, record;
    MstTestMeter meter = {.tick = 100};
    mst_test_meter = &meter;
    meter.record = mode == MST_TEST_OFF ? NULL : &initial;
    mst_start(meter.record, 2, route, NULL, NULL);
    e->calls.current = controlled_current;
    current_fault = (CurrentReadFault){f->current_reads + 1u, MENU_CURRENT_UNAVAILABLE, NULL, NULL};
    assert(mst_test_call(&s, MST_SCENE, option) == MENU_FINISH_NOT_READY);
    assert(!s.slots.state && !f->used && f->state.handoff.phase == MCH_PENDING_COPY);
    if (meter.record) {
        assert(initial.outcome == MST_NOT_READY && initial.finish_status == MENU_FINISH_NOT_READY);
        mst_test_invalid(&initial);
    }

    e->calls.current = current;
    meter.record = mode == MST_TEST_OFF ? NULL : &record;
    meter.mode = mode;
    mst_start(meter.record, 2, route, mode == MST_TEST_NO_CLOCK ? NULL : mst_test_clock, &meter);
    assert(mst_test_call(&s, MST_SCENE, option) ==
           (copy_fails ? MENU_FINISH_COPY_FAILED : MENU_FINISH_MORE));
    if (!copy_fails) {
        const unsigned before = f->used;
        assert(mst_test_call(&s, MST_SUBMIT, NULL) == MENU_FINISH_REFUSED);
        assert(f->used == before && s.slots.state == &f->state);
        meter.tick += 11; /* Caller gap includes the refused call's five ticks. */
        slot_ui(&s);
        assert(mst_test_call(&s, MST_LATE, NULL) == MENU_FINISH_MORE);
        meter.tick += 3;
        assert(mst_test_call(&s, MST_COPY_SLOT, NULL) == MENU_FINISH_MORE);
        meter.tick += 7;
        assert(mst_test_call(&s, MST_SUBMIT, NULL) == MENU_FINISH_OK);
    }
    assert(!s.slots.state && f->submitted.frame_id == (copy_fails ? 1u : 2u));
    assert(f->state.handoff.phase == (copy_fails ? MCH_AWAIT_COPY : MCH_PENDING_COPY));
    if (meter.record) {
        const MstClock clocks[] = {MST_CLOCK_OK, MST_CLOCK_OK, MST_NO_CLOCK, MST_READ_FAILED,
                                   MST_CLOCK_REGRESSED, MST_CLOCK_OK};
        assert(record.clock == clocks[mode]);
        assert(record.outcome == (copy_fails ? MST_FAILED : MST_COMPLETED));
        assert(record.finish_status == (copy_fails ? MENU_FINISH_COPY_FAILED : MENU_FINISH_OK));
        if (!copy_fails && mode == MST_TEST_CLOCKED) mst_test_numbers(&record, route);
        else mst_test_invalid(&record);
    }
    memcpy(out, f, sizeof *out);
    mst_test_meter = NULL;
}

static void mst_test_compare(MstCopy route, unsigned mode, int copy_fails)
{
    Fixture baseline, marked;
    mst_test_pass(&baseline, route, MST_TEST_OFF, copy_fails);
    mst_test_pass(&marked, route, mode, copy_fails);
    assert(memcmp(&baseline, &marked, sizeof baseline) == 0);
}

static void mst_test_cases(void)
{
    for (unsigned mode = MST_TEST_CLOCKED; mode <= MST_TEST_MISSING_COPY; ++mode)
        mst_test_compare(MST_ORDINARY_COPY, mode, 0);
    mst_test_compare(MST_EARLY_COPY, MST_TEST_CLOCKED, 0);
    mst_test_compare(MST_EARLY_COPY, MST_TEST_CLOCKED, 1);
}
