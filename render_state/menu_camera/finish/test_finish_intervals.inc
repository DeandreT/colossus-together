#include "finish_intervals.h"

typedef enum {
    SPLIT_PASS, PAUSED_PASS, FADE_PASS, WAIT_PASS, UNKNOWN_COPY_PASS,
    INCOMPLETE_VIEW, FAILED_CLOCK_PASS, REGRESSED_CLOCK_PASS, MISSING_COPY_ADAPTER
} Scenario;

typedef struct {
    const Fixture *finish;
    Scenario scenario;
} FakeClock;

static uint64_t ticks(size_t events, uint32_t reads)
{
    return 1000u + events * (10u + events) + reads;
}

static int read_ticks(void *user, uint64_t *out)
{
    const FakeClock *clock = user;
    const Fixture *f = clock->finish;
    const int last = f->used ? f->events[f->used - 1] : 0;
    if (clock->scenario == FAILED_CLOCK_PASS && last == HUD_0) return 0;
    if (clock->scenario == REGRESSED_CLOCK_PASS && last == HUD_1) {
        *out = 0;
        return 1;
    }
    *out = ticks(f->used, f->current_reads);
    return 1;
}

static void setup_pass(EarlyFixture *e, int early, Scenario scenario)
{
    Fixture *f = &e->finish;
    if (early) {
        seed_early(e, MCH_BUILD_SPLIT);
    } else {
        *e = (EarlyFixture){0};
        e->calls = setup(f);
        f->verified_bank_mask = 3;
        assert(run(f, &e->calls, 1, 0) == MENU_FINISH_OK);
        f->used = 0;
    }
    f->evidence.pause_flags = scenario == PAUSED_PASS;
    if (scenario == WAIT_PASS) {
        e->calls.current = controlled_current;
        current_fault = (CurrentReadFault){f->current_reads + 1, MENU_CURRENT_UNAVAILABLE, NULL, NULL};
    }
    if (scenario == UNKNOWN_COPY_PASS) {
        f->fault = COPY_UNKNOWN;
        e->unknown_copy = 1;
    }
    if (scenario == INCOMPLETE_VIEW) f->fault = FAILED_FINISH;
    if (scenario == MISSING_COPY_ADAPTER && !early) e->calls.copy = NULL;
}

static MenuFinishStatus attempt(EarlyFixture *e, int early, Scenario scenario,
                                uint64_t frame, MftRecord *record)
{
    Fixture *f = &e->finish;
    const MenuEarlyCopy opt = {&e->grant, early_verify,
                               scenario == MISSING_COPY_ADAPTER ? NULL : early_present};
    f->evidence.frame_id = frame;
    const uint32_t fade = scenario == FADE_PASS;
    const uint32_t cam = fade ? 0 : camera;
    if (record) {
        FakeClock clock = {f, scenario};
        return mft_run(&f->state, frame, cam, fade, &e->calls, early ? &opt : NULL,
                        read_ticks, &clock, record);
    }
    return early ? menu_finish_frame_early_copy(&f->state, frame, cam, fade, &e->calls, &opt)
                 : menu_finish_frame(&f->state, frame, cam, fade, &e->calls);
}

static void same_submission(const MchSubmission *a, const MchSubmission *b)
{
    assert(a->frame_id == b->frame_id && a->identity_gen == b->identity_gen &&
           a->submission_id == b->submission_id && a->build == b->build);
    assert(a->copy.layout_id == b->copy.layout_id && a->copy.source_id == b->copy.source_id &&
           a->copy.source_generation == b->copy.source_generation && a->copy.mode == b->copy.mode);
}

