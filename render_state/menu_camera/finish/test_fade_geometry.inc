#include "shadow_geometry.h"

enum { FADE_UI = 130 };
enum { FADE_OK, STALE_FADE_READ, MISSED_FADE_WRITE, WRONG_FADE_FRAME, WRONG_FADE_IDENTITY,
       LOST_FADE_OWNER, WRONG_FADE_BINDING, WRONG_FADE_BUILDER, CHANGED_FADE_PUBLICATION,
       MISSING_FADE_COMPLETION, LOST_FADE_CONTEXT };

typedef struct {
    Fixture finish;
    MenuFinishSlots slots;
    MenuFinishCallbacks calls;
    McdShadowExpectation expected;
    McdShadowRebuild banks;
    uint64_t live_binding[MCD_SHADOW_BANKS], builder_binding[MCD_SHADOW_BANKS];
    uint64_t packet_binding[MCD_SHADOW_BANKS], completed, ui_seq;
    LateHudFrame packet_frame;
    int owned, fault;
    unsigned writes;
} FadeGeometryFixture;

static void set_fade_banks(FadeGeometryFixture *f, unsigned height)
{
    for (unsigned i = 0; i < MCD_SHADOW_BANKS; ++i) {
        const McdShadowBankExpectation *want = &f->expected.bank[i];
        McdShadowBankValues *bank = &f->banks.bank[i];
        *bank = (McdShadowBankValues){.fbp = want->fbp, .zbp = want->zbp, .width = 512, .height = height};
        for (unsigned j = 0; j < MCD_SHADOW_CONTEXTS; ++j) {
            bank->context[j] = (McdShadowContextValues){
                want->context[j],
                UINT64_C(0x7000) | ((uint64_t)(2048 - height / 2) << 36),
                (UINT64_C(511) << 16) | ((uint64_t)(height - 1) << 48) | (UINT64_C(0x800) << (16 * j))
            };
        }
    }
}

static McdShadowRead read_fade_banks(const FadeGeometryFixture *f, const McdEvidence *ev)
{
    McdShadowRead observed;
    for (unsigned i = 0; i < MCD_SHADOW_BANKS; ++i) {
        const McdShadowBankValues *b = &f->banks.bank[i];
        const McdShadowStamp stamp = {ev->frame_id, ev->evidence_seq, ev->identity_gen, f->live_binding[i]};
        McdShadowBankRead *out = &observed.bank[i];
        *out = (McdShadowBankRead){.stamp = stamp, .fbp = b->fbp, .zbp = b->zbp,
                                  .width = b->width, .height = b->height};
        for (unsigned j = 0; j < MCD_SHADOW_CONTEXTS; ++j) {
            const McdShadowContextValues *v = &b->context[j];
            const unsigned ctx = j + 1;
            out->context[j] = (McdShadowContextRead){stamp, {v->targets.frame, MCD_SHADOW_FRAME, ctx},
                {v->targets.zbuf, MCD_SHADOW_ZBUF, ctx}, {v->xyoffset, MCD_SHADOW_XYOFFSET, ctx},
                {v->scissor, MCD_SHADOW_SCISSOR, ctx}};
        }
    }
    return observed;
}

static int fade_scene_evidence(void *user, uint32_t camera, McdEvidence *out)
{
    FadeGeometryFixture *f = user;
    assert(read_evidence(&f->finish, camera, out));
    McdShadowRead actual = read_fade_banks(f, out);
    assert(!mcd_check_fade_geometry(out, 0, &f->expected, MCD_SHADOW_ALL_BANKS_MASK, &actual));
    mcd_confirm_fullscreen_geometry(out, &f->expected, &actual);
    return 1;
}

static int fade_split_drain(void *user, const LateHudView *view)
{
    FadeGeometryFixture *f = user;
    if (!drain_view(&f->finish, view)) return 0;
    set_fade_banks(f, 224);
    return 1;
}

static int fade_pause_restore(void *user, uint32_t fenced)
{
    FadeGeometryFixture *f = user;
    assert(restore(&f->finish, fenced) == 0);
    set_fade_banks(f, 448);
    return 0;
}

