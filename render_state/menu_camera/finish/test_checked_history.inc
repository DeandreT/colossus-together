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

#ifdef MENU_FINISH_HAS_SPLIT_COLOR_BLEND_MATCH
enum AssociationFault {
    ASSOC_OK, ASSOC_PAIR, ASSOC_INACTIVE, ASSOC_PHASE, ASSOC_STALE, ASSOC_DEPTH, ASSOC_MANDATORY
};
enum { ASSOC_A = 137, ASSOC_B = 257, ASSOC_DEST = 11, ASSOC_Z0 = 369, ASSOC_Z1 = 425 };

typedef struct {
    CheckedHistoryFixture checked;
    SplitColorPass pass;
    CopySurface provisional, retained;
    CopiedSplit copied;
    CsCompleted completed;
    SplitBlendGroup groups[VH_VIEWS];
    unsigned lengths[VH_VIEWS], exposed_blends;
    SplitColorDepth depth;
    enum AssociationFault fault;
    int standalone;
} AssociationFixture;

static unsigned association_first(uint64_t frame)
{
    return frame == 1 ? ASSOC_A : ASSOC_B;
}

static int association_verify(void *user, const MchEarlyCopyGrant *grant, MchEarlyCopyCheck *out)
{
    AssociationFixture *f = user;
    const MchDisplayWindow observed = {91, 94, 822};
    assert(grant->retained.submission_id == f->retained.submitted.submission_id &&
           grant->destination.window_id == observed.window_id);
    *out = (MchEarlyCopyCheck){observed, 1, 1, 1};
    return 1;
}

static uint32_t association_copy(void *user, const MchSubmission *prior, const MchSourceLease *lease,
                                  const MchDisplayWindow *window)
{
    AssociationFixture *f = user;
    CheckedHistoryFixture *h = &f->checked;
    EarlyFixture *e = &h->hud.early;
    const CopyFullDestination observed = {
        prior->submission_id, lease->lease_id, *window, {COPY_FULL_FORMAT_CT32, ASSOC_DEST, 512, 448, 512}
    };
    CopyPacket packet;
    assert(!e->copies && h->history.committed_frame == prior->frame_id &&
           copy_split_packet_build_checked(&e->finish.state.handoff, lease, &f->retained, window,
                                           &observed, &packet) == COPY_ROUTE_SPLIT);
    assert((blend_get_word(packet.bytes + 32) & 0x3fffu) == ASSOC_A * 32 &&
           (blend_get_word(packet.bytes + 96) & 0x3fffu) == (ASSOC_A + 56) * 32);
    f->completed = (CsCompleted){{prior->submission_id, lease->lease_id, window->window_id},
        {window->binding_id, window->incarnation, 775, 1, ASSOC_DEST, 512, 448, 512}, 1};
    assert(copied_split_capture(&f->copied, &h->history, &h->slots, prior, lease, &f->retained,
                                 window, &f->completed));
    ++e->copies;
    event(&e->finish, COPY);
    return 1;
}

