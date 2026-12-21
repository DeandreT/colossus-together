#include "fixed_shot.h"

enum { FIXED_BEGIN = 300, FIXED_WORK, FIXED_CLOSE };
enum FixedTestScene { SHOT_FIXED, SHOT_PAUSED, SHOT_FADE, SHOT_WITHDRAWN };

typedef struct {
    PauseFixture pause;
    FixedShotHistory fixed;
    uint64_t shot_id, prior_frame;
    int withhold, uncertain;
    unsigned verifies;
} FixedTest;

static unsigned fixed_event_count(const Fixture *f, int code)
{
    unsigned count = 0;
    for (size_t i = 0; i < f->used; ++i) count += f->events[i] == code;
    return count;
}

static int fixed_test_verify(void *user, const MenuFinishState *owner, const LateHudFrame *frame,
                             const MchSubmission *prior, uint64_t prior_shot, FixedShotCheck *out)
{
    FixedTest *t = user;
    const Fixture *f = &t->pause.history.bank.prior.finish;
    assert(owner == &f->state && frame == &t->pause.history.slots.frame);
    assert(frame->lifecycle_published == 1 && !f->evidence.pause_flags);
    assert(fixed_event_count(f, DRAW_FULL) == 1 && f->events[f->used - 1] == SLOTS_UI);
    assert((prior ? prior->frame_id : 0) == t->prior_frame && !!prior == !!prior_shot);
    ++t->verifies;
    out->shot_id = t->shot_id;
    if (!prior) return 1;
    assert(prior->submission_id == f->submitted.submission_id &&
           prior->identity_gen == f->submitted.identity_gen &&
           prior->copy.source_generation == f->submitted.copy.source_generation);
    if (prior_shot == t->shot_id && !t->withhold)
        out->scope = (FullscreenPairScope){81, frame->frame_id, prior->submission_id};
    return 1;
}

static int fixed_test_begin(void *user, const FullscreenPairScope *scope)
{
    Fixture *f = user;
    assert(scope->owner_id == 81 && scope->current_binding_id == f->evidence.frame_id);
    event(f, FIXED_BEGIN);
    return 1;
}

static int fixed_test_work(void *user, const FullscreenPairScope *scope, const MchSubmission *prior)
{
    FixedTest *t = user;
    Fixture *f = user;
    assert(f->events[f->used - 1] == FIXED_BEGIN && scope->history_lease_id == prior->submission_id);
    event(f, FIXED_WORK);
    return t->uncertain ? -1 : 1;
}

static void fixed_test_close(void *user, const FullscreenPairScope *scope)
{
    Fixture *f = user;
    assert(f->events[f->used - 1] == FIXED_WORK && scope->history_lease_id == f->submitted.submission_id);
    event(f, FIXED_CLOSE);
}

static int fixed_test_late(void *user, const LateHudFrame *frame, MchBuildMode build)
{
    FixedTest *t = user;
    const FixedShotPair pair = {t, fixed_test_verify, fixed_test_begin, fixed_test_work, fixed_test_close};
    return fixed_shot_late(&t->fixed, &t->pause.history.slots, &pair, frame, build) &&
           pause_late(user, frame, build);
}

static int fixed_test_outer(void *user, const LateHudFrame *frame, MchBuildMode build)
{
    Fixture *f = user;
    assert(frame->frame_id == f->evidence.frame_id && build == f->late_build);
    assert(build != MCH_BUILD_SPLIT && f->events[f->used - 1] == LATE);
    event(f, OUTER);
    return 1;
}

