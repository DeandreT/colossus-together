/* SPDX-License-Identifier: MIT */
#include "hud_packet.h"
#include "hud_extra_restore.h"
#include "hud_ct32.h"
#include "hud_target_group.h"

#include <math.h>

typedef struct { uint64_t id, value; } HudTestRegister;
typedef struct { HudTestRegister data[23]; unsigned count; } HudTestStream;
typedef struct { HudVitals vitals; unsigned hp, grip, ready; } HudTestCase;
enum HudCt32Test {
    CT32_OFF, CT32_VALID, CT32_SHORT, CT32_NO_PROOF, CT32_OFFSET, CT32_SHADOW,
    TARGET_VALID, TARGET_SHORT, TARGET_STALE, TARGET_WRONG_CONTEXT,
};
enum { HUD_TEST_TARGET_BYTES = (HUD_TARGET_GROUP_MAX_QWORDS + 2) * HUD_PACKET_QWORD_BYTES };
typedef struct {
    Fixture base;
    HudTestCase cases[2];
    HudTestStream expect;
    HudPacketWriter writer;
    _Alignas(16) uint8_t backing[(HUD_CT32_MAX_QWORDS + 2) * HUD_PACKET_QWORD_BYTES];
    HudTargetGroup target;
    _Alignas(16) uint8_t target_bytes[2][HUD_TEST_TARGET_BYTES];
    uint8_t first_target[HUD_TEST_TARGET_BYTES];
    unsigned caps[2], regs[2], snapshots[2], chains[2], packets[2], refuse;
    const unsigned *contexts;
    const HudExtraShadow *const *shadows;
    enum HudCt32Test ct32;
} HudTestFixture;

static void hud_test_add(HudTestStream *s, uint64_t id, uint64_t value)
{
    assert(s->count < sizeof s->data / sizeof s->data[0]);
    s->data[s->count++] = (HudTestRegister){id, value};
}

static uint64_t hud_test_coordinate(unsigned view, unsigned x, unsigned y)
{
    const uint32_t *words = dc[view];
    return ((words[0x60 / 4] + x * 16u) % 65536u) +
           UINT64_C(65536) * ((words[0x64 / 4] + y * 16u) % 65536u);
}

static void hud_test_box(HudTestStream *s, unsigned view, unsigned x, unsigned y,
                         unsigned w, unsigned h, uint32_t color)
{
    if (w == 0) return;
    assert(x < x + w && x + w <= 136 && y >= 200 && y + h <= 217);
    hud_test_add(s, 1, UINT64_C(0x3f80000000000000) + color);
    hud_test_add(s, 5, hud_test_coordinate(view, x, y));
    hud_test_add(s, 5, hud_test_coordinate(view, x + w, y + h));
}

static HudTestStream hud_test_expected(unsigned view, unsigned hp, unsigned grip)
{
    HudTestStream s = {0};
    hud_test_add(&s, 0x47, 0);
    hud_test_add(&s, 0x1a, 1);
    hud_test_add(&s, 0x46, 1);
    hud_test_add(&s, 0x42, 0x44);
    hud_test_add(&s, 0, 0x46);
    hud_test_box(&s, view, 16, 200, 120, 7, 0x40181818);
    hud_test_box(&s, view, 16, 210, 120, 7, 0x40181818);
    hud_test_box(&s, view, 16, 200, hp, 7, 0x8030cf40);
    hud_test_box(&s, view, 16, 210, grip, 7, 0x802090ff);
    hud_test_box(&s, view, 7, 200, 3, 17, 0x80ffffff);
    if (view) hud_test_box(&s, view, 12, 200, 2, 17, 0x80ffffff);
    return s;
}

static void hud_test_bytes(const uint8_t *p, uint64_t word)
{
    for (unsigned i = 0; i < 8; ++i) assert(p[i] == (uint8_t)(word >> (i * 8)));
}

static void hud_test_tag_clear(const uint8_t *p)
{
    hud_test_bytes(p, 0);
    hud_test_bytes(p + 8, 0);
}

static void hud_test_payload(const uint8_t *p, const HudTestStream *s)
{
    for (unsigned i = 0; i < s->count; ++i) {
        p += 16;
        hud_test_bytes(p, s->data[i].value);
        hud_test_bytes(p + 8, s->data[i].id);
    }
}

