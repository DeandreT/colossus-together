/* SPDX-License-Identifier: MIT */
#include "split_color.h"
#include "copy_packet.h"

enum ColorCase { COLOR_GOOD, COLOR_MIXED, COLOR_WRONG_HUD, COLOR_WRONG_COPY, COLOR_STALE, COLOR_ZERO };

typedef struct {
    AccuracyFixture hud;
    SplitColorPass pass;
    CopySurface provisional, retained;
    enum ColorCase defect;
    unsigned scene_pages[2], paint[512], presented[2];
    unsigned scenes, candidates, copies, destination;
} ColorFixture;

static SplitSetupExpectation color_expectation(const ColorFixture *f, const LateHudFrame *frame,
                                                unsigned i)
{
    const unsigned first = f->scene_pages[i];
    const Fixture *base = &f->hud.early.finish;
    return (SplitSetupExpectation){
        .frame = *frame, .view = i, .actor = base->words[0x140 / 4 + i],
        .dc = (uint32_t)(uintptr_t)dc[i],
        .context = i + 1, .origin = LATE_HUD_ORIGIN_LOCAL, .ready = 1,
        .color = {{first, 56}, {first + 56, 56}}, .depth = {{336, 56}, {392, 56}},
        .frame_mask = i ? 0 : UINT32_C(0xff000000),
        .alpha = i ? SPLIT_SETUP_WRITES_ALLOWED : SPLIT_SETUP_MASKED,
        .z = i ? SPLIT_SETUP_WRITES_ALLOWED : SPLIT_SETUP_MASKED,
        .prim = i ? 0x206 : 6,
    };
}

static int color_draw(void *user, const LateHudFrame *frame, uint32_t camera_in,
                      uint32_t view, LateHudView *out)
{
    ColorFixture *f = user;
    if (!accuracy_draw(user, frame, camera_in, view, out)) return 0;
    const McdState *decision = &f->hud.early.finish.state.decision;
    const SplitSetupExpectation planned = color_expectation(f, frame, view);
    SplitSetupPacket packet;
    assert(split_setup_packet_build(decision, frame, view, out, &planned, &packet));
    LateHudFrame now;
    assert(current(user, &now) == 1);
    const SplitSetupExpectation fresh = color_expectation(f, &now, view);
    if (!split_color_check_scene(&f->pass, decision, &now, view, out, &fresh, &packet, sizeof packet))
        return 0;
    /* Model only which page received the view; decode the issued FRAME bytes. */
    const unsigned page = packet.bytes[32] | (unsigned)(packet.bytes[33] & 1u) << 8;
    assert(page == f->scene_pages[view] + view * 56);
    f->paint[page] = (unsigned)now.frame_id * 2 + view;
    ++f->scenes;
    return 1;
}

static int color_drain(void *user, const LateHudView *view)
{
    ColorFixture *f = user;
    const Fixture *base = &f->hud.early.finish;
    const unsigned i = view->view;
    assert(i < 2 && f->hud.sampled[i] == 1 && f->hud.attempts && !f->hud.exposed &&
           view->finish_window_open == 1 && view->frame_id == base->evidence.frame_id &&
           view->identity_gen == base->evidence.identity_gen && i == base->words[0x14c / 4] &&
           view->actor == base->words[0x140 / 4 + i] && view->dc == base->words[0xe4 / 4] &&
           !base->builder && base->layer == 7);

    const unsigned first = i && f->defect == COLOR_WRONG_HUD ? 224 : f->scene_pages[i];
    const unsigned context = 2 - i; /* Opposite of the scene context for this view. */
    const HudTargetBinding bound = {view->frame_id, view->identity_gen, i, view->actor, view->dc};
    const HudExtraShadow shadow = {0, 0x44, 1, 6, 1, UINT64_C(0x3f80000080808080), context};
    const HudTargetProof proof = {
        bound, {&shadow, context, 1, 2, dc[i][0x60 / 4], dc[i][0x64 / 4]},
        {(uint16_t)first, (uint16_t)(first + 56)}, {392, 336},
    };
    const HudSavedTargets saved = {
        bound, UINT64_C(0x000801c0), UINT64_C(0x100000188),
        UINT64_C(0x432100001234) + i, UINT64_C(0x000a0000000a0000), context,
    };
    const int draw = f->hud.cases[i].draw;
    const int words = split_color_take_hud(&f->pass, &f->hud.group[i], view, draw ? &proof : NULL,
                                          draw ? &saved : NULL, &f->hud.attempts[i]);
    f->hud.words[i] = words;
    const uint8_t *bytes = f->hud.bytes[i];
    if (words > 0) {
        assert(words == 39 + 3 * (int)i);
        hud_test_bytes(bytes + 16, UINT64_C(0xff00000000080000) | (first + 56 * i));
        hud_test_bytes(bytes + 24, 0x4c + context - 1);
        hud_test_bytes(bytes + 16 * (words - 4), saved.frame);
        hud_test_bytes(bytes + 16 * (words - 2), saved.xyoffset);
    } else {
        hud_test_tag_clear(bytes);
        hud_test_tag_clear(bytes + 64);
    }
    assert(drain_view(user, view)); /* Close the verified finish even on adapter refusal. */
    return words >= 0;
}

