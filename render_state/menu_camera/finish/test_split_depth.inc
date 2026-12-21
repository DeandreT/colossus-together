/* SPDX-License-Identifier: MIT */
enum DepthFault {
    DEPTH_OK, DEPTH_SCENE_FORMAT, DEPTH_MIX_SCENE, DEPTH_MIX_HUD, DEPTH_SAVED_Z32,
    DEPTH_SAVED_INTERNAL_31, DEPTH_SAVED_INTERNAL_30, DEPTH_SAVED_RESERVED, DEPTH_SAVED_CONTEXT,
    DEPTH_HUD_ALIAS, DEPTH_HUD_EXTENT, DEPTH_HUD_FILL
};
enum { DEPTH_FIRST = 11, DEPTH_A = 117, DEPTH_B = 231, DEPTH_Z0 = 344, DEPTH_Z1 = 456 };

typedef struct {
    ColorFixture color;
    enum DepthFault fault;
    unsigned z24, reverse;
} DepthFixture;

static unsigned depth_scene_context(const DepthFixture *f, unsigned view)
{
    return 1 + (view ^ f->reverse);
}

static void depth_word(const uint8_t *bytes, unsigned index, uint64_t id, uint64_t value)
{
    hud_test_bytes(bytes + 16 * index, value);
    hud_test_bytes(bytes + 16 * index + 8, id);
}

static void depth_scene_oracle(const SplitSetupPacket *packet, unsigned first, unsigned view,
                               unsigned context, unsigned z24)
{
    const uint64_t mask = view ? UINT64_C(0x0000230000000000) : UINT64_C(0xff02000000000000);
    const uint64_t zbuf = (view ? DEPTH_Z1 : DEPTH_Z0) + (z24 ? UINT64_C(0x1000000) : 0) +
                          (view ? 0 : UINT64_C(0x100000000));
    const unsigned bank = context - 1;
    depth_word(packet->bytes, 0, 14, UINT64_C(0x1000000000008006));
    depth_word(packet->bytes, 1, 0x1a, 1);
    depth_word(packet->bytes, 2, 0x4c + bank, mask | UINT64_C(0x80000) | (first + 56 * view));
    depth_word(packet->bytes, 3, 0x4e + bank, zbuf);
    depth_word(packet->bytes, 4, 0x18 + bank, UINT64_C(0x0000790000007000));
    depth_word(packet->bytes, 5, 0x40 + bank, UINT64_C(0x00df000001ff0000));
    depth_word(packet->bytes, 6, 0, 3 + 512 * bank);
}

static void depth_scene_controls(const McdState *decision, const LateHudFrame *frame,
                                 const LateHudView *view, const SplitSetupExpectation *good,
                                 const SplitSetupPacket *packet)
{
    SplitSetupPacket untouched;
    memset(untouched.bytes, 0xa5, sizeof untouched.bytes);
    for (unsigned i = 0; i < 6; ++i) {
        SplitSetupExpectation bad = *good;
        switch (i) {
        case 0: bad.depth[1].page = 457; break;
        case 1: bad.depth[1].page = bad.color[1].page; break;
        case 2: bad.depth[1].count = 55; break;
        case 3: ++bad.actor; break;
        case 4: ++bad.frame.identity_gen; break;
        case 5: ++bad.dc; break;
        }
        assert(!split_setup_packet_build_z24(decision, frame, view->view, view, &bad, &untouched));
        hud_test_canary(untouched.bytes, 0, sizeof untouched.bytes);
        assert(!split_setup_packet_check_z24(decision, frame, view->view, view, &bad, packet, sizeof *packet));
    }
    SplitSetupExpectation fresh = *good;
    fresh.z = SPLIT_SETUP_WRITES_ALLOWED; /* Planned P1 setup was masked. */
    assert(!split_setup_packet_check_z24(decision, frame, view->view, view, &fresh, packet, sizeof *packet));
    assert(!split_setup_packet_check_z24(decision, frame, view->view, view, good, packet, sizeof *packet - 16));
    assert(!split_setup_packet_check_z24(decision, frame, view->view, view, good,
                                         packet->bytes + 1, sizeof *packet));
}

