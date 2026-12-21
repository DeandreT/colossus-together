#if defined(__linux__) && !defined(_DEFAULT_SOURCE)
#define _DEFAULT_SOURCE
#endif

#include "menu_finish.h"
#include "copy_packet.h"

#include <assert.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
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
    NOT_SUBMITTED, CHANGED_DURING_RESTORE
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
    unsigned verified_bank_mask;
} Fixture;

static Fixture *drawing;
static uint32_t (*dc)[0x70 / 4];
static const uint32_t camera = 0x2000;
static const uint32_t alternate_camera = 0x2400;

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
    assert(incoming == f->evidence.attested_camera);
    f->evidence.evidence_seq++;
    *out = f->evidence;
    for (unsigned bank = 0; bank < 2; ++bank) {
        if (f->verified_bank_mask & (1u << bank))
            out->fullscreen_bank_seq[bank] = out->evidence_seq;
    }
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
    if (f->fault == CHANGED_DURING_RESTORE) ++f->evidence.identity_gen;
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

static int draw_view(void *user, const LateHudFrame *frame, uint32_t base_camera,
                     uint32_t requested, LateHudView *out)
{
    Fixture *f = user;
    assert(requested <= 1 && base_camera == f->evidence.attested_camera);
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

static int draw_full(void *user, const LateHudFrame *frame, uint32_t base_camera)
{
    Fixture *f = user;
    assert(frame->identity_gen == f->evidence.identity_gen && !f->evidence.shadow_local_dirty);
    assert(base_camera == f->evidence.attested_camera);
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
        .attested_camera = camera, .camera_alive = 1, .camera_type = 17, .camera_raw = 0x3000,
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

typedef struct {
    uint32_t read;
    int result;
    const LateHudFrame *output;
    const MenuFinishCallbacks *reenter;
} CurrentReadFault;

static CurrentReadFault current_fault;

static int controlled_current(void *user, LateHudFrame *out)
{
    Fixture *f = user;
    if (f->current_reads + 1u != current_fault.read) return current(user, out);
    ++f->current_reads;
    if (current_fault.reenter) {
        const uint32_t reads = f->current_reads;
        assert(menu_finish_frame(&f->state, f->evidence.frame_id, camera, 0, current_fault.reenter)
               == MENU_FINISH_REFUSED);
        assert(f->current_reads == reads);
    }
    if (current_fault.output) *out = *current_fault.output;
    return current_fault.result;
}

static void refused_without_read(Fixture *f, const MenuFinishCallbacks *calls, uint64_t frame)
{
    const uint32_t reads = f->current_reads;
    assert(f->used == 0 && run(f, calls, frame, 0) == MENU_FINISH_REFUSED);
    assert(f->used == 0 && f->current_reads == reads);
}

static void pending_copy_read_retry(void)
{
    Fixture f;
    MenuFinishCallbacks calls = setup(&f);
    assert(run(&f, &calls, 1, 0) == MENU_FINISH_OK);
    TRACE(&f, SPLIT_EVENTS, LATE, SUBMIT);
    calls.current = controlled_current;
    f.evidence.pause_flags = 1;
    const uint32_t reads = f.current_reads;
    const uint64_t seq = f.evidence.evidence_seq;
    const uint64_t generation = f.state.decision.max_identity_gen;
    current_fault = (CurrentReadFault){reads + 1u, MENU_CURRENT_UNAVAILABLE, NULL, &calls};
    assert(run(&f, &calls, 2, 0) == MENU_FINISH_NOT_READY);
    assert(f.current_reads == reads + 1u && f.used == 0 && f.evidence.evidence_seq == seq);
    assert(f.state.decision.frame_id == 1 && f.state.decision.phase == MCD_PHASE_PRESENTABLE &&
           f.state.handoff.phase == MCH_PENDING_COPY && f.state.handoff.record.submission_id == 101);
    assert(f.state.decision.max_identity_gen == generation);
    refused_without_read(&f, &calls, 3);
    refused_without_read(&f, &calls, 1);

    ++f.evidence.identity_gen;
    f.verified_bank_mask = 3;
    assert(run(&f, &calls, 2, 0) == MENU_FINISH_OK);
    TRACE(&f, SHADOW_DRAIN, RESTORE, DRAW_FULL, LATE, OUTER, PROOF, COPY, SUBMIT);
    assert(f.state.decision.max_identity_gen == generation + 1u &&
           f.state.handoff.phase == MCH_PENDING_COPY && f.state.handoff.record.submission_id == 102);
    refused_without_read(&f, &calls, 2);

    f.evidence.identity_gen = generation;
    assert(run(&f, &calls, 3, 0) == MENU_FINISH_BUILD_FAILED && f.used == 0);
    assert(f.state.decision.max_identity_gen == generation + 1u);
    refused_without_read(&f, &calls, 3);
}

static void pending_copy_read_failures(void)
{
    const LateHudFrame frame_only = {.frame_id = 2};
    const LateHudFrame identity_only = {.identity_gen = 21};
    const LateHudFrame publication_only = {.lifecycle_published = 1};
    const LateHudFrame complete = {2, 21, 1};
    const struct { int result; const LateHudFrame *output; } failures[] = {
        {0, NULL}, {0, &identity_only}, {0, &complete},
        {MENU_CURRENT_UNAVAILABLE, &frame_only},
        {MENU_CURRENT_UNAVAILABLE, &identity_only},
        {MENU_CURRENT_UNAVAILABLE, &publication_only},
        {MENU_CURRENT_UNAVAILABLE, &complete},
        {1, NULL}
    };
    for (size_t i = 0; i < sizeof failures / sizeof failures[0]; ++i) {
        Fixture f;
        MenuFinishCallbacks calls = setup(&f);
        assert(run(&f, &calls, 1, 0) == MENU_FINISH_OK);
        TRACE(&f, SPLIT_EVENTS, LATE, SUBMIT);
        calls.current = controlled_current;
        ++f.evidence.identity_gen;
        current_fault = (CurrentReadFault){f.current_reads + 1u, failures[i].result,
                                         failures[i].output, NULL};
        assert(run(&f, &calls, 2, 0) == MENU_FINISH_BUILD_FAILED && f.used == 0);
        assert(f.state.decision.frame_id == 2 && f.state.handoff.phase == MCH_PENDING_COPY &&
               f.state.handoff.record.submission_id == 101);
        refused_without_read(&f, &calls, 2);
        refused_without_read(&f, &calls, 3);
    }
}

static void empty_copy_read_failures(void)
{
    const int failures[] = {0, MENU_CURRENT_UNAVAILABLE};
    for (size_t i = 0; i < sizeof failures / sizeof failures[0]; ++i) {
        Fixture f;
        MenuFinishCallbacks calls = setup(&f);
        calls.decision.read_evidence = NULL;
        assert(run(&f, &calls, 1, 0) == MENU_FINISH_BUILD_FAILED && f.used == 0);
        assert(f.state.decision.frame_id == 1 && f.state.handoff.phase == MCH_EMPTY);
        calls.decision.read_evidence = read_evidence;
        calls.current = controlled_current;
        current_fault = (CurrentReadFault){f.current_reads + 1u, failures[i], NULL, NULL};
        assert(run(&f, &calls, 2, 0) == MENU_FINISH_BUILD_FAILED && f.used == 0);
        refused_without_read(&f, &calls, 2);
        assert(run(&f, &calls, 3, 0) == MENU_FINISH_OK);
        TRACE(&f, SPLIT_EVENTS, LATE, SUBMIT);
    }
}

static void later_unavailable_reads(void)
{
    Fixture f;
    MenuFinishCallbacks calls = setup(&f);
    f.evidence.pause_flags = 1;
    f.verified_bank_mask = 3;
    assert(run(&f, &calls, 1, 0) == MENU_FINISH_OK);
    TRACE(&f, DRAW_FULL, LATE, OUTER, SUBMIT);
    calls.current = controlled_current;
    current_fault = (CurrentReadFault){f.current_reads + 2u, MENU_CURRENT_UNAVAILABLE, NULL, NULL};
    assert(run(&f, &calls, 2, 0) == MENU_FINISH_BUILD_FAILED && f.used == 0);
    assert(f.state.decision.frame_id == 2 && f.state.decision.phase == MCD_PHASE_FAILED &&
           f.state.handoff.phase == MCH_PENDING_COPY);
    refused_without_read(&f, &calls, 2);
    refused_without_read(&f, &calls, 3);

    calls = setup(&f);
    calls.current = controlled_current;
    current_fault = (CurrentReadFault){3, MENU_CURRENT_UNAVAILABLE, NULL, NULL};
    assert(run(&f, &calls, 1, 0) == MENU_FINISH_BUILD_FAILED);
    TRACE(&f, DRAW_0);
    expect_next_held(&f, &calls);
}

static void ordinary(void)
{
    Fixture f;
    const MenuFinishCallbacks calls = setup(&f);
    assert(run(&f, &calls, 1, 0) == MENU_FINISH_OK);
    TRACE(&f, SPLIT_EVENTS, LATE, SUBMIT);
    f.evidence.pause_flags = 1;
    f.verified_bank_mask = 3;
    /* The original frame argument carries no camera. Reusing the initial main
     * (or the previous split's base) would give the wrong fullscreen camera. */
    f.evidence.attested_camera = f.evidence.authoritative_camera = alternate_camera;
    f.evidence.frame_id = 2;
    ++f.evidence.identity_gen;
    assert(f.evidence.initial_main_camera != alternate_camera);
    assert(menu_finish_frame(&f.state, 2, alternate_camera, 0, &calls) == MENU_FINISH_OK);
    TRACE(&f, SHADOW_DRAIN, RESTORE, DRAW_FULL, LATE, OUTER, PROOF, COPY, SUBMIT);
    assert(f.words[0xe0 / 4] == 1 && f.submitted.build == MCH_BUILD_FULLSCREEN);
    f.evidence.pause_flags = 0;
    f.evidence.attested_camera = f.evidence.authoritative_camera = camera;
    ++f.evidence.identity_gen;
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

    calls = setup(&f);
    f.evidence.pause_flags = f.evidence.shadow_local_dirty = 1;
    f.verified_bank_mask = 3;
    f.fault = CHANGED_DURING_RESTORE;
    assert(run(&f, &calls, 1, 0) == MENU_FINISH_BUILD_FAILED);
    TRACE(&f, SHADOW_DRAIN, RESTORE);
    assert(f.evidence.evidence_seq == 3);
    expect_next_held(&f, &calls);

    calls = setup(&f);
    f.evidence.pause_flags = 1;
    f.verified_bank_mask = 3;
    f.evidence.authoritative_camera = alternate_camera;
    assert(run(&f, &calls, 1, 0) == MENU_FINISH_BUILD_FAILED && f.used == 0);
}

static void missing_bank_proof_after_restore(void)
{
    Fixture f;
    const MenuFinishCallbacks calls = setup(&f);
    assert(run(&f, &calls, 1, 0) == MENU_FINISH_OK);
    TRACE(&f, SPLIT_EVENTS, LATE, SUBMIT);
    f.evidence.pause_flags = 1;
    assert(f.evidence.shadow_local_dirty == 1 && f.verified_bank_mask == 0);
    assert(run(&f, &calls, 2, 0) == MENU_FINISH_BUILD_FAILED);
    TRACE(&f, SHADOW_DRAIN, RESTORE);
    assert(!f.evidence.shadow_local_dirty && f.state.decision.phase == MCD_PHASE_FAILED);
    assert(f.state.handoff.phase == MCH_PENDING_COPY && f.state.handoff.record.submission_id == 101);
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
    f.verified_bank_mask = 3;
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

static CopySurface next_surface, frozen;
static CopySplitPlan observed;
static CopyPacket observed_packet;
static CopyRoute route;
static int check_metadata;
static uint64_t last_layout_id = 1000;

static void rejected(const MchState *handoff, const MchSourceLease *lease, const CopySurface *surface)
{
    CopySplitPlan plan, before;
    memset(&plan, 0xa5, sizeof plan);
    memcpy(&before, &plan, sizeof before);
    assert(copy_layout_plan(handoff, lease, surface, &plan) == COPY_ROUTE_REJECTED);
    assert(memcmp(&plan, &before, sizeof plan) == 0);

    CopyPacket packet, packet_before;
    memset(&packet, 0xa5, sizeof packet);
    memcpy(&packet_before, &packet, sizeof packet);
    assert(copy_packet_build(handoff, lease, surface, &packet) == COPY_ROUTE_REJECTED);
    assert(memcmp(&packet, &packet_before, sizeof packet) == 0);
}

static void mismatches(const MchState *handoff, const MchSourceLease *lease)
{
    CopySurface bad = frozen;
    bad.source_page[0] = frozen.source_page[1];
    bad.source_page[1] = frozen.source_page[0];
    rejected(handoff, lease, &bad);
    bad = frozen;
    ++bad.source_page[1];
    rejected(handoff, lease, &bad);
    bad = frozen;
    ++bad.submitted.identity_gen;
    rejected(handoff, lease, &bad);
    bad = frozen;
    ++bad.submitted.frame_id;
    rejected(handoff, lease, &bad);
    bad = frozen;
    ++bad.submitted.copy.layout_id;
    rejected(handoff, lease, &bad);
    bad = frozen;
    bad.submitted.build = MCH_BUILD_FULLSCREEN;
    rejected(handoff, lease, &bad);
    bad = frozen;
    bad.layout = COPY_LAYOUT_UNKNOWN;
    rejected(handoff, lease, &bad);
    bad.layout = COPY_LAYOUT_SEPARATE;
    rejected(handoff, lease, &bad);

    MchSourceLease stale = *lease;
    --stale.lease_id;
    rejected(handoff, &stale, &frozen);
    stale = *lease;
    --stale.submission_id;
    rejected(handoff, &stale, &frozen);
    stale = *lease;
    ++stale.copy.source_id;
    rejected(handoff, &stale, &frozen);
    stale = *lease;
    ++stale.copy.source_generation; /* Same pages, recycled backing. */
    rejected(handoff, &stale, &frozen);
    stale = *lease;
    stale.copy.mode = MCD_MODE_FULLSCREEN;
    rejected(handoff, &stale, &frozen);
}

static int copy_binding(void *user, const LateHudFrame *frame, MchBuildMode build,
                        MchSubmission *candidate)
{
    if (binding(user, frame, build, candidate) != 1) return 0;
    /* Bind the geometry before reservation, not when acknowledging a submit. */
    if (build == MCH_BUILD_SPLIT) candidate->copy.layout_id = ++last_layout_id;
    return 1;
}

static MchSubmitResult seal(void *user, const MchSubmission *candidate, MchSubmission *actual)
{
    const MchSubmitResult result = submit(user, candidate, actual);
    if (result == MCH_SUBMITTED) {
        frozen = next_surface;
        frozen.submitted = *actual;
        if (actual->build != MCH_BUILD_SPLIT) frozen.layout = COPY_LAYOUT_SEPARATE;
    }
    return result;
}

static uint32_t plan_copy(void *user, const MchSubmission *prior, const MchSourceLease *lease)
{
    Fixture *f = user;
    CopySplitPlan before;
    CopyPacket packet_before;
    memset(&observed, 0x5a, sizeof observed);
    memcpy(&before, &observed, sizeof before);
    memset(&observed_packet, 0x5a, sizeof observed_packet);
    memcpy(&packet_before, &observed_packet, sizeof packet_before);
    assert(prior->submission_id == frozen.submitted.submission_id);
    if (check_metadata) {
        if (prior->build == MCH_BUILD_SPLIT) {
            assert(copy_packet_build(&f->state.handoff, lease, &frozen, NULL) == COPY_ROUTE_REJECTED);
            mismatches(&f->state.handoff, lease);
        } else {
            CopySurface bad = frozen;
            bad.layout = COPY_LAYOUT_SPLIT_CT32;
            rejected(&f->state.handoff, lease, &bad);
        }
    }
    MchState handoff_before;
    memcpy(&handoff_before, &f->state.handoff, sizeof handoff_before);
    route = copy_packet_build(&f->state.handoff, lease, &frozen, &observed_packet);
    assert(memcmp(&f->state.handoff, &handoff_before, sizeof handoff_before) == 0);
    assert(copy_layout_plan(&f->state.handoff, lease, &frozen, &observed) == route);
    if (route != COPY_ROUTE_SPLIT) {
        assert(memcmp(&observed, &before, sizeof before) == 0);
        assert(memcmp(&observed_packet, &packet_before, sizeof packet_before) == 0);
    }
    if (route == COPY_ROUTE_REJECTED) return 0;
    return copy(user, prior, lease);
}

static MenuFinishCallbacks setup_copy(Fixture *f)
{
    MenuFinishCallbacks calls = setup(f);
    calls.submission = copy_binding;
    calls.submit = seal;
    calls.copy = plan_copy;
    route = COPY_ROUTE_REJECTED;
    return calls;
}

static CopySurface geometry(uint32_t width, uint32_t height, uint32_t p1, uint32_t p2, uint32_t dst)
{
    return (CopySurface){.layout = COPY_LAYOUT_SPLIT_CT32, .width = width, .height = height,
                         .source_page = {p1, p2}, .destination_page = dst};
}

static void transitions(void)
{
    Fixture f;
    const MenuFinishCallbacks calls = setup_copy(&f);
    next_surface = geometry(512, 448, 224, 280, 0);
    f.words[0x14 / 4] = 512;
    check_metadata = 1;
    assert(run(&f, &calls, 1, 0) == MENU_FINISH_OK);
    TRACE(&f, SPLIT_EVENTS, LATE, SUBMIT);
    const uint64_t layout_512 = frozen.submitted.copy.layout_id;
    const MchSourceLease unissued = {101, 701, frozen.submitted.copy};
    rejected(&f.state.handoff, &unissued, &frozen);

    next_surface = geometry(640, 448, 320, 390, 0);
    f.evidence.pause_flags = 1;
    f.verified_bank_mask = 3;
    assert(run(&f, &calls, 2, 0) == MENU_FINISH_OK);
    TRACE(&f, SHADOW_DRAIN, RESTORE, DRAW_FULL, LATE, OUTER, PROOF, COPY, SUBMIT);
    assert(route == COPY_ROUTE_SPLIT);
    assert(observed.view[0].source_page == 224 && observed.view[1].source_page == 280);
    assert(observed.view[0].destination_page == 0 && observed.view[1].destination_page == 0);
    assert(observed.view[0].destination_y == 0 && observed.view[1].destination_y == 224);
    assert(observed.view[1].width == 512 && observed.view[1].height == 224);
    rejected(&f.state.handoff, &unissued, &frozen); /* Old issue is no longer live. */

    f.evidence.pause_flags = 0;
    f.words[0x14 / 4] = 640;
    ++f.evidence.identity_gen;
    assert(run(&f, &calls, 3, 0) == MENU_FINISH_OK && route == COPY_ROUTE_FULLSCREEN);
    TRACE(&f, SPLIT_EVENTS, LATE, PROOF, COPY, SUBMIT);
    assert(frozen.submitted.copy.layout_id != layout_512);
    assert(f.state.handoff.record.copy.layout_id == frozen.submitted.copy.layout_id);
    assert(run(&f, &calls, 4, 1) == MENU_FINISH_OK && route == COPY_ROUTE_SPLIT);
    TRACE(&f, LATE, OUTER, PROOF, COPY, SUBMIT);
    assert(observed.view[1].source_page == 390 && observed.view[1].width == 640);
    assert(run(&f, &calls, 5, 0) == MENU_FINISH_OK && route == COPY_ROUTE_FADE_ONLY);
    TRACE(&f, SPLIT_EVENTS, LATE, PROOF, COPY, SUBMIT);

    check_metadata = 0;
    f.fault = STALE_LEASE;
    route = COPY_ROUTE_FADE_ONLY;
    const CopyPacket packet_before = observed_packet;
    assert(run(&f, &calls, 6, 1) == MENU_FINISH_COPY_FAILED);
    TRACE(&f, LATE, OUTER, PROOF);
    assert(route == COPY_ROUTE_FADE_ONLY); /* Handoff stopped before packet building. */
    assert(memcmp(&observed_packet, &packet_before, sizeof packet_before) == 0);
}

enum { HALF_PAGES = 56, IMAGE_PAGES = 112, EARLY_VERIFY = DRAIN_REFUSED + 1 };

typedef struct {
    Fixture finish; /* first member: retain the ordinary fixture callbacks */
    MenuFinishCallbacks calls;
    MchEarlyCopyGrant grant;
    MchEarlyCopyCheck display;
    unsigned pages[IMAGE_PAGES], presented[IMAGE_PAGES], copies;
    uint64_t live_lease;
    int unknown_copy, replace_after_copy;
} EarlyFixture;

static int early_verify(void *user, const MchEarlyCopyGrant *grant, MchEarlyCopyCheck *out)
{
    EarlyFixture *e = user;
    event(&e->finish, EARLY_VERIFY);
    *out = e->display;
    return grant->retained.lease_id == e->live_lease;
}

static uint32_t early_present(void *user, const MchSubmission *prior, const MchSourceLease *lease,
                              const MchDisplayWindow *destination)
{
    EarlyFixture *e = user;
    Fixture *f = &e->finish;
    assert(!e->copies && f->state.handoff.phase == MCH_AWAIT_COPY);
    assert(f->events[f->used - 1] == EARLY_VERIFY);
    assert(lease->lease_id == e->live_lease && lease->submission_id == f->submitted.submission_id);
    assert(prior->frame_id == f->submitted.frame_id && prior->identity_gen == f->submitted.identity_gen &&
           prior->submission_id == f->submitted.submission_id && prior->build == f->submitted.build &&
           prior->copy.mode == f->submitted.copy.mode &&
           prior->copy.source_generation == f->submitted.copy.source_generation);
    assert(destination->binding_id == e->display.destination.binding_id &&
           destination->incarnation == e->display.destination.incarnation &&
           destination->window_id == e->display.destination.window_id);
    for (unsigned i = 0; i < IMAGE_PAGES; ++i) assert(e->pages[i] == 1);
    memcpy(e->presented, e->pages, sizeof e->pages);
    ++e->copies;
    event(f, COPY);
    if (e->replace_after_copy) ++f->evidence.identity_gen;
    return e->unknown_copy ? 0 : 1;
}

static int reuse_upper(void *user, const LateHudView *view)
{
    EarlyFixture *e = user;
    const int closed = drain_view(user, view);
    if (closed == 1 && view->frame_id == 2 && view->view == 0)
        for (unsigned i = 0; i < HALF_PAGES; ++i) e->pages[i] = 2;
    return closed;
}

static int check_ordinary_retention(void *user, uint64_t frame, MchCopyProof *out)
{
    EarlyFixture *e = user;
    assert(frame == 2);
    for (unsigned i = 0; i < IMAGE_PAGES; ++i)
        assert(e->pages[i] == (i < HALF_PAGES ? 2u : 1u));
    (void)out; /* Mixed generations cannot attest a retained image. */
    event(&e->finish, PROOF);
    return 0;
}

static int early_late(void *user, const LateHudFrame *frame, MchBuildMode build)
{
    EarlyFixture *e = user;
    Fixture *f = &e->finish;
    if (!e->copies) return late(user, frame, build);
    assert(f->state.handoff.phase == MCH_EMPTY && f->words[0x14c / 4] == UINT32_MAX);
    f->late_build = build;
    event(f, LATE);
    return 1;
}

static int early_outer(void *user, const LateHudFrame *frame, MchBuildMode build)
{
    EarlyFixture *e = user;
    Fixture *f = &e->finish;
    if (!e->copies) return outer(user, frame, build);
    assert(f->state.handoff.phase == MCH_EMPTY && f->events[f->used - 1] == LATE);
    assert(frame->lifecycle_published == 1 && build != MCH_BUILD_SPLIT);
    event(f, OUTER);
    return f->fault != FAILED_OUTER;
}

static MchSubmitResult early_submit(void *user, const MchSubmission *attempt,
                                     MchSubmission *actual)
{
    EarlyFixture *e = user;
    Fixture *f = &e->finish;
    if (!e->copies) return submit(user, attempt, actual);
    assert(e->copies == 1 && f->state.handoff.phase == MCH_AWAIT_SUBMIT);
    assert(f->events[f->used - 1] == (attempt->build == MCH_BUILD_SPLIT ? LATE : OUTER));
    event(f, SUBMIT);
    f->submitted = *actual = *attempt;
    return MCH_SUBMITTED;
}

static void arm_early(EarlyFixture *e)
{
    Fixture *f = &e->finish;
    e->live_lease = 700;
    e->display = (MchEarlyCopyCheck){{4, 7, 22}, 1, 1, 1};
    e->grant = (MchEarlyCopyGrant){f->submitted.frame_id + 1, f->evidence.identity_gen,
                                  f->submitted.submission_id,
                                  {f->submitted.submission_id, e->live_lease, f->submitted.copy},
                                  e->display.destination, f->evidence.lifecycle_published};
    for (unsigned i = 0; i < IMAGE_PAGES; ++i) e->pages[i] = 1;
    e->calls.copy_proof = check_ordinary_retention;
    e->calls.drain_view = reuse_upper;
    e->calls.late_packets = early_late;
    e->calls.finish_outer = early_outer;
    e->calls.submit = early_submit;
}

static void seed_early(EarlyFixture *e, MchBuildMode prior)
{
    memset(e, 0, sizeof *e);
    Fixture *f = &e->finish;
    e->calls = setup(f);
    f->evidence.pause_flags = prior == MCH_BUILD_FULLSCREEN;
    f->verified_bank_mask = 3;
    assert(run(f, &e->calls, 1, prior == MCH_BUILD_SKIPPED) == MENU_FINISH_OK);
    assert(f->submitted.build == prior);
    f->used = 0;
    f->evidence.pause_flags = 0;
    arm_early(e);
}

static MenuFinishStatus run_early(EarlyFixture *e, int grant_present, uint32_t fade)
{
    const MenuEarlyCopy early = {grant_present ? &e->grant : NULL, early_verify, early_present};
    Fixture *f = &e->finish;
    f->evidence.frame_id = 2;
    return menu_finish_frame_early_copy(&f->state, 2, fade ? 0 : camera, fade, &e->calls, &early);
}

#include "test_menu_split_bank.inc"
#include "test_fade_geometry.inc"
#include "test_full_copy.inc"

static void early_success(void)
{
    EarlyFixture e;
    Fixture *f = &e.finish;
    /* The old slot sees the new upper half and the retained lower half. */
    seed_early(&e, MCH_BUILD_SPLIT);
    assert(run(f, &e.calls, 2, 0) == MENU_FINISH_COPY_FAILED);
    TRACE(f, SPLIT_EVENTS, LATE, PROOF);
    assert(!e.copies && f->state.handoff.phase == MCH_PENDING_COPY);

    const MchBuildMode prior[] = {MCH_BUILD_SPLIT, MCH_BUILD_FULLSCREEN, MCH_BUILD_SKIPPED};
    for (size_t i = 0; i < sizeof prior / sizeof prior[0]; ++i) {
        seed_early(&e, prior[i]);
        e.grant.identity_gen = ++f->evidence.identity_gen;
        assert(run_early(&e, 1, 0) == MENU_FINISH_OK);
        TRACE(f, EARLY_VERIFY, COPY, SPLIT_EVENTS, LATE, SUBMIT);
        for (unsigned j = 0; j < IMAGE_PAGES; ++j) {
            assert(e.presented[j] == 1);
            assert(e.pages[j] == (j < HALF_PAGES ? 2u : 1u));
        }
        assert(f->submitted.build == MCH_BUILD_SPLIT && f->submitted.frame_id == 2);
        assert(run_early(&e, 1, 0) == MENU_FINISH_REFUSED);
        refused_without_read(f, &e.calls, 2); /* late ordinary attempt in the same pass */
        assert(e.copies == 1 && f->used == 0);
    }

    seed_early(&e, MCH_BUILD_SPLIT);
    f->evidence.pause_flags = 1;
    assert(run_early(&e, 1, 0) == MENU_FINISH_OK);
    TRACE(f, EARLY_VERIFY, COPY, SHADOW_DRAIN, RESTORE, DRAW_FULL, LATE, OUTER, SUBMIT);
    assert(f->submitted.build == MCH_BUILD_FULLSCREEN);

    seed_early(&e, MCH_BUILD_SPLIT);
    assert(run_early(&e, 1, 1) == MENU_FINISH_OK);
    TRACE(f, EARLY_VERIFY, COPY, LATE, OUTER, SUBMIT);
    assert(f->submitted.build == MCH_BUILD_SKIPPED);
}

static void early_bad_grants(void)
{
    enum {
        ABSENT, WRONG_PASS, STALE_IDENTITY, WRONG_PUBLICATION, WRONG_COMPLETION, WRONG_PRIOR,
        STALE_LEASE_ID, REUSED_SOURCE, WRONG_MODE, WRONG_TARGET, REPLACED_TARGET, CLOSED_WINDOW,
        NOT_EXCLUSIVE, UNSAFE_SCANOUT, DUPLICATE_NOT_SUPPRESSED, BAD_CASES
    };
    EarlyFixture e;
    Fixture *f = &e.finish;
    for (int fault = ABSENT; fault < BAD_CASES; ++fault) {
        seed_early(&e, MCH_BUILD_SPLIT);
        switch (fault) {
        case WRONG_PASS: ++e.grant.handoff_frame_id; break;
        case STALE_IDENTITY: --e.grant.identity_gen; break;
        case WRONG_PUBLICATION: e.grant.lifecycle_published = 0; break;
        case WRONG_COMPLETION: ++e.grant.completed_submission_id; break;
        case WRONG_PRIOR: ++e.grant.retained.submission_id; break;
        case STALE_LEASE_ID: ++e.live_lease; break;
        case REUSED_SOURCE: ++e.grant.retained.copy.source_generation; break;
        case WRONG_MODE: e.grant.retained.copy.mode = MCD_MODE_FULLSCREEN; break;
        case WRONG_TARGET: ++e.display.destination.binding_id; break;
        case REPLACED_TARGET: ++e.display.destination.incarnation; break;
        case CLOSED_WINDOW: ++e.display.destination.window_id; break;
        case NOT_EXCLUSIVE: e.display.exclusive = 0; break;
        case UNSAFE_SCANOUT: e.display.scanout_safe = 0; break;
        case DUPLICATE_NOT_SUPPRESSED: e.display.later_copy_suppressed = 0; break;
        }
        assert(run_early(&e, fault != ABSENT, 0) == MENU_FINISH_COPY_FAILED);
        if (fault >= WRONG_COMPLETION) TRACE(f, EARLY_VERIFY);
        assert(f->used == 0 && e.copies == 0 && f->state.handoff.phase == MCH_PENDING_COPY);
        assert(f->state.handoff.record.submission_id == 101);
        refused_without_read(f, &e.calls, 2);
        refused_without_read(f, &e.calls, 3);
    }
    seed_early(&e, MCH_BUILD_SPLIT);
    e.grant.identity_gen = --f->evidence.identity_gen;
    assert(run_early(&e, 1, 0) == MENU_FINISH_BUILD_FAILED && f->used == 0);
    assert(!e.copies && f->state.handoff.phase == MCH_PENDING_COPY);
}

static void early_failure_and_retry(void)
{
    EarlyFixture e;
    Fixture *f = &e.finish;
    seed_early(&e, MCH_BUILD_SPLIT);
    e.unknown_copy = 1;
    assert(run_early(&e, 1, 0) == MENU_FINISH_COPY_FAILED);
    TRACE(f, EARLY_VERIFY, COPY);
    assert(f->state.handoff.phase == MCH_AWAIT_COPY && e.copies == 1);
    assert(run_early(&e, 1, 0) == MENU_FINISH_REFUSED);
    expect_next_held(f, &e.calls);

    seed_early(&e, MCH_BUILD_SPLIT);
    e.replace_after_copy = 1;
    assert(run_early(&e, 1, 0) == MENU_FINISH_BUILD_FAILED);
    TRACE(f, EARLY_VERIFY, COPY);
    assert(f->state.handoff.phase == MCH_EMPTY && e.copies == 1);
    assert(run_early(&e, 1, 0) == MENU_FINISH_REFUSED);
    expect_next_held(f, &e.calls);

    seed_early(&e, MCH_BUILD_SPLIT);
    f->fault = FAILED_OUTER;
    assert(run_early(&e, 1, 1) == MENU_FINISH_BUILD_FAILED);
    TRACE(f, EARLY_VERIFY, COPY, LATE, OUTER);
    assert(f->state.handoff.phase == MCH_EMPTY && e.copies == 1 && f->submitted.frame_id == 1);
    expect_next_held(f, &e.calls);

    seed_early(&e, MCH_BUILD_SPLIT);
    e.calls.current = controlled_current;
    current_fault = (CurrentReadFault){f->current_reads + 1u, MENU_CURRENT_UNAVAILABLE, NULL, &e.calls};
    assert(run_early(&e, 1, 0) == MENU_FINISH_NOT_READY);
    assert(f->state.decision.frame_id == 1 && f->state.handoff.phase == MCH_PENDING_COPY &&
           f->used == 0 && e.copies == 0);
    assert(run_early(&e, 1, 0) == MENU_FINISH_OK);
    TRACE(f, EARLY_VERIFY, COPY, SPLIT_EVENTS, LATE, SUBMIT);

    for (unsigned read = 2; read <= 3; ++read) {
        seed_early(&e, MCH_BUILD_SPLIT);
        e.calls.current = controlled_current;
        current_fault = (CurrentReadFault){f->current_reads + read, MENU_CURRENT_UNAVAILABLE, NULL, NULL};
        if (read == 2) {
            assert(run_early(&e, 1, 0) == MENU_FINISH_COPY_FAILED);
            TRACE(f, EARLY_VERIFY);
            assert(f->state.handoff.phase == MCH_PENDING_COPY && e.copies == 0);
        } else {
            assert(run_early(&e, 1, 0) == MENU_FINISH_BUILD_FAILED);
            TRACE(f, EARLY_VERIFY, COPY);
            assert(f->state.handoff.phase == MCH_EMPTY && e.copies == 1);
        }
        assert(run_early(&e, 1, 0) == MENU_FINISH_REFUSED);
    }

    /* Syntactically valid but changed publication cannot authorize issue. */
    seed_early(&e, MCH_BUILD_SPLIT);
    const LateHudFrame withdrawn = {2, 21, 0};
    e.calls.current = controlled_current;
    current_fault = (CurrentReadFault){f->current_reads + 2u, 1, &withdrawn, NULL};
    assert(run_early(&e, 1, 0) == MENU_FINISH_COPY_FAILED);
    TRACE(f, EARLY_VERIFY);
    assert(!e.copies && f->state.handoff.phase == MCH_PENDING_COPY);
}

static void early_without_pending(void)
{
    Fixture f;
    const MenuFinishCallbacks calls = setup(&f);
    const MchEarlyCopyGrant grant = {0};
    const MenuEarlyCopy stale = {&grant, NULL, NULL};
    const MenuEarlyCopy empty = {0};
    f.evidence.frame_id = 1;
    assert(menu_finish_frame_early_copy(&f.state, 1, camera, 0, &calls, &stale) == MENU_FINISH_REFUSED);
    assert(!f.current_reads && f.state.decision.frame_id == 0);
    assert(menu_finish_frame_early_copy(&f.state, 1, camera, 0, &calls, &empty) == MENU_FINISH_OK);
    TRACE(&f, SPLIT_EVENTS, LATE, SUBMIT);
}

static void early_fade_identity_floor(void)
{
    for (uint64_t identity = 29; identity <= 31; ++identity) {
        EarlyFixture e = {0};
        Fixture *f = &e.finish;
        e.calls = setup(f);
        f->evidence.identity_gen = 21;
        assert(run(f, &e.calls, 1, 0) == MENU_FINISH_OK);
        TRACE(f, SPLIT_EVENTS, LATE, SUBMIT);
        f->evidence.identity_gen = 30;
        assert(run(f, &e.calls, 2, 1) == MENU_FINISH_OK);
        TRACE(f, LATE, OUTER, PROOF, COPY, SUBMIT);
        assert(f->state.decision.max_identity_gen == 21);
        assert(f->state.handoff.phase == MCH_PENDING_COPY &&
               f->submitted.build == MCH_BUILD_SKIPPED && f->submitted.identity_gen == 30);

        f->evidence.identity_gen = identity;
        arm_early(&e);
        const MenuEarlyCopy early = {&e.grant, early_verify, early_present};
        MchState isolated;
        memcpy(&isolated, &f->state.handoff, sizeof isolated);
        f->evidence.frame_id = 3;
        const uint64_t sequence = f->evidence.evidence_seq;
        const int stale = identity < 30;
        assert(menu_finish_frame_early_copy(&f->state, 3, camera, 0, &e.calls, &early) ==
               (stale ? MENU_FINISH_BUILD_FAILED : MENU_FINISH_OK));
        if (stale) {
            assert(f->used == 0 && e.copies == 0 && f->evidence.evidence_seq == sequence);
            assert(memcmp(&isolated, &f->state.handoff, sizeof isolated) == 0);
            assert(f->submitted.submission_id == 102 && f->submitted.identity_gen == 30);
        } else {
            TRACE(f, EARLY_VERIFY, COPY, SPLIT_EVENTS, LATE, SUBMIT);
            assert(e.copies == 1 && f->submitted.frame_id == 3 && f->submitted.identity_gen == identity);
        }

        /* Exercise the lower-level entry separately, including its output. */
        MchSubmission out;
        unsigned char untouched[sizeof out];
        memset(&out, 0xa5, sizeof out);
        memcpy(untouched, &out, sizeof out);
        assert(mch_begin_early_copy(&isolated, &e.grant, &e.display, &out) ==
               (stale ? MCH_MISMATCH : MCH_OK));
        if (stale) {
            assert(memcmp(untouched, &out, sizeof out) == 0);
            assert(memcmp(&isolated, &f->state.handoff, sizeof isolated) == 0);
        } else {
            assert(isolated.phase == MCH_AWAIT_COPY && out.frame_id == 2 &&
                   out.identity_gen == 30 && out.build == MCH_BUILD_SKIPPED);
        }
    }
}

#include "test_finish_intervals.inc"

static void oracle_cases(void)
{
    uint32_t width, height, p1, p2, dst;
    int fields;
    while ((fields = scanf("%" SCNu32 " %" SCNu32 " %" SCNu32 " %" SCNu32 " %" SCNu32,
                           &width, &height, &p1, &p2, &dst)) == 5) {
        Fixture f;
        const MenuFinishCallbacks calls = setup_copy(&f);
        next_surface = geometry(width, height, p1, p2, dst);
        assert(run(&f, &calls, 1, 0) == MENU_FINISH_OK);
        TRACE(&f, SPLIT_EVENTS, LATE, SUBMIT);
        const MenuFinishStatus status = run(&f, &calls, 2, 1);
        if (route == COPY_ROUTE_REJECTED) {
            assert(status == MENU_FINISH_COPY_FAILED);
            TRACE(&f, LATE, OUTER, PROOF);
            puts("reject");
        } else {
            assert(status == MENU_FINISH_OK && route == COPY_ROUTE_SPLIT);
            TRACE(&f, LATE, OUTER, PROOF, COPY, SUBMIT);
            for (unsigned index = 0; index < COPY_PACKET_BYTES; ++index)
                printf("%02x", (unsigned)observed_packet.bytes[index]);
            putchar('\n');
        }
    }
    assert(fields == EOF && feof(stdin));
}

#include "test_scheduler_slots.inc"
#include "test_view_history.inc"
#include "test_pause_history.inc"
#include "test_fixed_shot.inc"
#include "test_copied_split.inc"

#ifdef MENU_FINISH_HAS_CHECKED_HUD_SLOTS
static void checked_history_cases(void);
#endif

#include "test_staged_intervals.inc"
#include "test_hud_packet.inc"
#include "test_hud_accuracy.inc"
#include "test_split_color.inc"
#include "test_split_depth.inc"
#include "test_display_reuse.inc"

int main(int argc, char **argv)
{
    assert(argc == 1 || (argc == 2 && strcmp(argv[1], "--oracle") == 0));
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
    if (argc == 2) {
        oracle_cases();
    } else {
        scheduler_slots_cases();
        view_history_cases();
        pause_history_cases();
        fixed_shot_cases();
        copied_split_cases();
#ifdef MENU_FINISH_HAS_CHECKED_HUD_SLOTS
        checked_history_cases();
#endif
        pending_copy_read_retry();
        pending_copy_read_failures();
        empty_copy_read_failures();
        later_unavailable_reads();
        mst_test_cases();
        hud_packet_cases();
        hud_accuracy_cases();
        split_color_cases();
        split_depth_cases();
        display_reuse_cases();
        ordinary();
        restoration();
        missing_bank_proof_after_restore();
        refused_finishes();
        view_closure();
        refused_handoffs();
        full_copy_cases();
        transitions();
        fade_geometry_cases();
        split_bank_cases();
        early_success();
        early_bad_grants();
        early_failure_and_retry();
        early_without_pending();
        early_fade_identity_floor();
        finish_intervals();
    }
    if (munmap(storage, bytes) != 0) return 1;
    return 0;
#else
    /* Keep the test translation unit buildable when there is no low mapping. */
    (void)scheduler_slots_cases;
    (void)view_history_cases;
    (void)pause_history_cases;
    (void)fixed_shot_cases;
    (void)copied_split_cases;
#ifdef MENU_FINISH_HAS_CHECKED_HUD_SLOTS
    (void)checked_history_cases;
#endif
    (void)pending_copy_read_retry;
    (void)pending_copy_read_failures;
    (void)empty_copy_read_failures;
    (void)later_unavailable_reads;
    (void)mst_test_cases;
    (void)hud_packet_cases;
    (void)hud_accuracy_cases;
    (void)split_color_cases;
    (void)split_depth_cases;
    (void)display_reuse_cases;
    (void)ordinary;
    (void)restoration;
    (void)missing_bank_proof_after_restore;
    (void)refused_finishes;
    (void)view_closure;
    (void)refused_handoffs;
    (void)full_copy_cases;
    (void)transitions;
    (void)fade_geometry_cases;
    (void)split_bank_cases;
    (void)early_success;
    (void)early_bad_grants;
    (void)early_failure_and_retry;
    (void)early_without_pending;
    (void)early_fade_identity_floor;
    (void)finish_intervals;
    (void)oracle_cases;
    fputs("unsupported test host: requires 32-bit Linux or Linux with MAP_32BIT\n", stderr);
    return 77;
#endif
}

#ifdef MENU_FINISH_HAS_CHECKED_HUD_SLOTS
#include "test_checked_history.inc"
#endif
