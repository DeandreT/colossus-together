/* SPDX-License-Identifier: MIT */
enum AccuracyFault {
    ACC_OK, ACC_LOST_HP, ACC_WRONG_WIDTH, ACC_WRONG_FILL, ACC_NO_STREAM,
    ACC_NO_RECORD, ACC_OTHER_VIEW, ACC_PRIOR_FRAME, ACC_SKIP_WITH_STREAM, ACC_SHORT
};
enum AccuracyRoute { ACC_ORDINARY, ACC_STAGED, ACC_STAGED_EARLY };

typedef struct {
    HudTestCase vitals;
    int draw;
} AccuracyCase;

typedef struct {
    EarlyFixture early; /* first member, as in the existing scheduler fixture */
    HudTargetGroup group[2];
    _Alignas(16) uint8_t bytes[2][HUD_TARGET_GROUP_MAX_QWORDS * 16];
    AccuracyCase cases[2];
    int words[2];
    unsigned context[2], sampled[2], reg_index, exposed;
    enum AccuracyFault fault;
    enum AccuracyRoute route;
    unsigned ui, next_slot;
    LateHudAttempt ordinary_attempts[2];
    const LateHudAttempt *attempts;
    const LateHudAttempt *prior;
} AccuracyFixture;

static enum AccuracyFault accuracy_fault(const AccuracyFixture *f, unsigned view)
{
    return view ? f->fault : ACC_OK;
}

static int accuracy_snapshot(uint32_t actor, HudVitals *out)
{
    AccuracyFixture *f = (AccuracyFixture *)drawing;
    const unsigned view = drawing->words[0x14c / 4];
    assert(view < 2 && !f->sampled[view]++);
    assert(snapshot(actor, out)); /* Original fixture verifies the exact actor and finish. */
    *out = f->cases[view].vitals.vitals;
    return f->cases[view].vitals.ready ? -7 : 0; /* Legacy treats every nonzero as success. */
}

static void accuracy_chain(uint32_t address)
{
    AccuracyFixture *f = (AccuracyFixture *)drawing;
    const unsigned view = drawing->words[0x14c / 4];
    chain(address);
    if (accuracy_fault(f, view) != ACC_NO_STREAM) hud_target_group_chain(&f->group[view], address);
}

static void accuracy_begin(void)
{
    AccuracyFixture *f = (AccuracyFixture *)drawing;
    const unsigned view = drawing->words[0x14c / 4];
    f->reg_index = 0;
    begin();
    if (accuracy_fault(f, view) != ACC_NO_STREAM) hud_target_group_begin(&f->group[view]);
}

static void accuracy_reg(uint64_t id, uint64_t value)
{
    AccuracyFixture *f = (AccuracyFixture *)drawing;
    const unsigned view = drawing->words[0x14c / 4];
    const unsigned i = f->reg_index++;
    const enum AccuracyFault fault = accuracy_fault(f, view);
    reg(id, value);
    if (fault == ACC_NO_STREAM || (fault == ACC_LOST_HP && i >= 11 && i <= 13)) return;
    if (fault == ACC_WRONG_WIDTH && i == 13)
        value = (value & ~UINT64_C(65535)) | (uint16_t)(value + 16);
    if (fault == ACC_WRONG_FILL && i >= 11 && i <= 13) {
        /* Replace the only HP fill with a legal grip fill of the same width and length. */
        const HudTestStream grip = hud_test_expected(view, 0, f->cases[view].vitals.hp);
        assert(id == grip.data[i].id);
        value = grip.data[i].value;
    }
    hud_target_group_reg(&f->group[view], id, value);
}

static void accuracy_end(void)
{
    AccuracyFixture *f = (AccuracyFixture *)drawing;
    const unsigned view = drawing->words[0x14c / 4];
    if (accuracy_fault(f, view) != ACC_NO_STREAM) hud_target_group_end(&f->group[view]);
    end();
}

