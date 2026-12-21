#if defined(__linux__) && !defined(_DEFAULT_SOURCE)
#define _DEFAULT_SOURCE
#endif

#include "menu_finish.h"

#include <assert.h>
#include <stdio.h>
#if defined(__linux__)
#include <sys/mman.h>
#endif

enum {
    DRAW_0 = 1, FINISH_0, HUD_0, DRAIN_0, DRAW_1, FINISH_1, HUD_1, DRAIN_1,
    DRAW_FULL, SHADOW_DRAIN, RESTORE, LATE, OUTER, PROOF, COPY, SUBMIT,
    BANK_MISSING, DRAIN_REFUSED
};
enum {
    NONE, MISSING_VIEW, WRONG_VIEW, STALE_VIEW, FAILED_FINISH, NO_FADE, FAILED_OUTER,
    CHANGED_DURING_DRAIN, STALE_LEASE, COPY_UNKNOWN, STALE_CANDIDATE, SUBMIT_UNKNOWN,
    UNKNOWN_ORIGIN, MISSING_BANK, FAILED_DRAIN, LOST_IDENTITY, UNVERIFIED_OWNER,
    NOT_SUBMITTED
};

typedef struct {
    MenuFinishState state;
    McdEvidence evidence;
    MchSubmission submitted;
    MchBuildMode late_build;
    uint32_t words[0x150 / 4];
    int fault, events[40], layer;
    size_t used;
    uint32_t builder, current_reads;
} Fixture;

static Fixture *drawing;
static uint32_t (*dc)[0x70 / 4];
static const uint32_t camera = 0x2000;

static void event(Fixture *f, int code)
{
    assert(f->used < sizeof f->events / sizeof f->events[0]);
    f->events[f->used++] = code;
}

static void trace(Fixture *f, const int *expected, size_t count)
{
    assert(f->used == count);
    for (size_t i = 0; i < count; ++i) assert(f->events[i] == expected[i]);
    f->used = 0;
}

#define TRACE(f, ...) trace((f), (const int[]){__VA_ARGS__}, \
                            sizeof((const int[]){__VA_ARGS__}) / sizeof(int))
#define SPLIT_EVENTS DRAW_0, FINISH_0, HUD_0, DRAIN_0, DRAW_1, FINISH_1, HUD_1, DRAIN_1

static int current(void *user, LateHudFrame *out)
{
    Fixture *f = user;
    ++f->current_reads;
    *out = (LateHudFrame){f->evidence.frame_id, f->evidence.identity_gen,
                          f->evidence.lifecycle_published};
    return 1;
}

static int read_evidence(void *user, uint32_t incoming, McdEvidence *out)
{
    Fixture *f = user;
    assert(incoming == camera);
    f->evidence.attested_camera = incoming;
    f->evidence.evidence_seq++;
    *out = f->evidence;
    return 1;
}

static int shadow_drain(void *user)
{
    Fixture *f = user;
    event(f, SHADOW_DRAIN);
    if (f->fault == CHANGED_DURING_DRAIN) ++f->evidence.identity_gen;
    return 0;
}

static int restore(void *user, uint32_t fenced)
{
    Fixture *f = user;
    assert(fenced == 1 && f->evidence.lifecycle_published == 1 &&
           f->evidence.shadow_local_dirty == 1 && f->events[f->used - 1] == SHADOW_DRAIN);
    event(f, RESTORE);
    /* The test supplies a qualified effective-fullscreen restore. */
    f->evidence.shadow_local_dirty = 0;
    return 0;
}

static int snapshot(uint32_t actor, HudVitals *out)
{
    Fixture *f = drawing;
    const uint32_t view = f->words[0x14c / 4];
    assert(view <= 1 && actor == f->words[0x140 / 4 + view]);
    assert(f->events[f->used - 1] == (view ? FINISH_1 : FINISH_0));
    if (view == 0 && f->fault == MISSING_BANK) {
        event(f, BANK_MISSING);
        return 0;
    }
    event(f, view ? HUD_1 : HUD_0);
    *out = (HudVitals){50, 100, 25, 100};
    return 1;
}

