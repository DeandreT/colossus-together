/* SPDX-License-Identifier: MIT */
#include "menu_finish.h"
#include "shadow_geometry.h"
#include "split_setup_packet.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

enum {
    ISSUE_0 = 1, FINISH_0, HUD_0, DRAIN_0, ISSUE_1, FINISH_1, HUD_1, DRAIN_1,
    FULL, UI, LATE, OUTER, COPY, SUBMIT, REJECT_1
};
enum { INTACT, DROPPED_FRAME, STALE_FRAME };
static const uint32_t camera = 0x2400;
static const uint32_t dc[2] = {0x1000, 0x2000};

typedef struct {
    MenuFinishState owner;
    MenuFinishSlots slots;
    McdEvidence evidence;
    MchSubmission submitted;
    uint32_t words[0x150 / 4];
    int events[24];
    unsigned used, context[2], fault, active, reads;
} Fixture;

static Fixture *hud_owner;

static void event(Fixture *f, int code)
{
    assert(f->used < sizeof f->events / sizeof f->events[0]);
    f->events[f->used++] = code;
}

static void trace(Fixture *f, const int *expected, unsigned count)
{
    assert(f->used == count && !memcmp(f->events, expected, count * sizeof *expected));
    f->used = 0;
}

#define TRACE(f, ...) trace((f), (const int[]){__VA_ARGS__}, sizeof((const int[]){__VA_ARGS__}) / sizeof(int))
#define P1 ISSUE_0, FINISH_0, HUD_0, DRAIN_0
#define P2 ISSUE_1, FINISH_1, HUD_1, DRAIN_1

static uint32_t dc_id(unsigned view)
{
    return dc[view];
}

static int current(void *user, LateHudFrame *out)
{
    Fixture *f = user;
    ++f->reads;
    *out = (LateHudFrame){f->evidence.frame_id, f->evidence.identity_gen, f->evidence.lifecycle_published};
    return 1;
}

static int read_evidence(void *user, uint32_t base, McdEvidence *out)
{
    Fixture *f = user;
    assert(base == camera);
    ++f->evidence.evidence_seq;
    *out = f->evidence;
    if (out->pause_flags) {
        /* Clean CPU fixture for the pause leg: separate fullscreen color
         * and a masked depth arena reused after the split leg completes. */
        static const McdShadowExpectation full = {.bank = {
            {11, 385, 273, 512, 448, {{0xff00000000080181, 0x100000111}, {0xff00000000080181, 0x100000111}}},
            {12, 385, 273, 512, 448, {{0xff00000000080181, 0x100000111}, {0xff00000000080181, 0x100000111}}},
        }};
        McdShadowRead read;
        for (unsigned b = 0; b < 2; ++b) {
            const McdShadowStamp stamp = {out->frame_id, out->evidence_seq, out->identity_gen, 11u + b};
            read.bank[b] = (McdShadowBankRead){.stamp = stamp, .fbp = 385, .zbp = 273, .width = 512, .height = 448};
            for (unsigned c = 1; c <= 2; ++c)
                read.bank[b].context[c - 1] = (McdShadowContextRead){stamp,
                    {0xff00000000080181, MCD_SHADOW_FRAME, c}, {0x100000111, MCD_SHADOW_ZBUF, c},
                    {0x0000720000007000, MCD_SHADOW_XYOFFSET, c}, {0x01bf000001ff0000, MCD_SHADOW_SCISSOR, c}};
        }
        assert(mcd_confirm_fullscreen_geometry(out, &full, &read));
    }
    return 1;
}

static SplitSetupExpectation independently_expected(Fixture *f, unsigned requested)
{
    SplitSetupExpectation e = {
        .view = requested, .actor = 0x6000 + 0x1000 * requested, .dc = dc_id(requested),
        .context = f->context[requested], .origin = LATE_HUD_ORIGIN_LOCAL, .ready = 1,
        .color = {{161, 56}, {217, 56}}, .depth = {{273, 56}, {329, 56}},
        .frame_mask = requested ? 0 : UINT32_C(0xff000000),
        .alpha = requested ? SPLIT_SETUP_WRITES_ALLOWED : SPLIT_SETUP_MASKED,
        .z = requested ? SPLIT_SETUP_WRITES_ALLOWED : SPLIT_SETUP_MASKED,
        .prim = (requested ? 6u : 3u) | (f->context[requested] == 2 ? 0x200u : 0u)
    };
    assert(current(f, &e.frame) == 1);
    return e;
}