static int accuracy_draw(void *user, const LateHudFrame *frame, uint32_t camera_in,
                         uint32_t view, LateHudView *out)
{
    AccuracyFixture *f = user;
    assert(view < 2 && f->attempts && !f->attempts[view].binding.frame_id &&
           f->attempts[view].snapshot.outcome == HUD_SNAPSHOT_MISSING);
    assert(draw_view(user, frame, camera_in, view, out));
    const unsigned cap = HUD_TARGET_GROUP_MAX_QWORDS - (accuracy_fault(f, view) == ACC_SHORT);
    return hud_target_group_prepare(&f->group[view], f->bytes[view], cap, out,
                                    dc[view][0x60 / 4], dc[view][0x64 / 4]);
}

static int accuracy_drain(void *user, const LateHudView *view)
{
    AccuracyFixture *f = user;
    const Fixture *base = &f->early.finish;
    const unsigned i = view->view;
    assert(i < 2 && f->sampled[i] == 1 && !f->exposed);
    /* Verify the live owner before doing anything at the drain. */
    assert(view->finish_window_open == 1 && view->frame_id == base->evidence.frame_id &&
           view->identity_gen == base->evidence.identity_gen &&
           i == base->words[0x14c / 4] && view->actor == base->words[0x140 / 4 + i] &&
           view->dc == base->words[0xe4 / 4] && !base->builder && base->layer == 7);

    const unsigned context = f->context[i];
    const HudTargetBinding bound = {view->frame_id, view->identity_gen, i, view->actor, view->dc};
    const HudExtraShadow shadow = {0, 0x44, 1, 6, 1, UINT64_C(0x3f80000080808080), context};
    const HudTargetProof proof = {
        bound, {&shadow, context, 1, 2, dc[i][0x60 / 4], dc[i][0x64 / 4]}, {40, 96}, {240, 360},
    };
    const HudSavedTargets saved = {bound, 0x80120, UINT64_C(0x100000160), 0, 0, context};
    const AccuracyCase c = f->cases[i];
    const enum AccuracyFault fault = accuracy_fault(f, i);
    if (fault == ACC_SKIP_WITH_STREAM) {
        const HudTestStream stream = hud_test_expected(i, 0, 0);
        hud_target_group_chain(&f->group[i], view->dc);
        hud_target_group_begin(&f->group[i]);
        for (unsigned j = 0; j < stream.count; ++j)
            hud_target_group_reg(&f->group[i], stream.data[j].id, stream.data[j].value);
        hud_target_group_end(&f->group[i]);
        hud_target_group_chain(&f->group[i], view->dc);
    }
    uint8_t *area = f->bytes[i];
    hud_test_tag_clear(area);
    hud_test_tag_clear(area + 64);
    const int target_proof = c.draw || fault == ACC_SKIP_WITH_STREAM;
    assert(f->attempts);
    const LateHudAttempt *record = &f->attempts[i];
    assert(record->binding.frame_id == view->frame_id && record->binding.identity_gen == view->identity_gen &&
           record->binding.view == i && record->binding.actor == view->actor && record->binding.dc == view->dc);
    assert(record->snapshot.returned == (c.vitals.ready ? -7 : 0));
    assert(!memcmp(&record->snapshot.vitals, &c.vitals.vitals, sizeof(HudVitals)));
    assert(record->snapshot.outcome == (c.draw ? HUD_SNAPSHOT_DRAW :
           c.vitals.ready ? HUD_SNAPSHOT_INVALID : HUD_SNAPSHOT_UNAVAILABLE));
    if (c.draw) assert(record->snapshot.fills.hp == c.vitals.hp && record->snapshot.fills.grip == c.vitals.grip);
    if (fault == ACC_NO_RECORD) record = NULL;
    if (fault == ACC_OTHER_VIEW) record = &f->attempts[0];
    if (fault == ACC_PRIOR_FRAME) record = f->prior;
    const int words = hud_target_group_take_checked(&f->group[i], view, target_proof ? &proof : NULL,
                                                    target_proof ? &saved : NULL, record);
    f->words[i] = words;
    if (words <= 0) {
        hud_test_tag_clear(area);
        hud_test_tag_clear(area + 64);
    } else {
        const HudTestStream expected = hud_test_selected(hud_test_expected(i, c.vitals.hp, c.vitals.grip),
                                                         context);
        assert(words == (int)expected.count + 19);
        hud_test_bytes(area, UINT64_C(0x1000000000008000) + (unsigned)words - 1);
        hud_test_bytes(area + 8, 14);
        hud_test_payload(area + 96, &expected);
        hud_test_restore_words(area + 16 * (expected.count + 9), context, &shadow);
    }
    uint8_t before[sizeof f->bytes[i]];
    memcpy(before, area, sizeof before);
    assert(hud_target_group_take(&f->group[i], view, &proof, &saved) == -1);
    assert(hud_target_group_take_checked(&f->group[i], view, &proof, &saved, &f->attempts[i]) == -1);
    assert(hud_ct32_take(&f->group[i].writer, &proof.hud) == -1);
    assert(!memcmp(before, area, sizeof before));
    assert(drain_view(user, view)); /* Close verified finish even on a refused HUD. */
    return words >= 0;
}