static int get_layer(void) { return drawing->layer; }
static void set_layer(int layer) { assert(!drawing->builder); drawing->layer = layer; }
static void chain(uint32_t address)
{
    assert(address == drawing->words[0xe4 / 4] && drawing->layer == 31 && !drawing->builder);
}
static void begin(void)
{
    assert(!drawing->builder && drawing->events[drawing->used - 1] != BANK_MISSING);
    drawing->builder = 1;
}
static void reg(uint64_t id, uint64_t value)
{
    (void)id;
    (void)value;
    assert(drawing->builder && drawing->layer == 31);
}
static void end(void) { assert(drawing->builder); drawing->builder = 0; }
static const HudCallbacks hud = {snapshot, get_layer, set_layer, chain, begin, reg, end};

static int draw_view(void *user, const LateHudFrame *frame, uint32_t requested, LateHudView *out)
{
    Fixture *f = user;
    assert(requested <= 1);
    event(f, requested ? DRAW_1 : DRAW_0);
    if (requested && f->fault == MISSING_VIEW) return 0;
    const uint32_t active = requested && f->fault == WRONG_VIEW ? 0 : requested;
    f->words[0x14c / 4] = active;
    f->words[0xe4 / 4] = (uint32_t)(uintptr_t)dc[active];
    *out = (LateHudView){frame->frame_id, frame->identity_gen, f->words, sizeof f->words,
                        active, f->words[0x140 / 4 + active], f->words[0xe4 / 4], 0,
                        LATE_HUD_ORIGIN_LOCAL};
    if (f->fault == STALE_VIEW) --out->identity_gen;
    if (f->fault == UNKNOWN_ORIGIN) out->origin = LATE_HUD_ORIGIN_UNKNOWN;
    return 1;
}

static int finish_view(void *user, const LateHudView *view)
{
    Fixture *f = user;
    assert(!view->finish_window_open && view->view == f->words[0x14c / 4] &&
           view->dc == f->words[0xe4 / 4] && !f->builder);
    event(f, view->view ? FINISH_1 : FINISH_0);
    if (f->fault == LOST_IDENTITY) ++f->evidence.identity_gen;
    return !view->view || f->fault != FAILED_FINISH;
}

static int drain_view(void *user, const LateHudView *view)
{
    Fixture *f = user;
    if (view->finish_window_open != 1 || view->view > 1 ||
        view->frame_id != f->evidence.frame_id || view->identity_gen != f->evidence.identity_gen ||
        view->view != f->words[0x14c / 4] || view->dc != f->words[0xe4 / 4] ||
        view->actor != f->words[0x140 / 4 + view->view] || f->builder ||
        f->fault == UNVERIFIED_OWNER) {
        event(f, DRAIN_REFUSED);
        return 0;
    }
    assert(f->layer == 7);
    event(f, view->view ? DRAIN_1 : DRAIN_0);
    if (f->fault == FAILED_DRAIN) return 0;
    f->words[0x14c / 4] = UINT32_MAX;
    f->evidence.shadow_local_dirty = 1;
    return 1;
}

static int draw_full(void *user, const LateHudFrame *frame)
{
    Fixture *f = user;
    assert(frame->identity_gen == f->evidence.identity_gen && !f->evidence.shadow_local_dirty);
    event(f, DRAW_FULL);
    return 1;
}

static int late(void *user, const LateHudFrame *frame, MchBuildMode build)
{
    Fixture *f = user;
    assert(frame->frame_id == f->evidence.frame_id && f->words[0x14c / 4] == UINT32_MAX);
    if (f->submitted.submission_id) {
        assert(f->state.handoff.phase == MCH_PENDING_COPY &&
               f->state.handoff.record.submission_id == f->submitted.submission_id);
    }
    f->late_build = build;
    event(f, LATE);
    return f->fault != NO_FADE;
}