/* The adapter samples its own authority and live context, never the old scene
 * approval. Completion is a separate fixture input, not a finish return. */
static int fade_snapshot(FadeGeometryFixture *f, const LateHudFrame *frame,
                         McdEvidence *ev, McdShadowRead *actual)
{
    const McdEvidence *live = &f->finish.evidence;
    if (!f->owned || f->completed != f->finish.submitted.submission_id ||
        frame->frame_id != live->frame_id || frame->identity_gen != live->identity_gen ||
        frame->lifecycle_published != live->lifecycle_published) return 0;
    for (unsigned i = 0; i < MCD_SHADOW_BANKS; ++i) {
        if (f->live_binding[i] != f->expected.bank[i].binding_id) return 0;
    }
    *ev = (McdEvidence){.frame_id = live->frame_id, .evidence_seq = ++f->finish.evidence.evidence_seq,
        .identity_gen = live->identity_gen, .lifecycle_published = live->lifecycle_published,
        .active_view_outside = live->active_view_outside, .drain_error = live->drain_error,
        .shadow_local_dirty = live->shadow_local_dirty, .flags = MCD_EV_FADE_SKIPPED |
            MCD_EV_FRAME_VALID | MCD_EV_LIFECYCLE_VALID | MCD_EV_IDENTITY_VALID | MCD_EV_RENDER_STATE_OK};
    *actual = read_fade_banks(f, ev);
    return 1;
}

/* This helper is called before the independent UI emits anything. */
static int prepare_fade_ui(FadeGeometryFixture *f)
{
    const LateHudFrame *frame = &f->slots.frame;
    assert(f->slots.build == MCH_BUILD_SKIPPED && !f->writes && !f->ui_seq);
    for (unsigned i = 0; i < MCD_SHADOW_BANKS; ++i) {
        if (f->builder_binding[i] != f->expected.bank[i].binding_id) return 0;
    }
    McdEvidence ev;
    McdShadowRead actual;
    uint64_t after = f->finish.evidence.evidence_seq;
    if (!fade_snapshot(f, frame, &ev, &actual)) return 0;
    const uint32_t all = MCD_SHADOW_ALL_BANKS_MASK;
    if (ev.shadow_local_dirty && !mcd_check_fade_geometry(&ev, after, &f->expected, all, &actual)) {
        McdShadowRebuild repair;
        assert(!mcd_rebuild_fullscreen_geometry(&ev, &f->expected, all, &actual, &repair));
        if (!mcd_rebuild_fade_geometry(&ev, &f->expected, all, &actual, &repair)) return 0;
        after = ev.evidence_seq;
        if (f->fault == MISSED_FADE_WRITE) repair.bank[1].context[1] = f->banks.bank[1].context[1];
        f->banks = repair; /* Synthetic application under the checked ownership. */
        ++f->writes;
        if (f->fault != STALE_FADE_READ && !fade_snapshot(f, frame, &ev, &actual)) return 0;
    }
    if (!mcd_check_fade_geometry(&ev, after, &f->expected, all, &actual)) return 0;
    assert(ev.fullscreen_bank_seq[0] == 0 && ev.fullscreen_bank_seq[1] == 0);
    f->ui_seq = ev.evidence_seq;
    return 1;
}

static void stage_fade_ui(FadeGeometryFixture *f)
{
    assert(f->ui_seq && f->finish.evidence.evidence_seq == f->ui_seq);
    for (unsigned i = 0; i < MCD_SHADOW_BANKS; ++i) {
        assert(f->banks.bank[i].width == 512 && f->banks.bank[i].height == 448);
        assert(f->banks.bank[i].context[0].scissor == UINT64_C(0x01bf000001ff0800));
        assert(f->banks.bank[i].context[1].scissor == UINT64_C(0x01bf000009ff0000));
        f->packet_binding[i] = f->builder_binding[i];
    }
    f->packet_frame = f->slots.frame;
    event(&f->finish, FADE_UI);
}

