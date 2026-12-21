#include "finish_intervals.h"

typedef struct {
    const MenuFinishCallbacks *calls;
    const MenuEarlyCopy *early;
    MftReadTicks read;
    void *clock_user;
    MftRecord *record;
    uint64_t last;
} Timing;

static void stamp(Timing *timing, uint64_t *out)
{
    MftRecord *r = timing->record;
    if (r->clock_status != MFT_CLOCK_OK) return;
    uint64_t tick;
    if (timing->read(timing->clock_user, &tick) != 1) {
        r->clock_status = MFT_READ_FAILED;
    } else if (tick < timing->last) {
        r->clock_status = MFT_CLOCK_REGRESSED;
    } else {
        timing->last = *out = tick;
    }
}

static int current(void *user, LateHudFrame *out)
{
    const MenuFinishCallbacks *c = ((const Timing *)user)->calls;
    return c->current(c->user, out);
}

static int draw_view(void *user, const LateHudFrame *frame, uint32_t camera,
                     uint32_t view, LateHudView *out)
{
    Timing *t = user;
    if (view < 2) {
        const unsigned work = view ? MFT_P2_WORK : MFT_P1_WORK;
        t->record->entered |= 1u << work;
        stamp(t, &t->record->spans[work].begin);
    }
    return t->calls->draw_view(t->calls->user, frame, camera, view, out);
}

static int finish_view(void *user, const LateHudView *view)
{
    const MenuFinishCallbacks *c = ((const Timing *)user)->calls;
    return c->finish_view(c->user, view);
}

static int drain_view(void *user, const LateHudView *view)
{
    Timing *t = user;
    MftRecord *r = t->record;
    const uint32_t index = view->view;
    const unsigned work = index ? MFT_P2_WORK : MFT_P1_WORK;
    const unsigned drain = index ? MFT_P2_DRAIN : MFT_P1_DRAIN;
    if (index < 2) {
        stamp(t, &r->spans[drain].begin);
        r->spans[work].end = r->spans[drain].begin;
        r->closed |= 1u << work;
        r->entered |= 1u << drain;
    }
    const int result = t->calls->drain_view(t->calls->user, view);
    if (index < 2) {
        stamp(t, &r->spans[drain].end);
        r->closed |= 1u << drain;
    }
    return result;
}

static int draw_fullscreen(void *user, const LateHudFrame *frame, uint32_t camera)
{
    const MenuFinishCallbacks *c = ((const Timing *)user)->calls;
    return c->draw_fullscreen(c->user, frame, camera);
}

static int late_packets(void *user, const LateHudFrame *frame, MchBuildMode build)
{
    const MenuFinishCallbacks *c = ((const Timing *)user)->calls;
    return c->late_packets(c->user, frame, build);
}

static int finish_outer(void *user, const LateHudFrame *frame, MchBuildMode build)
{
    const MenuFinishCallbacks *c = ((const Timing *)user)->calls;
    return c->finish_outer(c->user, frame, build);
}

static int copy_proof(void *user, uint64_t frame, MchCopyProof *out)
{
    const MenuFinishCallbacks *c = ((const Timing *)user)->calls;
    return c->copy_proof(c->user, frame, out);
}

static void copy_begin(Timing *t, const MchSubmission *prior, MftCopySlot slot)
{
    MftRecord *r = t->record;
    r->copy_slot = slot;
    r->copy_frame_id = prior->frame_id;
    r->copy_submission_id = prior->submission_id;
    r->entered |= 1u << MFT_COPY;
    stamp(t, &r->spans[MFT_COPY].begin);
}

static uint32_t copy_end(Timing *t, uint32_t result)
{
    MftRecord *r = t->record;
    stamp(t, &r->spans[MFT_COPY].end);
    r->closed |= 1u << MFT_COPY;
    r->copy_result = result;
    return result;
}

static uint32_t copy(void *user, const MchSubmission *prior, const MchSourceLease *lease)
{
    Timing *t = user;
    copy_begin(t, prior, MFT_ORDINARY_COPY);
    return copy_end(t, t->calls->copy(t->calls->user, prior, lease));
}