static int outer(void *user, const LateHudFrame *frame, MchBuildMode build)
{
    Fixture *f = user;
    assert(frame->lifecycle_published == 1);
    assert(build == MCH_BUILD_FULLSCREEN || build == MCH_BUILD_SKIPPED);
    assert(f->events[f->used - 1] == LATE);
    if (f->submitted.submission_id) assert(f->state.handoff.phase == MCH_PENDING_COPY);
    event(f, OUTER);
    return f->fault != FAILED_OUTER;
}

static int copy_proof(void *user, uint64_t handoff_frame, MchCopyProof *out)
{
    Fixture *f = user;
    /* Inject evidence from the fixture's last submitted image, independently
     * of both module state and the frame currently being built. */
    const MchSubmission *prior = &f->submitted;
    assert(prior->frame_id + 1u == handoff_frame);
    *out = (MchCopyProof){handoff_frame, prior->submission_id,
                         {prior->submission_id, prior->submission_id + 600u, prior->copy}, 1};
    if (f->fault == STALE_LEASE) ++out->retained.copy.source_generation;
    event(f, PROOF);
    return 1;
}

static uint32_t copy(void *user, const MchSubmission *submission, const MchSourceLease *lease)
{
    Fixture *f = user;
    assert(f->events[f->used - 1] == PROOF);
    assert(submission->frame_id == f->submitted.frame_id &&
           submission->identity_gen == f->submitted.identity_gen &&
           submission->submission_id == f->submitted.submission_id &&
           submission->build == f->submitted.build && lease->submission_id == submission->submission_id);
    assert(submission->copy.layout_id == f->submitted.copy.layout_id &&
           submission->copy.source_id == f->submitted.copy.source_id &&
           submission->copy.source_generation == f->submitted.copy.source_generation &&
           submission->copy.mode == f->submitted.copy.mode);
    event(f, COPY);
    return f->fault != COPY_UNKNOWN;
}

static int binding(void *user, const LateHudFrame *frame, MchBuildMode build, MchSubmission *out)
{
    Fixture *f = user;
    assert(build == f->late_build);
    *out = (MchSubmission){frame->frame_id, frame->identity_gen, 100u + frame->frame_id, build,
                          {20u + (uint64_t)build, 31, frame->frame_id,
                           build == MCH_BUILD_SPLIT ? MCD_MODE_SPLIT : MCD_MODE_FULLSCREEN}};
    if (f->fault == STALE_CANDIDATE) --out->identity_gen;
    return 1;
}

static MchSubmitResult submit(void *user, const MchSubmission *attempt, MchSubmission *actual)
{
    Fixture *f = user;
    assert(f->state.handoff.phase == MCH_AWAIT_SUBMIT);
    if (f->submitted.submission_id) assert(f->events[f->used - 1] == COPY);
    event(f, SUBMIT);
    *actual = *attempt;
    if (f->fault == SUBMIT_UNKNOWN) return MCH_SUBMIT_UNKNOWN;
    if (f->fault == NOT_SUBMITTED) return MCH_PROVED_NOT_SUBMITTED;
    f->submitted = *attempt;
    return MCH_SUBMITTED;
}

static MenuFinishCallbacks setup(Fixture *f)
{
    const McdBounds bounds = {0x1000, 0x9000, 16, 0x80, 16, 0x100, 4};
    const McdPolicy policy = {17, 0, 77, 0, 0, 1, 6, 7, 1, 1};
    *f = (Fixture){0};
    assert(mcd_init(&f->state.decision, &bounds, &policy) == MCD_OK);
    f->evidence = (McdEvidence){
        .identity_gen = 20, .flags = MCD_EV_ALL_KNOWN_FLAGS & ~MCD_EV_FADE_SKIPPED,
        .lifecycle_published = 1, .active_view_outside = 1,
        .camera_alive = 1, .camera_type = 17, .camera_raw = 0x3000,
        .owner_ptr = 0x5000, .authoritative_camera = camera, .owner_target_group = 77,
        .camera_mode = 2, .initial_main_camera = camera
    };
    f->layer = 7;
    f->words[0x14 / 4] = 640;
    f->words[0x18 / 4] = 448;
    f->words[0xe0 / 4] = 1;
    f->words[0x140 / 4] = 0x6000;
    f->words[0x144 / 4] = 0x7000;
    f->words[0x14c / 4] = UINT32_MAX;
    drawing = f;
    return (MenuFinishCallbacks){f, {f, read_evidence, shadow_drain, restore}, &hud,
                                 current, draw_view, finish_view, drain_view, draw_full,
                                 late, outer, copy_proof, copy, binding, submit};
}

