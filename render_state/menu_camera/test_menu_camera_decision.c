#include "menu_camera_decision.h"

#include <assert.h>

/* The evidence refers to an imaginary address space, never host memory. */
enum {
    ARENA_START = 24576, ARENA_END = 28672, ALIGNMENT = 32,
    CAMERA_SPAN = 64, OWNER_SPAN = 96,
    MAIN_VIEW = ARENA_START + 2 * ALIGNMENT,
    OTHER_VIEW = MAIN_VIEW + 4 * ALIGNMENT,
    BACKING = MAIN_VIEW + 8 * ALIGNMENT,
    AUX_LEFT = MAIN_VIEW + 10 * ALIGNMENT,
    AUX_RIGHT = MAIN_VIEW + 11 * ALIGNMENT,
    VIEW_OWNER = MAIN_VIEW + 16 * ALIGNMENT,
    RESERVED = MAIN_VIEW + 24 * ALIGNMENT,
    CAMERA_TAG = 41, LIVE_GROUP = 73, PLAYER_CONTROL = 29, FOLLOW_STATE = 37,
    FOLLOW_MODE = 51, FIXED_MODE = 54, CUTOUT_MODE = 57, CUTOUT_ACTIVE = 83
};

static const McdBounds bounds = {
    .ram_lo = ARENA_START, .ram_hi = ARENA_END,
    .camera_align = ALIGNMENT, .camera_size = CAMERA_SPAN,
    .owner_align = ALIGNMENT, .owner_size = OWNER_SPAN, .max_owner_slots = 3,
};

static const McdPolicy policy = {
    .expected_camera_type = CAMERA_TAG, .require_camera_aux_ptrs = 1,
    .expected_target_group = LIVE_GROUP, .gameplay_owner_mode = PLAYER_CONTROL,
    .gameplay_camera_state = FOLLOW_STATE, .min_gameplay_cam_mode = FOLLOW_MODE,
    .max_gameplay_cam_mode = CUTOUT_MODE, .fixed_point_cam_mode = FIXED_MODE,
    .cutout_cam_mode = CUTOUT_MODE, .cutout_active_value = CUTOUT_ACTIVE,
};

typedef struct Fixture Fixture;
typedef void (*DuringWait)(Fixture *);

struct Fixture {
    McdState state;
    McdEvidence live;
    uint64_t sequence;
    unsigned reads, drains, restores;
    unsigned stale_read, failed_read;
    unsigned verified_bank_mask, proof_read;
    int drain_error, restore_error, leave_dirty;
    DuringWait during_read, during_drain, during_restore;
};

static int read_evidence(void *user, uint32_t incoming, McdEvidence *out)
{
    Fixture *f = user;
    assert(incoming == MAIN_VIEW || incoming == OTHER_VIEW);
    assert(out->evidence_seq == 0 && out->fullscreen_bank_seq[0] == 0 &&
           out->fullscreen_bank_seq[1] == 0);
    ++f->reads;
    if (f->during_read) f->during_read(f);
    if (f->reads == f->failed_read) return 0;
    if (f->reads != f->stale_read) ++f->sequence;
    *out = f->live;
    out->evidence_seq = f->sequence;
    if (!f->proof_read || f->proof_read == f->reads) {
        for (unsigned bank = 0; bank < 2; ++bank) {
            if (f->verified_bank_mask & (1u << bank))
                out->fullscreen_bank_seq[bank] = f->sequence;
        }
    }
    return 1;
}

static int drain(void *user)
{
    Fixture *f = user;
    ++f->drains;
    if (f->during_drain) f->during_drain(f);
    return f->drain_error;
}

static int restore(void *user, uint32_t fence_completed)
{
    Fixture *f = user;
    ++f->restores;
    assert(fence_completed == 1 && f->drains == f->restores);
    if (f->during_restore) f->during_restore(f);
    if (!f->leave_dirty && !f->restore_error) f->live.shadow_local_dirty = 0;
    return f->restore_error;
}