static int depth_draw(void *user, const LateHudFrame *frame, uint32_t camera_in,
                      uint32_t view, LateHudView *out)
{
    DepthFixture *f = user;
    ColorFixture *color = &f->color;
    const McdState *decision = &color->hud.early.finish.state.decision;
    assert(accuracy_draw(user, frame, camera_in, view, out));
    const unsigned first = color->scene_pages[view];
    const unsigned context = depth_scene_context(f, view);
    const unsigned z24 = f->z24 && !(view && f->fault == DEPTH_MIX_SCENE);
    SplitSetupExpectation expectation = {
        .frame = *frame, .view = view, .actor = out->actor, .dc = out->dc,
        .origin = LATE_HUD_ORIGIN_LOCAL, .context = context, .ready = 1,
        .color = {{first, 56}, {first + 56, 56}}, .depth = {{DEPTH_Z0, 56}, {DEPTH_Z1, 56}},
        .frame_mask = view ? UINT32_C(0x00002300) : UINT32_C(0xff020000),
        .alpha = view ? SPLIT_SETUP_WRITES_ALLOWED : SPLIT_SETUP_MASKED,
        .z = view ? SPLIT_SETUP_WRITES_ALLOWED : SPLIT_SETUP_MASKED, .prim = 3 + 512 * (context - 1)
    };
    SplitSetupPacket packet;
    assert(z24 ? split_setup_packet_build_z24(decision, frame, view, out, &expectation, &packet) :
                 split_setup_packet_build(decision, frame, view, out, &expectation, &packet));
    depth_scene_oracle(&packet, first, view, context, z24);
    assert(!(z24 ? split_setup_packet_check(decision, frame, view, out, &expectation, &packet, sizeof packet) :
                   split_setup_packet_check_z24(decision, frame, view, out, &expectation, &packet, sizeof packet)));
    if (z24 && !view && !f->fault) depth_scene_controls(decision, frame, out, &expectation, &packet);

    /* In the fixture the independently observed targets stay constant until issue. */
    LateHudFrame now;
    assert(current(user, &now) == 1);
    expectation.frame = now;
    if (z24 && view && !f->fault) {
        SplitColorPass out_of_order = {0};
        assert(split_setup_packet_check_z24(decision, &now, view, out, &expectation, &packet, sizeof packet));
        assert(!split_color_check_scene_z24(&out_of_order, decision, &now, view, out,
                                            &expectation, &packet, sizeof packet));
    }
    if (view && f->fault == DEPTH_SCENE_FORMAT) {
        packet.bytes[51] = 0; /* Still legal Z32 setup bytes for these same spans. */
        assert(split_setup_packet_check(decision, &now, view, out, &expectation, &packet, sizeof packet));
    }
    const int issued = z24 ?
        split_color_check_scene_z24(&color->pass, decision, &now, view, out, &expectation, &packet, sizeof packet) :
        split_color_check_scene(&color->pass, decision, &now, view, out, &expectation, &packet, sizeof packet);
    if (!issued) {
        assert(view && (f->fault == DEPTH_SCENE_FORMAT || f->fault == DEPTH_MIX_SCENE));
        return 0;
    }
    const unsigned page = packet.bytes[32] | (unsigned)(packet.bytes[33] & 1u) << 8;
    assert(page == first + 56 * view && color->scenes == view);
    color->paint[page] = (unsigned)now.frame_id * 2 + view;
    ++color->scenes;
    return 1;
}

static void depth_hud_oracle(const uint8_t *bytes, unsigned count, unsigned view,
                             const HudTestCase *sample, const HudTargetProof *proof,
                             const HudSavedTargets *saved, unsigned z24)
{
    const unsigned context = proof->hud.context, bank = context - 1;
    const HudTestStream sprite = hud_test_selected(hud_test_expected(view, sample->hp, sample->grip), context);
    assert(count == sprite.count + 19 && count == (view ? 42u : 39u));
    depth_word(bytes, 0, 14, UINT64_C(0x1000000000008000) + count - 1);
    depth_word(bytes, 1, 0x4c + bank, UINT64_C(0xff00000000080000) + proof->color_page[view]);
    depth_word(bytes, 2, 0x4e + bank, UINT64_C(0x100000000) + proof->depth_page[view] +
                                     (z24 ? UINT64_C(0x1000000) : 0));
    depth_word(bytes, 3, 0x18 + bank, ((uint64_t)proof->hud.offset_y << 32) + proof->hud.offset_x);
    depth_word(bytes, 4, 0x40 + bank, UINT64_C(0x00df000001ff0000));
    depth_word(bytes, 5, 0x49, 0);
    depth_word(bytes, 6, 0x22, 0);
    hud_test_payload(bytes + 96, &sprite);
    const unsigned restore = 7 + sprite.count;
    depth_word(bytes, restore, 0x49, proof->hud.pabe);
    depth_word(bytes, restore + 1, 0x22, proof->hud.scanmsk);
    hud_test_restore_words(bytes + (restore + 2) * 16, context, proof->hud.shadow);
    depth_word(bytes, count - 4, 0x4c + bank, saved->frame);
    depth_word(bytes, count - 3, 0x4e + bank, saved->zbuf);
    depth_word(bytes, count - 2, 0x18 + bank, saved->xyoffset);
    depth_word(bytes, count - 1, 0x40 + bank, saved->scissor);
}