static MenuFinishStatus run(Fixture *f, const MenuFinishCallbacks *calls, uint64_t frame, uint32_t fade)
{
    f->evidence.frame_id = frame;
    return menu_finish_frame(&f->state, frame, fade ? 0 : camera, fade, calls);
}

static void expect_next_held(Fixture *f, const MenuFinishCallbacks *calls)
{
    const uint64_t last_frame = f->state.decision.frame_id;
    const uint32_t reads = f->current_reads;
    f->fault = NONE;
    assert(f->used == 0 && run(f, calls, last_frame + 1, 0) == MENU_FINISH_REFUSED);
    assert(f->current_reads == reads && f->used == 0 && f->state.decision.frame_id == last_frame);
}

static void ordinary(void)
{
    Fixture f;
    const MenuFinishCallbacks calls = setup(&f);
    assert(run(&f, &calls, 1, 0) == MENU_FINISH_OK);
    TRACE(&f, SPLIT_EVENTS, LATE, SUBMIT);
    f.evidence.pause_flags = 1;
    assert(run(&f, &calls, 2, 0) == MENU_FINISH_OK);
    TRACE(&f, SHADOW_DRAIN, RESTORE, DRAW_FULL, LATE, OUTER, PROOF, COPY, SUBMIT);
    assert(f.words[0xe0 / 4] == 1 && f.submitted.build == MCH_BUILD_FULLSCREEN);
    f.evidence.pause_flags = 0;
    ++f.evidence.identity_gen; /* Same addresses, independently witnessed replacement. */
    assert(run(&f, &calls, 3, 0) == MENU_FINISH_OK);
    TRACE(&f, SPLIT_EVENTS, LATE, PROOF, COPY, SUBMIT);
    assert(run(&f, &calls, 4, 1) == MENU_FINISH_OK);
    TRACE(&f, LATE, OUTER, PROOF, COPY, SUBMIT);
    assert(f.submitted.build == MCH_BUILD_SKIPPED && f.evidence.shadow_local_dirty == 1);
    assert(run(&f, &calls, 5, 0) == MENU_FINISH_OK);
    TRACE(&f, SPLIT_EVENTS, LATE, PROOF, COPY, SUBMIT);
}


static void restoration(void)
{
    Fixture f;
    MenuFinishCallbacks calls = setup(&f);
    f.evidence.pause_flags = f.evidence.shadow_local_dirty = 1;
    calls.decision.restore_fullscreen = NULL;
    assert(run(&f, &calls, 1, 0) == MENU_FINISH_BUILD_FAILED);
    TRACE(&f, SHADOW_DRAIN);
    assert(f.state.decision.last_reason == MCD_REASON_RESTORE_FAILED && f.words[0xe0 / 4] == 1);
    expect_next_held(&f, &calls);

    calls = setup(&f);
    f.evidence.pause_flags = f.evidence.shadow_local_dirty = 1;
    f.fault = CHANGED_DURING_DRAIN;
    assert(run(&f, &calls, 1, 0) == MENU_FINISH_BUILD_FAILED);
    TRACE(&f, SHADOW_DRAIN);
    expect_next_held(&f, &calls);
}