static void check_oracle(const SplitSetupPacket *packet, unsigned view, unsigned context)
{
    /* Literal byte-word oracle independent from the builder and checker. */
    static const uint64_t color[] = {UINT64_C(0xff000000000800a1), UINT64_C(0x00000000000800d9)};
    static const uint64_t depth[] = {UINT64_C(0x0000000100000111), UINT64_C(0x0000000000000149)};
    static const unsigned regs[2][4] = {{0x4c, 0x4e, 0x18, 0x40}, {0x4d, 0x4f, 0x19, 0x41}};
    const unsigned *r = regs[context - 1];
    const uint64_t oracle[] = {
        UINT64_C(0x1000000000008006), 14, 1, 0x1a, color[view], r[0], depth[view], r[1],
        UINT64_C(0x0000790000007000), r[2], UINT64_C(0x00df000001ff0000), r[3],
        (view ? 6u : 3u) + (context == 2 ? 512u : 0u), 0
    };
    assert(sizeof packet->bytes == sizeof oracle);
    for (unsigned i = 0; i < sizeof oracle; ++i)
        assert(packet->bytes[i] == (uint8_t)(oracle[i / 8] >> (8 * (i % 8))));
}

static void refuses(const McdState *decision, const LateHudFrame *frame, unsigned requested,
                    const LateHudView *view, const SplitSetupExpectation *expected, const SplitSetupPacket *packet)
{
    SplitSetupPacket poisoned;
    memset(&poisoned, 0xa5, sizeof poisoned);
    assert(!split_setup_packet_build(decision, frame, requested, view, expected, &poisoned));
    for (unsigned i = 0; i < sizeof poisoned.bytes; ++i) assert(poisoned.bytes[i] == 0xa5);
    assert(!split_setup_packet_check(decision, frame, requested, view, expected, packet, sizeof *packet));
}

