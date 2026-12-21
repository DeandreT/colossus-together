enum { SLOTS_UI = 120, SLOTS_OWNER };

typedef struct {
    EarlyFixture early;
    MenuFinishSlots slots;
    uint64_t ui_frame;
    unsigned packet_owner, checks;
} SlotsFixture;

static int slot_owner(void *user, const LateHudFrame *frame, MchBuildMode build, MenuFinishSlot step)
{
    SlotsFixture *s = user;
    Fixture *f = &s->early.finish;
    assert(frame->frame_id == s->ui_frame && frame->identity_gen == f->evidence.identity_gen &&
           frame->lifecycle_published == f->evidence.lifecycle_published);
    assert(build != MCH_BUILD_UNKNOWN && f->words[0x14c / 4] == UINT32_MAX);
    assert(menu_finish_slots_next(&s->slots, frame->frame_id, step) == MENU_FINISH_REFUSED);
    assert(!menu_finish_slots_abandon(&s->slots, frame->frame_id));
    ++s->checks;
    event(f, SLOTS_OWNER);
    return s->packet_owner == 1;
}

static int slot_late(void *user, const LateHudFrame *frame, MchBuildMode build)
{
    SlotsFixture *s = user;
    assert(s->ui_frame == frame->frame_id);
    return early_late(user, frame, build);
}

static MchSubmitResult slot_submit(void *user, const MchSubmission *attempt, MchSubmission *actual)
{
    Fixture *f = user;
    assert(f->state.handoff.phase == MCH_AWAIT_SUBMIT && f->events[f->used - 1] == SLOTS_OWNER);
    event(f, SUBMIT);
    *actual = *attempt;
    if (f->fault == SUBMIT_UNKNOWN) return MCH_SUBMIT_UNKNOWN;
    if (f->fault == NOT_SUBMITTED) return MCH_PROVED_NOT_SUBMITTED;
    f->submitted = *attempt;
    return MCH_SUBMITTED;
}

static void slot_setup(SlotsFixture *s)
{
    *s = (SlotsFixture){0};
    Fixture *f = &s->early.finish;
    s->early.calls = setup(f);
    s->packet_owner = 1;
    f->verified_bank_mask = 3;
}

static MenuFinishStatus slot_begin(SlotsFixture *s, uint64_t frame, unsigned fade, int early)
{
    Fixture *f = &s->early.finish;
    /* This stack object is gone before any later slot runs. */
    const MenuEarlyCopy grant = {&s->early.grant, early_verify, early_present};
    f->evidence.frame_id = frame;
    return menu_finish_slots_begin(&s->slots, &f->state, frame, fade ? 0 : camera, fade,
                                   &s->early.calls, early ? &grant : NULL, slot_owner);
}

static void slot_ui(SlotsFixture *s)
{
    s->ui_frame = s->early.finish.evidence.frame_id;
    event(&s->early.finish, SLOTS_UI);
}

static void slot_flow(void)
{
    SlotsFixture s;
    slot_setup(&s);
    Fixture *f = &s.early.finish;
    s.early.calls.late_packets = slot_late;
    s.early.calls.submit = slot_submit;
    for (uint64_t frame = 1; frame <= 4; ++frame) {
        unsigned fade = frame == 3;
        f->evidence.pause_flags = frame == 2;
        assert(slot_begin(&s, frame, fade, 0) == MENU_FINISH_MORE);
        if (fade) assert(f->used == 0 && f->state.decision.phase == MCD_PHASE_SKIPPED);
        else if (frame == 2) TRACE(f, SHADOW_DRAIN, RESTORE, DRAW_FULL);
        else TRACE(f, SPLIT_EVENTS);
        assert(menu_finish_slots_next(&s.slots, frame, MENU_SLOT_SUBMIT) == MENU_FINISH_REFUSED);
        assert(menu_finish_slots_next(&s.slots, frame + 1, MENU_SLOT_LATE) == MENU_FINISH_REFUSED);
        refused_without_read(f, &s.early.calls, frame + 1);
        MenuFinishSlots other = {0};
        assert(menu_finish_slots_begin(&other, &f->state, frame + 1, camera, 0,
                                       &s.early.calls, NULL, slot_owner) == MENU_FINISH_REFUSED);
        f->evidence.frame_id = frame;
        slot_ui(&s);
        assert(menu_finish_slots_next(&s.slots, frame, MENU_SLOT_LATE) == MENU_FINISH_MORE);
        if (fade || frame == 2) TRACE(f, SLOTS_UI, SLOTS_OWNER, LATE, OUTER);
        else TRACE(f, SLOTS_UI, SLOTS_OWNER, LATE);
        assert(menu_finish_slots_next(&s.slots, frame, MENU_SLOT_LATE) == MENU_FINISH_REFUSED);
        assert(menu_finish_slots_next(&s.slots, frame, MENU_SLOT_COPY) == MENU_FINISH_MORE);
        if (frame == 1) TRACE(f, SLOTS_OWNER);
        else TRACE(f, SLOTS_OWNER, PROOF, COPY);
        assert(f->state.handoff.phase == MCH_EMPTY && f->state.handoff.last_attempt_id < 100 + frame);
        assert(menu_finish_slots_next(&s.slots, frame, MENU_SLOT_COPY) == MENU_FINISH_REFUSED);
        assert(menu_finish_slots_next(&s.slots, frame, MENU_SLOT_SUBMIT) == MENU_FINISH_OK);
        TRACE(f, SLOTS_OWNER, SUBMIT);
        assert(f->state.handoff.phase == MCH_PENDING_COPY && f->submitted.frame_id == frame);
        assert(menu_finish_slots_next(&s.slots, frame, MENU_SLOT_SUBMIT) == MENU_FINISH_REFUSED);
    }
    assert(s.checks == 12);
}