static void hud_test_validate(const uint8_t *p, unsigned n, const HudTestStream *s)
{
    assert(n == s->count + 1);
    hud_test_bytes(p, UINT64_C(0x1000000000008000) + s->count);
    hud_test_bytes(p + 8, 14);
    hud_test_payload(p, s);
}

static void hud_test_canary(const uint8_t *area, unsigned from, unsigned to)
{
    for (unsigned i = from; i < to; ++i) assert(area[i] == 0xa5);
}

static int hud_test_snapshot(uint32_t actor, HudVitals *out)
{
    HudTestFixture *f = (HudTestFixture *)drawing;
    const unsigned view = f->base.words[0x14c / 4];
    assert(view < 2 && !f->snapshots[view]++);
    if (!snapshot(actor, out) || !f->cases[view].ready) return 0;
    *out = f->cases[view].vitals;
    return 1;
}

static void hud_test_chain(uint32_t address)
{
    HudTestFixture *f = (HudTestFixture *)drawing;
    const unsigned view = f->base.words[0x14c / 4];
    const unsigned step = f->chains[view]++;
    assert(step < 2 && f->regs[view] == (step ? f->expect.count : 0u));
    if (f->ct32 >= TARGET_VALID) {
        hud_test_tag_clear(f->target_bytes[view] + 16);
        hud_target_group_chain(&f->target, address);
    } else {
        hud_test_tag_clear(f->backing + 16);
    }
    chain(address);
}

static void hud_test_begin(void)
{
    HudTestFixture *f = (HudTestFixture *)drawing;
    assert(f->chains[f->base.words[0x14c / 4]] == 1);
    begin();
    if (f->ct32 >= TARGET_VALID) hud_target_group_begin(&f->target);
    else hud_packet_begin(&f->writer);
}

static void hud_test_reg(uint64_t id, uint64_t value)
{
    HudTestFixture *f = (HudTestFixture *)drawing;
    const unsigned view = f->base.words[0x14c / 4];
    const unsigned i = f->regs[view]++;
    reg(id, value);
    assert(i < f->expect.count && id == f->expect.data[i].id && value == f->expect.data[i].value);
    if (f->ct32 >= TARGET_VALID) hud_target_group_reg(&f->target, id, value);
    else hud_packet_reg(&f->writer, id, value);
}

static void hud_test_end(void)
{
    HudTestFixture *f = (HudTestFixture *)drawing;
    if (f->ct32 >= TARGET_VALID) hud_target_group_end(&f->target);
    else hud_packet_end(&f->writer);
    end();
}

static int hud_test_draw(void *user, const LateHudFrame *frame, uint32_t incoming,
                         uint32_t view, LateHudView *out)
{
    HudTestFixture *f = user;
    assert(draw_view(user, frame, incoming, view, out));
    assert(out->origin == LATE_HUD_ORIGIN_LOCAL && f->base.words[0x14 / 4] == 512 &&
           f->base.words[0x18 / 4] == 448);
    f->expect = hud_test_expected(view, f->cases[view].hp, f->cases[view].grip);
    if (f->ct32 >= TARGET_VALID) {
        uint8_t *area = f->target_bytes[view];
        const unsigned capacity = f->expect.count + 1 + HUD_CT32_EXTRA_QWORDS + 8 -
                                  (view == 1 && f->ct32 == TARGET_SHORT);
        f->caps[view] = capacity;
        memset(area, 0xa5, sizeof f->target_bytes[view]);
        assert(hud_target_group_prepare(&f->target, area + 16, capacity, out,
                                        dc[view][0x60 / 4], dc[view][0x64 / 4]));
        return 1;
    }
    uint8_t *packet = f->backing + 16;
    memset(packet + 16, 0xa5, sizeof f->backing - 32);
    unsigned capacity = f->expect.count + 1;
    if (f->ct32) capacity += HUD_CT32_EXTRA_QWORDS;
    if (view == 1 && (f->refuse || f->ct32 == CT32_SHORT)) --capacity;
    f->caps[view] = capacity;
    /* Reuse the buffer only after the previous view's CPU reader is done. */
    hud_packet_prepare(&f->writer, packet, capacity, view, dc[view][0x60 / 4], dc[view][0x64 / 4]);
    hud_test_tag_clear(packet);
    return 1;
}