static void refused_finishes(void)
{
    Fixture f;
    MenuFinishCallbacks calls = setup(&f);
    assert(menu_finish_frame(&f.state, 1, 0, 0, &calls) == MENU_FINISH_REFUSED);
    assert(f.current_reads == 0 && f.used == 0 && f.state.decision.frame_id == 0);
    calls.finish_view = NULL;
    assert(run(&f, &calls, 1, 0) == MENU_FINISH_BUILD_FAILED && f.used == 0);
    calls.finish_view = finish_view;
    assert(run(&f, &calls, 2, 0) == MENU_FINISH_OK);
    TRACE(&f, SPLIT_EVENTS, LATE, SUBMIT);

    calls = setup(&f);
    f.fault = FAILED_FINISH;
    assert(run(&f, &calls, 1, 0) == MENU_FINISH_BUILD_FAILED);
    TRACE(&f, DRAW_0, FINISH_0, HUD_0, DRAIN_0, DRAW_1, FINISH_1);
    assert(run(&f, &calls, 1, 0) == MENU_FINISH_REFUSED && f.used == 0);
    expect_next_held(&f, &calls);

    calls = setup(&f);
    f.fault = MISSING_VIEW;
    assert(run(&f, &calls, 1, 0) == MENU_FINISH_BUILD_FAILED);
    TRACE(&f, DRAW_0, FINISH_0, HUD_0, DRAIN_0, DRAW_1);

    calls = setup(&f);
    f.fault = WRONG_VIEW;
    assert(run(&f, &calls, 1, 0) == MENU_FINISH_BUILD_FAILED);
    TRACE(&f, DRAW_0, FINISH_0, HUD_0, DRAIN_0, DRAW_1);

    calls = setup(&f);
    f.fault = STALE_VIEW;
    assert(run(&f, &calls, 1, 0) == MENU_FINISH_BUILD_FAILED);
    TRACE(&f, DRAW_0);

    calls = setup(&f);
    f.fault = NO_FADE;
    assert(run(&f, &calls, 1, 1) == MENU_FINISH_BUILD_FAILED);
    TRACE(&f, LATE);

    calls = setup(&f);
    f.evidence.pause_flags = 1;
    f.fault = FAILED_OUTER;
    assert(f.state.handoff.phase == MCH_EMPTY);
    assert(run(&f, &calls, 1, 0) == MENU_FINISH_BUILD_FAILED);
    TRACE(&f, DRAW_FULL, LATE, OUTER);
    assert(f.state.handoff.phase == MCH_EMPTY);
    expect_next_held(&f, &calls);
}

static void view_closure(void)
{
    Fixture f;
    MenuFinishCallbacks calls = setup(&f);
    f.fault = UNKNOWN_ORIGIN;
    assert(run(&f, &calls, 1, 0) == MENU_FINISH_BUILD_FAILED);
    TRACE(&f, DRAW_0, FINISH_0, DRAIN_0);
    assert(f.words[0x14c / 4] == UINT32_MAX && f.state.hud.attempted_views == 0);
    expect_next_held(&f, &calls);

    calls = setup(&f);
    f.fault = FAILED_DRAIN;
    assert(run(&f, &calls, 1, 0) == MENU_FINISH_BUILD_FAILED);
    TRACE(&f, DRAW_0, FINISH_0, HUD_0, DRAIN_0);
    assert(f.words[0x14c / 4] == 0);
    expect_next_held(&f, &calls);

    calls = setup(&f);
    f.fault = LOST_IDENTITY;
    assert(run(&f, &calls, 1, 0) == MENU_FINISH_BUILD_FAILED);
    TRACE(&f, DRAW_0, FINISH_0);
    assert(f.words[0x14c / 4] == 0);
    expect_next_held(&f, &calls);

    calls = setup(&f);
    f.fault = UNVERIFIED_OWNER;
    assert(run(&f, &calls, 1, 0) == MENU_FINISH_BUILD_FAILED);
    TRACE(&f, DRAW_0, FINISH_0, HUD_0, DRAIN_REFUSED);
    assert(f.words[0x14c / 4] == 0);
    expect_next_held(&f, &calls);

    calls = setup(&f);
    f.fault = MISSING_BANK;
    assert(run(&f, &calls, 1, 0) == MENU_FINISH_OK);
    TRACE(&f, DRAW_0, FINISH_0, BANK_MISSING, DRAIN_0, DRAW_1, FINISH_1, HUD_1, DRAIN_1,
          LATE, SUBMIT);
}

