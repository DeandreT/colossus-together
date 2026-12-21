#include "shadow_geometry.h"

/* Reuse the pinned synthetic decision setup; no extra code is run by its main. */
#define main pinned_decision_tests_main
#include "test_menu_camera_decision.c"
#undef main

enum { INITIAL, POST_DRAIN, POST_RESTORE, READ_STAGES };

/* Independent policy inputs for two imaginary bindings, not a device layout. */
static const McdShadowExpectation full = {.bank = {
    { 11, 300, 90, 768, 512, {{101, 401}, {102, 402}} },
    { 29, 350, 100, 768, 512, {{201, 501}, {202, 502}} },
}};

/* Literal fixture words for an independent 768x512 full-origin snapshot. */
#define FULL_XY UINT64_C(0x0000700000006800)
#define FULL_SCISSOR UINT64_C(0x01ff000002ff0000)
#define HALF_XY UINT64_C(0x0000780000006800)
#define HALF_SCISSOR UINT64_C(0x00ff000002ff0000)

static McdShadowContextRead context_read(McdShadowStamp stamp, uint32_t context,
                                        uint64_t frame, uint64_t zbuf)
{
    return (McdShadowContextRead){
        .stamp = stamp,
        .frame = {frame, MCD_SHADOW_FRAME, context},
        .zbuf = {zbuf, MCD_SHADOW_ZBUF, context},
        .xyoffset = {FULL_XY, MCD_SHADOW_XYOFFSET, context},
        .scissor = {FULL_SCISSOR, MCD_SHADOW_SCISSOR, context},
    };
}

static McdShadowRead snapshot(uint64_t seq)
{
    const McdShadowStamp a = {1, seq, 1, 11}, b = {1, seq, 1, 29};
    return (McdShadowRead){.bank = {
        {a, 300, 90, 768, 512, {context_read(a, 1, 101, 401), context_read(a, 2, 102, 402)}},
        {b, 350, 100, 768, 512, {context_read(b, 1, 201, 501), context_read(b, 2, 202, 502)}},
    }};
}

typedef struct {
    McdShadowRead observed;
    uint32_t pause, dirty, fade, missing;
} Sample;

typedef struct {
    Fixture decision;
    Sample samples[READ_STAGES];
    const McdShadowExpectation *expected;
    unsigned stage, matches;
    int sequence_only;
} Probe;

static void setup(Probe *probe)
{
    *probe = (Probe){0};
    start(&probe->decision);
    probe->expected = &full;
    /* Inherited stand-in confirmations allow the old sequence-only control;
     * the adapter must clear them even if they happen to match this sequence. */
    probe->decision.verified_bank_mask = 3;
    for (unsigned i = 0; i < READ_STAGES; ++i) {
        probe->samples[i].observed = snapshot(i + 1u);
        probe->samples[i].pause = 1;
    }
}

static int read_with_geometry(void *user, uint32_t camera, McdEvidence *ev)
{
    Probe *probe = user;
    const Sample *sample = &probe->samples[probe->stage];
    if (!read_evidence(&probe->decision, camera, ev)) {
        mcd_confirm_fullscreen_geometry(ev, NULL, NULL);
        return 0;
    }
    ev->pause_flags = sample->pause;
    ev->shadow_local_dirty = sample->dirty;
    if (sample->fade) ev->flags |= MCD_EV_FADE_SKIPPED;
    if (!probe->sequence_only) {
        int confirmed = mcd_confirm_fullscreen_geometry(
            ev, probe->expected, sample->missing ? NULL : &sample->observed);
        probe->matches += (unsigned)confirmed;
        uint64_t want = confirmed ? ev->evidence_seq : 0u;
        assert(ev->fullscreen_bank_seq[0] == want && ev->fullscreen_bank_seq[1] == want);
    }
    /* A complete ordinary read can have no fullscreen proof. The decision
     * still owns split, fade, dirty processing and the final proof gate. */
    return 1;
}

/* These callbacks only select preconstructed values; they perform no work on
 * a device or backing storage. */
static int select_post_drain(void *user)
{
    Probe *probe = user;
    assert(probe->stage == INITIAL);
    ++probe->decision.drains;
    probe->stage = POST_DRAIN;
    return 0;
}

static int select_post_restore(void *user, uint32_t fence_completed)
{
    Probe *probe = user;
    assert(probe->stage == POST_DRAIN && fence_completed == 1);
    ++probe->decision.restores;
    probe->stage = POST_RESTORE;
    return 0;
}