static int color_submission(void *user, const LateHudFrame *frame, MchBuildMode build,
                            MchSubmission *candidate)
{
    ColorFixture *f = user;
    ++f->candidates;
    if (!binding(user, frame, build, candidate)) return 0;
    candidate->copy.layout_id = 900 + frame->frame_id;
    candidate->copy.source_id = 40 + frame->frame_id;
    /* The display owner's independently finalized selection is A for N and B
     * for N+1. It need not have been chosen by the render callback. */
    const unsigned first = f->defect == COLOR_ZERO ? 0 :
                           frame->frame_id == 2 || f->defect == COLOR_WRONG_COPY ? 224 : 112;
    CopySurface final = geometry(512, 448, first, first + 56, f->destination);
    final.submitted = *candidate;
    if (f->defect == COLOR_STALE) --final.submitted.identity_gen;
    return split_color_freeze(&f->pass, frame, &final, candidate, &f->provisional);
}

static uint32_t color_copy(void *user, const MchSubmission *prior, const MchSourceLease *lease)
{
    ColorFixture *f = user;
    const Fixture *base = &f->hud.early.finish;
    assert(!f->copies && base->state.handoff.phase == MCH_AWAIT_COPY &&
           prior->frame_id == 1 && lease->submission_id == prior->submission_id &&
           lease->lease_id == base->state.handoff.issued_lease_id);
    const MchDisplayWindow window = {7, 13, 21};
    const CopyFullDestination live = {
        prior->submission_id, lease->lease_id, {7, 13, 21},
        {COPY_FULL_FORMAT_CT32, f->destination, 512, 448, 512},
    };
    CopyPacket packet;
    assert(copy_split_packet_build_checked(&base->state.handoff, lease, &f->retained, &window,
                                           &live, &packet) == COPY_ROUTE_SPLIT);
    for (unsigned i = 0; i < 2; ++i) {
        const uint8_t *bitblt = packet.bytes + 32 + 64 * i;
        const unsigned page = (bitblt[0] | (unsigned)(bitblt[1] & 0x3fu) << 8) / 32;
        assert(page == f->retained.source_page[i]);
        f->presented[i] = f->paint[page];
    }
    ++f->copies;
    return copy(user, prior, lease);
}