static void hud_test_restore_words(const uint8_t *restore, unsigned context, const HudExtraShadow *saved)
{
    const HudTestRegister expected[] = {
        {0x46u + context, saved->test}, {0x41u + context, saved->alpha},
        {0x46, saved->colclamp}, {0x00, saved->effective_prim},
        {0x01, saved->rgbaq}, {0x1a, saved->prmodecont},
    };
    for (unsigned i = 0; i < HUD_EXTRA_RESTORE_QWORDS; ++i) {
        const uint8_t *entry = restore + i * HUD_PACKET_QWORD_BYTES;
        hud_test_bytes(entry, expected[i].value);
        hud_test_bytes(entry + 8, expected[i].id); /* No PRMODE or draw kick. */
    }
}

static int hud_test_restore(const HudTestFixture *f, unsigned view, unsigned context)
{
    _Alignas(16) uint8_t area[(HUD_EXTRA_RESTORE_QWORDS + 2) * HUD_PACKET_QWORD_BYTES];
    uint8_t *restore = area + HUD_PACKET_QWORD_BYTES;
    const HudExtraShadow *saved = f->shadows[view];
    memset(area, 0xa5, sizeof area);
    const unsigned words = hud_extra_restore(restore, HUD_EXTRA_RESTORE_QWORDS, context, saved);
    if (!words) {
        hud_test_canary(area, 0, sizeof area);
        return 0;
    }
    assert(words == HUD_EXTRA_RESTORE_QWORDS && saved);
    /* The HUD established AC=1; the restore must keep it through PRIM. */
    hud_test_bytes(f->backing + 3 * HUD_PACKET_QWORD_BYTES, 1);
    hud_test_restore_words(restore, context, saved);
    hud_test_canary(area, 0, HUD_PACKET_QWORD_BYTES);
    hud_test_canary(area, (1 + words) * HUD_PACKET_QWORD_BYTES, sizeof area);
    return 1;
}

static HudTestStream hud_test_selected(HudTestStream expected, unsigned context)
{
    if (context == 2) {
        expected.data[0].id = 0x48;     /* TEST_2 */
        expected.data[3].id = 0x43;     /* ALPHA_2 */
        expected.data[4].value = 0x246; /* PRIM.CTXT */
    }
    return expected;
}

static int hud_test_ct32_drain(HudTestFixture *f, unsigned index, unsigned context, int hide)
{
    const enum HudCt32Test defect = index == 1 ? f->ct32 : CT32_VALID;
    const uint8_t *packet = f->backing + 16;
    const HudTestStream expected = hud_test_selected(f->expect, context);
    const unsigned legacy = expected.count + 1;
    HudExtraShadow saved = {
        .test = 0x50001, .alpha = UINT64_C(0x2000000064), .colclamp = 0,
        .effective_prim = context == 1 ? 0x206 : 0x006, .prmodecont = 0,
        .rgbaq = UINT64_C(0x4020000011223344), .context = context,
    };
    HudCt32Proof proof = {&saved, context, 1, index ? 3u : 2u,
                         dc[index][0x60 / 4], dc[index][0x64 / 4]};
    if (defect == CT32_OFFSET) ++proof.offset_x;
    if (defect == CT32_SHADOW) saved.context = 3 - context;
    const int words = hud_ct32_take(&f->writer, hide || defect == CT32_NO_PROOF ? NULL : &proof);
    if (hide) {
        assert(words == 0);
        hud_test_tag_clear(packet);
    } else if (defect != CT32_VALID) {
        assert(words == -1);
        hud_test_tag_clear(packet);
        if (defect == CT32_SHORT) assert(legacy == 24 && f->caps[index] == 33);
        /* These faults occur after the legacy payload was accepted privately. */
        hud_test_payload(packet, defect == CT32_SHORT || defect == CT32_SHADOW ? &expected : &f->expect);
        hud_test_canary(f->backing, 16 * (1 + legacy), sizeof f->backing);
    } else {
        assert(words == (int)legacy + 10);
        hud_test_bytes(packet, UINT64_C(0x1000000000008000) + (unsigned)words - 1);
        hud_test_bytes(packet + 8, 0x0e);
        hud_test_bytes(packet + 16, 0);
        hud_test_bytes(packet + 24, 0x49);
        hud_test_bytes(packet + 32, 0);
        hud_test_bytes(packet + 40, 0x22);
        hud_test_payload(packet + 32, &expected);
        const uint8_t *tail = packet + (legacy + 2u) * 16;
        hud_test_bytes(tail, proof.pabe);
        hud_test_bytes(tail + 8, 0x49);
        hud_test_bytes(tail + 16, proof.scanmsk);
        hud_test_bytes(tail + 24, 0x22);
        hud_test_restore_words(tail + 32, context, &saved);
        f->packets[index] = (unsigned)words; /* Still private until the pass can submit. */
    }
    uint8_t before[sizeof f->backing];
    memcpy(before, f->backing, sizeof before);
    assert(hud_ct32_take(&f->writer, &proof) == -1);
    assert(hud_packet_take(&f->writer) == -1);
    assert(memcmp(before, f->backing, sizeof before) == 0);
    return words >= 0;
}