static void slot_failures(void)
{
    enum {
        COPY_UNCERTAIN, SUBMIT_UNCERTAIN, SUBMIT_NEGATIVE, SUBMIT_OWNER_LOST,
        OWNER_LOST, CHANGED, UNAVAILABLE, ABANDON
    };
    for (int fault = COPY_UNCERTAIN; fault <= ABANDON; ++fault) {
        SlotsFixture s;
        slot_setup(&s);
        Fixture *f = &s.early.finish;
        assert(run(f, &s.early.calls, 1, 0) == MENU_FINISH_OK);
        TRACE(f, SPLIT_EVENTS, LATE, SUBMIT);
        s.early.calls.late_packets = slot_late;
        s.early.calls.submit = slot_submit;
        s.early.calls.current = controlled_current;
        current_fault = (CurrentReadFault){f->current_reads + 1u, MENU_CURRENT_UNAVAILABLE, NULL, NULL};
        assert(slot_begin(&s, 2, 1, 0) == MENU_FINISH_NOT_READY);
        assert(!s.slots.state && !f->used && f->state.decision.frame_id == 1);
        assert(slot_begin(&s, 2, 1, 0) == MENU_FINISH_MORE && !f->used);
        slot_ui(&s);
        if (fault == OWNER_LOST) s.packet_owner = 2;
        if (fault == CHANGED) ++f->evidence.identity_gen;
        if (fault == UNAVAILABLE)
            current_fault = (CurrentReadFault){f->current_reads + 1u, MENU_CURRENT_UNAVAILABLE, NULL, NULL};
        if (fault == ABANDON) {
            assert(menu_finish_slots_abandon(&s.slots, 2));
            TRACE(f, SLOTS_UI);
        } else if (fault >= OWNER_LOST) {
            assert(menu_finish_slots_next(&s.slots, 2, MENU_SLOT_LATE) == MENU_FINISH_BUILD_FAILED);
            if (fault == OWNER_LOST) TRACE(f, SLOTS_UI, SLOTS_OWNER);
            else TRACE(f, SLOTS_UI);
        } else {
            assert(menu_finish_slots_next(&s.slots, 2, MENU_SLOT_LATE) == MENU_FINISH_MORE);
            TRACE(f, SLOTS_UI, SLOTS_OWNER, LATE, OUTER);
            if (fault == COPY_UNCERTAIN) f->fault = COPY_UNKNOWN;
            assert(menu_finish_slots_next(&s.slots, 2, MENU_SLOT_COPY) ==
                   (fault == COPY_UNCERTAIN ? MENU_FINISH_COPY_FAILED : MENU_FINISH_MORE));
            TRACE(f, SLOTS_OWNER, PROOF, COPY);
            if (fault == SUBMIT_OWNER_LOST) {
                s.packet_owner = 2;
                assert(menu_finish_slots_next(&s.slots, 2, MENU_SLOT_SUBMIT) == MENU_FINISH_BUILD_FAILED);
                TRACE(f, SLOTS_OWNER);
                assert(f->state.handoff.last_attempt_id == 101);
            } else if (fault != COPY_UNCERTAIN) {
                f->fault = fault == SUBMIT_UNCERTAIN ? SUBMIT_UNKNOWN : NOT_SUBMITTED;
                assert(menu_finish_slots_next(&s.slots, 2, MENU_SLOT_SUBMIT) == MENU_FINISH_SUBMIT_FAILED);
                TRACE(f, SLOTS_OWNER, SUBMIT);
            }
        }
        assert(f->state.handoff.phase == (fault == COPY_UNCERTAIN ? MCH_AWAIT_COPY :
               fault == SUBMIT_UNCERTAIN ? MCH_AWAIT_SUBMIT :
               fault <= SUBMIT_OWNER_LOST ? MCH_EMPTY : MCH_PENDING_COPY));
        assert(!s.slots.state && f->submitted.frame_id == 1);
        assert(menu_finish_slots_next(&s.slots, 2, MENU_SLOT_LATE) == MENU_FINISH_REFUSED);
        expect_next_held(f, &s.early.calls);
    }
}