static MenuFinishStatus color_frame(ColorFixture *f, const MenuFinishCallbacks *calls, uint64_t frame)
{
    Fixture *base = &f->hud.early.finish;
    f->pass = (SplitColorPass){0};
    f->hud.cases[0] = f->hud.cases[1] = (AccuracyCase){{{32, 128, 96, 128}, 30, 90, 1}, 1};
    if (frame == 2) f->hud.cases[1] = (AccuracyCase){0}; /* Proven unavailable, no HUD target. */
    f->hud.next_slot = f->hud.ui = f->hud.exposed = f->scenes = 0;
    f->hud.sampled[0] = f->hud.sampled[1] = 0;
    base->evidence.frame_id = frame;
    base->used = 0;
    f->scene_pages[0] = f->defect == COLOR_ZERO ? 0 : frame == 2 ? 224 : 112;
    f->scene_pages[1] = f->defect == COLOR_MIXED ? 224 : f->scene_pages[0];
    MenuFinishSlots slots = {0};
    MenuFinishStatus status;
    {
        LateHudAttempt attempts[2];
        f->hud.attempts = attempts;
        status = menu_finish_slots_begin_checked_hud(&slots, &base->state, frame, camera, 0,
                                                     calls, NULL, accuracy_slot_owner, attempts);
        f->hud.attempts = NULL;
    }
    assert(!f->hud.exposed && menu_finish_slots_next(&slots, frame, MENU_SLOT_SUBMIT) == MENU_FINISH_REFUSED);
    if (status == MENU_FINISH_MORE) {
        f->hud.ui = 1;
        assert(menu_finish_slots_next(&slots, frame, MENU_SLOT_LATE) == MENU_FINISH_MORE);
        assert(menu_finish_slots_next(&slots, frame, MENU_SLOT_COPY) == MENU_FINISH_MORE);
        assert(!f->hud.exposed);
        status = menu_finish_slots_next(&slots, frame, MENU_SLOT_SUBMIT);
    }
    assert(!slots.state && menu_finish_slots_next(&slots, frame, MENU_SLOT_SUBMIT) == MENU_FINISH_REFUSED);
    if (status == MENU_FINISH_OK) {
        assert(base->state.handoff.phase == MCH_PENDING_COPY &&
               f->provisional.submitted.submission_id == base->submitted.submission_id);
        f->retained = f->provisional;
    } else {
        assert(!f->hud.exposed && !base->state.handoff.last_attempt_id &&
               base->state.handoff.phase == MCH_EMPTY && !base->submitted.submission_id);
        assert(menu_finish_slots_next(&slots, frame, MENU_SLOT_LATE) == MENU_FINISH_REFUSED);
        assert(menu_finish_slots_next(&slots, frame, MENU_SLOT_COPY) == MENU_FINISH_REFUSED);
    }
    return status;
}

static MenuFinishCallbacks color_setup(ColorFixture *f)
{
    static const HudCallbacks callbacks = {
        accuracy_snapshot, get_layer, set_layer, accuracy_chain, accuracy_begin, accuracy_reg, accuracy_end,
    };
    Fixture *base = &f->hud.early.finish;
    MenuFinishCallbacks calls = setup(base);
    base->words[0x14 / 4] = 512;
    f->hud.route = ACC_STAGED;
    calls.hud = &callbacks;
    calls.draw_view = color_draw;
    calls.drain_view = color_drain;
    calls.submission = color_submission;
    calls.submit = accuracy_submit;
    calls.copy = color_copy;
    return calls;
}

static int color_match_draw(void *user, const LateHudFrame *frame, uint32_t camera_in,
                            uint32_t view, LateHudView *out)
{
    ColorFixture *f = user;
    assert(color_draw(user, frame, camera_in, view, out));
    const uint32_t first = f->scene_pages[view];
    unsigned char before[sizeof f->pass];
    memcpy(before, &f->pass, sizeof before);
    assert(split_color_matches_blend(&f->pass, frame, out, SPLIT_COLOR_Z32, first, first + 56));
    assert(!split_color_matches_blend(&f->pass, frame, out, SPLIT_COLOR_Z24, first, first + 56));
    assert(!split_color_matches_blend(&f->pass, frame, out, SPLIT_COLOR_Z32, first + (view != 0),
                                     first + 56 + (view == 0))); /* Only inactive changes. */
    assert(!split_color_matches_blend(&f->pass, frame, out, SPLIT_COLOR_Z32, first + 65536, first + 56));
    LateHudFrame stale = *frame;
    ++stale.identity_gen;
    assert(!split_color_matches_blend(&f->pass, &stale, out, SPLIT_COLOR_Z32, first, first + 56));
    stale = *frame;
    stale.lifecycle_published = 0;
    assert(!split_color_matches_blend(&f->pass, &stale, out, SPLIT_COLOR_Z32, first, first + 56));
    LateHudView rebound = *out;
    ++rebound.actor;
    assert(!split_color_matches_blend(&f->pass, frame, &rebound, SPLIT_COLOR_Z32, first, first + 56));
    rebound = *out;
    rebound.dc += 16;
    assert(!split_color_matches_blend(&f->pass, frame, &rebound, SPLIT_COLOR_Z32, first, first + 56));
    assert(!memcmp(before, &f->pass, sizeof before));
    return 1;
}