static MchSubmitResult accuracy_submit(void *user, const MchSubmission *request, MchSubmission *actual)
{
    AccuracyFixture *f = user;
    assert(f->sampled[0] == 1 && f->sampled[1] == 1 && f->words[0] >= 0 && f->words[1] >= 0);
    assert(f->route == ACC_ORDINARY || (f->ui && !f->attempts && f->next_slot == 3));
    f->exposed = (unsigned)(f->words[0] > 0) + (unsigned)(f->words[1] > 0);
    return early_submit(user, request, actual);
}

static int accuracy_slot_owner(void *user, const LateHudFrame *frame, MchBuildMode build,
                               MenuFinishSlot slot)
{
    AccuracyFixture *f = user;
    const Fixture *base = &f->early.finish;
    assert(f->ui && !f->attempts && !f->exposed && (unsigned)slot == f->next_slot);
    ++f->next_slot;
    return build == MCH_BUILD_SPLIT && frame->frame_id == base->evidence.frame_id &&
           frame->identity_gen == base->evidence.identity_gen && base->words[0x14c / 4] == UINT32_MAX;
}

static MenuFinishStatus accuracy_staged(AccuracyFixture *f, MenuFinishCallbacks *calls, uint64_t frame)
{
    Fixture *base = &f->early.finish;
    MenuFinishSlots slots = {0};
    const MenuEarlyCopy grant = {&f->early.grant, early_verify, early_present};
    const MenuEarlyCopy *early = f->route == ACC_STAGED_EARLY ? &grant : NULL;
    const unsigned reads = base->current_reads;
    const uint64_t previous = base->submitted.frame_id;
    assert(menu_finish_slots_begin_checked_hud(&slots, &base->state, frame, camera, 0, calls,
                                               early, accuracy_slot_owner, NULL) == MENU_FINISH_REFUSED);
    assert(base->current_reads == reads && !base->used && !slots.state &&
           base->state.decision.frame_id == previous);
    MenuFinishStatus status;
    {
        LateHudAttempt records[2] = {
            {.binding.frame_id = previous, .snapshot.outcome = HUD_SNAPSHOT_UNAVAILABLE},
            {.binding.frame_id = previous, .snapshot.outcome = HUD_SNAPSHOT_INVALID},
        };
        f->attempts = records;
        if (early) {
            unsigned char before[sizeof records];
            memcpy(before, records, sizeof before);
            calls->current = controlled_current;
            current_fault = (CurrentReadFault){reads + 1, MENU_CURRENT_UNAVAILABLE, NULL, NULL};
            assert(menu_finish_slots_begin_checked_hud(&slots, &base->state, frame, camera, 0, calls,
                                                       early, accuracy_slot_owner, records) == MENU_FINISH_NOT_READY);
            assert(!slots.state && !base->used && !f->early.copies &&
                   base->state.handoff.phase == MCH_PENDING_COPY &&
                   !memcmp(before, records, sizeof before));
        }
        status = menu_finish_slots_begin_checked_hud(&slots, &base->state, frame, camera, 0, calls,
                                                     early, accuracy_slot_owner, records);
        f->attempts = NULL;
    }
    assert(!f->exposed && base->submitted.frame_id == previous);
    assert(menu_finish_slots_next(&slots, frame, MENU_SLOT_SUBMIT) == MENU_FINISH_REFUSED);
    if (status != MENU_FINISH_MORE) {
        assert(status == MENU_FINISH_BUILD_FAILED && !slots.state);
        assert(menu_finish_slots_next(&slots, frame, MENU_SLOT_LATE) == MENU_FINISH_REFUSED);
        assert(menu_finish_slots_next(&slots, frame, MENU_SLOT_COPY) == MENU_FINISH_REFUSED);
        assert(!menu_finish_slots_abandon(&slots, frame));
        return status;
    }
    if (early) assert(f->early.copies == 1 && base->state.handoff.phase == MCH_EMPTY);
    f->ui = 1;
    assert(menu_finish_slots_next(&slots, frame, MENU_SLOT_LATE) == MENU_FINISH_MORE);
    assert(menu_finish_slots_next(&slots, frame, MENU_SLOT_COPY) == MENU_FINISH_MORE);
    assert(!f->exposed && base->submitted.frame_id == previous);
    return menu_finish_slots_next(&slots, frame, MENU_SLOT_SUBMIT);
}

