#include "frame_handoff.h"

#include <assert.h>
#include <string.h>

static const uint32_t camera = 0x2000;

typedef struct {
    McdState decision;
    McdEvidence evidence;
    uint64_t reads;
    unsigned drains;
    unsigned restores;
    unsigned verified_bank_mask;
} Build;

static int read_evidence(void *user, uint32_t incoming, McdEvidence *out)
{
    Build *build = user;
    assert(incoming == camera);
    *out = build->evidence;
    out->attested_camera = incoming;
    out->evidence_seq = ++build->reads;
    for (unsigned bank = 0; bank < 2; ++bank) {
        if (build->verified_bank_mask & (1u << bank))
            out->fullscreen_bank_seq[bank] = out->evidence_seq;
    }
    return 1;
}

static int drain(void *user)
{
    Build *build = user;
    ++build->drains;
    return 0;
}

static int restore(void *user, uint32_t fence_completed)
{
    Build *build = user;
    assert(fence_completed == 1u);
    ++build->restores;
    build->evidence.shadow_local_dirty = 0u;
    return 0;
}

static void init_build(Build *build)
{
    const McdBounds bounds = {0x1000, 0x9000, 16, 0x80, 16, 0x100, 4};
    const McdPolicy policy = {17, 0, 77, 0, 0, 1, 6, 7, 1, 1};
    *build = (Build){0};
    assert(mcd_init(&build->decision, &bounds, &policy) == MCD_OK);
    build->evidence = (McdEvidence){
        .identity_gen = 20,
        .flags = MCD_EV_ALL_KNOWN_FLAGS & ~MCD_EV_FADE_SKIPPED,
        .lifecycle_published = 1, .active_view_outside = 1,
        .camera_alive = 1, .camera_type = 17, .camera_raw = 0x3000,
        .owner_ptr = 0x5000, .authoritative_camera = camera,
        .owner_target_group = 77, .camera_mode = 2, .initial_main_camera = camera
    };
}

static MchBuildMode build_mode(const Build *build)
{
    const McdEvidence *ev = &build->evidence;
    return mch_build_mode(&build->decision, ev->frame_id, ev->lifecycle_published,
                          ev->identity_gen);
}

static MchStatus reserve(MchState *state, const Build *build, const MchSubmission *frame)
{
    return mch_reserve_submission(state, &build->decision,
                                  build->evidence.lifecycle_published, frame);
}

static void start_frame(Build *build, uint64_t id)
{
    build->evidence.frame_id = id;
    build->evidence.flags &= ~MCD_EV_FADE_SKIPPED;
    assert(mcd_begin_frame(&build->decision, id) == MCD_OK);
    assert(build_mode(build) == MCH_BUILD_UNKNOWN);
}

static void consume_frame(Build *build, MchBuildMode expected)
{
    const McdCallbacks callbacks = {build, read_evidence, drain, restore};
    const McdEvidence *ev = &build->evidence;
    McdRenderAction action;
    assert(mcd_prepare_render(&build->decision, ev->frame_id, camera, &callbacks) == MCD_OK);
    assert(build_mode(build) == MCH_BUILD_UNKNOWN);
    assert(mcd_consume_render(&build->decision, ev->frame_id, camera,
                              ev->lifecycle_published, ev->identity_gen, &action) == MCD_OK);
    assert(action == (expected == MCH_BUILD_SPLIT ? MCD_RENDER_SPLIT
                                                 : MCD_RENDER_FULLSCREEN_ORIGINAL));
    assert(build_mode(build) == expected);
}

static void draw_frame(Build *build, MchBuildMode expected)
{
    const McdEvidence *ev = &build->evidence;
    consume_frame(build, expected);
    assert(mcd_finish_render(&build->decision, ev->frame_id, ev->identity_gen, 1) == MCD_OK);
    assert(build_mode(build) == expected);
}