static void negative_checks(Fixture *f, const LateHudFrame *frame, const LateHudView *view,
                            const SplitSetupExpectation *good, const SplitSetupPacket *packet)
{
    const McdState *decision = &f->owner.decision;
    SplitSetupExpectation bad = *good;
    const unsigned v = view->view;
#define REFUSE() do { refuses(decision, frame, v, view, &bad, packet); bad = *good; } while (0)
    bad.ready = 0; REFUSE();
    ++bad.frame.identity_gen; REFUSE();
    --bad.frame.frame_id; REFUSE();
    bad.frame.lifecycle_published = 0; REFUSE();
    ++bad.actor; REFUSE();
    ++bad.dc; REFUSE();
    bad.origin = LATE_HUD_ORIGIN_LEGACY; REFUSE();
    bad.depth[1].page = 457; REFUSE();
    bad.depth[1].page = UINT32_MAX; REFUSE();
    --bad.depth[1].count; REFUSE();
    bad.depth[1].page = bad.color[1].page + 1; REFUSE();
    ++bad.color[1].page; REFUSE(); /* A gap is not the split-copy layout. */
    bad.alpha = 0; REFUSE();
    bad.frame_mask ^= UINT32_C(0xff000000); REFUSE();
    bad.z = 0; REFUSE();
    bad.prim ^= 0x200u; REFUSE();
    bad.prim |= 7u; REFUSE();
    bad.prim |= 0x800u; REFUSE();
    bad.context = 0; REFUSE();
#undef REFUSE
    SplitSetupPacket changed_policy;
    bad = *good;
    bad.z = bad.z == SPLIT_SETUP_MASKED ? SPLIT_SETUP_WRITES_ALLOWED : SPLIT_SETUP_MASKED;
    assert(split_setup_packet_build(decision, frame, v, view, &bad, &changed_policy));
    assert(!split_setup_packet_check(decision, frame, v, view, good, &changed_policy, sizeof changed_policy));
    refuses(decision, frame, v ^ 1u, view, good, packet);
    LateHudView closed_required = *view;
    closed_required.finish_window_open = 1;
    refuses(decision, frame, v, &closed_required, good, packet);
    f->words[0xe4 / 4] = dc_id(v ^ 1u);
    refuses(decision, frame, v, view, good, packet);
    f->words[0xe4 / 4] = dc_id(v);
    McdState without_consume = *decision;
    without_consume.render_consumed = 0;
    refuses(&without_consume, frame, v, view, good, packet);

    _Alignas(16) uint8_t storage[SPLIT_SETUP_PACKET_BYTES + 16];
    memcpy(storage, packet->bytes, sizeof packet->bytes);
    assert(!split_setup_packet_check(decision, frame, v, view, good, storage, sizeof storage));
    assert(!split_setup_packet_check(decision, frame, v, view, good, storage, sizeof *packet - 16));
    assert(!split_setup_packet_check(decision, frame, v, view, good, storage + 1, sizeof *packet));
    const struct { unsigned byte; uint16_t bits; } corrupt[] = {
        {1, 0x80},    /* EOP */
        {7, 0x10},    /* NREG */
        {40, 1},      /* FRAME address: other context */
        {97, 2},      /* PRIM.CTXT */
        {69, 0x0b},   /* XYOFFSET Y high byte: 0x79 -> 0x72 */
        {86, 0x0160}, /* SCISSOR Y1: 223 -> 447 */
    };
    for (unsigned i = 0; i < sizeof corrupt / sizeof corrupt[0]; ++i) {
        const unsigned byte = corrupt[i].byte;
        storage[byte] ^= (uint8_t)corrupt[i].bits;
        storage[byte + 1] ^= (uint8_t)(corrupt[i].bits >> 8);
        assert(!split_setup_packet_check(decision, frame, v, view, good, storage, sizeof *packet));
        memcpy(storage, packet->bytes, sizeof packet->bytes);
    }
}

static int draw_view(void *user, const LateHudFrame *frame, uint32_t base, uint32_t requested, LateHudView *out)
{
    Fixture *f = user;
    assert(requested < 2 && base == camera && f->active == 2 && !f->owner.decision.approved_camera &&
           f->owner.decision.render_consumed == 1);
    if (requested) assert(f->events[f->used - 1] == DRAIN_0);
    f->active = f->words[0x14c / 4] = requested;
    f->words[0xe4 / 4] = dc_id(requested);
    *out = (LateHudView){frame->frame_id, frame->identity_gen, f->words, sizeof f->words,
                         requested, f->words[0x140 / 4 + requested], f->words[0xe4 / 4], 0, LATE_HUD_ORIGIN_LOCAL};
    const SplitSetupExpectation planned = independently_expected(f, requested);
    SplitSetupPacket packet;
    assert(split_setup_packet_build(&f->owner.decision, frame, requested, out, &planned, &packet));
    check_oracle(&packet, requested, planned.context);
    if (frame->frame_id == 1 && requested == 0) negative_checks(f, frame, out, &planned, &packet);

    size_t length = sizeof packet;
    if (frame->frame_id == 3 && requested == 1) {
        if (f->fault == DROPPED_FRAME) {
            memmove(packet.bytes + 32, packet.bytes + 48, length - 48);
            length -= 16;
        } else if (f->fault == STALE_FRAME) {
            packet.bytes[32] = 0xa1; /* Same context and mask, P1 FBP instead of P2. */
        }
    }
    const SplitSetupExpectation fresh = independently_expected(f, requested);
    LateHudFrame live;
    assert(current(f, &live) == 1);
    if (!split_setup_packet_check(&f->owner.decision, &live, requested, out, &fresh, &packet, length)) {
        event(f, REJECT_1);
        return 0;
    }
    event(f, requested ? ISSUE_1 : ISSUE_0); /* CPU dispatch witness, no DMA. */
    return 1;
}