static void accuracy_run(AccuracyFixture *f, AccuracyCase a, AccuracyCase b, unsigned context,
                         enum AccuracyFault fault, uint64_t frame, int p2_words)
{
    Fixture *base = &f->early.finish;
    MenuFinishCallbacks calls;
    if (f->route == ACC_STAGED_EARLY) {
        seed_early(&f->early, MCH_BUILD_SPLIT);
        calls = f->early.calls;
    } else {
        calls = setup(base);
    }
    const HudCallbacks cb = {accuracy_snapshot, get_layer, set_layer, accuracy_chain,
                             accuracy_begin, accuracy_reg, accuracy_end};
    calls.hud = &cb;
    calls.draw_view = accuracy_draw;
    calls.drain_view = accuracy_drain;
    calls.submit = accuracy_submit;
    base->evidence.frame_id = frame;
    base->words[0x14 / 4] = 512;
    f->cases[0] = a;
    f->cases[1] = b;
    f->context[0] = context;
    f->context[1] = 3 - context;
    f->fault = fault;
    memset(f->bytes, 0xa5, sizeof f->bytes);
    f->attempts = f->ordinary_attempts;
    const MenuFinishStatus status = f->route == ACC_ORDINARY ?
        menu_finish_frame_checked_hud(&base->state, frame, camera, 0, &calls, f->ordinary_attempts) :
        accuracy_staged(f, &calls, frame);
    const int p1_words = a.draw ? 33 + 3 * (!!a.vitals.hp + !!a.vitals.grip) : 0;
    assert(f->words[0] == p1_words && f->words[1] == p2_words);
    if (p2_words < 0) {
        TRACE(base, SPLIT_EVENTS);
        assert(status == MENU_FINISH_BUILD_FAILED && !f->exposed && !base->submitted.submission_id &&
               base->state.handoff.phase == MCH_EMPTY && f->words[0] > 0);
        expect_next_held(base, &calls);
    } else {
        if (f->route == ACC_STAGED_EARLY) TRACE(base, EARLY_VERIFY, COPY, SPLIT_EVENTS, LATE, SUBMIT);
        else TRACE(base, SPLIT_EVENTS, LATE, SUBMIT);
        assert(status == MENU_FINISH_OK && base->submitted.frame_id == frame &&
               f->exposed == (unsigned)(p1_words > 0) + (unsigned)(p2_words > 0));
    }
}