static MchSubmission frame_for(const Build *build, uint64_t id, uint64_t source_gen)
{
    MchBuildMode mode = build_mode(build);
    return (MchSubmission){
        .frame_id = build->evidence.frame_id, .identity_gen = build->evidence.identity_gen,
        .submission_id = id, .build = mode,
        .copy = {mode == MCH_BUILD_SPLIT ? 201u : 202u, 301u, source_gen,
                 mode == MCH_BUILD_SPLIT ? MCD_MODE_SPLIT : MCD_MODE_FULLSCREEN},
    };
}

static MchCopyProof proof_for(const MchSubmission *frame, uint64_t lease)
{
    return (MchCopyProof){
        .handoff_frame_id = frame->frame_id + 1,
        .completed_submission_id = frame->submission_id,
        .retained = {frame->submission_id, lease, frame->copy},
        .ordinary_copy = 1
    };
}

static void submit(MchState *state, const Build *build, const MchSubmission *frame)
{
    assert(reserve(state, build, frame) == MCH_OK);
    assert(mch_ack_submission(state, frame, MCH_SUBMITTED) == MCH_OK);
}

static void expect_copy(MchState *state, const MchSubmission *expected)
{
    const MchCopyProof proof = proof_for(expected, 400 + expected->submission_id);
    MchSubmission copy = {0};
    assert(mch_begin_copy(state, &proof, &copy) == MCH_OK);
    assert(copy.frame_id == expected->frame_id && copy.identity_gen == expected->identity_gen);
    assert(copy.submission_id == expected->submission_id && copy.build == expected->build);
    assert(copy.copy.mode == expected->copy.mode && copy.copy.layout_id == expected->copy.layout_id);
    assert(copy.copy.source_id == expected->copy.source_id &&
           copy.copy.source_generation == expected->copy.source_generation);
    assert(mch_ack_copy(state, proof.handoff_frame_id, &proof.retained, 1) == MCH_OK);
}

static void pause_and_resume(void)
{
    Build build;
    MchState state = {0};
    init_build(&build);
    start_frame(&build, 1);
    draw_frame(&build, MCH_BUILD_SPLIT);
    MchSubmission split = frame_for(&build, 100, 41);
    submit(&state, &build, &split);

    start_frame(&build, 2);
    build.evidence.pause_flags = 1;
    build.evidence.camera_state = 2;
    build.evidence.shadow_local_dirty = 1;
    build.verified_bank_mask = 3;
    draw_frame(&build, MCH_BUILD_FULLSCREEN);
    assert(build.drains == 1 && build.restores == 1);
    MchSubmission paused = frame_for(&build, 101, 41);
    assert(reserve(&state, &build, &paused) == MCH_BLOCKED);
    expect_copy(&state, &split);
    submit(&state, &build, &paused);

    start_frame(&build, 3);
    build.evidence.pause_flags = 0;
    draw_frame(&build, MCH_BUILD_FULLSCREEN); /* Camera transition still active. */
    MchSubmission transitioning = frame_for(&build, 102, 41);
    expect_copy(&state, &paused);
    submit(&state, &build, &transitioning);

    start_frame(&build, 4);
    build.evidence.camera_state = 0;
    build.verified_bank_mask = 0;
    draw_frame(&build, MCH_BUILD_SPLIT);
    expect_copy(&state, &transitioning); /* Current split cannot re-label prior fullscreen. */
    MchSubmission resumed = frame_for(&build, 103, 41);
    submit(&state, &build, &resumed);

    start_frame(&build, 5);
    expect_copy(&state, &resumed);
}

