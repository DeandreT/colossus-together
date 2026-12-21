#include "copied_split.h"
#include "test_split_blend_packet.inc"

typedef struct {
    HistoryFixture history;
    CopySurface frozen;
    CopiedSplit candidate;
    CsCompleted shown;
    unsigned want, selections, draws, destination_page;
    int read_rights, protect_hud;
} CopiedFixture;

static uint32_t sampled_early_copy(void *user, const MchSubmission *prior, const MchSourceLease *lease,
                                   const MchDisplayWindow *window)
{
    CopiedFixture *t = user;
    HistoryFixture *h = &t->history;
    const uint32_t done = early_present(user, prior, lease, window);
    t->shown = (CsCompleted){{prior->submission_id, lease->lease_id, window->window_id},
        {window->binding_id, window->incarnation, 1000u + prior->submission_id, 1, t->destination_page, 512, 448, 512},
        done};
    if (done && prior->build == MCH_BUILD_SPLIT) {
        CsCompleted bad = t->shown;
        --bad.copy.submission_id; /* Stale producer, even if destination is unchanged. */
        CopiedSplit guard = {0};
        assert(!copied_split_capture(&guard, &h->history, &h->slots, prior, lease, &t->frozen, window, &bad));
        bad = t->shown;
        ++bad.copy.window_id;
        assert(!copied_split_capture(&guard, &h->history, &h->slots, prior, lease, &t->frozen, window, &bad));
        assert(!guard.history);
    }
    assert(copied_split_capture(&t->candidate, &h->history, &h->slots, prior, lease, &t->frozen,
                                window, &t->shown) == (done && prior->build == MCH_BUILD_SPLIT));
    return done;
}

static void reject_copied_view(const CopiedFixture *t, const LateHudFrame *frame, const LateHudView *view,
                               unsigned previous, const CsReadProof *live, const CsFootprint *feet)
{
    CsRegion out, before;
    memset(&out, 0xa5, sizeof out);
    memcpy(&before, &out, sizeof before);
    assert(!copied_split_view(&t->candidate, &t->history.history, frame, view, previous, live, feet, &out));
    assert(memcmp(&out, &before, sizeof out) == 0);
}

static void copied_rejections(const CopiedFixture *t, const LateHudFrame *frame, const LateHudView *view,
                              unsigned previous, const CsReadProof *live, const CsFootprint *feet)
{
    enum { OLD_COPY, REBOUND, REPLACED_CONTENT, STRIDE, SIZE, FORMAT, LOST_COMPATIBILITY, OLD_FRAME };
    for (unsigned fault = OLD_COPY; fault <= OLD_FRAME; ++fault) {
        CsReadProof bad = *live;
        switch (fault) {
        case OLD_COPY: --bad.copy.submission_id; break;
        case REBOUND: ++bad.image.incarnation; break;
        case REPLACED_CONTENT: ++bad.image.content_id; break;
        case STRIDE: bad.image.pitch = 576; break;
        case SIZE: bad.image.height = 224; break;
        case FORMAT: bad.image.ct32 = 0; break;
        case LOST_COMPATIBILITY: bad.rights &= ~CS_COMPATIBLE; break;
        case OLD_FRAME: --bad.frame.frame_id; break;
        }
        reject_copied_view(t, frame, view, previous, &bad, feet);
    }
    LateHudView wrong_view = *view;
    wrong_view.view ^= 1u;
    reject_copied_view(t, frame, &wrong_view, previous, live, feet);
    wrong_view.view = VH_VIEWS;
    reject_copied_view(t, frame, &wrong_view, previous, live, feet);
    const CsFootprint empty = {0, feet->y0, 0, feet->y1};
    const CsFootprint wrapped = {UINT32_MAX, feet->y0, 1, feet->y1};
    reject_copied_view(t, frame, view, previous, live, &empty);
    reject_copied_view(t, frame, view, previous, live, &wrapped);
}

static int sampled_draw(void *user, const LateHudFrame *frame, uint32_t base,
                        uint32_t view, LateHudView *out)
{
    CopiedFixture *t = user;
    HistoryFixture *h = &t->history;
    assert(draw_view(user, frame, base, view, out));
    ++t->draws;
    unsigned previous;
    assert(vh_begin_view(&h->history, frame, out, &h->live[view], &previous, &h->write_slot[view]));
    /* Separately observed destination and rights for this use. No source
     * storage or display-window right is used to authorize the read. */
    const CsReadProof live = {*frame, h->live[view], t->shown.copy, t->shown.image, view, out->dc,
                             t->read_rights ? CS_READ_READY : CS_READ_READY & ~CS_RETAINED};
    const CsFootprint edge = {511, view ? 224u : 223u, 512, view ? 225u : 224u};
    const CsFootprint seam = {511, 223, 512, 225};
    blend_cases_in_draw(&t->candidate, &h->history, frame, out, previous, &live,
                        t->destination_page, (t->want & (1u << view)) != 0, t->protect_hud);
    if (t->want & (1u << view)) {
        CsRegion result;
        assert(copied_split_view(&t->candidate, &h->history, frame, out, previous, &live, &edge, &result));
        assert(result.page == t->destination_page && result.pitch == 512 && result.width == 512 && result.height == 224 &&
               result.origin_y == 224u * view && result.local.x0 == 511 && result.local.x1 == 512 &&
               result.local.y0 == edge.y0 - result.origin_y && result.local.y1 == edge.y1 - result.origin_y);
        reject_copied_view(t, frame, out, previous, &live, &seam);
        if (frame->frame_id == 2 && view == 0) copied_rejections(t, frame, out, previous, &live, &edge);
        if (frame->frame_id == 2 && view == 1) {
            const EarlyFixture *e = &h->bank.prior;
            assert(e->pages[0] == 2 && e->pages[HALF_PAGES] == 1);
            for (unsigned i = 0; i < IMAGE_PAGES; ++i) assert(e->presented[i] == 1);
        }
        ++t->selections;
    } else {
        reject_copied_view(t, frame, out, previous, &live, &edge);
    }
    if (h->expected[view]) {
        assert(previous < 2 && h->samples[view][previous] == camera_sample(h->expected[view], view));
    } else {
        assert(previous == VH_NO_SAMPLE);
    }
    h->drawn = *out;
    return 1;
}