static int color_match_drain(void *user, const LateHudView *view)
{
    ColorFixture *f = user;
    const unsigned first = f->scene_pages[view->view];
    const LateHudFrame frame = {view->frame_id, view->identity_gen, 1};
    assert(!split_color_matches_blend(&f->pass, &frame, view, SPLIT_COLOR_Z32, first, first + 56));
    assert(color_drain(user, view));
    LateHudView closed = *view;
    closed.finish_window_open = 0;
    assert(!split_color_matches_blend(&f->pass, &frame, &closed, SPLIT_COLOR_Z32, first, first + 56));
    return 1;
}

static void split_color_match_cases(void)
{
    ColorFixture f = {0};
    MenuFinishCallbacks calls = color_setup(&f);
    calls.draw_view = color_match_draw;
    calls.drain_view = color_match_drain;
    assert(color_frame(&f, &calls, 1) == MENU_FINISH_OK && f.hud.exposed == 2);
    TRACE(&f.hud.early.finish, SPLIT_EVENTS, LATE, SUBMIT);
}

static void split_color_cases(void)
{
    split_color_match_cases();
    for (enum ColorCase defect = COLOR_MIXED; defect <= COLOR_STALE; ++defect) {
        ColorFixture f = {.defect = defect};
        Fixture *base = &f.hud.early.finish;
        const MenuFinishCallbacks calls = color_setup(&f);
        const int draw_or_drain = defect == COLOR_MIXED || defect == COLOR_WRONG_HUD;
        assert(color_frame(&f, &calls, 1) ==
               (draw_or_drain ? MENU_FINISH_BUILD_FAILED : MENU_FINISH_SUBMIT_FAILED));
        assert(f.scenes == (defect == COLOR_MIXED ? 1u : 2u) &&
               f.candidates == (draw_or_drain ? 0u : 1u) && !f.copies && f.hud.words[0] == 39);
        if (defect == COLOR_MIXED) {
            assert(!f.hud.sampled[1] && !f.paint[280]);
            TRACE(base, DRAW_0, FINISH_0, HUD_0, DRAIN_0, DRAW_1);
        } else if (defect == COLOR_WRONG_HUD) {
            assert(f.hud.words[1] == -1);
            TRACE(base, SPLIT_EVENTS);
        } else {
            assert(f.hud.words[1] == 42);
            TRACE(base, SPLIT_EVENTS, LATE);
        }
        expect_next_held(base, &calls);
    }

    ColorFixture good = {0};
    MenuFinishCallbacks calls = color_setup(&good);
    assert(color_frame(&good, &calls, 1) == MENU_FINISH_OK);
    assert(good.retained.source_page[0] == 112 && good.retained.source_page[1] == 168);
    TRACE(&good.hud.early.finish, SPLIT_EVENTS, LATE, SUBMIT);
    assert(color_frame(&good, &calls, 2) == MENU_FINISH_OK);
    assert(good.copies == 1 && good.presented[0] == 2 && good.presented[1] == 3 &&
           good.hud.words[1] == 0 && good.retained.source_page[0] == 224 &&
           good.retained.source_page[1] == 280);
    TRACE(&good.hud.early.finish, SPLIT_EVENTS, LATE, PROOF, COPY, SUBMIT);

    ColorFixture zero = {.defect = COLOR_ZERO, .destination = 224};
    calls = color_setup(&zero);
    assert(color_frame(&zero, &calls, 1) == MENU_FINISH_OK && zero.retained.source_page[0] == 0);
}