static void fade_skip(void)
{
    Build build;
    MchState state = {0};
    init_build(&build);
    start_frame(&build, 1);
    draw_frame(&build, MCH_BUILD_SPLIT);
    MchSubmission prior = frame_for(&build, 100, 41);
    submit(&state, &build, &prior);

    start_frame(&build, 2);
    build.evidence.flags |= MCD_EV_FADE_SKIPPED;
    const McdCallbacks callbacks = {&build, read_evidence, drain, restore};
    assert(mcd_prepare_render(&build.decision, 2, camera, &callbacks) == MCD_ERR_RENDER_SKIPPED);
    assert(build_mode(&build) == MCH_BUILD_SKIPPED);
    MchSubmission fade = frame_for(&build, 101, 41);
    assert(fade.build == MCH_BUILD_SKIPPED);
    assert(reserve(&state, &build, &fade) == MCH_BLOCKED);
    expect_copy(&state, &prior);

    MchSubmission wrong = fade;
    wrong.build = MCH_BUILD_FULLSCREEN;
    assert(reserve(&state, &build, &wrong) == MCH_MISMATCH);
    wrong = fade;
    wrong.copy.source_id = 0;
    assert(reserve(&state, &build, &wrong) == MCH_BAD_ARGUMENT);
    MchCopyProof proof = proof_for(&fade, 501);
    MchSubmission out = {0};
    assert(mch_begin_copy(&state, &proof, &out) == MCH_BLOCKED);
    submit(&state, &build, &fade); /* Separate attestation of a real fade-only submission. */
    start_frame(&build, 3);
    draw_frame(&build, MCH_BUILD_SPLIT);
    expect_copy(&state, &fade);
}

static void withdrawal_and_reuse(void)
{
    Build build;
    MchState state = {0};
    init_build(&build);
    start_frame(&build, 1);
    draw_frame(&build, MCH_BUILD_SPLIT);
    MchSubmission old = frame_for(&build, 100, 41);
    submit(&state, &build, &old);

    start_frame(&build, 2);
    ++build.evidence.identity_gen;
    build.evidence.lifecycle_published = 0;
    build.evidence.flags &= ~MCD_EV_OWNER_VALID;
    build.evidence.owner_retired = 1;
    build.verified_bank_mask = 3;
    draw_frame(&build, MCH_BUILD_FULLSCREEN);
    MchSubmission withdrawn = frame_for(&build, 101, 71);
    withdrawn.copy.source_id = 302; /* Preserve the prior binding independently. */
    MchCopyProof proof = proof_for(&old, 501);
    MchSubmission out = {0};

    proof.retained.lease_id = 0;
    assert(mch_begin_copy(&state, &proof, &out) == MCH_UNPROVEN);
    assert(out.frame_id == 0 && reserve(&state, &build, &withdrawn) == MCH_BLOCKED);
    /* The exact old lease allows the historical split copy under a new live incarnation. */
    expect_copy(&state, &old);
    submit(&state, &build, &withdrawn);

    start_frame(&build, 3);
    ++build.evidence.identity_gen;
    build.evidence.lifecycle_published = 1;
    build.evidence.flags |= MCD_EV_OWNER_VALID;
    build.evidence.owner_retired = 0;
    build.verified_bank_mask = 0;
    draw_frame(&build, MCH_BUILD_SPLIT);
    expect_copy(&state, &withdrawn);
}

static void same_address_reuse(void)
{
    Build build;
    MchState state = {0};
    init_build(&build);
    start_frame(&build, 1);
    draw_frame(&build, MCH_BUILD_SPLIT);
    MchSubmission old = frame_for(&build, 100, 41);
    submit(&state, &build, &old);
    start_frame(&build, 2);
    draw_frame(&build, MCH_BUILD_SPLIT);
    MchSubmission recycled = frame_for(&build, 101, 42);
    MchCopyProof proof = proof_for(&old, 501);
    MchSubmission out = {0};
    /* Even unchanged live identity and address do not prove old retention. */
    proof.retained.copy = recycled.copy;
    assert(mch_begin_copy(&state, &proof, &out) == MCH_MISMATCH && out.frame_id == 0);
    assert(reserve(&state, &build, &recycled) == MCH_BLOCKED);
}