static int fade_slot_owner(void *user, const LateHudFrame *frame, MchBuildMode build, MenuFinishSlot slot)
{
    FadeGeometryFixture *f = user;
    (void)slot;
    if (!f->owned) return 0;
    if (build != MCH_BUILD_SKIPPED) return 1;
    for (unsigned i = 0; i < MCD_SHADOW_BANKS; ++i) {
        if (f->packet_binding[i] != f->live_binding[i]) return 0;
    }
    return f->packet_frame.frame_id == frame->frame_id && f->packet_frame.identity_gen == frame->identity_gen &&
           f->packet_frame.lifecycle_published == frame->lifecycle_published;
}

static int fade_late_packets(void *user, const LateHudFrame *frame, MchBuildMode build)
{
    FadeGeometryFixture *f = user;
    if (build == MCH_BUILD_SKIPPED) {
        McdEvidence ev;
        McdShadowRead actual;
        if (!fade_snapshot(f, frame, &ev, &actual) ||
            !mcd_check_fade_geometry(&ev, f->ui_seq, &f->expected, MCD_SHADOW_ALL_BANKS_MASK, &actual))
            return 0;
    }
    return late(user, frame, build);
}

static void fade_setup(FadeGeometryFixture *f)
{
    *f = (FadeGeometryFixture){0};
    f->calls = setup_copy(&f->finish);
    check_metadata = 0;
    f->calls.decision.read_evidence = fade_scene_evidence;
    f->calls.decision.restore_fullscreen = fade_pause_restore;
    f->calls.drain_view = fade_split_drain;
    f->calls.late_packets = fade_late_packets;
    f->owned = 1;
    for (unsigned i = 0; i < MCD_SHADOW_BANKS; ++i) {
        f->live_binding[i] = f->builder_binding[i] = 50 + i;
        f->expected.bank[i] = (McdShadowBankExpectation){50 + i, 224, 112, 512, 448,
                                                        {{0, 31 + i}, {19 + i, 0}}};
    }
    set_fade_banks(f, 448);
    next_surface = geometry(512, 448, 224, 280, 0);
}

static void fade_begin(FadeGeometryFixture *f, uint64_t frame, uint32_t skipped)
{
    f->finish.evidence.frame_id = frame;
    assert(menu_finish_slots_begin(&f->slots, &f->finish.state, frame, skipped ? 0 : camera,
                                   skipped, &f->calls, NULL, fade_slot_owner) == MENU_FINISH_MORE);
}

static void fade_submit_slots(FadeGeometryFixture *f, uint64_t frame, CopyRoute prior)
{
    assert(menu_finish_slots_next(&f->slots, frame, MENU_SLOT_COPY) == MENU_FINISH_MORE);
    assert(route == prior);
    assert(menu_finish_slots_next(&f->slots, frame, MENU_SLOT_SUBMIT) == MENU_FINISH_OK);
}

static void fade_already_full(void)
{
    FadeGeometryFixture f;
    fade_setup(&f);
    fade_begin(&f, 1, 1);
    McdEvidence ev;
    McdShadowRead actual;
    assert(fade_snapshot(&f, &f.slots.frame, &ev, &actual) && !ev.shadow_local_dirty);
    assert(!mcd_check_fade_geometry(&ev, 0, &f.expected, 1, &actual)); /* Missing expectation. */
    assert(!mcd_confirm_fullscreen_geometry(&ev, &f.expected, &actual));
    assert(prepare_fade_ui(&f) && !f.writes);
    stage_fade_ui(&f);
    assert(menu_finish_slots_next(&f.slots, 1, MENU_SLOT_LATE) == MENU_FINISH_MORE);
    fade_submit_slots(&f, 1, COPY_ROUTE_REJECTED);
    TRACE(&f.finish, FADE_UI, LATE, OUTER, SUBMIT);
}