static int depth_drain(void *user, const LateHudView *view)
{
    DepthFixture *f = user;
    ColorFixture *color = &f->color;
    AccuracyFixture *hud_fixture = &color->hud;
    const Fixture *base = &hud_fixture->early.finish;
    const unsigned i = view->view, context = 3 - depth_scene_context(f, i);
    assert(i < 2 && hud_fixture->sampled[i] == 1 && !hud_fixture->exposed &&
           view->finish_window_open == 1 && view->frame_id == base->evidence.frame_id &&
           view->identity_gen == base->evidence.identity_gen && i == base->words[0x14c / 4] &&
           view->actor == base->words[0x140 / 4 + i] && view->dc == base->words[0xe4 / 4] &&
           !base->builder && base->layer == 7);
    const HudTargetBinding bound = {view->frame_id, view->identity_gen, i, view->actor, view->dc};
    const HudExtraShadow shadow = {0x30000, 0x44, 0, 0, 3 + (2 - context) * 512,
                                   UINT64_C(0x3f80000092939495), context};
    const uint16_t first = (uint16_t)color->scene_pages[i];
    HudTargetProof proof = {
        bound, {&shadow, context, 1, 2 + i, dc[i][0x60 / 4], dc[i][0x64 / 4]},
        {first, (uint16_t)(first + 56)}, {DEPTH_Z1, DEPTH_Z0},
    };
    HudSavedTargets saved = {
        bound, UINT64_C(0x8400000000080071) + i,
        (i ? UINT64_C(0x1000001c8) : UINT64_C(0x190)) + (f->z24 ? UINT64_C(0x01000000) : 0),
        UINT64_C(0x391200002763) + i, UINT64_C(0x00db000701dd0005), context,
    };
    if (i) switch (f->fault) {
    case DEPTH_SAVED_Z32: saved.zbuf ^= UINT64_C(0x01000000); break;
    case DEPTH_SAVED_INTERNAL_31: saved.zbuf |= UINT64_C(0x30000000); break;
    case DEPTH_SAVED_INTERNAL_30: saved.zbuf ^= UINT64_C(0x31000000); break;
    case DEPTH_SAVED_RESERVED: saved.zbuf |= UINT64_C(1) << 33; break;
    case DEPTH_SAVED_CONTEXT: saved.context = 3 - context; break;
    case DEPTH_HUD_ALIAS: proof.depth_page[i] = proof.color_page[i]; break;
    case DEPTH_HUD_EXTENT: proof.depth_page[0] = 457; break;
    default: break;
    }
    const AccuracyCase *c = &hud_fixture->cases[i];
    const LateHudAttempt *attempt = &hud_fixture->attempts[i];
    assert(attempt->binding.view == i && attempt->binding.actor == view->actor &&
           attempt->binding.dc == view->dc && attempt->binding.frame_id == view->frame_id &&
           attempt->binding.identity_gen == view->identity_gen);
    const uint8_t *bytes = hud_fixture->bytes[i];
    hud_test_tag_clear(bytes);
    hud_test_tag_clear(bytes + 64);
    const int z24 = f->z24 && !(i && f->fault == DEPTH_MIX_HUD);
    int (*const take)(SplitColorPass *, HudTargetGroup *, const LateHudView *,
                       const HudTargetProof *, const HudSavedTargets *, const LateHudAttempt *) =
        z24 ? split_color_take_hud_z24 : split_color_take_hud;
    const int words = take(&color->pass, &hud_fixture->group[i], view, c->draw ? &proof : NULL,
                           c->draw ? &saved : NULL, attempt);
    hud_fixture->words[i] = words;
    if (i && f->fault) {
        assert(words == -1);
    } else if (c->draw) {
        assert(words == (i ? HUD_TARGET_GROUP_MAX_QWORDS : 39));
        depth_hud_oracle(bytes, (unsigned)words, i, &c->vitals, &proof, &saved, f->z24);
    } else {
        assert(words == 0 && attempt->snapshot.outcome == HUD_SNAPSHOT_UNAVAILABLE);
    }
    if (words <= 0) {
        hud_test_tag_clear(bytes);
        hud_test_tag_clear(bytes + 64);
    }
    uint8_t before[sizeof hud_fixture->bytes[i]];
    memcpy(before, bytes, sizeof before);
    assert(hud_target_group_take_checked_z24(&hud_fixture->group[i], view, &proof, &saved, attempt) == -1);
    assert(hud_target_group_take_checked(&hud_fixture->group[i], view, &proof, &saved, attempt) == -1);
    assert(!memcmp(before, bytes, sizeof before));
    assert(drain_view(user, view));
    return words >= 0;
}