static void republish_before_reserve(void)
{
    Build build;
    MchState state = {0};
    unsigned char uncommitted[sizeof(state)];
    init_build(&build);
    start_frame(&build, 1);
    draw_frame(&build, MCH_BUILD_SPLIT);
    MchSubmission candidate = frame_for(&build, 100, 41);
    memcpy(uncommitted, &state, sizeof(state));

    /* Withdraw and republish P2 without changing the camera or owner address. */
    build.evidence.lifecycle_published = 0;
    ++build.evidence.identity_gen;
    build.evidence.lifecycle_published = 1;
    ++build.evidence.identity_gen;
    candidate.identity_gen = build.evidence.identity_gen;

    assert(build.decision.phase == MCD_PHASE_PRESENTABLE);
    assert(reserve(&state, &build, &candidate) == MCH_UNPROVEN);
    assert(memcmp(&state, uncommitted, sizeof(state)) == 0);
}

static void acknowledgments_and_bypass(void)
{
    Build build;
    MchState state = {0};
    init_build(&build);
    start_frame(&build, 1);
    draw_frame(&build, MCH_BUILD_SPLIT);
    MchSubmission frame = frame_for(&build, 100, 41);
    MchSubmission proof_frame = frame;
    MchSubmission out = {0};
    MchCopyProof proof = proof_for(&frame, 501);

    assert(reserve(&state, &build, &frame) == MCH_OK);
    assert(mch_begin_copy(&state, &proof, &out) == MCH_BLOCKED);
    assert(mch_ack_submission(&state, NULL, MCH_SUBMITTED) == MCH_BAD_ARGUMENT);
    assert(mch_ack_submission(&state, &frame, MCH_SUBMIT_UNKNOWN) == MCH_UNPROVEN);
    ++proof_frame.identity_gen;
    assert(mch_ack_submission(&state, &proof_frame, MCH_SUBMITTED) == MCH_MISMATCH);
    assert(reserve(&state, &build, &frame) == MCH_BLOCKED);
    assert(mch_ack_submission(&state, &frame, MCH_PROVED_NOT_SUBMITTED) == MCH_OK);
    assert(reserve(&state, &build, &frame) == MCH_BAD_ARGUMENT); /* Never reuse an attempt ID. */

    ++frame.submission_id;
    submit(&state, &build, &frame);
    assert(mch_ack_submission(&state, &frame, MCH_PROVED_NOT_SUBMITTED) == MCH_BLOCKED);
    assert(mch_ack_submission(&state, &frame, MCH_SUBMITTED) == MCH_BLOCKED);
    start_frame(&build, 2);
    draw_frame(&build, MCH_BUILD_SPLIT);
    MchSubmission next = frame_for(&build, 102, 41);
    assert(reserve(&state, &build, &next) == MCH_BLOCKED);

    proof = proof_for(&frame, 501);
    assert(mch_begin_copy(&state, NULL, &out) == MCH_BAD_ARGUMENT);
    proof.ordinary_copy = 0;
    assert(mch_begin_copy(&state, &proof, &out) == MCH_UNPROVEN);
    proof.ordinary_copy = 1;
    proof.handoff_frame_id = 3;
    assert(mch_begin_copy(&state, &proof, &out) == MCH_WRONG_FRAME);
    proof.handoff_frame_id = 2;
    proof.completed_submission_id = 0;
    assert(mch_begin_copy(&state, &proof, &out) == MCH_UNPROVEN);
    proof.completed_submission_id = 100;
    assert(mch_begin_copy(&state, &proof, &out) == MCH_MISMATCH);
    proof.completed_submission_id = 101;
    proof.retained.submission_id = 100;
    assert(mch_begin_copy(&state, &proof, &out) == MCH_MISMATCH);
    proof.retained.submission_id = 101;
    ++proof.retained.copy.layout_id;
    assert(mch_begin_copy(&state, &proof, &out) == MCH_MISMATCH && out.frame_id == 0);
    --proof.retained.copy.layout_id;

    assert(mch_ack_copy(&state, 2, &proof.retained, 1) == MCH_BLOCKED);
    assert(mch_begin_copy(&state, &proof, &out) == MCH_OK && out.submission_id == 101);
    assert(mch_begin_copy(&state, &proof, &out) == MCH_BLOCKED);
    assert(mch_ack_copy(&state, 2, NULL, 1) == MCH_BAD_ARGUMENT);
    assert(mch_ack_copy(&state, 2, &proof.retained, 0) == MCH_UNPROVEN);
    assert(mch_ack_copy(&state, 3, &proof.retained, 1) == MCH_WRONG_FRAME);
    ++proof.retained.lease_id;
    assert(mch_ack_copy(&state, 2, &proof.retained, 1) == MCH_MISMATCH);
    --proof.retained.lease_id;
    assert(reserve(&state, &build, &next) == MCH_BLOCKED);
    assert(mch_ack_copy(&state, 2, &proof.retained, 1) == MCH_OK);
    assert(mch_ack_copy(&state, 2, &proof.retained, 1) == MCH_BLOCKED);
    submit(&state, &build, &next);
    assert(mch_ack_copy(&state, 2, &proof.retained, 1) == MCH_BLOCKED);
    start_frame(&build, 3);
    expect_copy(&state, &next);
}