static int hud_test_target_drain(HudTestFixture *f, const LateHudView *view,
                                 unsigned context, int hide)
{
    const unsigned index = view->view;
    const enum HudCt32Test fault = index ? f->ct32 : TARGET_VALID;
    const HudTargetBinding binding = {view->frame_id, view->identity_gen, index, view->actor, view->dc};
    const HudExtraShadow shadow = {
        .test = 0x60021, .alpha = UINT64_C(0x3000000064), .colclamp = 0,
        .effective_prim = context == 1 ? 0x206 : 0x006, .prmodecont = 0,
        .rgbaq = index ? UINT64_C(0xbf00000011223344) : UINT64_C(0x4000000044332211),
        .context = context,
    };
    HudTargetProof proof = {
        binding, {&shadow, context, 1, 2 + index, dc[index][0x60 / 4], dc[index][0x64 / 4]},
        {40, 96}, {240, 360},
    };
    HudSavedTargets saved = {
        .binding = binding, .context = context,
        .frame = UINT64_C(0x5500aa00000a0180) + index,
        .zbuf = UINT64_C(0x1000001c0) + index,
        .xyoffset = UINT64_C(0x443300001188) + index,
        .scissor = UINT64_C(0x00c8000b01e00009),
    };
    if (fault == TARGET_STALE) --proof.binding.frame_id;
    if (fault == TARGET_WRONG_CONTEXT) saved.context = 3 - context;
    const uint8_t *area = f->target_bytes[index];
    const uint8_t *packet = area + 16;
    hud_test_tag_clear(packet);
    hud_test_tag_clear(packet + 64);
    if (!hide) hud_test_payload(packet + 64, &f->expect);
    const int words = hud_target_group_take(&f->target, view, hide ? NULL : &proof,
                                            hide ? NULL : &saved);
    if (hide || fault != TARGET_VALID) {
        assert(words == (hide ? 0 : -1));
        if (fault == TARGET_SHORT) {
            assert(index == 1 && f->caps[index] == 41);
            /* The inner CT32 take encoded its prefix before the outer hold. */
            hud_test_bytes(packet + 88, 0x49);
            hud_test_bytes(packet + 104, 0x22);
        }
        hud_test_tag_clear(packet);
        hud_test_tag_clear(packet + 64);
        hud_test_canary(area, 32, 80); /* No outer setup on a skip or hold. */
        if (hide) hud_test_canary(area, 96, sizeof f->target_bytes[index]);
    } else {
        const HudTestStream expected = hud_test_selected(f->expect, context);
        const unsigned bank = context - 1;
        const unsigned total = expected.count + 19;
        assert(words == (int)total && total == f->caps[index]);
        const HudTestRegister setup_words[] = {
            {0x0e, UINT64_C(0x1000000000008000) + total - 1},
            {0x4c + bank, UINT64_C(0xff00000000080000) + proof.color_page[index]},
            {0x4e + bank, UINT64_C(0x100000000) + proof.depth_page[index]},
            {0x18 + bank, ((uint64_t)proof.hud.offset_y << 32) | proof.hud.offset_x},
            {0x40 + bank, UINT64_C(0x00df000001ff0000)},
            {0x49, 0}, {0x22, 0},
        };
        const HudTestRegister restored[] = {
            {0x4c + bank, saved.frame}, {0x4e + bank, saved.zbuf},
            {0x18 + bank, saved.xyoffset}, {0x40 + bank, saved.scissor},
        };
        for (unsigned i = 0; i < sizeof setup_words / sizeof setup_words[0]; ++i) {
            hud_test_bytes(packet + 16 * i, setup_words[i].value);
            hud_test_bytes(packet + 16 * i + 8, setup_words[i].id);
        }
        hud_test_payload(packet + 96, &expected);
        const uint8_t *tail = packet + 16 * (7 + expected.count);
        hud_test_bytes(tail, 1);
        hud_test_bytes(tail + 8, 0x49);
        hud_test_bytes(tail + 16, proof.hud.scanmsk);
        hud_test_bytes(tail + 24, 0x22);
        hud_test_restore_words(tail + 32, context, &shadow);
        for (unsigned i = 0; i < sizeof restored / sizeof restored[0]; ++i) {
            const uint8_t *entry = packet + 16 * (total - 4 + i);
            hud_test_bytes(entry, restored[i].value);
            hud_test_bytes(entry + 8, restored[i].id);
        }
        f->packets[index] = total; /* Remains private until the frame passes. */
    }
    uint8_t before[sizeof f->target_bytes[index]];
    memcpy(before, area, sizeof before);
    assert(hud_target_group_take(&f->target, view, &proof, &saved) == -1);
    assert(memcmp(before, area, sizeof before) == 0);
    if (index) assert(memcmp(f->first_target, f->target_bytes[0], sizeof before) == 0);
    else memcpy(f->first_target, area, sizeof before);
    hud_test_canary(area, 0, 16);
    hud_test_canary(area, 16 * (1 + f->caps[index]), sizeof before);
    assert(drain_view(f, view));
    return words >= 0;
}