static void same_effects(const EarlyFixture *a, const EarlyFixture *b)
{
    const Fixture *f = &a->finish, *g = &b->finish;
    const MenuFinishState *s = &f->state, *t = &g->state;
    assert(f->used == g->used && f->current_reads == g->current_reads && f->late_build == g->late_build);
    assert(memcmp(f->events, g->events, f->used * sizeof f->events[0]) == 0);
    assert(memcmp(f->words, g->words, sizeof f->words) == 0 && f->builder == g->builder && f->layer == g->layer);
    assert(f->evidence.evidence_seq == g->evidence.evidence_seq &&
           f->evidence.identity_gen == g->evidence.identity_gen &&
           f->evidence.shadow_local_dirty == g->evidence.shadow_local_dirty);
    assert(s->busy == t->busy && s->decision.frame_id == t->decision.frame_id &&
           s->decision.phase == t->decision.phase && s->decision.effective_mode == t->decision.effective_mode &&
           s->decision.last_reason == t->decision.last_reason && s->hud.attempted_frame == t->hud.attempted_frame &&
           s->hud.attempted_views == t->hud.attempted_views);
    assert(s->handoff.phase == t->handoff.phase &&
           s->handoff.last_attempt_id == t->handoff.last_attempt_id &&
           s->handoff.issued_lease_id == t->handoff.issued_lease_id &&
           s->handoff.last_submitted_frame == t->handoff.last_submitted_frame);
    same_submission(&s->handoff.record, &t->handoff.record);
    same_submission(&f->submitted, &g->submitted);
    assert(a->copies == b->copies && memcmp(a->pages, b->pages, sizeof a->pages) == 0 &&
           memcmp(a->presented, b->presented, sizeof a->presented) == 0);
}

static void span_is(MftSpan span, uint64_t begin, uint64_t end)
{
    assert(span.begin == begin && span.end == end);
}

static void totals(const MftRecord *r)
{
    uint64_t sum = r->remaining;
    assert((r->closed & ~r->entered) == 0);
    for (unsigned i = 0; i < MFT_SPAN_COUNT; ++i) {
        if (!(r->closed & (1u << i))) continue;
        const MftSpan span = r->spans[i];
        assert(r->pass.begin <= span.begin && span.begin <= span.end && span.end <= r->pass.end);
        for (unsigned j = 0; j < i; ++j) {
            if (!(r->closed & (1u << j))) continue;
            assert(r->spans[j].end <= span.begin || span.end <= r->spans[j].begin);
        }
        sum += span.end - span.begin;
    }
    assert(sum == r->pass.end - r->pass.begin);
}

static void split_spans(const MftRecord *r, int early, uint32_t initial)
{
    const size_t first_draw_events = early ? 2 : 0;
    const uint32_t first_draw_reads = initial + (early ? 4 : 2);
    const size_t copy_events = early ? 1 : 10;
    const uint32_t copy_reads = initial + (early ? 2 : 12);
    span_is(r->spans[MFT_P1_WORK], ticks(first_draw_events, first_draw_reads),
            ticks(first_draw_events + 3, first_draw_reads + 3));
    span_is(r->spans[MFT_P1_DRAIN], ticks(first_draw_events + 3, first_draw_reads + 3),
            ticks(first_draw_events + 4, first_draw_reads + 3));
    span_is(r->spans[MFT_P2_WORK], ticks(first_draw_events + 4, first_draw_reads + 4),
            ticks(first_draw_events + 7, first_draw_reads + 7));
    span_is(r->spans[MFT_P2_DRAIN], ticks(first_draw_events + 7, first_draw_reads + 7),
            ticks(first_draw_events + 8, first_draw_reads + 7));
    span_is(r->spans[MFT_COPY], ticks(copy_events, copy_reads), ticks(copy_events + 1, copy_reads));
}