static int depth_submission(void *user, const LateHudFrame *frame, MchBuildMode build, MchSubmission *candidate)
{
    DepthFixture *f = user;
    ColorFixture *color = &f->color;
    assert(!color->hud.exposed && color->scenes == 2 && binding(user, frame, build, candidate));
    ++color->candidates;
    const unsigned first = frame->frame_id == DEPTH_FIRST ? DEPTH_A : DEPTH_B;
    CopySurface finalized = geometry(512, 448, first, first + 56, 0);
    finalized.submitted = *candidate;
    return split_color_freeze(&color->pass, frame, &finalized, candidate, &color->provisional);
}

static uint32_t depth_copy(void *user, const MchSubmission *prior, const MchSourceLease *lease)
{
    DepthFixture *f = user;
    ColorFixture *color = &f->color;
    assert(!color->copies && prior->frame_id == DEPTH_FIRST);
    const MchDisplayWindow window = {35, 69, 121};
    const CopyFullDestination observed = {
        prior->submission_id, lease->lease_id, window, {COPY_FULL_FORMAT_CT32, 0, 512, 448, 512}
    };
    CopyPacket packet;
    assert(copy_split_packet_build_checked(&color->hud.early.finish.state.handoff, lease, &color->retained,
                                           &window, &observed, &packet) == COPY_ROUTE_SPLIT);
    depth_word(packet.bytes, 0, 0, UINT64_C(0x70000009));
    depth_word(packet.bytes, 1, 14, UINT64_C(0x1000000000008008));
    for (unsigned i = 0; i < 2; ++i) {
        const unsigned q = 2 + 4 * i, prior_page = DEPTH_A + 56 * i;
        depth_word(packet.bytes, q, 0x50, UINT64_C(0x0008000000080000) + 32 * prior_page);
        depth_word(packet.bytes, q + 1, 0x51, (uint64_t)(224 * i) << 48);
        depth_word(packet.bytes, q + 2, 0x52, UINT64_C(0x000000e000000200));
        depth_word(packet.bytes, q + 3, 0x53, 2);
        assert(color->paint[prior_page] == DEPTH_FIRST * 2 + i);
    }
    ++color->copies;
    return copy(user, prior, lease);
}