static void refused_handoffs(void)
{
    Fixture f;
    MenuFinishCallbacks calls = setup(&f);
    assert(run(&f, &calls, 1, 0) == MENU_FINISH_OK);
    TRACE(&f, SPLIT_EVENTS, LATE, SUBMIT);
    f.fault = STALE_LEASE;
    assert(run(&f, &calls, 2, 1) == MENU_FINISH_COPY_FAILED);
    TRACE(&f, LATE, OUTER, PROOF);
    assert(f.state.handoff.phase == MCH_PENDING_COPY);
    assert(run(&f, &calls, 3, 1) == MENU_FINISH_REFUSED && f.used == 0);

    calls = setup(&f);
    assert(run(&f, &calls, 1, 0) == MENU_FINISH_OK);
    TRACE(&f, SPLIT_EVENTS, LATE, SUBMIT);
    f.fault = COPY_UNKNOWN;
    assert(run(&f, &calls, 2, 1) == MENU_FINISH_COPY_FAILED);
    TRACE(&f, LATE, OUTER, PROOF, COPY);
    assert(f.state.handoff.phase == MCH_AWAIT_COPY);
    assert(run(&f, &calls, 3, 1) == MENU_FINISH_REFUSED && f.used == 0);

    calls = setup(&f);
    f.fault = STALE_CANDIDATE;
    assert(run(&f, &calls, 1, 1) == MENU_FINISH_SUBMIT_FAILED);
    TRACE(&f, LATE, OUTER);

    calls = setup(&f);
    f.fault = SUBMIT_UNKNOWN;
    assert(run(&f, &calls, 1, 1) == MENU_FINISH_SUBMIT_FAILED);
    TRACE(&f, LATE, OUTER, SUBMIT);
    assert(f.state.handoff.phase == MCH_AWAIT_SUBMIT);
    assert(run(&f, &calls, 2, 1) == MENU_FINISH_REFUSED && f.used == 0);

    calls = setup(&f);
    f.fault = NOT_SUBMITTED;
    assert(run(&f, &calls, 1, 1) == MENU_FINISH_SUBMIT_FAILED);
    TRACE(&f, LATE, OUTER, SUBMIT);
    assert(f.state.handoff.phase == MCH_EMPTY);
    expect_next_held(&f, &calls);
}

int main(void)
{
#if defined(__linux__) && (defined(MAP_32BIT) || UINTPTR_MAX <= UINT32_MAX)
    int flags = MAP_PRIVATE | MAP_ANONYMOUS;
#ifdef MAP_32BIT
    flags |= MAP_32BIT;
#endif
    const size_t bytes = 2 * sizeof *dc;
    void *storage = mmap(NULL, bytes, PROT_READ | PROT_WRITE, flags, -1, 0);
    if (storage == MAP_FAILED) {
        perror("test DC mmap");
        return 1;
    }
    if ((uintptr_t)storage > UINT32_MAX - (bytes - 1u)) {
        if (munmap(storage, bytes) != 0) return 1;
        fputs("unsupported test host: DC storage outside the 32-bit address range\n", stderr);
        return 77;
    }
    dc = storage;
    ordinary();
    restoration();
    refused_finishes();
    view_closure();
    refused_handoffs();
    if (munmap(storage, bytes) != 0) return 1;
    puts("menu finish: normal ordering, view closure, terminal holds and handoff evidence passed");
    return 0;
#else
    /* Keep the test translation unit buildable when there is no low mapping. */
    (void)ordinary;
    (void)restoration;
    (void)refused_finishes;
    (void)view_closure;
    (void)refused_handoffs;
    fputs("unsupported test host: requires 32-bit Linux or Linux with MAP_32BIT\n", stderr);
    return 77;
#endif
}