static int hud_test_drain(void *user, const LateHudView *view)
{
    HudTestFixture *f = user;
    const unsigned index = view->view;
    const int hide = !f->cases[index].ready ||
                     !isfinite(f->cases[index].vitals.hp) || !isfinite(f->cases[index].vitals.grip);
    const unsigned context = f->contexts ? f->contexts[index] : 1u;
    const int refused = (index == 1 && f->refuse) || (context != 1u && context != 2u);
    const uint8_t *packet = f->backing + 16;
    assert(index < 2 && f->snapshots[index] == 1 && f->base.layer == 7 && !f->base.builder);
    assert(f->chains[index] == (hide ? 0u : 2u));
    if (f->ct32 >= TARGET_VALID) return hud_test_target_drain(f, view, context, hide);
    hud_test_tag_clear(packet);
    if (f->contexts && !hide) hud_test_payload(packet, &f->expect);
    if (f->ct32) {
        const int accepted = hud_test_ct32_drain(f, index, context, hide);
        hud_test_canary(f->backing, 0, 16);
        hud_test_canary(f->backing, 16 * (1 + (hide ? 1 : f->caps[index])), sizeof f->backing);
        assert(drain_view(user, view));
        return accepted;
    }
    const int words = f->contexts ? hud_packet_take_for_context(&f->writer, context) :
                                   hud_packet_take(&f->writer);
    int restored = 1;
    if (hide || refused) {
        assert(words == (hide ? 0 : -1));
        hud_test_tag_clear(packet);
        if (f->contexts && !hide) hud_test_payload(packet, &f->expect);
    } else {
        const HudTestCase c = f->cases[index];
        assert(words == 15 + 3 * ((int)index + !!c.hp + !!c.grip));
        const HudTestStream expected = hud_test_selected(f->expect, context);
        hud_test_validate(packet, (unsigned)words, &expected);
        if (f->shadows) {
            restored = hud_test_restore(f, index, context);
            /* Even a failed restore leaves the once-taken packet private and intact. */
            hud_test_validate(packet, (unsigned)words, &expected);
        }
        if (restored) f->packets[index] = (unsigned)words;
    }
    assert(hud_packet_take(&f->writer) == -1);
    if (f->contexts) assert(hud_packet_take_for_context(&f->writer, 2) == -1);
    assert(f->regs[index] == (hide ? 0u : f->expect.count));
    hud_test_canary(f->backing, 0, 16);
    hud_test_canary(f->backing, 16 * (1 + (hide ? 1 : f->caps[index])), sizeof f->backing);
    assert(drain_view(user, view));
    return words >= 0 && restored;
}