static void fade_geometry_cases(void)
{
    fade_already_full();
    for (int fault = FADE_OK; fault <= LOST_FADE_CONTEXT; ++fault) {
        FadeGeometryFixture f;
        fade_setup(&f);
        Fixture *s = &f.finish;
        for (unsigned frame = 1; frame <= 2; ++frame) {
            fade_begin(&f, frame, 0);
            TRACE(s, SPLIT_EVENTS);
            assert(menu_finish_slots_next(&f.slots, frame, MENU_SLOT_LATE) == MENU_FINISH_MORE);
            fade_submit_slots(&f, frame, frame == 1 ? COPY_ROUTE_REJECTED : COPY_ROUTE_SPLIT);
            if (frame == 1) TRACE(s, LATE, SUBMIT);
            else TRACE(s, LATE, PROOF, COPY, SUBMIT);
        }

        f.fault = fault;
        f.completed = s->submitted.submission_id; /* Model an independent matching completion. */
        fade_begin(&f, 3, 1);
        assert(s->used == 0 && s->state.decision.phase == MCD_PHASE_SKIPPED &&
               !s->state.decision.render_approved && s->evidence.shadow_local_dirty == 1);
        assert(f.banks.bank[0].height == 224 && f.banks.bank[1].height == 224);
        if (fault == WRONG_FADE_FRAME) ++s->evidence.frame_id;
        if (fault == WRONG_FADE_IDENTITY) ++s->evidence.identity_gen;
        if (fault == LOST_FADE_OWNER) f.owned = 0;
        if (fault == WRONG_FADE_BINDING) ++f.live_binding[1];
        if (fault == WRONG_FADE_BUILDER) ++f.builder_binding[1];
        if (fault == CHANGED_FADE_PUBLICATION) s->evidence.lifecycle_published = 0;
        if (fault == MISSING_FADE_COMPLETION) f.completed = 0;
        if (fault && fault != LOST_FADE_CONTEXT) {
            assert(!prepare_fade_ui(&f) && !f.ui_seq && !s->used);
            assert(f.writes == (unsigned)(fault == STALE_FADE_READ || fault == MISSED_FADE_WRITE));
            assert(menu_finish_slots_abandon(&f.slots, 3));
            expect_next_held(s, &f.calls);
            continue;
        }

        assert(prepare_fade_ui(&f) && f.writes == 1);
        assert(s->evidence.shadow_local_dirty == 1 && s->evidence.lifecycle_published == 1);
        stage_fade_ui(&f);
        if (fault == LOST_FADE_CONTEXT) {
            f.banks.bank[0].context[1].scissor = 0;
            assert(menu_finish_slots_next(&f.slots, 3, MENU_SLOT_LATE) == MENU_FINISH_BUILD_FAILED);
            TRACE(s, FADE_UI);
            expect_next_held(s, &f.calls);
            continue;
        }
        assert(menu_finish_slots_next(&f.slots, 3, MENU_SLOT_LATE) == MENU_FINISH_MORE);
        fade_submit_slots(&f, 3, COPY_ROUTE_SPLIT);
        TRACE(s, FADE_UI, LATE, OUTER, PROOF, COPY, SUBMIT);
        assert(f.writes == 1 && s->submitted.build == MCH_BUILD_SKIPPED);

        s->evidence.pause_flags = 1;
        fade_begin(&f, 4, 0);
        TRACE(s, SHADOW_DRAIN, RESTORE, DRAW_FULL);
        assert(menu_finish_slots_next(&f.slots, 4, MENU_SLOT_LATE) == MENU_FINISH_MORE);
        fade_submit_slots(&f, 4, COPY_ROUTE_FADE_ONLY);
        TRACE(s, LATE, OUTER, PROOF, COPY, SUBMIT);
        s->evidence.pause_flags = 0;
        fade_begin(&f, 5, 0);
        TRACE(s, SPLIT_EVENTS);
        assert(menu_finish_slots_next(&f.slots, 5, MENU_SLOT_LATE) == MENU_FINISH_MORE);
        fade_submit_slots(&f, 5, COPY_ROUTE_FULLSCREEN);
        TRACE(s, LATE, PROOF, COPY, SUBMIT);
    }
}