static void start(Fixture *f)
{
    *f = (Fixture){0};
    assert(mcd_init(&f->state, &bounds, &policy) == MCD_OK);
    f->live = (McdEvidence){
        .frame_id = 1, .identity_gen = 1,
        .flags = MCD_EV_ALL_KNOWN_FLAGS & ~MCD_EV_FADE_SKIPPED,
        .lifecycle_published = 1, .active_view_outside = 1,
        .attested_camera = MAIN_VIEW, .camera_alive = 1, .camera_type = CAMERA_TAG,
        .camera_raw = BACKING, .camera_aux0 = AUX_LEFT, .camera_aux1 = AUX_RIGHT,
        .owner_ptr = VIEW_OWNER, .authoritative_camera = MAIN_VIEW,
        .owner_mode = PLAYER_CONTROL, .owner_target_group = LIVE_GROUP,
        .camera_state = FOLLOW_STATE, .camera_mode = FOLLOW_MODE,
        .initial_main_camera = MAIN_VIEW,
        .excluded_count = 1, .excluded = {{RESERVED, ALIGNMENT}},
    };
}

static McdStatus prepare(Fixture *f, uint32_t incoming)
{
    const McdCallbacks callbacks = {f, read_evidence, drain, restore};
    return mcd_prepare_render(&f->state, f->live.frame_id, incoming, &callbacks);
}

static McdStatus consume(Fixture *f, uint32_t incoming, McdRenderAction *action)
{
    return mcd_consume_render(&f->state, f->live.frame_id, incoming,
                              f->live.lifecycle_published, f->live.identity_gen, action);
}

static McdStatus finish(Fixture *f, int ok)
{
    return mcd_finish_render(&f->state, f->live.frame_id, f->live.identity_gen, ok);
}

static McdEffectiveMode mode(const Fixture *f)
{
    return mcd_query_effective_mode(&f->state, f->live.frame_id,
                                    f->live.lifecycle_published, f->live.identity_gen);
}

static void complete(Fixture *f, McdRenderAction expected, McdEffectiveMode effective)
{
    McdRenderAction action = MCD_RENDER_REJECT;
    assert(mode(f) == MCD_MODE_FULLSCREEN);
    assert(consume(f, MAIN_VIEW, &action) == MCD_OK && action == expected);
    assert(mode(f) == effective);
    assert(finish(f, 1) == MCD_OK);
    assert(mode(f) == effective);
}

static void next_gameplay_frame(Fixture *f)
{
    ++f->live.frame_id;
    f->live.pause_flags = 0;
    f->live.camera_mode = FOLLOW_MODE;
    f->live.lifecycle_published = 1;
    f->live.flags &= ~MCD_EV_FADE_SKIPPED;
    assert(prepare(f, MAIN_VIEW) == MCD_OK);
    complete(f, MCD_RENDER_SPLIT, MCD_MODE_SPLIT);
}

static void test_camera_selection(void)
{
    Fixture f;
    McdRenderAction action;
    start(&f);
    f.live.pause_flags = 1;
    assert(prepare(&f, OTHER_VIEW) == MCD_ERR_CAMERA_MISMATCH);
    ++f.live.frame_id;
    f.live.attested_camera = OTHER_VIEW;
    assert(prepare(&f, OTHER_VIEW) == MCD_ERR_CAMERA_MISMATCH);
    assert(consume(&f, OTHER_VIEW, &action) == MCD_ERR_NOT_APPROVED);
    assert(action == MCD_RENDER_REJECT && mode(&f) == MCD_MODE_FULLSCREEN);
    assert(!f.drains && !f.restores && f.live.lifecycle_published == 1);

    ++f.live.frame_id;
    f.live.attested_camera = MAIN_VIEW;
    f.verified_bank_mask = 3; /* Both synthetic banks separately verified. */
    assert(prepare(&f, MAIN_VIEW) == MCD_OK);
    assert(consume(&f, OTHER_VIEW, &action) == MCD_ERR_CAMERA_MISMATCH);
    assert(action == MCD_RENDER_REJECT);

    ++f.live.frame_id;
    f.live.pause_flags = 0;
    f.live.camera_mode = FIXED_MODE;
    assert(prepare(&f, MAIN_VIEW) == MCD_OK);
    assert(f.state.last_reason == MCD_REASON_FIXED_POINT_MODE);
    complete(&f, MCD_RENDER_FULLSCREEN_ORIGINAL, MCD_MODE_FULLSCREEN);
    next_gameplay_frame(&f);
}