static void association_blend(AssociationFixture *f, const LateHudFrame *frame,
                               const LateHudView *view, unsigned previous)
{
    const unsigned i = view->view, context = 2 - i;
    const CheckedHistoryFixture *h = &f->checked;
    const CsReadProof live = {*frame, h->live[i], f->completed.copy, f->completed.image, i, view->dc, CS_READ_READY};
    SplitBlendTargetProof target = {
        *frame, i, view->dc, context, 1, {{ASSOC_B, 56}, {ASSOC_B + 56, 56}},
        {{ASSOC_Z1, 56}, {ASSOC_Z0, 56}}, {ASSOC_DEST + i * 56, 56}
    };
    if (i && f->fault == ASSOC_PAIR) {
        target.color[0].page = ASSOC_A;
        target.color[1].page = ASSOC_A + 56;
    }
    if (i && f->fault == ASSOC_INACTIVE) target.color[0].page = ASSOC_A;
    /* The model's acknowledged first frame had neither a HUD nor other overlays. */
    const SplitBlendPriorProof prior = {*frame, live.image.content_id, i, LATE_HUD_ORIGIN_LOCAL,
                                       SPLIT_BLEND_PRIOR_NO_OVERLAYS};
    const SplitBlendSaved saved = {
        .frame = *frame, .view = i, .actor = view->actor, .dc = view->dc,
        .extra = blend_test_shadow(context), .frame_word = UINT64_C(0xff00000000080088),
        .zbuf = UINT64_C(0x10000017f) | (f->depth == SPLIT_COLOR_Z24 ? UINT64_C(0x1000000) : 0),
        .xyoffset = UINT64_C(0x467800001234), .scissor = UINT64_C(0x00df000001ff0000)
    };
    LateHudView offered = *view;
    if (i && f->fault == ASSOC_STALE) ++offered.identity_gen;
    const SplitColorDepth depth = i && f->fault == ASSOC_DEPTH ?
        (f->depth == SPLIT_COLOR_Z24 ? SPLIT_COLOR_Z32 : SPLIT_COLOR_Z24) : f->depth;
    SplitBlendGroup *group = &f->groups[i];
    unsigned char pass_before[sizeof f->pass];
    memcpy(pass_before, &f->pass, sizeof pass_before);
    if (f->standalone) {
        unsigned (*const build)(const CopiedSplit *, const ViewHistory *, const LateHudFrame *,
                                const LateHudView *, unsigned, const CsReadProof *, const SplitBlendTargetProof *,
                                const SplitBlendPriorProof *, const SplitBlendSaved *, SplitBlendGroup *, unsigned) =
            depth == SPLIT_COLOR_Z24 ? split_blend_group_build_z24 : split_blend_group_build;
        f->lengths[i] = build(&f->copied, &h->history, frame, &offered, previous, &live,
                              &target, &prior, &saved, group, 46);
    } else {
        f->lengths[i] = split_blend_group_build_for_color(&f->pass, depth, &f->copied, &h->history,
            frame, &offered, previous, &live, &target, &prior, &saved, group, 46);
    }
    assert(group->attempted && !memcmp(pass_before, &f->pass, sizeof pass_before));
    const unsigned expected = (!i || f->fault == ASSOC_OK || f->fault == ASSOC_MANDATORY ||
                               f->standalone) ? 46 : 0;
    assert(f->lengths[i] == expected);
    const uint8_t *wire = group->packet.bytes;
    if (expected) {
        const unsigned bank = context - 1;
        assert(blend_get_word(wire) == UINT64_C(0x100000000000802d) && blend_get_word(wire + 8) == 14);
        assert(blend_get_word(wire + 16) == (UINT64_C(0xff00000000080000) | target.color[i].page));
        assert(blend_get_word(wire + 24) == 0x4c + bank);
        assert(blend_get_word(wire + 32) == (UINT64_C(0x100000000) | target.depth[i].page |
               (f->depth == SPLIT_COLOR_Z24 ? UINT64_C(0x1000000) : 0)));
        assert(blend_get_word(wire + 40) == 0x4e + bank);
        assert(blend_get_word(wire + 43 * 16) == saved.zbuf && blend_get_word(wire + 43 * 16 + 8) == 0x4e + bank);
    } else {
        assert(!blend_get_word(wire) && !blend_get_word(wire + 8));
        blend_group_guard(wire + 16, sizeof group->packet - 16);
    }
    unsigned char before[sizeof *group];
    memcpy(before, group, sizeof before);
    assert(!split_blend_group_build_for_color(NULL, depth, NULL, NULL, NULL, NULL, 0, NULL,
                                              NULL, NULL, NULL, group, 0));
    assert(!memcmp(before, group, sizeof before));
}

static int association_draw(void *user, const LateHudFrame *frame, uint32_t camera_in,
                            uint32_t view, LateHudView *out)
{
    AssociationFixture *f = user;
    CheckedHistoryFixture *h = &f->checked;
    const McdState *decision = &h->hud.early.finish.state.decision;
    unsigned previous;
    assert(accuracy_draw(user, frame, camera_in, view, out));
    assert(vh_begin_view(&h->history, frame, out, &h->live[view], &previous, &h->write[view]));
    assert(previous == (frame->frame_id == 1 ? VH_NO_SAMPLE : h->history.slot));
    if (frame->frame_id == 2) assert(h->samples[view][previous].frame == 1);
    if (frame->frame_id == 2 && view && f->fault == ASSOC_PHASE)
        association_blend(f, frame, out, previous);
    const unsigned first = association_first(frame->frame_id);
    const SplitSetupExpectation expectation = {
        .frame = *frame, .view = view, .actor = out->actor, .dc = out->dc, .context = 1 + view,
        .origin = LATE_HUD_ORIGIN_LOCAL, .ready = 1, .color = {{first, 56}, {first + 56, 56}},
        .depth = {{ASSOC_Z0, 56}, {ASSOC_Z1, 56}}, .frame_mask = 0xff000000u,
        .alpha = SPLIT_SETUP_MASKED, .z = SPLIT_SETUP_WRITES_ALLOWED, .prim = 3 + 512 * view
    };
    SplitSetupPacket packet;
    if (f->depth == SPLIT_COLOR_Z24) {
        assert(split_setup_packet_build_z24(decision, frame, view, out, &expectation, &packet));
        assert(split_color_check_scene_z24(&f->pass, decision, frame, view, out, &expectation,
                                           packet.bytes, sizeof packet.bytes));
    } else {
        assert(split_setup_packet_build(decision, frame, view, out, &expectation, &packet));
        assert(split_color_check_scene(&f->pass, decision, frame, view, out, &expectation,
                                       packet.bytes, sizeof packet.bytes));
    }
    /* This is the setup consumed by the synthetic scene. */
    assert((blend_get_word(packet.bytes + 32) & 511u) == first + 56 * view);
    if (frame->frame_id == 2 && !(view && f->fault == ASSOC_PHASE))
        association_blend(f, frame, out, previous);
    h->drawn[view] = *out;
    return 1;
}