static void slot_early(void)
{
    for (int fault = 0; fault < 3; ++fault) {
        SlotsFixture s = {0};
        seed_early(&s.early, MCH_BUILD_SPLIT);
        Fixture *f = &s.early.finish;
        s.packet_owner = 1;
        s.early.calls.late_packets = slot_late;
        s.early.calls.submit = slot_submit;
        f->evidence.pause_flags = 1;
        s.early.unknown_copy = fault == 2;
        assert(slot_begin(&s, 2, 0, 1) == (fault == 2 ? MENU_FINISH_COPY_FAILED : MENU_FINISH_MORE));
        if (fault == 2) {
            TRACE(f, EARLY_VERIFY, COPY);
            assert(!s.slots.state && f->state.handoff.phase == MCH_AWAIT_COPY);
            expect_next_held(f, &s.early.calls);
            continue;
        }
        TRACE(f, EARLY_VERIFY, COPY, SHADOW_DRAIN, RESTORE, DRAW_FULL);
        slot_ui(&s);
        if (fault) f->fault = FAILED_OUTER;
        assert(menu_finish_slots_next(&s.slots, 2, MENU_SLOT_LATE) ==
               (fault ? MENU_FINISH_BUILD_FAILED : MENU_FINISH_MORE));
        TRACE(f, SLOTS_UI, SLOTS_OWNER, LATE, OUTER);
        assert(s.early.copies == 1 && f->state.handoff.phase == MCH_EMPTY);
        if (fault) {
            expect_next_held(f, &s.early.calls);
        } else {
            assert(menu_finish_slots_next(&s.slots, 2, MENU_SLOT_COPY) == MENU_FINISH_MORE);
            TRACE(f, SLOTS_OWNER);
            assert(menu_finish_slots_next(&s.slots, 2, MENU_SLOT_SUBMIT) == MENU_FINISH_OK);
            TRACE(f, SLOTS_OWNER, SUBMIT);
        }
    }
}

static void slot_identity_floor(void)
{
    for (int route = 0; route < 3; ++route) {
        SlotsFixture s;
        slot_setup(&s);
        Fixture *f = &s.early.finish;
        f->evidence.identity_gen = 21;
        assert(run(f, &s.early.calls, 1, 0) == MENU_FINISH_OK);
        TRACE(f, SPLIT_EVENTS, LATE, SUBMIT);
        f->evidence.identity_gen = 30;
        assert(run(f, &s.early.calls, 2, 1) == MENU_FINISH_OK);
        TRACE(f, LATE, OUTER, PROOF, COPY, SUBMIT);
        assert(f->state.decision.max_identity_gen == 21);
        f->evidence.identity_gen = 29;
        arm_early(&s.early);
        const MenuFinishStatus result = route == 0 ? run(f, &s.early.calls, 3, 0) :
                                        slot_begin(&s, 3, 0, route == 2);
        assert(result == MENU_FINISH_BUILD_FAILED && !f->used && !s.slots.state);
        assert(f->state.handoff.phase == MCH_PENDING_COPY && f->state.handoff.record.identity_gen == 30);
    }
}

static int bank_slot_owner(void *user, const LateHudFrame *frame, MchBuildMode build, MenuFinishSlot step)
{
    SplitBankFixture *f = user;
    assert(frame->frame_id == 1 && build == MCH_BUILD_SPLIT && step <= MENU_SLOT_SUBMIT);
    return f->bank.phase == RB_IDLE && f->bank.fault == RB_OK;
}

static void slot_bank(void)
{
    SplitBankFixture f = {0};
    Fixture *s = &f.prior.finish;
    MenuFinishSlots slots = {0};
    f.prior.calls = setup(s);
    install_adapters(&f);
    f.prior.calls.late_packets = f.forward_late; /* Close before UI instead. */
    s->evidence.frame_id = 1;
    assert(menu_finish_slots_begin(&slots, &s->state, 1, camera, 0, &f.prior.calls,
                                   NULL, bank_slot_owner) == MENU_FINISH_MORE);
    TRACE(s, P1_ATTEMPT(HUD_0), P2_DONE);
    assert(memcmp(f.values, result_values[1], sizeof f.values) == 0);
    assert(menu_split_bank_before_late(&f.bank, MCH_BUILD_SPLIT) == RB_OK);
    event(s, SLOTS_UI);
    assert(f.bank.phase == RB_IDLE && memcmp(f.values, result_values[0], sizeof f.values) == 0);
    f.values[0] = 53; /* Independent UI can use the restored range. */
    assert(menu_finish_slots_next(&slots, 1, MENU_SLOT_LATE) == MENU_FINISH_MORE);
    TRACE(s, P1_RESTORED, SLOTS_UI, LATE);
    assert(menu_finish_slots_next(&slots, 1, MENU_SLOT_COPY) == MENU_FINISH_MORE);
    assert(menu_finish_slots_next(&slots, 1, MENU_SLOT_SUBMIT) == MENU_FINISH_OK);
    TRACE(s, SUBMIT);
    assert(f.fences == 5 && f.values[0] == 53);
}

static void scheduler_slots_cases(void)
{
    slot_flow();
    slot_failures();
    slot_early();
    slot_identity_floor();
    slot_bank();
}