static void fixed_shot_split_transition(void)
{
    static const struct {
        MchBuildMode build;
        unsigned split_prior, shot, fixed_prior, work;
    } frames[] = {
        {MCH_BUILD_SPLIT, 0, 0, 0, 0}, {MCH_BUILD_SPLIT, 1, 0, 0, 0},
        {MCH_BUILD_FULLSCREEN, 0, 51, 0, 0}, {MCH_BUILD_FULLSCREEN, 0, 51, 3, 1},
        {MCH_BUILD_FULLSCREEN, 0, 52, 4, 0}, /* Cut without changing the camera binding. */
        {MCH_BUILD_SKIPPED, 0, 0, 0, 0},
        {MCH_BUILD_SPLIT, 0, 0, 0, 0}, {MCH_BUILD_SPLIT, 7, 0, 0, 0},
    };
    for (int early = 0; early <= 1; ++early) {
        FixedTest t = {0};
        HistoryFixture *h = &t.pause.history;
        history_setup(h, 0);
        Fixture *f = &h->bank.prior.finish;
        h->bank.prior.calls.late_packets = fixed_test_late;
        h->bank.prior.calls.finish_outer = fixed_test_outer;
        const uint32_t gameplay_mode = f->evidence.camera_mode;
        const uint64_t identity = f->evidence.identity_gen;
        for (unsigned i = 0; i < sizeof frames / sizeof frames[0]; ++i) {
            const unsigned frame = i + 1, confirms = h->confirmations, verifies = t.verifies;
            const MchBuildMode build = frames[i].build;
            const unsigned split = build == MCH_BUILD_SPLIT, fixed = build == MCH_BUILD_FULLSCREEN;
            const unsigned prior = frames[i].split_prior;
            f->evidence.camera_mode = fixed ? f->state.decision.policy.fixed_point_cam_mode : gameplay_mode;
            t.shot_id = frames[i].shot;
            t.prior_frame = frames[i].fixed_prior;
            assert(history_begin(h, frame, build == MCH_BUILD_SKIPPED, 1, early && i,
                                 prior, prior) == MENU_FINISH_MORE);
            assert(h->slots.build == build && h->stages == 2u * split);
            assert(fixed_event_count(f, DRAW_0) == split && fixed_event_count(f, DRAW_1) == split &&
                   fixed_event_count(f, DRAW_FULL) == fixed);
            assert(fixed_event_count(f, HUD_0) == split && fixed_event_count(f, HUD_1) == split);
            assert(fixed_event_count(f, COPY) == (unsigned)(early && i));
            history_ui(h, frame);
            assert(vh_slots_next(&h->history, frame, MENU_SLOT_LATE) == MENU_FINISH_MORE);
            assert(f->late_build == build && t.verifies == verifies + fixed &&
                   t.fixed.shot_id == frames[i].shot && !t.pause.verifies);
            assert(fixed_event_count(f, FIXED_BEGIN) == frames[i].work &&
                   fixed_event_count(f, FIXED_WORK) == frames[i].work &&
                   fixed_event_count(f, FIXED_CLOSE) == frames[i].work);
            assert(vh_slots_next(&h->history, frame, MENU_SLOT_COPY) == MENU_FINISH_MORE);
            assert(fixed_event_count(f, COPY) == (i != 0u) && h->dispatches == i);
            PausedSubmitCheck check;
            assert(paused_history_before_submit(&t.pause.paused, &h->slots, frame, &check));
            const MenuFinishStatus result = vh_slots_next(&h->history, frame, MENU_SLOT_SUBMIT);
            paused_history_after_submit(&check, result);
            assert(result == MENU_FINISH_OK && h->dispatches == frame);
            assert(fixed_event_count(f, OUTER) == !split && fixed_event_count(f, SUBMIT) == 1);
            assert(f->state.handoff.last_submitted_frame == frame && f->submitted.build == build);
            assert(h->confirmations == confirms + split && h->history.committed_frame == (split ? frame : 0u) &&
                   !t.pause.paused.prior_pause.frame_id);
            assert(f->evidence.lifecycle_published == 1 && f->submitted.identity_gen == identity);
            t.pause.retained = f->submitted;
        }
        drawing = NULL;
    }
}