static void check_pass(int early, Scenario scenario)
{
    EarlyFixture base, measured;
    MftRecord r;
    setup_pass(&base, early, scenario);
    const MenuFinishStatus baseline = attempt(&base, early, scenario, 2, NULL);
    setup_pass(&measured, early, scenario);
    const uint32_t initial = measured.finish.current_reads;
    memset(&r, 0xa5, sizeof r);
    assert(attempt(&measured, early, scenario, 2, &r) == baseline);
    same_effects(&base, &measured);
    assert(r.status == baseline && r.frame_id == 2);

    const uint32_t copy_bit = 1u << MFT_COPY;
    const int copied = scenario != WAIT_PASS && scenario != MISSING_COPY_ADAPTER &&
                       (early || scenario != INCOMPLETE_VIEW);
    assert(r.copy_slot == (copied ? (early ? MFT_EARLY_COPY : MFT_ORDINARY_COPY) : MFT_NO_COPY));
    assert(r.copy_frame_id == (copied ? 1u : 0u) && r.copy_submission_id == (copied ? 101u : 0u));
    assert(r.copy_result == (uint32_t)(copied && scenario != UNKNOWN_COPY_PASS));
    assert((r.closed & copy_bit) == (copied ? copy_bit : 0u));
    const MftClockStatus clock_status = scenario == FAILED_CLOCK_PASS ? MFT_READ_FAILED :
        scenario == REGRESSED_CLOCK_PASS ? MFT_CLOCK_REGRESSED : MFT_CLOCK_OK;
    assert(r.clock_status == clock_status);
    if (clock_status == MFT_CLOCK_OK) {
        span_is(r.pass, ticks(0, initial), ticks(measured.finish.used, measured.finish.current_reads));
        totals(&r);
    } else {
        const MftInterval work = scenario == FAILED_CLOCK_PASS ? MFT_P1_WORK : MFT_P2_WORK;
        assert(r.spans[work].begin && !r.spans[work].end && !r.pass.end);
    }
    for (unsigned i = 0; i < MFT_SPAN_COUNT; ++i) {
        if (!(r.entered & (1u << i))) span_is(r.spans[i], 0, 0);
        else if (!(r.closed & (1u << i))) assert(!r.spans[i].end);
    }

    if (scenario == WAIT_PASS) {
        assert(baseline == MENU_FINISH_NOT_READY && !r.entered && !r.closed && r.remaining == 1);
        assert(measured.finish.state.handoff.phase == MCH_PENDING_COPY && !measured.finish.used &&
               measured.finish.state.decision.frame_id == 1 && measured.finish.current_reads == initial + 1);
        /* A retry is explicitly requested by the caller; the diagnostic has done none. */
        drawing = &base.finish;
        assert(attempt(&base, early, SPLIT_PASS, 2, NULL) == MENU_FINISH_OK);
        drawing = &measured.finish;
        MftRecord retry;
        assert(attempt(&measured, early, SPLIT_PASS, 2, &retry) == MENU_FINISH_OK);
        same_effects(&base, &measured);
        assert(retry.frame_id == 2 && retry.copy_submission_id == 101 && retry.status == MENU_FINISH_OK);
        split_spans(&retry, early, initial + 1);
    } else if (scenario == UNKNOWN_COPY_PASS || scenario == INCOMPLETE_VIEW) {
        if (scenario == UNKNOWN_COPY_PASS) {
            assert(baseline == MENU_FINISH_COPY_FAILED && measured.finish.state.handoff.phase == MCH_AWAIT_COPY);
            assert(r.closed == (early ? copy_bit : (1u << MFT_SPAN_COUNT) - 1u));
        } else {
            assert(baseline == MENU_FINISH_BUILD_FAILED && (r.entered & (1u << MFT_P2_WORK)));
            assert(!(r.closed & (1u << MFT_P2_WORK)) && !(r.entered & (1u << MFT_P2_DRAIN)));
        }
        const size_t used = measured.finish.used;
        const uint32_t reads = measured.finish.current_reads;
        MftRecord held;
        assert(attempt(&base, early, SPLIT_PASS, 3, NULL) == MENU_FINISH_REFUSED);
        assert(attempt(&measured, early, SPLIT_PASS, 3, &held) == MENU_FINISH_REFUSED);
        same_effects(&base, &measured);
        assert(held.status == MENU_FINISH_REFUSED && !held.entered && !held.closed &&
               measured.finish.used == used && measured.finish.current_reads == reads);
        assert(held.clock_status == MFT_CLOCK_OK && held.pass.begin == held.pass.end && !held.remaining);
    } else if (scenario == MISSING_COPY_ADAPTER) {
        assert(baseline == MENU_FINISH_COPY_FAILED && !(r.entered & copy_bit));
    } else {
        assert(baseline == MENU_FINISH_OK);
        if (scenario == FADE_PASS || scenario == PAUSED_PASS) {
            assert(r.entered == copy_bit && r.closed == copy_bit);
            assert(measured.finish.submitted.build == (scenario == FADE_PASS ? MCH_BUILD_SKIPPED : MCH_BUILD_FULLSCREEN));
        } else {
            assert(r.entered == (1u << MFT_SPAN_COUNT) - 1u && r.closed == r.entered);
            if (scenario == SPLIT_PASS) split_spans(&r, early, initial);
            else assert(r.remaining == 0); /* Invalid clock is never summed. */
        }
    }
}