static void test_bounded_evidence(void)
{
    Fixture f;
    McdClassification decision;
    McdBounds invalid = bounds;
    invalid.camera_align = ALIGNMENT - 1;
    start(&f);
    McdState state;
    assert(mcd_init(&state, &invalid, &policy) == MCD_ERR_BAD_CONFIG);
    f.live.evidence_seq = 1;
    assert(mcd_classify_evidence(&bounds, &policy, &f.live, RESERVED, &decision)
           == MCD_ERR_CAMERA_ALIAS);
    assert(mcd_classify_evidence(&bounds, &policy, &f.live, ARENA_END - ALIGNMENT, &decision)
           == MCD_ERR_CAMERA_EXTENT);
    f.live.owner_ptr = MAIN_VIEW + ALIGNMENT;
    assert(mcd_classify_evidence(&bounds, &policy, &f.live, MAIN_VIEW, &decision)
           == MCD_ERR_OWNER_ALIAS);
    f.live.owner_ptr = ARENA_END - ALIGNMENT;
    assert(mcd_classify_evidence(&bounds, &policy, &f.live, MAIN_VIEW, &decision)
           == MCD_ERR_OWNER_EXTENT);
    f.live.owner_retired = 1;
    assert(mcd_classify_evidence(&bounds, &policy, &f.live, MAIN_VIEW, &decision)
           == MCD_ERR_BAD_EVIDENCE);
    f.live.flags &= ~MCD_EV_OWNER_VALID;
    assert(mcd_classify_evidence(&bounds, &policy, &f.live, MAIN_VIEW, &decision) == MCD_OK);
    assert(decision.reason == MCD_REASON_OWNER_RETIRED);
    f.live.flags &= ~MCD_EV_IDENTITY_VALID;
    assert(mcd_classify_evidence(&bounds, &policy, &f.live, MAIN_VIEW, &decision)
           == MCD_ERR_MISSING_EVIDENCE);
}

static void test_fullscreen_vetoes(void)
{
    Fixture f;
    start(&f);
    for (unsigned condition = 0; condition < 7; ++condition) {
        McdEvidence ev = f.live;
        McdClassification decision;
        ev.evidence_seq = 1;
        McdReason expected;
        switch (condition) {
        case 0: ev.lifecycle_published = 0; expected = MCD_REASON_LIFECYCLE_WITHDRAWN; break;
        case 1: ev.owner_target_group = 0; expected = MCD_REASON_TARGET_GROUP; break;
        case 2: ev.owner_mode = 0; expected = MCD_REASON_OWNER_MODE; break;
        case 3: ev.camera_state = 0; expected = MCD_REASON_CAMERA_STATE; break;
        case 4: ev.camera_mode = 0; expected = MCD_REASON_CAMERA_MODE; break;
        case 5: ev.initial_main_camera = OTHER_VIEW; expected = MCD_REASON_INIT_CAMERA_MISMATCH; break;
        default:
            ev.camera_mode = CUTOUT_MODE;
            ev.cutout = CUTOUT_ACTIVE;
            expected = MCD_REASON_CUTOUT;
            break;
        }
        assert(mcd_classify_evidence(&bounds, &policy, &ev, MAIN_VIEW, &decision) == MCD_OK);
        assert(decision.effective_mode == MCD_MODE_FULLSCREEN && decision.reason == expected);
    }
}

static void replace_at_same_address(Fixture *f)
{
    ++f->live.identity_gen;
}

static void change_backing(Fixture *f)
{
    f->live.camera_raw = BACKING + ALIGNMENT;
}

static void replace_owner(Fixture *f)
{
    f->live.owner_ptr += 4 * ALIGNMENT;
}

static void resume(Fixture *f)
{
    f->live.pause_flags = 0;
}