static void fixed_shot_cases(void)
{
    static const struct {
        enum FixedTestScene scene;
        unsigned shot, prior, work;
    } frames[] = {
        {SHOT_FIXED, 41, 0, 0}, {SHOT_FIXED, 41, 1, 1},
        {SHOT_FIXED, 42, 2, 0}, /* Known cut on the same camera and identity. */
        {SHOT_FIXED, 42, 3, 0}, /* Missing separate effect-read rights. */
        {SHOT_FIXED, 42, 0, 0},
        {SHOT_PAUSED, 0, 0, 0}, {SHOT_PAUSED, 0, 0, 0},
        {SHOT_FADE, 0, 0, 0}, {SHOT_FIXED, 43, 0, 0},
        {SHOT_WITHDRAWN, 0, 0, 0}, {SHOT_FIXED, 44, 0, 0},
        {SHOT_FIXED, 44, 11, 1}, {SHOT_FIXED, 44, 12, 1},
    };
    for (int early = 0; early <= 1; ++early) {
        FixedTest t = {0};
        HistoryFixture *h = &t.pause.history;
        history_setup(h, 0);
        Fixture *f = &h->bank.prior.finish;
        h->bank.prior.calls.late_packets = fixed_test_late;
        h->bank.prior.calls.finish_outer = fixed_test_outer;
        for (unsigned i = 0; i < sizeof frames / sizeof frames[0]; ++i) {
            const unsigned frame = i + 1, verifies = t.verifies;
            const enum FixedTestScene scene = frames[i].scene;
            const unsigned published = scene != SHOT_WITHDRAWN;
            if (f->evidence.lifecycle_published != published) {
                /* Both withdrawal and republication replace the lifecycle identity. */
                ++f->evidence.identity_gen;
                f->evidence.lifecycle_published = published;
            }
            f->evidence.pause_flags = scene == SHOT_PAUSED;
            f->evidence.camera_mode = f->state.decision.policy.fixed_point_cam_mode;
            t.shot_id = frames[i].shot;
            t.prior_frame = frames[i].prior;
            t.withhold = frame == 4;
            t.uncertain = frame == 13;
            assert(history_begin(h, frame, scene == SHOT_FADE, 1, early && i, 0, 0) == MENU_FINISH_MORE);
            history_ui(h, frame);
            const MenuFinishStatus late_result = vh_slots_next(&h->history, frame, MENU_SLOT_LATE);
            assert(t.verifies == verifies + (scene == SHOT_FIXED));
            assert(fixed_event_count(f, FIXED_BEGIN) == frames[i].work);
            assert(fixed_event_count(f, FIXED_WORK) == frames[i].work);
            assert(fixed_event_count(f, FIXED_CLOSE) == frames[i].work);
            assert(fixed_event_count(f, PAUSE_WORK) == (unsigned)(frame == 7));
            if (t.uncertain) {
                assert(late_result == MENU_FINISH_BUILD_FAILED && !t.fixed.shot_id);
                assert(!fixed_event_count(f, OUTER) && !fixed_event_count(f, SUBMIT));
                assert(fixed_event_count(f, COPY) == (unsigned)early);
                assert(f->state.handoff.last_submitted_frame == i && h->dispatches == i);
                assert(vh_slots_next(&h->history, frame, MENU_SLOT_COPY) == MENU_FINISH_REFUSED);
                assert(vh_slots_next(&h->history, frame, MENU_SLOT_SUBMIT) == MENU_FINISH_REFUSED);
                break;
            }
            assert(late_result == MENU_FINISH_MORE);
            assert(t.fixed.shot_id == (t.withhold ? 0 : frames[i].shot));
            assert(vh_slots_next(&h->history, frame, MENU_SLOT_COPY) == MENU_FINISH_MORE);
            PausedSubmitCheck check;
            assert(paused_history_before_submit(&t.pause.paused, &h->slots, frame, &check));
            const MenuFinishStatus result = vh_slots_next(&h->history, frame, MENU_SLOT_SUBMIT);
            paused_history_after_submit(&check, result);
            assert(result == MENU_FINISH_OK && h->dispatches == frame);
            t.pause.retained = f->submitted;
            assert(fixed_event_count(f, OUTER) == 1 && fixed_event_count(f, SUBMIT) == 1);
            assert(fixed_event_count(f, COPY) == (unsigned)(i != 0));
        }
    }
    fixed_shot_split_transition();
}