static int copy_clear(const MchState *state, const Build *build, const MchSubmission *prior)
{
    const McdEvidence *ev = &build->evidence;
    return mch_split_draw_copy_clear(state, &build->decision, ev->frame_id,
                                     ev->lifecycle_published, ev->identity_gen, prior);
}

static void copy_clear_initial_and_unsubmitted(void)
{
    Build build;
    MchState state = {0};
    const MchSubmission absent = {0};
    init_build(&build);
    start_frame(&build, 1);
    assert(!copy_clear(&state, &build, NULL)); /* No consumed decision. */
    consume_frame(&build, MCH_BUILD_SPLIT);
    assert(!copy_clear(&state, &build, &absent));
    assert(mcd_finish_render(&build.decision, 1, build.evidence.identity_gen, 1) == MCD_OK);
    init_build(&build);
    start_frame(&build, 5); /* Initial quiescence does not require frame 1. */
    consume_frame(&build, MCH_BUILD_SPLIT);
    assert(copy_clear(&state, &build, NULL));
    assert(mcd_finish_render(&build.decision, 5, build.evidence.identity_gen, 1) == MCD_OK);
    assert(!copy_clear(&state, &build, NULL));

    MchSubmission attempt = frame_for(&build, 100, 41);
    assert(reserve(&state, &build, &attempt) == MCH_OK);
    assert(mch_ack_submission(&state, &attempt, MCH_PROVED_NOT_SUBMITTED) == MCH_OK);
    start_frame(&build, 6);
    consume_frame(&build, MCH_BUILD_SPLIT);
    assert(state.phase == MCH_EMPTY && state.last_attempt_id == attempt.submission_id);
    assert(!copy_clear(&state, &build, NULL) && !copy_clear(&state, &build, &attempt));

    init_build(&build);
    start_frame(&build, UINT64_MAX);
    consume_frame(&build, MCH_BUILD_SPLIT);
    assert(!copy_clear(&(MchState){0}, &build, NULL));
}