static void hud_test_group_with_ct32(HudTestCase p1, HudTestCase p2, unsigned refuse,
                                    const unsigned contexts[2], const HudExtraShadow *const shadows[2],
                                    int expect_hold, enum HudCt32Test ct32)
{
    HudTestFixture f = {0};
    MenuFinishCallbacks calls = setup(&f.base);
    const HudCallbacks cb = {hud_test_snapshot, get_layer, set_layer, hud_test_chain,
                             hud_test_begin, hud_test_reg, hud_test_end};
    calls.hud = &cb;
    calls.draw_view = hud_test_draw;
    calls.drain_view = hud_test_drain;
    f.base.words[0x14 / 4] = 512;
    f.base.evidence.frame_id = 1;
    f.cases[0] = p1;
    f.cases[1] = p2;
    f.refuse = refuse;
    f.contexts = contexts;
    f.shadows = shadows;
    f.ct32 = ct32;
    memset(f.backing, 0xa5, sizeof f.backing);
    const MenuFinishStatus result = menu_finish_frame(&f.base.state, 1, camera, 0, &calls);
    assert(f.base.state.hud.attempted_frame == 1 && f.base.state.hud.attempted_views == 3);
    if (expect_hold) {
        TRACE(&f.base, SPLIT_EVENTS);
        assert(result == MENU_FINISH_BUILD_FAILED && !f.base.submitted.submission_id &&
               f.base.state.handoff.phase == MCH_EMPTY && f.packets[0] && !f.packets[1]);
        assert(menu_finish_frame(&f.base.state, 2, camera, 0, &calls) == MENU_FINISH_REFUSED);
    } else {
        TRACE(&f.base, SPLIT_EVENTS, LATE, SUBMIT);
        assert(result == MENU_FINISH_OK && f.base.submitted.frame_id == 1 &&
               f.base.state.handoff.phase == MCH_PENDING_COPY);
    }
}

static void hud_test_group(HudTestCase p1, HudTestCase p2, unsigned refuse,
                           const unsigned contexts[2], const HudExtraShadow *const shadows[2],
                           int expect_hold)
{
    hud_test_group_with_ct32(p1, p2, refuse, contexts, shadows, expect_hold, CT32_OFF);
}

static void hud_test_frame(HudTestCase p1, HudTestCase p2, unsigned refuse,
                           const unsigned contexts[2], int expect_hold)
{
    hud_test_group(p1, p2, refuse, contexts, NULL, expect_hold);
}

enum HudTestDefect {
    HUD_TEST_OMIT_TICK, HUD_TEST_OMIT_BACKGROUND, HUD_TEST_TRUNCATED, HUD_TEST_CORRUPT,
    HUD_TEST_OVERFLOW, HUD_TEST_NO_END, HUD_TEST_UNALIGNED
};

static void hud_test_reject(enum HudTestDefect defect)
{
    _Alignas(16) uint8_t area[27 * HUD_PACKET_QWORD_BYTES];
    uint8_t *p = area + 16;
    const unsigned capacity = 25;
    HudPacketWriter w;
    const HudTestStream s = hud_test_expected(1, 30, 90);
    memset(area, 0xa5, sizeof area);
    hud_packet_prepare(&w, p + (defect == HUD_TEST_UNALIGNED), capacity, 1,
                       dc[1][0x60 / 4], dc[1][0x64 / 4]);
    hud_packet_begin(&w);
    for (unsigned i = 0; i < s.count; ++i) {
        if (defect == HUD_TEST_OMIT_TICK && i >= s.count - 3) continue;
        if (defect == HUD_TEST_OMIT_BACKGROUND && i >= 5 && i < 8) continue;
        if (defect == HUD_TEST_TRUNCATED && i == s.count - 1) break;
        hud_packet_reg(&w, s.data[i].id, s.data[i].value ^ (defect == HUD_TEST_CORRUPT && i == 7 ? 1u : 0u));
    }
    if (defect == HUD_TEST_OVERFLOW) hud_packet_reg(&w, 5, 0);
    if (defect != HUD_TEST_NO_END) hud_packet_end(&w);
    assert(hud_packet_take(&w) == -1 && hud_packet_take(&w) == -1);
    hud_test_canary(area, 0, 16);
    hud_test_canary(area, 16 * (1 + HUD_PACKET_MAX_QWORDS), sizeof area);
    if (defect != HUD_TEST_UNALIGNED) hud_test_tag_clear(p);
    else hud_test_canary(area, 16, sizeof area);
}