static void replace_and_resume(Fixture *f)
{
    replace_at_same_address(f);
    resume(f);
}

static void republish(Fixture *f)
{
    f->live.lifecycle_published = 0;
    ++f->live.identity_gen;
    f->live.lifecycle_published = 1;
    ++f->live.identity_gen;
}

static void test_identity_during_waits(void)
{
    const struct {
        DuringWait during_drain, during_restore;
        unsigned reads, restores;
    } cases[] = {
        {replace_at_same_address, NULL, 2, 0},
        {replace_and_resume, NULL, 2, 0},
        {change_backing, NULL, 2, 0},
        {replace_owner, NULL, 2, 0},
        {republish, NULL, 2, 0},
        {NULL, replace_at_same_address, 3, 1},
        {NULL, change_backing, 3, 1},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        Fixture f;
        McdRenderAction action;
        start(&f);
        f.live.pause_flags = 1;
        f.live.shadow_local_dirty = 1;
        f.during_drain = cases[i].during_drain;
        f.during_restore = cases[i].during_restore;
        assert(prepare(&f, MAIN_VIEW) == MCD_ERR_IDENTITY_CHANGED);
        assert(f.reads == cases[i].reads && f.drains == 1 && f.restores == cases[i].restores);
        assert(consume(&f, MAIN_VIEW, &action) == MCD_ERR_NOT_APPROVED);
        assert(action == MCD_RENDER_REJECT && mode(&f) == MCD_MODE_FULLSCREEN);
        next_gameplay_frame(&f);
    }
}

static void test_restore(void)
{
    const struct {
        int drain_error, restore_error, leave_dirty;
        unsigned stale_read, failed_read;
        McdStatus expected;
        unsigned reads, restores;
    } cases[] = {
        {0, 0, 0, 0, 0, MCD_OK, 3, 1},
        {1, 0, 0, 0, 0, MCD_ERR_DRAIN_FAILED, 1, 0},
        {0, 1, 0, 0, 0, MCD_ERR_RESTORE_FAILED, 2, 1},
        {0, 0, 1, 0, 0, MCD_ERR_RESTORE_FAILED, 3, 1},
        {0, 0, 0, 2, 0, MCD_ERR_STALE_EVIDENCE, 2, 0},
        {0, 0, 0, 3, 0, MCD_ERR_STALE_EVIDENCE, 3, 1},
        {0, 0, 0, 0, 3, MCD_ERR_EVIDENCE_READ, 3, 1},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        Fixture f;
        start(&f);
        f.live.pause_flags = 1;
        f.live.shadow_local_dirty = 1;
        f.drain_error = cases[i].drain_error;
        f.restore_error = cases[i].restore_error;
        f.leave_dirty = cases[i].leave_dirty;
        f.stale_read = cases[i].stale_read;
        f.failed_read = cases[i].failed_read;
        f.verified_bank_mask = 3; /* Independent evidence on the restore read. */
        f.proof_read = 3;
        assert(prepare(&f, MAIN_VIEW) == cases[i].expected);
        assert(f.reads == cases[i].reads && f.drains == 1 && f.restores == cases[i].restores);
        if (cases[i].expected == MCD_OK) {
            assert(!f.live.shadow_local_dirty);
            complete(&f, MCD_RENDER_FULLSCREEN_ORIGINAL, MCD_MODE_FULLSCREEN);
        } else {
            McdRenderAction action;
            assert(consume(&f, MAIN_VIEW, &action) == MCD_ERR_NOT_APPROVED);
            assert(action == MCD_RENDER_REJECT);
        }
        next_gameplay_frame(&f);
    }

    Fixture f;
    start(&f);
    f.live.pause_flags = 1;
    f.live.shadow_local_dirty = 1;
    f.during_drain = resume;
    assert(prepare(&f, MAIN_VIEW) == MCD_OK);
    assert(f.drains == 1 && !f.restores);
    complete(&f, MCD_RENDER_SPLIT, MCD_MODE_SPLIT);
}

static void report_clean(Fixture *f)
{
    f->live.shadow_local_dirty = 0;
}

