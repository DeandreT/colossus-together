#include "paused_history.h"

enum { PAUSE_VERIFY = 200, PAUSE_BEGIN, PAUSE_WORK, PAUSE_CLOSE };
enum PauseAction { NO_PAIR, OPEN_PAIR, WITHHOLD_PAIR, UNCERTAIN_PAIR };
enum PauseScene { SPLIT_SCENE, PAUSED_SCENE, FIXED_SCENE, FADE_SCENE };

typedef struct {
    HistoryFixture history;
    PausedHistory paused;
    MchSubmission retained;
    enum PauseAction action;
    unsigned verifies, opens, closes;
    int open, in_late;
} PauseFixture;

static int pause_verify(void *user, const LateHudFrame *frame, const MchSubmission *prior,
                        FullscreenPairScope *scope)
{
    PauseFixture *p = user;
    Fixture *f = user;
    const MchSubmission *retained = &p->retained;
    assert(p->in_late && frame->frame_id == f->evidence.frame_id && frame->lifecycle_published == 1);
    assert(f->evidence.pause_flags && prior->frame_id == retained->frame_id &&
           prior->identity_gen == retained->identity_gen && prior->submission_id == retained->submission_id &&
           prior->build == retained->build && prior->copy.mode == retained->copy.mode &&
           prior->copy.layout_id == retained->copy.layout_id && prior->copy.source_id == retained->copy.source_id &&
           prior->copy.source_generation == retained->copy.source_generation);
    ++p->verifies;
    event(f, PAUSE_VERIFY);
    /* Independent toy authorization; it does not classify the prior scene. */
    if (p->action == WITHHOLD_PAIR) return 0;
    *scope = (FullscreenPairScope){71, 72, 73};
    return 1;
}

static int pause_open(void *user, const FullscreenPairScope *scope)
{
    PauseFixture *p = user;
    assert(p->in_late && !p->open && scope->owner_id == 71 && scope->current_binding_id == 72);
    p->open = 1;
    ++p->opens;
    event(user, PAUSE_BEGIN);
    return 1;
}

static int pause_work(void *user, const FullscreenPairScope *scope, const MchSubmission *prior)
{
    PauseFixture *p = user;
    assert(p->in_late && p->open && scope->history_lease_id == 73 &&
           prior->submission_id == p->retained.submission_id);
    event(user, PAUSE_WORK);
    return p->action == UNCERTAIN_PAIR ? -1 : 1;
}

static void pause_close(void *user, const FullscreenPairScope *scope)
{
    PauseFixture *p = user;
    assert(p->in_late && p->open && scope->history_lease_id == 73);
    p->open = 0;
    ++p->closes;
    event(user, PAUSE_CLOSE);
}

static int pause_late(void *user, const LateHudFrame *frame, MchBuildMode build)
{
    PauseFixture *p = user;
    Fixture *f = user;
    const FullscreenPair pair = {p, pause_verify, pause_open, pause_work, pause_close};
    p->in_late = 1;
    const int completed = paused_history_late(&p->paused, &f->state, &pair, frame, build);
    p->in_late = 0;
    assert(!p->open);
    return completed && history_late(user, frame, build);
}

static void pause_history_cases(void)
{
    static const struct { enum PauseScene scene; unsigned previous_split; enum PauseAction action; } frames[] = {
        {SPLIT_SCENE, 0, NO_PAIR}, {SPLIT_SCENE, 1, NO_PAIR},
        {PAUSED_SCENE, 0, NO_PAIR}, {PAUSED_SCENE, 0, OPEN_PAIR},
        {SPLIT_SCENE, 0, NO_PAIR}, {SPLIT_SCENE, 5, NO_PAIR},
        {FIXED_SCENE, 0, NO_PAIR}, {PAUSED_SCENE, 0, NO_PAIR},
        {FADE_SCENE, 0, NO_PAIR}, {PAUSED_SCENE, 0, NO_PAIR},
        {PAUSED_SCENE, 0, WITHHOLD_PAIR}, {PAUSED_SCENE, 0, UNCERTAIN_PAIR},
    };
    for (int early = 0; early <= 1; ++early) {
        PauseFixture p = {0};
        HistoryFixture *h = &p.history;
        history_setup(h, 0);
        h->bank.prior.calls.late_packets = pause_late;
        Fixture *f = &h->bank.prior.finish;
        for (unsigned i = 0; i < sizeof frames / sizeof frames[0]; ++i) {
            const unsigned frame = i + 1, previous_split = frames[i].previous_split;
            const enum PauseScene scene = frames[i].scene;
            p.action = frames[i].action;
            const unsigned verifies = p.verifies, opens = p.opens, closes = p.closes;
            const unsigned dispatches = h->dispatches, confirmations = h->confirmations;
            const uint64_t receipt = p.paused.prior_pause.frame_id;
            f->evidence.pause_flags = scene == PAUSED_SCENE;
            f->evidence.camera_mode = scene == FIXED_SCENE ? f->state.decision.policy.fixed_point_cam_mode : 2u;
            assert(history_begin(h, frame, scene == FADE_SCENE, 1, early && i,
                                 previous_split, previous_split) == MENU_FINISH_MORE);
            assert(h->bank.prior.copies == (unsigned)(early && i));
            f->used = 0;
            history_ui(h, frame);
            const MenuFinishStatus late_result = vh_slots_next(&h->history, frame, MENU_SLOT_LATE);
            const unsigned opened = p.action == OPEN_PAIR || p.action == UNCERTAIN_PAIR;
            assert(p.verifies == verifies + (p.action != NO_PAIR) && p.opens == opens + opened &&
                   p.closes == closes + opened && h->dispatches == dispatches);
            if (p.action == UNCERTAIN_PAIR) {
                assert(late_result == MENU_FINISH_BUILD_FAILED);
                TRACE(f, SLOTS_UI, PAUSE_VERIFY, PAUSE_BEGIN, PAUSE_WORK, PAUSE_CLOSE);
                assert(f->state.handoff.phase == (early ? MCH_EMPTY : MCH_PENDING_COPY));
                assert(history_begin(h, frame + 1, 0, 1, early, 0, 0) == MENU_FINISH_REFUSED);
                break;
            }
            assert(late_result == MENU_FINISH_MORE);
            assert(vh_slots_next(&h->history, frame, MENU_SLOT_COPY) == MENU_FINISH_MORE);
            assert(h->dispatches == dispatches && h->confirmations == confirmations &&
                   p.paused.prior_pause.frame_id == receipt);
            PausedSubmitCheck check;
            assert(paused_history_before_submit(&p.paused, &h->slots, frame, &check));
            const MenuFinishStatus result = vh_slots_next(&h->history, frame, MENU_SLOT_SUBMIT);
            paused_history_after_submit(&check, result);
            assert(result == MENU_FINISH_OK && h->dispatches == dispatches + 1 &&
                   h->confirmations == confirmations + (scene == SPLIT_SCENE));
            assert(p.paused.prior_pause.frame_id == (scene == PAUSED_SCENE ? frame : 0));
            p.retained = f->submitted;
        }
    }
}