static void hud_accuracy_cases(void)
{
    const AccuracyCase partial = {{{32, 128, 96, 128}, 30, 90, 1}, 1};
    const AccuracyCase full = {{{256, 128, 128, 128}, 120, 120, 1}, 1};
    const AccuracyCase subpixel = {{{1, 128, 32, 128}, 0, 30, 1}, 1};
    const AccuracyCase zero = {{{-0.0f, 128, 0, 128}, 0, 0, 1}, 1};
    const AccuracyCase hp_only = {{{32, 128, -9, 128}, 30, 0, 1}, 1};
    const AccuracyCase unavailable = {{{32, 128, 96, 128}, 0, 0, 0}, 0};
    const AccuracyCase invalid = {{{NAN, 128, 32, 128}, 0, 0, 1}, 0};
    const AccuracyCase invalid_max = {{{32, 128, 32, -0.0f}, 0, 0, 1}, 0};
    const AccuracyCase infinite = {{{32, 128, INFINITY, 128}, 0, 0, 1}, 0};
    const AccuracyCase good[][2] = {
        {partial, full}, {full, partial}, {subpixel, hp_only}, {zero, zero},
        {unavailable, invalid}, {invalid_max, unavailable}, {partial, infinite},
    };
    const uint32_t offsets[2][2] = {
        {dc[0][0x60 / 4], dc[0][0x64 / 4]}, {dc[1][0x60 / 4], dc[1][0x64 / 4]},
    };
    for (unsigned i = 0; i < 2; ++i) {
        dc[i][0x60 / 4] = 0xffe1 + i;
        dc[i][0x64 / 4] = 0xf800 + i;
    }
    for (unsigned context = 1; context <= 2; ++context) {
        for (unsigned j = 0; j < sizeof good / sizeof good[0]; ++j) {
            AccuracyFixture f = {.route = j % 2 ? ACC_STAGED : ACC_ORDINARY};
            const AccuracyCase b = good[j][1];
            const int n = b.draw ? 36 + 3 * (!!b.vitals.hp + !!b.vitals.grip) : 0;
            accuracy_run(&f, good[j][0], b, context, ACC_OK, 1, n);
        }
        AccuracyFixture earlier = {0};
        accuracy_run(&earlier, partial, partial, context, ACC_OK, 1, 42);
        for (enum AccuracyFault fault = ACC_LOST_HP; fault <= ACC_SHORT; ++fault) {
            AccuracyFixture f = {.prior = &earlier.ordinary_attempts[1]};
            if (fault == ACC_LOST_HP || fault == ACC_NO_STREAM) f.route = ACC_STAGED;
            const AccuracyCase b = fault == ACC_WRONG_FILL ? hp_only :
                                   fault == ACC_SKIP_WITH_STREAM ? unavailable :
                                   fault == ACC_SHORT ? full : partial;
            accuracy_run(&f, partial, b, context, fault, fault == ACC_PRIOR_FRAME ? 2 : 1, -1);
        }
        accuracy_run(&(AccuracyFixture){0}, partial, unavailable, context, ACC_NO_RECORD, 1, -1);
        accuracy_run(&(AccuracyFixture){0}, partial, invalid, context, ACC_SKIP_WITH_STREAM, 1, -1);
        accuracy_run(&(AccuracyFixture){.route = ACC_STAGED_EARLY}, partial, full, context, ACC_OK, 2, 42);
    }
    for (unsigned i = 0; i < 2; ++i) {
        dc[i][0x60 / 4] = offsets[i][0];
        dc[i][0x64 / 4] = offsets[i][1];
    }
}