static void hud_test_reject_substituted(unsigned context)
{
    _Alignas(16) uint8_t area[HUD_PACKET_MAX_QWORDS * HUD_PACKET_QWORD_BYTES];
    uint8_t before[sizeof area];
    HudPacketWriter writer;
    HudTestStream substituted = hud_test_expected(1, 30, 90);
    substituted.data[0].id = 0x48;
    substituted.data[3].id = 0x43;
    substituted.data[4].value = 0x246;
    memset(area, 0xa5, sizeof area);
    hud_packet_prepare(&writer, area, HUD_PACKET_MAX_QWORDS, 1,
                       dc[1][0x60 / 4], dc[1][0x64 / 4]);
    hud_packet_begin(&writer);
    for (unsigned i = 0; i < substituted.count; ++i)
        hud_packet_reg(&writer, substituted.data[i].id, substituted.data[i].value);
    hud_packet_end(&writer);
    memcpy(before, area, sizeof before);
    assert(hud_packet_take_for_context(&writer, context) == -1);
    assert(hud_packet_take(&writer) == -1);
    assert(memcmp(before, area, sizeof before) == 0);
    hud_test_tag_clear(area);
}

static void hud_test_restore_cases(HudTestCase ready, HudTestCase missing)
{
    const unsigned c12[] = {1, 2}, c21[] = {2, 1};
    const uint64_t raw[] = {0x006, 0x206};
    HudExtraShadow saved[] = {
        {0x50001, UINT64_C(0x2000000064), 0, 0, 0, UINT64_C(0x4000000011223344), 1},
        {0x60027, UINT64_C(0x1000000064), 0, 0, 0, UINT64_C(0x3f00000055667788), 2},
    };
    /* AC=0 keeps the primitive bits from raw PRIM and attributes from PRMODE. */
    saved[0].effective_prim = (raw[0] & 7u) | 0x200u;
    saved[1].effective_prim = raw[1] & 7u;
    assert(saved[0].effective_prim == 0x206 && saved[1].effective_prim == 0x006);
    const HudExtraShadow *shadows[] = {&saved[0], &saved[1]};
    hud_test_group(ready, ready, 0, c12, shadows, 0);

    saved[0].prmodecont = saved[1].prmodecont = 1;
    const HudExtraShadow *reversed[] = {&saved[1], &saved[0]};
    hud_test_group(ready, ready, 0, c21, reversed, 0);
    const HudExtraShadow *unproved[] = {&saved[0], NULL};
    hud_test_group(ready, missing, 0, c12, unproved, 0);
    hud_test_group(ready, ready, 0, c12, unproved, 1);
    const HudExtraShadow *wrong_context[] = {&saved[0], &saved[0]};
    hud_test_group(ready, ready, 0, c12, wrong_context, 1);

    static const uint32_t bad_q[] = {
        0, 0x80000000u, 0x7f800000u, 0xff800000u, 0x7fc00001u, 0xffc00001u,
    };
    for (unsigned i = 0; i < sizeof bad_q / sizeof bad_q[0]; ++i) {
        saved[1].rgbaq = (uint64_t)bad_q[i] << 32;
        hud_test_group(ready, ready, 0, c12, shadows, 1);
    }

    _Alignas(16) uint8_t area[(HUD_EXTRA_RESTORE_QWORDS + 1) * HUD_PACKET_QWORD_BYTES];
    memset(area, 0xa5, sizeof area);
    assert(!hud_extra_restore(area, HUD_EXTRA_RESTORE_QWORDS - 1, 1, &saved[0]));
    assert(!hud_extra_restore(area + 1, HUD_EXTRA_RESTORE_QWORDS, 1, &saved[0]));
    hud_test_canary(area, 0, sizeof area);
    _Alignas(16) union {
        HudExtraShadow shadow;
        uint8_t bytes[HUD_EXTRA_RESTORE_QWORDS * HUD_PACKET_QWORD_BYTES];
    } overlap;
    memset(&overlap, 0xa5, sizeof overlap);
    overlap.shadow = saved[0];
    uint8_t before[sizeof overlap];
    memcpy(before, &overlap, sizeof before);
    assert(!hud_extra_restore(&overlap, HUD_EXTRA_RESTORE_QWORDS, 1, &overlap.shadow));
    assert(memcmp(before, &overlap, sizeof before) == 0);
}