static void depth_frame(DepthFixture *f, const MenuFinishCallbacks *calls, uint64_t id)
{
    ColorFixture *color = &f->color;
    AccuracyFixture *hud_fixture = &color->hud;
    Fixture *base = &hud_fixture->early.finish;
    color->pass = (SplitColorPass){0};
    color->provisional = (CopySurface){0};
    color->scenes = color->candidates = 0;
    color->scene_pages[0] = color->scene_pages[1] = id == DEPTH_FIRST ? DEPTH_A : DEPTH_B;
    hud_fixture->cases[0] = (AccuracyCase){{{13, 32, 19, 64}, 48, 35, 1}, 1};
    hud_fixture->cases[1] = (AccuracyCase){{{23, 64, 11, 16}, 43, 82, 1}, 1};
    if (id != DEPTH_FIRST) hud_fixture->cases[f->reverse] = (AccuracyCase){0};
    hud_fixture->next_slot = hud_fixture->ui = hud_fixture->exposed = 0;
    hud_fixture->sampled[0] = hud_fixture->sampled[1] = 0;
    base->evidence.frame_id = id;
    MenuFinishSlots slots = {0};
    {
        LateHudAttempt attempts[2];
        hud_fixture->attempts = attempts;
        const MenuFinishStatus status = menu_finish_slots_begin_checked_hud(
            &slots, &base->state, id, camera, 0, calls, NULL, accuracy_slot_owner, attempts);
        assert(status == (f->fault ? MENU_FINISH_BUILD_FAILED : MENU_FINISH_MORE));
        hud_fixture->attempts = NULL;
    }
    assert(!hud_fixture->exposed && menu_finish_slots_next(&slots, id, MENU_SLOT_SUBMIT) == MENU_FINISH_REFUSED);
    if (f->fault) {
        const int scene = f->fault == DEPTH_SCENE_FORMAT || f->fault == DEPTH_MIX_SCENE;
        assert(!slots.state && !color->candidates && hud_fixture->words[0] == 39 &&
               hud_fixture->sampled[1] == (unsigned)!scene && color->scenes == (scene ? 1u : 2u));
        if (!scene) assert(hud_fixture->words[1] == -1);
        assert(!base->submitted.submission_id && !base->state.handoff.last_attempt_id);
        assert(menu_finish_slots_next(&slots, id, MENU_SLOT_LATE) == MENU_FINISH_REFUSED);
        assert(menu_finish_slots_next(&slots, id, MENU_SLOT_COPY) == MENU_FINISH_REFUSED);
        if (scene) TRACE(base, DRAW_0, FINISH_0, HUD_0, DRAIN_0, DRAW_1);
        else TRACE(base, SPLIT_EVENTS);
        expect_next_held(base, calls);
        return;
    }
    hud_fixture->ui = 1;
    assert(menu_finish_slots_next(&slots, id, MENU_SLOT_LATE) == MENU_FINISH_MORE);
    assert(menu_finish_slots_next(&slots, id, MENU_SLOT_COPY) == MENU_FINISH_MORE);
    assert(!hud_fixture->exposed);
    assert(menu_finish_slots_next(&slots, id, MENU_SLOT_SUBMIT) == MENU_FINISH_OK);
    assert(menu_finish_slots_next(&slots, id, MENU_SLOT_SUBMIT) == MENU_FINISH_REFUSED);
    assert(color->candidates == 1 && hud_fixture->exposed == (id == DEPTH_FIRST ? 2u : 1u) &&
           color->provisional.submitted.submission_id == base->submitted.submission_id &&
           base->state.handoff.phase == MCH_PENDING_COPY);
    color->retained = color->provisional;
    assert(color->retained.source_page[0] == color->scene_pages[0] &&
           color->retained.source_page[1] == color->scene_pages[1] + 56);
    if (id == DEPTH_FIRST) TRACE(base, SPLIT_EVENTS, LATE, SUBMIT);
    else TRACE(base, SPLIT_EVENTS, LATE, PROOF, COPY, SUBMIT);
}

static void split_depth_cases(void)
{
    const uint32_t old_x[2] = {dc[0][0x60 / 4], dc[1][0x60 / 4]};
    const uint32_t old_y[2] = {dc[0][0x64 / 4], dc[1][0x64 / 4]};
    dc[0][0x60 / 4] = 0xff95; dc[0][0x64 / 4] = 0xf1a0;
    dc[1][0x60 / 4] = 0x04b0; dc[1][0x64 / 4] = 0x1a20;
    for (unsigned z24 = 0; z24 < 2; ++z24) {
        for (unsigned reverse = 0; reverse < 2; ++reverse) {
            DepthFixture f = {.z24 = z24, .reverse = reverse};
            MenuFinishCallbacks calls = color_setup(&f.color);
            calls.draw_view = depth_draw;
            calls.drain_view = depth_drain;
            calls.submission = depth_submission;
            calls.copy = depth_copy;
            depth_frame(&f, &calls, DEPTH_FIRST);
            depth_frame(&f, &calls, DEPTH_FIRST + 1);
            assert(f.color.copies == 1);
        }
    }
    for (enum DepthFault fault = DEPTH_SCENE_FORMAT; fault <= DEPTH_HUD_FILL; ++fault) {
        DepthFixture f = {.fault = fault, .z24 = 1, .reverse = 1};
        MenuFinishCallbacks calls = color_setup(&f.color);
        if (fault == DEPTH_HUD_FILL) f.color.hud.fault = ACC_LOST_HP;
        calls.draw_view = depth_draw;
        calls.drain_view = depth_drain;
        calls.submission = depth_submission;
        depth_frame(&f, &calls, DEPTH_FIRST);
    }
    for (unsigned i = 0; i < 2; ++i) {
        dc[i][0x60 / 4] = old_x[i];
        dc[i][0x64 / 4] = old_y[i];
    }
    puts("split depth: Z24 and Z32 scene, HUD, one-shot and retained CT32 controls passed");
}