static int early_verify(void *user, const MchEarlyCopyGrant *grant, MchEarlyCopyCheck *out)
{
    const Timing *t = user;
    return t->early->verify(t->calls->user, grant, out);
}

static uint32_t early_copy(void *user, const MchSubmission *prior, const MchSourceLease *lease,
                           const MchDisplayWindow *destination)
{
    Timing *t = user;
    copy_begin(t, prior, MFT_EARLY_COPY);
    return copy_end(t, t->early->copy(t->calls->user, prior, lease, destination));
}

static int submission(void *user, const LateHudFrame *frame, MchBuildMode build, MchSubmission *out)
{
    const MenuFinishCallbacks *c = ((const Timing *)user)->calls;
    return c->submission(c->user, frame, build, out);
}

static MchSubmitResult submit(void *user, const MchSubmission *attempt, MchSubmission *actual)
{
    const MenuFinishCallbacks *c = ((const Timing *)user)->calls;
    return c->submit(c->user, attempt, actual);
}

static MenuFinishStatus run(MenuFinishState *state, uint64_t frame, uint32_t camera,
                            uint32_t fade, const MenuFinishCallbacks *calls,
                            const MenuEarlyCopy *early)
{
    return early ? menu_finish_frame_early_copy(state, frame, camera, fade, calls, early)
                 : menu_finish_frame(state, frame, camera, fade, calls);
}

MenuFinishStatus mft_run(MenuFinishState *state, uint64_t frame, uint32_t camera,
                         uint32_t fade, const MenuFinishCallbacks *calls,
                         const MenuEarlyCopy *early, MftReadTicks read, void *clock_user,
                         MftRecord *r)
{
    if (!r) return run(state, frame, camera, fade, calls, early);

    /* The EE compiler lowers whole-record initialization to a libc call. */
    r->frame_id = frame;
    r->copy_frame_id = 0;
    r->copy_submission_id = 0;
    r->pass = (MftSpan){0, 0};
    for (unsigned i = 0; i < MFT_SPAN_COUNT; ++i) r->spans[i] = (MftSpan){0, 0};
    r->remaining = 0;
    r->entered = 0;
    r->closed = 0;
    r->copy_result = 0;
    r->copy_slot = MFT_NO_COPY;
    r->clock_status = read ? MFT_CLOCK_OK : MFT_NO_CLOCK;
    r->status = MENU_FINISH_OK;
    Timing t = {calls, early, read, clock_user, r, 0};
    MenuFinishCallbacks wrapped;
    MenuEarlyCopy wrapped_early;
    if (calls) {
        wrapped.user = &t;
        wrapped.decision = calls->decision;
        wrapped.hud = calls->hud;
        wrapped.current = calls->current ? current : NULL;
        wrapped.draw_view = calls->draw_view ? draw_view : NULL;
        wrapped.finish_view = calls->finish_view ? finish_view : NULL;
        wrapped.drain_view = calls->drain_view ? drain_view : NULL;
        wrapped.draw_fullscreen = calls->draw_fullscreen ? draw_fullscreen : NULL;
        wrapped.late_packets = calls->late_packets ? late_packets : NULL;
        wrapped.finish_outer = calls->finish_outer ? finish_outer : NULL;
        wrapped.copy_proof = calls->copy_proof ? copy_proof : NULL;
        wrapped.copy = calls->copy ? copy : NULL;
        wrapped.submission = calls->submission ? submission : NULL;
        wrapped.submit = calls->submit ? submit : NULL;
        calls = &wrapped;
    }
    if (early) {
        wrapped_early.grant = early->grant;
        wrapped_early.verify = early->verify ? early_verify : NULL;
        wrapped_early.copy = early->copy ? early_copy : NULL;
        early = &wrapped_early;
    }

    stamp(&t, &r->pass.begin);
    const MenuFinishStatus status = run(state, frame, camera, fade, calls, early);
    stamp(&t, &r->pass.end);
    r->status = status;
    if (r->clock_status == MFT_CLOCK_OK) {
        r->remaining = r->pass.end - r->pass.begin;
        for (unsigned i = 0; i < MFT_SPAN_COUNT; ++i) {
            if (r->closed & (1u << i)) r->remaining -= r->spans[i].end - r->spans[i].begin;
        }
    }
    return status;
}