static int forbidden_clock(void *user, uint64_t *out)
{
    (void)user;
    (void)out;
    assert(0 && "no timestamp read without a record");
    return 0;
}

static void optional_clock(void)
{
    EarlyFixture base = {0}, bypassed = {0}, missing_clock = {0};
    base.calls = setup(&base.finish);
    assert(run(&base.finish, &base.calls, 1, 1) == MENU_FINISH_OK);
    bypassed.calls = setup(&bypassed.finish);
    bypassed.finish.evidence.frame_id = 1;
    assert(mft_run(&bypassed.finish.state, 1, 0, 1, &bypassed.calls, NULL,
                    forbidden_clock, NULL, NULL) == MENU_FINISH_OK);
    same_effects(&base, &bypassed);
    missing_clock.calls = setup(&missing_clock.finish);
    missing_clock.finish.evidence.frame_id = 1;
    MftRecord r;
    assert(mft_run(&missing_clock.finish.state, 1, 0, 1, &missing_clock.calls, NULL,
                    NULL, NULL, &r) == MENU_FINISH_OK);
    same_effects(&base, &missing_clock);
    assert(r.status == MENU_FINISH_OK && r.clock_status == MFT_NO_CLOCK && !r.entered && !r.closed);
}

static void reuse_record(void)
{
    EarlyFixture e;
    setup_pass(&e, 0, SPLIT_PASS);
    MftRecord r;
    assert(attempt(&e, 0, SPLIT_PASS, 2, &r) == MENU_FINISH_OK);
    assert(r.closed == (1u << MFT_SPAN_COUNT) - 1u && r.copy_frame_id == 1 &&
           r.copy_submission_id == 101 && r.copy_result == 1 && r.remaining);

    Fixture *f = &e.finish;
    const size_t used = f->used;
    const uint32_t reads = f->current_reads;
    e.calls.current = controlled_current;
    current_fault = (CurrentReadFault){reads + 1, MENU_CURRENT_UNAVAILABLE, NULL, NULL};
    f->evidence.frame_id = 3;
    assert(mft_run(&f->state, 3, camera, 0, &e.calls, NULL, NULL, NULL, &r) ==
           MENU_FINISH_NOT_READY);
    assert(f->used == used && f->current_reads == reads + 1 &&
           f->state.handoff.phase == MCH_PENDING_COPY && f->state.handoff.record.submission_id == 102);
    assert(r.frame_id == 3 && r.status == MENU_FINISH_NOT_READY && r.clock_status == MFT_NO_CLOCK);
    assert(!r.copy_frame_id && !r.copy_submission_id && !r.copy_result &&
           r.copy_slot == MFT_NO_COPY && !r.entered && !r.closed && !r.remaining);
    span_is(r.pass, 0, 0);
    for (unsigned i = 0; i < MFT_SPAN_COUNT; ++i) span_is(r.spans[i], 0, 0);
}

static void finish_intervals(void)
{
    optional_clock();
    reuse_record();
    for (int early = 0; early <= 1; ++early) {
        for (Scenario scenario = SPLIT_PASS; scenario <= MISSING_COPY_ADAPTER; ++scenario)
            check_pass(early, scenario);
    }
}