static int finish_view(void *user, const LateHudView *view)
{
    Fixture *f = user;
    assert(!view->finish_window_open && f->active == view->view);
    assert(f->events[f->used - 1] == (view->view ? ISSUE_1 : ISSUE_0));
    event(f, view->view ? FINISH_1 : FINISH_0);
    return 1;
}

static int hud_probe(uint32_t actor, HudVitals *out)
{
    Fixture *f = hud_owner;
    (void)out;
    assert(f->active < 2 && actor == f->words[0x140 / 4 + f->active]);
    assert(f->events[f->used - 1] == (f->active ? FINISH_1 : FINISH_0));
    event(f, f->active ? HUD_1 : HUD_0);
    return 0; /* Snapshot vetoes before dereferencing the synthetic DC ID. */
}

static int no_layer(void) { assert(0); return 0; }
static void no_set(int value) { (void)value; assert(0); }
static void no_chain(uint32_t value) { (void)value; assert(0); }
static void no_packet(void) { assert(0); }
static void no_reg(uint64_t reg, uint64_t value) { (void)reg; (void)value; assert(0); }

static int drain_view(void *user, const LateHudView *view)
{
    Fixture *f = user;
    assert(view->finish_window_open == 1 && view->view == f->active);
    assert(f->events[f->used - 1] == (view->view ? HUD_1 : HUD_0));
    event(f, view->view ? DRAIN_1 : DRAIN_0);
    f->active = 2;
    return 1;
}

static int draw_fullscreen(void *user, const LateHudFrame *frame, uint32_t base)
{
    Fixture *f = user;
    assert(frame->frame_id == 2 && base == camera && f->active == 2);
    event(f, FULL);
    return 1;
}

static int owns(void *user, const LateHudFrame *frame, MchBuildMode build, MenuFinishSlot step)
{
    const Fixture *f = user;
    (void)step;
    return frame->frame_id == f->evidence.frame_id && f->active == 2 &&
           build == (f->evidence.pause_flags ? MCH_BUILD_FULLSCREEN : MCH_BUILD_SPLIT);
}

static int late(void *user, const LateHudFrame *frame, MchBuildMode build)
{
    (void)frame; (void)build;
    event(user, LATE);
    return 1;
}

static int outer(void *user, const LateHudFrame *frame, MchBuildMode build)
{
    assert(frame->frame_id == 2 && build == MCH_BUILD_FULLSCREEN);
    event(user, OUTER);
    return 1;
}

static int copy_proof(void *user, uint64_t frame, MchCopyProof *out)
{
    const Fixture *f = user;
    assert(f->submitted.frame_id + 1 == frame);
    *out = (MchCopyProof){frame, f->submitted.submission_id,
                         {f->submitted.submission_id, 50 + frame, f->submitted.copy}, 1};
    return 1;
}

static uint32_t copy(void *user, const MchSubmission *prior, const MchSourceLease *lease)
{
    Fixture *f = user;
    assert(prior->submission_id == f->submitted.submission_id && lease->submission_id == prior->submission_id);
    event(f, COPY);
    return 1;
}

static int declare(void *user, const LateHudFrame *frame, MchBuildMode build, MchSubmission *out)
{
    (void)user;
    *out = (MchSubmission){frame->frame_id, frame->identity_gen, 100 + frame->frame_id, build,
        {1, build == MCH_BUILD_SPLIT ? 161 : 385, frame->frame_id,
         build == MCH_BUILD_SPLIT ? MCD_MODE_SPLIT : MCD_MODE_FULLSCREEN}};
    return 1;
}

static MchSubmitResult submit(void *user, const MchSubmission *attempt, MchSubmission *actual)
{
    Fixture *f = user;
    assert(f->owner.handoff.phase == MCH_AWAIT_SUBMIT);
    event(f, SUBMIT);
    f->submitted = *actual = *attempt;
    return MCH_SUBMITTED;
}