static void replay_bank_sequences(Fixture *f)
{
    f->live.fullscreen_bank_seq[0] = f->sequence;
    f->live.fullscreen_bank_seq[1] = f->sequence;
}

static void clean_with_replayed_banks(Fixture *f)
{
    report_clean(f);
    replay_bank_sequences(f);
}

static void expect_missing_fullscreen_proof(Fixture *f)
{
    McdRenderAction action = MCD_RENDER_FULLSCREEN_ORIGINAL;
    assert(prepare(f, MAIN_VIEW) == MCD_ERR_MISSING_EVIDENCE);
    assert(f->state.phase == MCD_PHASE_FAILED);
    assert(consume(f, MAIN_VIEW, &action) == MCD_ERR_NOT_APPROVED && action == MCD_RENDER_REJECT);
}

static void test_fullscreen_bank_evidence(void)
{
    for (unsigned final_read = 1; final_read <= 3; ++final_read) {
        for (unsigned mask = 0; mask < 4; ++mask) {
            Fixture f;
            start(&f);
            f.live.pause_flags = 1;
            f.live.lifecycle_published = final_read != 2; /* Also cover withdrawal. */
            f.live.shadow_local_dirty = final_read != 1;
            if (final_read == 2) f.during_drain = report_clean;
            /* No confirmations in the dirty reads that allow work to start. */
            f.proof_read = final_read;
            f.verified_bank_mask = mask;
            if (mask == 3) {
                assert(prepare(&f, MAIN_VIEW) == MCD_OK);
                complete(&f, MCD_RENDER_FULLSCREEN_ORIGINAL, MCD_MODE_FULLSCREEN);
            } else {
                expect_missing_fullscreen_proof(&f);
            }
            assert(f.reads == final_read && f.state.last_evidence_seq == final_read);
            assert(f.drains == (unsigned)(final_read > 1) && f.restores == (unsigned)(final_read == 3));
        }
    }

    for (unsigned final_read = 2; final_read <= 3; ++final_read) {
        Fixture f;
        start(&f);
        f.live.pause_flags = f.live.shadow_local_dirty = 1;
        if (final_read == 2) f.during_drain = clean_with_replayed_banks;
        else f.during_restore = replay_bank_sequences;
        f.proof_read = final_read;
        f.verified_bank_mask = 1; /* One bank fresh, the other from before the yield. */
        expect_missing_fullscreen_proof(&f);
        assert(f.state.last_evidence_seq == final_read);
    }
}

static void test_consumer_identity(void)
{
    Fixture f;
    McdRenderAction action;
    start(&f);
    assert(prepare(&f, MAIN_VIEW) == MCD_OK);
    republish(&f);
    assert(consume(&f, MAIN_VIEW, &action) == MCD_ERR_IDENTITY_CHANGED);
    assert(action == MCD_RENDER_REJECT && mode(&f) == MCD_MODE_FULLSCREEN);

    next_gameplay_frame(&f);
    f.live.lifecycle_published = 0;
    ++f.live.identity_gen;
    assert(mode(&f) == MCD_MODE_FULLSCREEN);
    f.live.lifecycle_published = 1;
    ++f.live.identity_gen;
    assert(mode(&f) == MCD_MODE_FULLSCREEN);

    ++f.live.frame_id;
    assert(prepare(&f, MAIN_VIEW) == MCD_OK);
    assert(consume(&f, MAIN_VIEW, &action) == MCD_OK && action == MCD_RENDER_SPLIT);
    replace_at_same_address(&f);
    assert(mode(&f) == MCD_MODE_FULLSCREEN);
    assert(finish(&f, 1) == MCD_ERR_IDENTITY_CHANGED);
    next_gameplay_frame(&f);
}

static void reenter(Fixture *f)
{
    assert(mcd_invalidate_frame(&f->state, f->live.frame_id, MCD_REASON_NONE)
           == MCD_ERR_REENTRANT);
}