static int association_drain(void *user, const LateHudView *view)
{
    AssociationFixture *f = user;
    AccuracyFixture *hud_fixture = &f->checked.hud;
    const Fixture *base = &hud_fixture->early.finish;
    const unsigned i = view->view, context = 2 - i;
    assert(!base->builder && view->finish_window_open == 1 && hud_fixture->sampled[i] == 1 &&
           view->frame_id == base->evidence.frame_id && view->identity_gen == base->evidence.identity_gen &&
           i == base->words[0x14c / 4] && view->actor == base->words[0x140 / 4 + i] &&
           view->dc == base->words[0xe4 / 4]);
    const unsigned first = i && f->fault == ASSOC_MANDATORY ? ASSOC_A : association_first(view->frame_id);
    const HudTargetBinding bound = {view->frame_id, view->identity_gen, i, view->actor, view->dc};
    const HudExtraShadow shadow = {0, 0x44, 1, 6, 1, UINT64_C(0x3f80000091929394), context};
    const HudTargetProof proof = {
        bound, {&shadow, context, 1, 2, dc[i][0x60 / 4], dc[i][0x64 / 4]},
        {(uint16_t)first, (uint16_t)(first + 56)}, {ASSOC_Z1, ASSOC_Z0}
    };
    const HudSavedTargets saved = {
        bound, UINT64_C(0x00080189), UINT64_C(0x100000185) |
        (f->depth == SPLIT_COLOR_Z24 ? UINT64_C(0x1000000) : 0), 0, 0, context
    };
    const int draw = hud_fixture->cases[i].draw;
    int (*const take)(SplitColorPass *, HudTargetGroup *, const LateHudView *, const HudTargetProof *,
                      const HudSavedTargets *, const LateHudAttempt *) =
        f->depth == SPLIT_COLOR_Z24 ? split_color_take_hud_z24 : split_color_take_hud;
    const int words = take(&f->pass, &hud_fixture->group[i], view, draw ? &proof : NULL,
                           draw ? &saved : NULL, &hud_fixture->attempts[i]);
    hud_fixture->words[i] = words;
    if (words <= 0) { hud_test_tag_clear(hud_fixture->bytes[i]); hud_test_tag_clear(hud_fixture->bytes[i] + 64); }
    assert(drain_view(user, view));
    return words >= 0;
}

static int association_submission(void *user, const LateHudFrame *frame, MchBuildMode build,
                                  MchSubmission *candidate)
{
    AssociationFixture *f = user;
    assert(binding(user, frame, build, candidate));
    const unsigned first = association_first(frame->frame_id);
    CopySurface observed = geometry(512, 448, first, first + 56, ASSOC_DEST);
    observed.submitted = *candidate;
    return split_color_freeze(&f->pass, frame, &observed, candidate, &f->provisional);
}

static MchSubmitResult association_submit(void *user, const MchSubmission *attempt, MchSubmission *actual)
{
    AssociationFixture *f = user;
    if (attempt->frame_id == 2 && !f->standalone)
        f->exposed_blends = (f->lengths[0] != 0) + (f->lengths[1] != 0);
    return checked_history_submit(user, attempt, actual);
}