static void run(unsigned fault, int reuse_context)
{
    const McdBounds bounds = {0x1000, 0x9000, 16, 0x80, 16, 0x100, 4};
    const McdPolicy policy = {17, 0, 83, 0, 0, 1, 6, 7, 1, 1};
    Fixture f = {.fault = fault, .active = 2};
    assert(mcd_init(&f.owner.decision, &bounds, &policy) == MCD_OK);
    f.evidence = (McdEvidence){.flags = MCD_EV_ALL_KNOWN_FLAGS & ~MCD_EV_FADE_SKIPPED,
        .lifecycle_published = 1, .active_view_outside = 1, .attested_camera = camera,
        .camera_alive = 1, .camera_type = 17, .camera_raw = 0x3800, .owner_ptr = 0x5600,
        .authoritative_camera = camera, .owner_target_group = 83, .camera_mode = 2, .initial_main_camera = camera};
    f.words[0x14 / 4] = 512;
    f.words[0x18 / 4] = 448;
    f.words[0xe0 / 4] = 1;
    f.words[0x140 / 4] = 0x6000;
    f.words[0x144 / 4] = 0x7000;
    hud_owner = &f;
    const HudCallbacks hud = {hud_probe, no_layer, no_set, no_chain, no_packet, no_reg, no_packet};
    const MenuFinishCallbacks calls = {
        .user = &f, .decision = {&f, read_evidence, NULL, NULL}, .hud = &hud, .current = current,
        .draw_view = draw_view, .finish_view = finish_view, .drain_view = drain_view,
        .draw_fullscreen = draw_fullscreen, .late_packets = late, .finish_outer = outer,
        .copy_proof = copy_proof, .copy = copy, .submission = declare, .submit = submit
    };
    for (unsigned frame = 1; frame <= 3; ++frame) {
        f.evidence.frame_id = frame;
        f.evidence.identity_gen = 20 + frame;
        f.evidence.pause_flags = frame == 2;
        f.context[0] = frame == 3 ? 2 : 1;
        f.context[1] = reuse_context ? f.context[0] : 3 - f.context[0];
        const MenuFinishStatus result = menu_finish_slots_begin(&f.slots, &f.owner, frame, camera, 0, &calls, NULL, owns);
        if (frame == 3 && fault) {
            assert(result == MENU_FINISH_BUILD_FAILED && f.active == 1);
            assert(f.owner.hud.attempted_frame == 3 && f.owner.hud.attempted_views == 1);
            assert(f.submitted.frame_id == 2 && f.owner.handoff.phase == MCH_PENDING_COPY && f.owner.busy);
            TRACE(&f, P1, REJECT_1);
            const unsigned reads = f.reads;
            assert(menu_finish_slots_begin(&f.slots, &f.owner, 4, camera, 0, &calls, NULL, owns) == MENU_FINISH_REFUSED);
            assert(f.reads == reads && f.used == 0);
            break;
        }
        assert(result == MENU_FINISH_MORE);
        event(&f, UI);
        assert(menu_finish_slots_next(&f.slots, frame, MENU_SLOT_LATE) == MENU_FINISH_MORE);
        assert(menu_finish_slots_next(&f.slots, frame, MENU_SLOT_COPY) == MENU_FINISH_MORE);
        assert(menu_finish_slots_next(&f.slots, frame, MENU_SLOT_SUBMIT) == MENU_FINISH_OK);
        if (frame == 1) TRACE(&f, P1, P2, UI, LATE, SUBMIT);
        if (frame == 2) TRACE(&f, FULL, UI, LATE, OUTER, COPY, SUBMIT);
        if (frame == 3) TRACE(&f, P1, P2, UI, LATE, COPY, SUBMIT);
    }
    hud_owner = NULL;
}

int main(void)
{
    run(INTACT, 0);
    run(INTACT, 1);
    run(DROPPED_FRAME, 1);
    run(STALE_FRAME, 1);
    puts("split-setup: independent packets, split/pause/re-entry, and two terminal P2 holds passed");
    return 0;
}