static void test_callback_reentry(void)
{
    for (unsigned phase = 0; phase < 3; ++phase) {
        Fixture f;
        start(&f);
        f.live.pause_flags = 1;
        f.live.shadow_local_dirty = 1;
        DuringWait *callbacks[] = {&f.during_read, &f.during_drain, &f.during_restore};
        *callbacks[phase] = reenter;
        assert(prepare(&f, MAIN_VIEW) == MCD_ERR_REENTRANT);
        assert(mode(&f) == MCD_MODE_FULLSCREEN);
        *callbacks[phase] = NULL;
        next_gameplay_frame(&f);
    }
}

static void test_frame_fences(void)
{
    Fixture f;
    McdRenderAction action;
    start(&f);
    assert(mcd_begin_frame(&f.state, f.live.frame_id) == MCD_OK);
    assert(prepare(&f, MAIN_VIEW) == MCD_OK);
    complete(&f, MCD_RENDER_SPLIT, MCD_MODE_SPLIT);
    assert(consume(&f, MAIN_VIEW, &action) == MCD_ERR_ALREADY_CONSUMED);
    assert(action == MCD_RENDER_REJECT && mode(&f) == MCD_MODE_SPLIT);

    ++f.live.frame_id;
    assert(mcd_invalidate_frame(&f.state, f.live.frame_id, MCD_REASON_NONE) == MCD_OK);
    const unsigned reads = f.reads;
    assert(prepare(&f, MAIN_VIEW) == MCD_ERR_STALE_FRAME && f.reads == reads);
    assert(consume(&f, MAIN_VIEW, &action) == MCD_ERR_NOT_APPROVED);
    assert(action == MCD_RENDER_REJECT && mode(&f) == MCD_MODE_FULLSCREEN);
    next_gameplay_frame(&f);
    assert(mcd_invalidate_frame(&f.state, f.live.frame_id - 1, MCD_REASON_NONE)
           == MCD_ERR_STALE_FRAME);
    assert(mode(&f) == MCD_MODE_SPLIT);
    assert(mcd_invalidate_frame(&f.state, f.live.frame_id, MCD_REASON_NONE) == MCD_OK);
    assert(mode(&f) == MCD_MODE_FULLSCREEN);

    ++f.live.frame_id;
    assert(mcd_note_render_skipped(&f.state, f.live.frame_id) == MCD_OK);
    assert(consume(&f, MAIN_VIEW, &action) == MCD_ERR_NOT_APPROVED);
    assert(action == MCD_RENDER_REJECT && mode(&f) == MCD_MODE_FULLSCREEN);
    ++f.live.frame_id;
    f.live.flags |= MCD_EV_FADE_SKIPPED;
    assert(prepare(&f, MAIN_VIEW) == MCD_ERR_RENDER_SKIPPED);
    assert(mode(&f) == MCD_MODE_FULLSCREEN);
    next_gameplay_frame(&f);

    ++f.live.frame_id;
    assert(prepare(&f, MAIN_VIEW) == MCD_OK);
    assert(consume(&f, MAIN_VIEW, &action) == MCD_OK && action == MCD_RENDER_SPLIT);
    assert(consume(&f, MAIN_VIEW, &action) == MCD_ERR_ALREADY_CONSUMED);
    assert(action == MCD_RENDER_REJECT && mode(&f) == MCD_MODE_FULLSCREEN);
    assert(finish(&f, 1) == MCD_ERR_STALE_FRAME);
    next_gameplay_frame(&f);

    ++f.live.frame_id;
    assert(prepare(&f, MAIN_VIEW) == MCD_OK);
    assert(consume(&f, MAIN_VIEW, &action) == MCD_OK && action == MCD_RENDER_SPLIT);
    assert(finish(&f, 0) == MCD_ERR_RENDER_STATE);
    assert(mode(&f) == MCD_MODE_FULLSCREEN);
    next_gameplay_frame(&f);
}

int main(void)
{
    test_camera_selection();
    test_bounded_evidence();
    test_fullscreen_vetoes();
    test_identity_during_waits();
    test_restore();
    test_fullscreen_bank_evidence();
    test_consumer_identity();
    test_callback_reentry();
    test_frame_fences();
    return 0;
}