static void association_case(SplitColorDepth depth, enum AssociationFault fault, int standalone,
                             SplitBlendGroup parity[VH_VIEWS])
{
    static const HudCallbacks hud_calls = {accuracy_snapshot, get_layer, set_layer, accuracy_chain,
                                           accuracy_begin, accuracy_reg, accuracy_end};
    const AccuracyCase draw = {{{15, 32, 23, 64}, 56, 43, 1}, 1};
    AssociationFixture f = {.fault = fault, .depth = depth, .standalone = standalone};
    CheckedHistoryFixture *h = &f.checked;
    EarlyFixture *e = &h->hud.early;
    Fixture *base = &e->finish;
    e->calls = setup(base);
    e->calls.hud = &hud_calls;
    e->calls.draw_view = association_draw;
    e->calls.finish_view = checked_history_finish;
    e->calls.drain_view = association_drain;
    e->calls.late_packets = early_late;
    e->calls.submission = association_submission;
    e->calls.submit = association_submit;
    base->words[0x14 / 4] = 512;
    for (unsigned i = 0; i < VH_VIEWS; ++i)
        h->live[i] = (VhBinding){171 + i, 281 + i, 1, base->words[0x140 / 4 + i]};
    for (unsigned id = 1; id <= 2; ++id) {
        base->evidence.frame_id = id;
        h->owner_checks = h->hud.exposed = 0;
        h->hud.sampled[0] = h->hud.sampled[1] = 0;
        f.pass = (SplitColorPass){0};
        memset(f.groups, 0xa5, sizeof f.groups);
        f.groups[0].attempted = f.groups[1].attempted = 0;
        if (id == 2) h->hud.cases[0] = h->hud.cases[1] = draw;
        const MchSubmission *prior = &f.retained.submitted;
        const MchEarlyCopyGrant grant = {id, base->evidence.identity_gen, prior->submission_id,
            {prior->submission_id, 729, prior->copy}, {91, 94, 822}, 1};
        const MenuEarlyCopy early = {&grant, association_verify, association_copy};
        LateHudAttempt attempts[VH_VIEWS];
        h->hud.attempts = attempts;
        const MenuFinishStatus begin = vh_slots_begin_checked_hud(
            &h->history, &h->slots, &base->state, id, camera, 0, &e->calls,
            id == 2 ? &early : NULL, checked_history_owner, checked_history_bound, attempts);
        h->hud.attempts = NULL;
        assert(!h->hud.exposed && !f.exposed_blends);
        if (id == 2 && fault == ASSOC_MANDATORY) {
            assert(begin == MENU_FINISH_BUILD_FAILED && h->hud.words[0] == 39 && h->hud.words[1] == -1 &&
                   f.lengths[0] == 46 && f.lengths[1] == 46 && h->submissions == 1 && h->confirmations == 1 &&
                   !h->history.committed_frame && e->copies == 1 && base->state.handoff.phase == MCH_EMPTY &&
                   base->state.handoff.last_submitted_frame == 1);
            assert(vh_slots_next(&h->history, id, MENU_SLOT_SUBMIT) == MENU_FINISH_REFUSED);
            drawing = NULL;
            return;
        }
        assert(begin == MENU_FINISH_MORE);
        checked_history_continue(h, id, 0);
        f.retained = f.provisional;
        if (id == 1) {
            assert(!h->hud.exposed && !e->copies);
            TRACE(base, SPLIT_EVENTS, LATE, SUBMIT);
        } else {
            assert(h->hud.exposed == 2 && e->copies == 1 && h->submissions == 2 &&
                   f.exposed_blends == (standalone ? 0u : 1u + (fault == ASSOC_OK)));
            TRACE(base, COPY, SPLIT_EVENTS, LATE, SUBMIT);
        }
    }
    if (fault == ASSOC_OK && standalone) memcpy(parity, f.groups, sizeof f.groups);
    if (fault == ASSOC_OK && !standalone) {
        for (unsigned i = 0; i < VH_VIEWS; ++i)
            assert(!memcmp(parity[i].packet.bytes, f.groups[i].packet.bytes, 46 * 16));
    }
    drawing = NULL;
}

static void split_blend_color_cases(void)
{
    for (unsigned z24 = 0; z24 < 2; ++z24) {
        const SplitColorDepth depth = z24 ? SPLIT_COLOR_Z24 : SPLIT_COLOR_Z32;
        SplitBlendGroup parity[VH_VIEWS];
        association_case(depth, ASSOC_OK, 1, parity);
        association_case(depth, ASSOC_PAIR, 1, parity);
        association_case(depth, ASSOC_INACTIVE, 1, parity);
        for (enum AssociationFault fault = ASSOC_OK; fault <= ASSOC_MANDATORY; ++fault)
            association_case(depth, fault, 0, parity);
    }
}
#endif

static void checked_history_cases(void)
{
#ifdef MENU_FINISH_HAS_SPLIT_COLOR_BLEND_MATCH
    split_blend_color_cases();
#endif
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