static void trial(Probe *probe, unsigned stage, unsigned matches, McdStatus status,
                  McdRenderAction action)
{
    Fixture *f = &probe->decision;
    const McdCallbacks callbacks = {
        probe, read_with_geometry, select_post_drain, select_post_restore
    };
    assert(mcd_begin_frame(&f->state, f->live.frame_id) == MCD_OK);
    assert(mcd_prepare_render(&f->state, f->live.frame_id, MAIN_VIEW, &callbacks) == status);
    assert(probe->stage == stage && probe->matches == matches && f->reads == stage + 1);
    assert(f->drains == (unsigned)(stage >= POST_DRAIN));
    assert(f->restores == (unsigned)(stage == POST_RESTORE));
    assert(f->live.lifecycle_published == 1);
    if (status == MCD_OK) {
        const McdEffectiveMode mode = action == MCD_RENDER_SPLIT ? MCD_MODE_SPLIT : MCD_MODE_FULLSCREEN;
        if (mode == MCD_MODE_FULLSCREEN) assert(f->state.last_reason == MCD_REASON_NATIVE_PAUSE);
        complete(f, action, mode); /* synthetic consume/finish only */
    } else {
        McdRenderAction rejected = MCD_RENDER_FULLSCREEN_ORIGINAL;
        assert(!f->state.render_approved);
        assert(f->state.phase == (status == MCD_ERR_RENDER_SKIPPED ? MCD_PHASE_SKIPPED : MCD_PHASE_FAILED));
        assert(consume(f, MAIN_VIEW, &rejected) == MCD_ERR_NOT_APPROVED);
        assert(rejected == MCD_RENDER_REJECT);
    }
}

static void prepare_paths(void)
{
    Probe probe;
    setup(&probe);
    trial(&probe, INITIAL, 1, MCD_OK, MCD_RENDER_FULLSCREEN_ORIGINAL);

    setup(&probe);
    probe.samples[INITIAL].dirty = 1;
    trial(&probe, POST_DRAIN, 1, MCD_OK, MCD_RENDER_FULLSCREEN_ORIGINAL);

    setup(&probe);
    probe.samples[INITIAL].dirty = probe.samples[POST_DRAIN].dirty = 1;
    trial(&probe, POST_RESTORE, 1, MCD_OK, MCD_RENDER_FULLSCREEN_ORIGINAL);

    /* A freshly cleared dirty flag and matching sequence values by themselves
     * let the unchanged decision accept a half-height context. */
    for (int sequence_only = 0; sequence_only <= 1; ++sequence_only) {
        setup(&probe);
        probe.sequence_only = sequence_only;
        probe.samples[INITIAL].dirty = probe.samples[POST_DRAIN].dirty = 1;
        probe.samples[POST_RESTORE].observed.bank[1].context[1].scissor.data = HALF_SCISSOR;
        trial(&probe, POST_RESTORE, 0,
              sequence_only ? MCD_OK : MCD_ERR_MISSING_EVIDENCE,
              sequence_only ? MCD_RENDER_FULLSCREEN_ORIGINAL : MCD_RENDER_REJECT);
    }

    /* The context word is numerically right but only one of the four was
     * supplied by the previous read. */
    setup(&probe);
    probe.samples[INITIAL].dirty = probe.samples[POST_DRAIN].dirty = 1;
    probe.samples[POST_RESTORE].observed.bank[1].context[0] =
        probe.samples[POST_DRAIN].observed.bank[1].context[0];
    trial(&probe, POST_RESTORE, 0, MCD_ERR_MISSING_EVIDENCE, MCD_RENDER_REJECT);

    setup(&probe);
    probe.samples[INITIAL].dirty = 1;
    probe.samples[POST_DRAIN].observed.bank[0].context[1].frame.data = 201;
    trial(&probe, POST_DRAIN, 0, MCD_ERR_MISSING_EVIDENCE, MCD_RENDER_REJECT);

    setup(&probe);
    for (unsigned i = 0; i < READ_STAGES; ++i) probe.samples[i].dirty = 1;
    trial(&probe, POST_RESTORE, 0, MCD_ERR_RESTORE_FAILED, MCD_RENDER_REJECT);

    setup(&probe);
    probe.samples[INITIAL].pause = 0;
    probe.samples[INITIAL].missing = 1;
    trial(&probe, INITIAL, 0, MCD_OK, MCD_RENDER_SPLIT);

    setup(&probe);
    probe.samples[INITIAL].dirty = 1;
    probe.samples[POST_DRAIN].pause = 0;
    probe.samples[POST_DRAIN].missing = 1;
    trial(&probe, POST_DRAIN, 0, MCD_OK, MCD_RENDER_SPLIT);

    setup(&probe);
    probe.samples[INITIAL].fade = 1;
    probe.samples[INITIAL].missing = 1;
    trial(&probe, INITIAL, 0, MCD_ERR_RENDER_SKIPPED, MCD_RENDER_REJECT);

    setup(&probe);
    probe.samples[INITIAL].missing = 1;
    trial(&probe, INITIAL, 0, MCD_ERR_MISSING_EVIDENCE, MCD_RENDER_REJECT);
}