static void hud_packet_cases(void)
{
    const uint32_t offsets[2][2] = {
        {dc[0][0x60 / 4], dc[0][0x64 / 4]}, {dc[1][0x60 / 4], dc[1][0x64 / 4]},
    };
    dc[0][0x60 / 4] = 0x4211;
    dc[0][0x64 / 4] = 0x8420;
    dc[1][0x60 / 4] = 0xffe1;
    dc[1][0x64 / 4] = 0xf800; /* Exercise 16-bit coordinate wrap in both axes. */
    const HudTestCase tests[][2] = {
        {{{128, 128, 0, 128}, 120, 0, 1}, {{0, 128, 128, 128}, 0, 120, 1}},
        {{{0, 128, 0, 128}, 0, 0, 1}, {{1, 128, 1, 128}, 0, 0, 1}},
        {{{1, 128, 128, 128}, 0, 120, 1}, {{128, 128, 1, 128}, 120, 0, 1}},
        {{{2, 128, 256, 128}, 1, 120, 1}, {{256, 128, 2, 128}, 120, 1, 1}},
        {{{32, 128, 96, 128}, 30, 90, 1}, {{96, 128, 32, 128}, 90, 30, 1}},
        {{{256, 128, 2, 128}, 120, 1, 1}, {{2, 128, 256, 128}, 1, 120, 1}},
        {{{128, 128, 128, 128}, 120, 120, 1}, {{128, 128, 128, 128}, 120, 120, 1}},
        {{{128, 128, 128, 128}, 0, 0, 0}, {{NAN, 128, 128, 128}, 0, 0, 1}},
        {{{128, 128, INFINITY, 128}, 0, 0, 1}, {{128, 128, 128, 128}, 0, 0, 0}},
    };
    for (unsigned i = 0; i < sizeof tests / sizeof tests[0]; ++i)
        hud_test_frame(tests[i][0], tests[i][1], 0, NULL, 0);
    hud_test_frame(tests[0][0], tests[0][1], 1, NULL, 1);
    for (enum HudTestDefect defect = HUD_TEST_OMIT_TICK; defect <= HUD_TEST_UNALIGNED; ++defect)
        hud_test_reject(defect);
    hud_test_frame(tests[6][0], tests[6][1], 0, (const unsigned[]){1, 2}, 0);
    hud_test_frame(tests[4][0], tests[4][1], 0, (const unsigned[]){2, 1}, 0);
    hud_test_frame(tests[7][0], tests[8][1], 0, (const unsigned[]){0, 3}, 0);
    hud_test_frame(tests[6][0], tests[6][1], 0, (const unsigned[]){2, 0}, 1);
    hud_test_frame(tests[6][0], tests[6][1], 0, (const unsigned[]){1, 3}, 1);
    hud_test_reject_substituted(1);
    hud_test_reject_substituted(2);
    hud_test_restore_cases(tests[6][0], tests[8][1]);
    const unsigned c12[] = {1, 2}, c21[] = {2, 1};
    hud_test_group_with_ct32(tests[4][0], tests[4][1], 0, c21, NULL, 0, CT32_VALID);
    hud_test_group_with_ct32(tests[1][0], tests[1][1], 0, c12, NULL, 0, CT32_VALID);
    hud_test_group_with_ct32(tests[0][0], tests[0][1], 0, c21, NULL, 0, CT32_VALID);
    hud_test_group_with_ct32(tests[7][0], tests[8][1], 0, c12, NULL, 0, CT32_VALID);
    for (enum HudCt32Test defect = CT32_SHORT; defect <= CT32_SHADOW; ++defect)
        hud_test_group_with_ct32(tests[6][0], tests[6][1], 0, c12, NULL, 1, defect);
    hud_test_group_with_ct32(tests[1][0], tests[1][1], 0, c12, NULL, 0, TARGET_VALID);
    hud_test_group_with_ct32(tests[0][0], tests[0][1], 0, c21, NULL, 0, TARGET_VALID);
    hud_test_group_with_ct32(tests[4][0], tests[4][1], 0, c21, NULL, 0, TARGET_VALID);
    hud_test_group_with_ct32(tests[4][0], tests[8][1], 0, c12, NULL, 0, TARGET_VALID);
    for (enum HudCt32Test defect = TARGET_SHORT; defect <= TARGET_WRONG_CONTEXT; ++defect)
        hud_test_group_with_ct32(tests[6][0], tests[6][1], 0, c12, NULL, 1, defect);
    for (unsigned view = 0; view < 2; ++view) {
        dc[view][0x60 / 4] = offsets[view][0];
        dc[view][0x64 / 4] = offsets[view][1];
    }
}