static void copy_clear_after_ack(MchBuildMode previous)
{
    Build build;
    MchState state = {0};
    init_build(&build);
    start_frame(&build, 1);
    if (previous == MCH_BUILD_SKIPPED) {
        const McdCallbacks callbacks = {&build, read_evidence, drain, restore};
        build.evidence.flags |= MCD_EV_FADE_SKIPPED;
        assert(mcd_prepare_render(&build.decision, 1, camera, &callbacks) == MCD_ERR_RENDER_SKIPPED);
    } else {
        build.evidence.pause_flags = previous == MCH_BUILD_FULLSCREEN;
        build.verified_bank_mask = 3;
        draw_frame(&build, previous);
    }
    const MchSubmission prior = frame_for(&build, 100, 41);
    assert(prior.build == previous);
    submit(&state, &build, &prior);

    start_frame(&build, 2);
    build.evidence.pause_flags = 0;
    ++build.evidence.identity_gen; /* Genuine current identity turnover. */
    consume_frame(&build, MCH_BUILD_SPLIT);
    assert(!copy_clear(&state, &build, &prior));
    MchSubmission issued;
    const MchCopyProof proof = proof_for(&prior, 501);
    assert(mch_begin_copy(&state, &proof, &issued) == MCH_OK);
    assert(!copy_clear(&state, &build, &prior));
    assert(mch_ack_copy(&state, 2, &proof.retained, 0) == MCH_UNPROVEN);
    assert(!copy_clear(&state, &build, &prior));
    assert(mch_ack_copy(&state, 2, &proof.retained, 1) == MCH_OK);

    assert(copy_clear(&state, &build, &prior));
    assert(!copy_clear(&state, &build, NULL) && !copy_clear(&state, &build, &state.record));
    MchSubmission wrong[] = {prior, prior, prior, prior, prior, prior, prior, prior};
    ++wrong[0].frame_id;
    ++wrong[1].identity_gen;
    ++wrong[2].submission_id;
    wrong[3].build = MCH_BUILD_UNKNOWN;
    ++wrong[4].copy.layout_id;
    ++wrong[5].copy.source_id;
    ++wrong[6].copy.source_generation;
    wrong[7].copy.mode = wrong[7].copy.mode == MCD_MODE_SPLIT ? MCD_MODE_FULLSCREEN : MCD_MODE_SPLIT;
    for (unsigned i = 0; i < sizeof wrong / sizeof *wrong; ++i)
        assert(!copy_clear(&state, &build, &wrong[i]));

    const uint64_t identity = build.evidence.identity_gen;
    assert(!mch_split_draw_copy_clear(&state, &build.decision, 0, 1, identity, &prior));
    assert(!mch_split_draw_copy_clear(&state, &build.decision, 3, 1, identity, &prior));
    assert(!mch_split_draw_copy_clear(&state, &build.decision, 2, 1, identity - 1, &prior));
    assert(!mch_split_draw_copy_clear(&state, &build.decision, 2, 0, identity, &prior));
    Build regressed;
    init_build(&regressed);
    regressed.evidence.identity_gen = prior.identity_gen - 1;
    start_frame(&regressed, 2);
    consume_frame(&regressed, MCH_BUILD_SPLIT);
    assert(!copy_clear(&state, &regressed, &prior));
    assert(copy_clear(&state, &build, &prior)); /* Reads and failed queries did not consume it. */
    assert(mcd_finish_render(&build.decision, 2, identity, 1) == MCD_OK);
    assert(!copy_clear(&state, &build, &prior));
    start_frame(&build, 3);
    consume_frame(&build, MCH_BUILD_SPLIT);
    assert(!copy_clear(&state, &build, &prior)); /* A cleared record is not a rolling grant. */
    assert(mcd_finish_render(&build.decision, 3, identity, 1) == MCD_OK);
    const MchSubmission denied = frame_for(&build, 101, 41);
    assert(reserve(&state, &build, &denied) == MCH_OK);
    assert(mch_ack_submission(&state, &denied, MCH_PROVED_NOT_SUBMITTED) == MCH_OK);
    start_frame(&build, 4);
    consume_frame(&build, MCH_BUILD_SPLIT);
    assert(!copy_clear(&state, &build, &denied));
}

int main(void)
{
    pause_and_resume();
    fade_skip();
    withdrawal_and_reuse();
    same_address_reuse();
    republish_before_reserve();
    acknowledgments_and_bypass();
    copy_clear_initial_and_unsubmitted();
    copy_clear_after_ack(MCH_BUILD_SPLIT);
    copy_clear_after_ack(MCH_BUILD_FULLSCREEN);
    copy_clear_after_ack(MCH_BUILD_SKIPPED);
    return 0;
}