static void all_contexts_are_checked(void)
{
    enum { FRAME, ZBUF, XY, SCISSOR, REG, CONTEXT, STALE, PARTIAL, CASES };
    for (unsigned bank = 0; bank < 2; ++bank) {
        for (unsigned i = 0; i < 2; ++i) {
            for (unsigned fault = 0; fault < CASES; ++fault) {
                Probe probe;
                setup(&probe);
                McdShadowContextRead *ctx = &probe.samples[INITIAL].observed.bank[bank].context[i];
                switch (fault) {
                case FRAME: ctx->frame.data ^= 1u; break;
                case ZBUF: ctx->zbuf.data ^= 1u; break;
                case XY: ctx->xyoffset.data = HALF_XY; break;
                case SCISSOR: ctx->scissor.data = HALF_SCISSOR; break;
                case REG: ctx->frame.reg = MCD_SHADOW_ZBUF; break;
                case CONTEXT: ctx->scissor.context = 2u - i; break;
                case STALE: ++ctx->stamp.frame_id; break;
                case PARTIAL: ctx->zbuf = (McdShadowWord){0}; break;
                }
                trial(&probe, INITIAL, 0, MCD_ERR_MISSING_EVIDENCE, MCD_RENDER_REJECT);
            }
        }
    }
}

static void binding_and_reset_checks(void)
{
    Probe probe;
    setup(&probe);
    McdShadowRead *read = &probe.samples[INITIAL].observed;
    McdShadowBankRead first = read->bank[0];
    read->bank[0] = read->bank[1];
    read->bank[1] = first;
    trial(&probe, INITIAL, 0, MCD_ERR_MISSING_EVIDENCE, MCD_RENDER_REJECT);

    setup(&probe);
    read->bank[1].context[1].stamp.binding_id = read->bank[0].stamp.binding_id;
    trial(&probe, INITIAL, 0, MCD_ERR_MISSING_EVIDENCE, MCD_RENDER_REJECT);

    setup(&probe);
    ++read->bank[1].context[1].stamp.identity_gen;
    trial(&probe, INITIAL, 0, MCD_ERR_MISSING_EVIDENCE, MCD_RENDER_REJECT);

    setup(&probe);
    McdShadowExpectation duplicate = full;
    duplicate.bank[1].binding_id = duplicate.bank[0].binding_id;
    read->bank[1].stamp.binding_id = duplicate.bank[1].binding_id;
    for (unsigned i = 0; i < MCD_SHADOW_CONTEXTS; ++i) {
        read->bank[1].context[i].stamp.binding_id = duplicate.bank[1].binding_id;
    }
    probe.expected = &duplicate;
    trial(&probe, INITIAL, 0, MCD_ERR_MISSING_EVIDENCE, MCD_RENDER_REJECT);

    setup(&probe);
    McdEvidence ev = probe.decision.live;
    ev.evidence_seq = 1;
    read->bank[1].context[0].scissor.data |= UINT64_C(1) << 63; /* unused */
    assert(mcd_confirm_fullscreen_geometry(&ev, &full, read));
    assert(ev.fullscreen_bank_seq[0] == 1 && ev.fullscreen_bank_seq[1] == 1);
    assert(!mcd_confirm_fullscreen_geometry(&ev, &full, NULL));
    assert(ev.fullscreen_bank_seq[0] == 0 && ev.fullscreen_bank_seq[1] == 0);
    assert(mcd_confirm_fullscreen_geometry(&ev, &full, read));
    read->bank[1].height /= 2u;
    assert(!mcd_confirm_fullscreen_geometry(&ev, &full, read));
    assert(ev.fullscreen_bank_seq[0] == 0 && ev.fullscreen_bank_seq[1] == 0);
}

static void old_frame_proof_is_not_reusable(void)
{
    Probe probe;
    setup(&probe);
    Fixture *f = &probe.decision;
    const McdCallbacks callbacks = {
        &probe, read_with_geometry, select_post_drain, select_post_restore
    };
    assert(mcd_prepare_render(&f->state, 1, MAIN_VIEW, &callbacks) == MCD_OK);
    assert(f->state.render_approved && probe.matches == 1);

    /* Ordinary evidence advances; the geometry fixture is still from frame 1. */
    f->live.frame_id = 2;
    assert(mcd_prepare_render(&f->state, 2, MAIN_VIEW, &callbacks) == MCD_ERR_MISSING_EVIDENCE);
    assert(!f->state.render_approved && probe.matches == 1);
    McdRenderAction action = MCD_RENDER_FULLSCREEN_ORIGINAL;
    assert(mcd_consume_render(&f->state, 1, MAIN_VIEW, 1, 1, &action) == MCD_ERR_STALE_FRAME);
    assert(action == MCD_RENDER_REJECT);
    assert(consume(f, MAIN_VIEW, &action) == MCD_ERR_NOT_APPROVED);
    assert(action == MCD_RENDER_REJECT);
}

int main(void)
{
    prepare_paths();
    all_contexts_are_checked();
    binding_and_reset_checks();
    old_frame_proof_is_not_reusable();
    return 0;
}
