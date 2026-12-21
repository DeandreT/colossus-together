/* SPDX-License-Identifier: MIT */
#include "hud_packet.h"
#include "hud_extra_restore.h"

#include <math.h>

typedef struct { uint64_t id, value; } HudTestRegister;
typedef struct { HudTestRegister data[23]; unsigned count; } HudTestStream;
typedef struct { HudVitals vitals; unsigned hp, grip, ready; } HudTestCase;
typedef struct {
    Fixture base;
    HudTestCase cases[2];
    HudTestStream expect;
    HudPacketWriter writer;
    _Alignas(16) uint8_t backing[26 * HUD_PACKET_QWORD_BYTES];
    unsigned caps[2], regs[2], snapshots[2], chains[2], packets[2], refuse;
    const unsigned *contexts;
    const HudExtraShadow *const *shadows;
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
    hud_test_tag_clear(f->backing + 16);
    chain(address);
}

static void hud_test_begin(void)
{
    HudTestFixture *f = (HudTestFixture *)drawing;
    assert(f->chains[f->base.words[0x14c / 4]] == 1);
    begin();
    hud_packet_begin(&f->writer);
}

static void hud_test_reg(uint64_t id, uint64_t value)
{
    HudTestFixture *f = (HudTestFixture *)drawing;
    const unsigned view = f->base.words[0x14c / 4];
    const unsigned i = f->regs[view]++;
    reg(id, value);
    assert(i < f->expect.count && id == f->expect.data[i].id && value == f->expect.data[i].value);
    hud_packet_reg(&f->writer, id, value);
}

static void hud_test_end(void)
{
    HudTestFixture *f = (HudTestFixture *)drawing;
    hud_packet_end(&f->writer);
    end();
}

static int hud_test_draw(void *user, const LateHudFrame *frame, uint32_t incoming,
                         uint32_t view, LateHudView *out)
{
    HudTestFixture *f = user;
    assert(draw_view(user, frame, incoming, view, out));
    assert(out->origin == LATE_HUD_ORIGIN_LOCAL && f->base.words[0x14 / 4] == 512 &&
           f->base.words[0x18 / 4] == 448);
    uint8_t *packet = f->backing + 16;
    memset(packet + 16, 0xa5, sizeof f->backing - 32);
    f->expect = hud_test_expected(view, f->cases[view].hp, f->cases[view].grip);
    const unsigned capacity = view == 1 && f->refuse ? f->expect.count : f->expect.count + 1;
    f->caps[view] = capacity;
    /* Reuse the buffer only after the previous view's CPU reader is done. */
    hud_packet_prepare(&f->writer, packet, capacity, view, dc[view][0x60 / 4], dc[view][0x64 / 4]);
    hud_test_tag_clear(packet);
    return 1;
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
    const HudTestRegister expected[] = {
        {0x46u + context, saved->test}, {0x41u + context, saved->alpha},
        {0x46, saved->colclamp}, {0x00, saved->effective_prim},
        {0x01, saved->rgbaq}, {0x1a, saved->prmodecont},
    };
    for (unsigned i = 0; i < words; ++i) {
        const uint8_t *entry = restore + i * HUD_PACKET_QWORD_BYTES;
        hud_test_bytes(entry, expected[i].value);
        hud_test_bytes(entry + 8, expected[i].id); /* No PRMODE or draw kick. */
    }
    hud_test_canary(area, 0, HUD_PACKET_QWORD_BYTES);
    hud_test_canary(area, (1 + words) * HUD_PACKET_QWORD_BYTES, sizeof area);
    return 1;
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
    hud_test_tag_clear(packet);
    if (f->contexts && !hide) hud_test_payload(packet, &f->expect);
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
        HudTestStream expected = f->expect;
        if (context == 2u) {
            expected.data[0].id = 0x48;     /* TEST_2 */
            expected.data[3].id = 0x43;     /* ALPHA_2 */
            expected.data[4].value = 0x246; /* PRIM.CTXT */
        }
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

static void hud_test_group(HudTestCase p1, HudTestCase p2, unsigned refuse,
                           const unsigned contexts[2], const HudExtraShadow *const shadows[2],
                           int expect_hold)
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
    for (unsigned view = 0; view < 2; ++view) {
        dc[view][0x60 / 4] = offsets[view][0];
        dc[view][0x64 / 4] = offsets[view][1];
    }
}