static int sampled_drain(void *user, const LateHudView *view)
{
    CopiedFixture *t = user;
    const int closed = reuse_upper(user, view);
    if (closed && view->view == 0 && view->frame_id == 3) t->read_rights = 0;
    return closed;
}

static void copied_split_cases(void)
{
    for (unsigned run = 0; run < 4; ++run) {
        const int unknown = run == 1;
        CopiedFixture t = {0};
        t.destination_page = run >= 2 ? 161u : 0u;
        t.protect_hud = run == 3; /* Independently controlled final overlay set in this fixture. */
        const unsigned source_page = t.destination_page + 224u;
        HistoryFixture *h = &t.history;
        history_setup(h, 0);
        EarlyFixture *e = &h->bank.prior;
        Fixture *f = &e->finish;
        HudCallbacks observed_hud = hud;
        if (t.protect_hud) {
            memset(blend_prior_hud, 0, sizeof blend_prior_hud);
            f->words[0x14 / 4] = 512;
            observed_hud.reg = blend_observe_hud;
            e->calls.hud = &observed_hud;
        }
        e->calls.draw_view = sampled_draw;
        for (unsigned frame = 1; frame <= (run >= 2 ? 2u : 8u); ++frame) {
            f->used = h->stages = e->copies = 0;
            f->evidence.frame_id = frame;
            f->evidence.pause_flags = frame == 5;
            const int early = frame >= 2 && frame <= 7, fade = frame == 6;
            unsigned prior_cpu = frame >= 2 && frame <= 4 ? frame - 1u : frame == 8 ? 7u : 0;
            h->expected[0] = prior_cpu;
            h->expected[1] = frame == 4 ? 0 : prior_cpu;
            if (frame == 4) ++h->live[1].continuity; /* Cut without a numeric address change. */
            t.read_rights = 1;
            t.want = frame == 2 ? 3u : frame == 3 || frame == 4 ? 1u : 0;
            e->calls.drain_view = early ? sampled_drain : drain_view;
            if (early) {
                const MenuFinishCallbacks calls = e->calls;
                arm_early(e);
                e->calls = calls;
            }
            e->unknown_copy = unknown && frame == 2;
            const MenuEarlyCopy ops = {&e->grant, early_verify, sampled_early_copy};
            const unsigned selections = t.selections, draws = t.draws, dispatches = h->dispatches;
            h->staged = 1;
            t.candidate = (CopiedSplit){0};
            const MenuFinishStatus start = vh_slots_begin(&h->history, &h->slots, &f->state, frame,
                fade ? 0 : camera, (uint32_t)fade, &e->calls, early ? &ops : NULL, history_owner, history_bound);
            if (e->unknown_copy) {
                assert(start == MENU_FINISH_COPY_FAILED && e->copies == 1 && t.draws == draws &&
                       t.selections == selections && !t.candidate.history && f->state.handoff.phase == MCH_AWAIT_COPY);
                assert(vh_slots_next(&h->history, frame, MENU_SLOT_COPY) == MENU_FINISH_REFUSED);
                break;
            }
            assert(start == MENU_FINISH_MORE && e->copies == (unsigned)early);
            assert(t.selections == selections + ((t.want & 1u) != 0) + ((t.want & 2u) != 0));
            history_ui(h, frame);
            assert(vh_slots_next(&h->history, frame, MENU_SLOT_LATE) == MENU_FINISH_MORE);
            assert(vh_slots_next(&h->history, frame, MENU_SLOT_COPY) == MENU_FINISH_MORE);
            assert(vh_slots_next(&h->history, frame, MENU_SLOT_SUBMIT) == MENU_FINISH_OK);
            assert(h->dispatches == dispatches + 1 && e->copies == (unsigned)early);
            if (f->submitted.build == MCH_BUILD_SPLIT)
                t.frozen = (CopySurface){f->submitted, COPY_LAYOUT_SPLIT_CT32, 512, 448,
                                         {source_page, source_page + 56}, t.destination_page};
        }
    }
}
