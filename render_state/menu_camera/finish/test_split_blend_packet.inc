/* SPDX-License-Identifier: MIT */
#include "split_blend_packet.h"
#include "blend_extra_restore.h"
#include "split_blend_group.h"
#include <stddef.h>

static uint64_t blend_get_word(const uint8_t *bytes)
{
    uint64_t word = 0;
    for (unsigned i = 8; i; --i) {
        word <<= 8;
        word |= bytes[i - 1];
    }
    return word;
}

static void check_words(const uint8_t *bytes, const uint64_t *addr, const uint64_t *data, unsigned count)
{
    for (unsigned i = 0; i < count; ++i) {
        assert(blend_get_word(bytes + 16 * i) == data[i]);
        assert(blend_get_word(bytes + 16 * i + 8) == addr[i]);
    }
}

static void blend_check_prefix(const uint8_t *bytes, uint32_t color_page, uint32_t depth_page, uint64_t tag)
{
    /* Full independent data/address expectations, including zero/reserved bits.
     * Word 0 is a packed GIF tag, with no leading DMA tag. */
    static const uint64_t addr[] = {
        0x0e, 0x4c, 0x4e, 0x18, 0x47, 0x1a, 0x46, 0x49, 0x4a, 0x45,
        0x22, 0x42, 0x14, 0x00, 0x01,
    };
    const uint64_t data[] = {
        tag,
        UINT64_C(0xff00000000080000) + color_page, UINT64_C(0x100000000) + depth_page,
        UINT64_C(0x800000008000), UINT64_C(0x30000), 1, 1, 0, 0, 0, 0,
        UINT64_C(0x4000000064), 1, UINT64_C(0x156), UINT64_C(0x3f80000080808080),
    };
    assert(sizeof addr == sizeof data && sizeof addr == 15 * sizeof addr[0]);
    check_words(bytes, addr, data, 15);
}

static void blend_check_words(const SplitBlendPacket *packet, uint32_t color_page,
                              uint32_t depth_page, uint32_t half_page)
{
    static const uint64_t addr[] = {
        0x06, 0x08, 0x40, 0x03, 0x05, 0x03, 0x05,
        0x06, 0x08, 0x40, 0x03, 0x05, 0x03, 0x05,
    };
    const uint64_t data[] = {
        UINT64_C(0x9e4020000) + 32u * half_page,
        UINT64_C(0x1fc007fc00a), UINT64_C(0x007f000001ff0000),
        UINT64_C(0x00040004), UINT64_C(0x80008000), UINT64_C(0x08042004), UINT64_C(0x8800a000),
        UINT64_C(0x9e4020300) + 32u * half_page,
        UINT64_C(0x1fc207fc00a), UINT64_C(0x00df008001ff0000),
        UINT64_C(0x02040004), UINT64_C(0x88008000), UINT64_C(0x08042004), UINT64_C(0x8e00a000),
    };
    assert(sizeof *packet == 464 && ((uintptr_t)packet & 15u) == 0);
    assert(sizeof addr == 14 * sizeof addr[0] && sizeof data == sizeof addr);
    blend_check_prefix(packet->bytes, color_page, depth_page, UINT64_C(0x100000000000801c));
    check_words(packet->bytes + 15 * 16, addr, data, 14);
}

/* Observe only the real HUD packets of the prior frame in the HUD test.
 * This measures geometry; it does not produce the overlay classification. */
static struct { CsFootprint rects[6]; unsigned vertices; } blend_prior_hud[VH_VIEWS];

static void blend_observe_hud(uint64_t id, uint64_t value)
{
    reg(id, value);
    if (drawing->evidence.frame_id != 1 || id != 5) return; /* XYZ2 */
    const uint32_t view = drawing->words[0x14c / 4];
    assert(view < VH_VIEWS && drawing->words[0x14 / 4] == 512 &&
           drawing->words[0x18 / 4] == 448 && drawing->words[0xe0 / 4] == 1);
    const uint32_t x = (uint32_t)value & 0xffffu, y = (uint32_t)(value >> 16) & 0xffffu;
    const uint32_t ox = dc[view][0x60 / 4] & 0xffffu, oy = dc[view][0x64 / 4] & 0xffffu;
    assert(x >= ox && y >= oy && !((x - ox) & 15u) && !((y - oy) & 15u));
    const unsigned i = blend_prior_hud[view].vertices++;
    assert(i < 12);
    CsFootprint *rect = &blend_prior_hud[view].rects[i / 2];
    if (i & 1u) {
        rect->x1 = (x - ox) / 16u;
        rect->y1 = (y - oy) / 16u;
    } else {
        rect->x0 = (x - ox) / 16u;
        rect->y0 = (y - oy) / 16u;
    }
}

static void blend_check_hud_words(const SplitBlendHudPacket *packet, uint32_t color_page,
                                  uint32_t depth_page, uint32_t half_page, unsigned view)
{
    static const uint64_t addr[] = {0x06, 0x08, 0x40, 0x03, 0x05, 0x03, 0x05};
    const uint64_t first = UINT64_C(0x9e4020000) + 32u * half_page, second = first + 0x300;
    const uint64_t data[][7] = {
        {first,  UINT64_C(0x1fc007fc00a), UINT64_C(0x007f000001ff0000), 0x00040004, 0x80008000, 0x08042004, 0x8800a000},
        {second, UINT64_C(0x19c207fc00a), UINT64_C(0x00c7008001ff0000), 0x02040004, 0x88008000, 0x06842004, 0x8c80a000},
        {second, UINT64_C(0x1e0687fc88a), UINT64_C(0x00d800c801ff0088), 0x06840884, 0x8c808880, 0x07942004, 0x8d90a000},
        {second, UINT64_C(0x1fc797fc00a), UINT64_C(0x00df00d901ff0000), 0x07940004, 0x8d908000, 0x08042004, 0x8e00a000},
    };
    CsFootprint covered[4];
    assert(sizeof *packet == 688 && ((uintptr_t)packet & 15u) == 0);
    blend_check_prefix(packet->bytes, color_page, depth_page, UINT64_C(0x100000000000802a));
    for (unsigned i = 0; i < 4; ++i) {
        const uint8_t *band = packet->bytes + (15 + 7 * i) * 16;
        check_words(band, addr, data[i], 7);
        const uint64_t scissor = blend_get_word(band + 2 * 16);
        covered[i] = (CsFootprint){scissor & 2047u, (scissor >> 32) & 2047u,
                                    ((scissor >> 16) & 2047u) + 1u, ((scissor >> 48) & 2047u) + 1u};
    }
    unsigned skipped = 0;
    for (unsigned y = 0; y < 224; ++y) {
        for (unsigned x = 0; x < 512; ++x) {
            unsigned hits = 0;
            for (unsigned i = 0; i < 4; ++i)
                hits += x >= covered[i].x0 && x < covered[i].x1 && y >= covered[i].y0 && y < covered[i].y1;
            const int in_hole = x < 136 && y >= 200 && y < 217;
            assert(hits == (in_hole ? 0u : 1u));
            skipped += in_hole;
        }
    }
    assert(skipped == 2312);
    assert(blend_prior_hud[view].vertices == (view ? 12u : 10u));
    for (unsigned i = 0; i < blend_prior_hud[view].vertices / 2; ++i) {
        const CsFootprint r = blend_prior_hud[view].rects[i];
        assert(r.x0 < r.x1 && r.y0 < r.y1 && r.x1 <= 136 && r.y0 >= 200 && r.y1 <= 217);
    }
}

static void blend_refused(const CopiedSplit *candidate, const ViewHistory *history,
                          const LateHudFrame *frame, const LateHudView *view, unsigned previous,
                          const CsReadProof *live, const SplitBlendTargetProof *proof)
{
    const SplitBlendPriorProof prior = {*frame, live->image.content_id, live->view,
                                         LATE_HUD_ORIGIN_LOCAL, SPLIT_BLEND_PRIOR_NO_OVERLAYS};
    SplitBlendPacket packet;
    memset(packet.bytes, 0xa5, sizeof packet.bytes);
    assert(!split_blend_packet_build(candidate, history, frame, view, previous, live, proof, &prior, &packet));
    for (unsigned i = 0; i < sizeof packet.bytes; ++i) assert(packet.bytes[i] == 0xa5);
}

static void blend_prior_refused(const CopiedSplit *candidate, const ViewHistory *history,
                                const LateHudFrame *frame, const LateHudView *view, unsigned previous,
                                const CsReadProof *live, const SplitBlendTargetProof *proof,
                                const SplitBlendPriorProof *prior, int protect_hud)
{
    if (protect_hud) {
        SplitBlendHudPacket packet;
        memset(packet.bytes, 0xa5, sizeof packet.bytes);
        assert(!split_blend_hud_packet_build(candidate, history, frame, view, previous, live, proof, prior, &packet));
        for (unsigned i = 0; i < sizeof packet.bytes; ++i) assert(packet.bytes[i] == 0xa5);
    } else {
        SplitBlendPacket packet;
        memset(packet.bytes, 0xa5, sizeof packet.bytes);
        assert(!split_blend_packet_build(candidate, history, frame, view, previous, live, proof, prior, &packet));
        for (unsigned i = 0; i < sizeof packet.bytes; ++i) assert(packet.bytes[i] == 0xa5);
    }
}

static void blend_check_prior(const CopiedSplit *candidate, const ViewHistory *history,
                              const LateHudFrame *frame, const LateHudView *view, unsigned previous,
                              const CsReadProof *live, const SplitBlendTargetProof *proof,
                              const SplitBlendPriorProof *prior, int protect_hud)
{
    blend_prior_refused(candidate, history, frame, view, previous, live, proof, NULL, protect_hud);
    blend_prior_refused(candidate, history, frame, view, previous, live, proof, prior, !protect_hud);
    enum { UNKNOWN, CONTENT, VIEW_ID, FRAME, IDENTITY, PUBLICATION, ORIGIN, COUNT };
    for (unsigned fault = 0; fault < COUNT; ++fault) {
        SplitBlendPriorProof bad = *prior;
        switch (fault) {
        case UNKNOWN: bad.contents = SPLIT_BLEND_PRIOR_UNKNOWN; break;
        case CONTENT: --bad.content_id; break;
        case VIEW_ID: bad.view ^= 1u; break;
        case FRAME: --bad.frame.frame_id; break;
        case IDENTITY: ++bad.frame.identity_gen; break;
        case PUBLICATION: bad.frame.lifecycle_published = 0; break;
        case ORIGIN: bad.origin = LATE_HUD_ORIGIN_LEGACY; break;
        }
        blend_prior_refused(candidate, history, frame, view, previous, live, proof, &bad, protect_hud);
    }
}

typedef union {
    SplitBlendPacket clean;
    SplitBlendHudPacket protected;
} BlendContextPacket;

static int blend_test_opt_in(const CopiedSplit *candidate, const ViewHistory *history,
                             const LateHudFrame *frame, const LateHudView *view, unsigned previous,
                             const CsReadProof *live, const SplitBlendTargetProof *target,
                             const SplitBlendPriorProof *prior, int protect_hud, BlendContextPacket *out)
{
    if (protect_hud)
        return split_blend_hud_packet_build_for_context(candidate, history, frame, view, previous,
                                                        live, target, prior, &out->protected);
    return split_blend_packet_build_for_context(candidate, history, frame, view, previous,
                                                live, target, prior, &out->clean);
}

static BlendExtraShadow blend_test_shadow(unsigned context)
{
    return (BlendExtraShadow){
        .effective_tex0 = (UINT64_C(2) << 51) | (UINT64_C(5) << 26) | UINT64_C(0x10100),
        .tex1 = 0x200, .clamp = 5, .fba = 1, .pabe = 1, .dthe = 1, .scanmsk = 2,
        .test = 0x30000, .alpha = 0x44, .colclamp = 1,
        .effective_prim = context == 1 ? 0x256 : 0x56,
        .rgbaq = (context == 1 ? UINT64_C(0x3fc00000) : UINT64_C(0x40200000)) << 32 | 0x10203040u,
        .prmodecont = 0, .context = context,
    };
}

static void blend_check_extra_words(const uint8_t *bytes, const BlendExtraShadow *shadow)
{
    const unsigned bank = shadow->context - 1;
    const uint64_t address[] = {
        0x06 + bank, 0x14 + bank, 0x08 + bank, 0x4a + bank, 0x49, 0x45, 0x22,
        0x47 + bank, 0x42 + bank, 0x46, 0x00, 0x01, 0x1a,
    };
    const uint64_t data[] = {
        shadow->effective_tex0, shadow->tex1, shadow->clamp, shadow->fba, shadow->pabe,
        shadow->dthe, shadow->scanmsk, shadow->test, shadow->alpha, shadow->colclamp,
        shadow->effective_prim, shadow->rgbaq, shadow->prmodecont,
    };
    check_words(bytes, address, data, 13);
}

static void blend_test_extra_restore(const uint8_t *packet, unsigned size, unsigned context)
{
    const unsigned bank = context - 1;
    uint64_t live_tex1 = UINT64_MAX, live_ac = UINT64_MAX;
    for (unsigned i = 16; i < size; i += 16) {
        const uint64_t address = blend_get_word(packet + i + 8);
        if (address == 0x14 + bank) live_tex1 = blend_get_word(packet + i);
        if (address == 0x1a) live_ac = blend_get_word(packet + i);
    }
    assert(live_tex1 == 1 && live_ac == 1); /* Blend leaves MTBA=0 and AC=1. */

    const BlendExtraShadow shadow = blend_test_shadow(context);
    _Alignas(16) uint8_t output[15 * 16], untouched[sizeof output];
    memset(untouched, 0xa5, sizeof untouched);
    memcpy(output, untouched, sizeof output);
    assert(blend_extra_restore(output + 16, 14, context, &shadow) == 13);
    blend_check_extra_words(output + 16, &shadow);
    assert(memcmp(output, untouched, 16) == 0);
    assert(memcmp(output + 14 * 16, untouched + 14 * 16, 16) == 0);

    memcpy(output, untouched, sizeof output);
    assert(!blend_extra_restore(output, 13, context, NULL));
    assert(!blend_extra_restore(output, 13, 3 - context, &shadow));
    assert(!blend_extra_restore(output, 12, context, &shadow));
    assert(!blend_extra_restore(output + 1, 13, context, &shadow));
    const uint64_t unsupported_tex0[] = {UINT64_C(0x13) << 20, UINT64_C(1) << 61};
    for (unsigned i = 0; i < sizeof unsupported_tex0 / sizeof unsupported_tex0[0]; ++i) {
        BlendExtraShadow bad = shadow;
        bad.effective_tex0 |= unsupported_tex0[i];
        assert(!blend_extra_restore(output, 13, context, &bad));
    }
    const uint32_t invalid_q[] = {0, 0x80000000u, 0x7f800000u, 0x7fc00000u};
    for (unsigned i = 0; i < sizeof invalid_q / sizeof invalid_q[0]; ++i) {
        BlendExtraShadow bad = shadow;
        bad.rgbaq = (uint64_t)invalid_q[i] << 32 | 0x10203040u;
        assert(!blend_extra_restore(output, 13, context, &bad));
    }
    assert(memcmp(output, untouched, sizeof output) == 0);

    struct BlendRestoreOverlap {
        _Alignas(16) uint8_t before[16];
        _Alignas(16) BlendExtraShadow saved;
        uint8_t after[13 * 16];
    } overlap;
    uint8_t original[sizeof overlap];
    memset(&overlap, 0xa5, sizeof overlap);
    overlap.saved = shadow;
    memcpy(original, &overlap, sizeof original);
    assert(!blend_extra_restore(overlap.before, 13, context, &overlap.saved));
    assert(!blend_extra_restore((uint8_t *)&overlap + offsetof(struct BlendRestoreOverlap, saved) + 16,
                                13, context, &overlap.saved));
    assert(memcmp(&overlap, original, sizeof overlap) == 0);
}

static void blend_group_guard(const uint8_t *bytes, unsigned size)
{
    for (unsigned i = 0; i < size; ++i) assert(bytes[i] == 0xa5);
}

static void blend_test_z24(const CopiedSplit *candidate, const ViewHistory *history,
                           const LateHudFrame *frame, const LateHudView *view, unsigned previous,
                           const CsReadProof *live, const SplitBlendTargetProof *target,
                           const SplitBlendPriorProof *prior, const uint8_t *legacy, unsigned size)
{
    const unsigned v = view->view, bank = target->context - 1;
    const unsigned total = prior->contents == SPLIT_BLEND_PRIOR_NO_OVERLAYS ? 46 : 60;
    const SplitBlendSaved saved = {
        .frame = *frame, .view = v, .actor = view->actor, .dc = view->dc,
        .extra = blend_test_shadow(target->context),
        .frame_word = UINT64_C(0x34982066001000cf),
        .zbuf = UINT64_C(0x01000093), /* Synthetic, independent ZBP; ZMSK clear. */
        .xyoffset = UINT64_C(0x782100003357), .scissor = UINT64_C(0x00d3001c01ad0011),
    };
    enum { VALID, LOW_EDGE, HIGH_EDGE, STALE_CONTEXT, STALE_SAVED, Z32_SAVED, INTERNAL_Z32,
           INTERNAL_Z24, RESERVED_LOW, RESERVED_HIGH, OTHER_PSM, SHORT_SPAN, PAST_END,
           SAME_TARGET, OTHER_PRIOR_HALF, NO_RIGHT, SHORT_GROUP, BAD_FBW, BAD_Q, CASE_COUNT };
    for (unsigned test = VALID; test < CASE_COUNT; ++test) {
        SplitBlendSaved state = saved;
        SplitBlendTargetProof proof = *target;
        CsReadProof read = *live;
        if (test == LOW_EDGE && !read.image.page) continue;
        switch (test) {
        case LOW_EDGE: proof.depth[v].page = 0; break;
        case HIGH_EDGE:
            if (read.image.page) {
                proof.color[0].page = 0;
                proof.color[1].page = 56;
            }
            proof.depth[v].page = 456;
            state.zbuf |= UINT64_C(1) << 32; /* Also restore a set mask verbatim. */
            break;
        case STALE_CONTEXT: state.extra.context = (bank ^ 1u) + 1; break;
        case STALE_SAVED: ++state.frame.identity_gen; break;
        case Z32_SAVED: state.zbuf = 0x93; break;
        case INTERNAL_Z32: state.zbuf = 0x30000093; break;
        case INTERNAL_Z24: state.zbuf = 0x31000093; break;
        case RESERVED_LOW: state.zbuf |= 0x200u; break;
        case RESERVED_HIGH: state.zbuf |= UINT64_C(1) << 33; break;
        case OTHER_PSM: state.zbuf = 0x02000093; break;
        case SHORT_SPAN: --proof.depth[v ^ 1u].count; break;
        case PAST_END: proof.depth[v].page = 457; break;
        case SAME_TARGET: proof.depth[v].page = proof.color[v ^ 1u].page; break;
        case OTHER_PRIOR_HALF: proof.depth[v].page = read.image.page + (v ^ 1u) * 56u; break;
        case NO_RIGHT: read.rights &= ~CS_EXCLUDED; break;
        case BAD_FBW: state.frame_word &= ~UINT64_C(0x003f0000); break;
        case BAD_Q: state.extra.rgbaq = 0; break;
        }
        struct {
            _Alignas(16) uint8_t before[16];
            SplitBlendGroup group;
            uint8_t after[16];
        } guarded;
        memset(&guarded, 0xa5, sizeof guarded);
        guarded.group.attempted = 0;
        const unsigned taken = split_blend_group_build_z24(candidate, history, frame, view, previous,
            &read, &proof, prior, &state, &guarded.group, total - (test == SHORT_GROUP));
        assert(guarded.group.attempted == 1);
        const uint8_t *bytes = guarded.group.packet.bytes;
        const int valid = test <= HIGH_EDGE;
        assert(taken == (valid ? total : 0));
        assert(blend_get_word(bytes) == (valid ? UINT64_C(0x1000000000008000) + total - 1 : 0));
        assert(blend_get_word(bytes + 8) == (valid ? 0x0e : 0));
        unsigned written = 16;
        if (valid || test == BAD_Q) {
            /* The legacy packet was independently decoded before this check.
             * Only the checked target pages and the setup PSM can differ. */
            for (unsigned offset = 16; offset < size; offset += 16) {
                uint64_t expected = blend_get_word(legacy + offset);
                if (offset == 16) expected = UINT64_C(0xff00000000080000) + proof.color[v].page;
                if (offset == 32) expected = UINT64_C(0x101000000) + proof.depth[v].page;
                assert(blend_get_word(bytes + offset) == expected);
                assert(blend_get_word(bytes + offset + 8) == blend_get_word(legacy + offset + 8));
            }
            written = size;
        }
        if (valid) {
            assert(state.zbuf != UINT64_C(0x101000000) + proof.depth[v].page);
            blend_check_extra_words(bytes + size, &state.extra);
            const uint64_t address[] = {0x4c + bank, 0x4e + bank, 0x18 + bank, 0x40 + bank};
            const uint64_t data[] = {state.frame_word, state.zbuf, state.xyoffset, state.scissor};
            check_words(bytes + size + 13 * 16, address, data, 4);
            written = total * 16;
        }
        blend_group_guard(bytes + written, sizeof guarded.group.packet - written);
        blend_group_guard(guarded.before, sizeof guarded.before);
        blend_group_guard(guarded.after, sizeof guarded.after);
        uint8_t snapshot[sizeof guarded];
        memcpy(snapshot, &guarded, sizeof snapshot);
        assert(!split_blend_group_build_z24(candidate, history, frame, view, previous, live, target,
                                           prior, &saved, &guarded.group, total));
        assert(!split_blend_group_build(candidate, history, frame, view, previous, live, target,
                                       prior, &saved, &guarded.group, total));
        assert(memcmp(snapshot, &guarded, sizeof snapshot) == 0);
    }
    /* A fresh attempt through the default path cannot consume a Z24 shadow. */
    SplitBlendGroup out;
    memset(&out, 0xa5, sizeof out);
    out.attempted = 0;
    assert(!split_blend_group_build(candidate, history, frame, view, previous, live, target,
                                    prior, &saved, &out, total));
    assert(out.attempted && !blend_get_word(out.packet.bytes) && !blend_get_word(out.packet.bytes + 8));
    blend_group_guard(out.packet.bytes + 16, sizeof out.packet - 16);
}

static void blend_test_group(const CopiedSplit *candidate, const ViewHistory *history,
                             const LateHudFrame *frame, const LateHudView *view, unsigned previous,
                             const CsReadProof *live, const SplitBlendTargetProof *target,
                             const SplitBlendPriorProof *prior, const uint8_t *legacy, unsigned size)
{
    const unsigned bank = target->context - 1;
    const unsigned total = prior->contents == SPLIT_BLEND_PRIOR_NO_OVERLAYS ? 46 : 60;
    const SplitBlendSaved saved = {
        .frame = *frame, .view = view->view, .actor = view->actor, .dc = view->dc,
        .extra = blend_test_shadow(target->context),
        .frame_word = UINT64_C(0x55aa00ff00200060), /* Canonical CT32, FBW=32. */
        .zbuf = UINT64_C(0x100000180), .xyoffset = UINT64_C(0x443300001188),
        .scissor = UINT64_C(0x00c8000b01e00009),
    };
    struct {
        _Alignas(16) uint8_t before[16];
        SplitBlendGroup group;
        uint8_t after[16];
    } guarded;
    uint8_t snapshot[sizeof guarded];
    const uint8_t *bytes = (const uint8_t *)&guarded.group.packet;
    enum { VALID, WIDTH_33, BAD_Z32, STALE_PRIOR, UNKNOWN_OVERLAYS, SHORT, BAD_Q };
    for (unsigned test = VALID; test <= BAD_Q; ++test) {
        SplitBlendSaved state = saved;
        SplitBlendPriorProof contents = *prior;
        const unsigned capacity = total - (test == SHORT);
        switch (test) {
        case WIDTH_33: state.frame_word += UINT64_C(0x10000); break;
        case BAD_Z32: state.zbuf |= UINT64_C(0x30) << 24; break;
        case STALE_PRIOR: --contents.frame.frame_id; break;
        case UNKNOWN_OVERLAYS: contents.contents = SPLIT_BLEND_PRIOR_UNKNOWN; break;
        case BAD_Q: state.extra.rgbaq &= UINT64_C(0xffffffff); break;
        }
        memset(&guarded, 0xa5, sizeof guarded);
        guarded.group.attempted = 0;
        const unsigned taken = split_blend_group_build(candidate, history, frame, view, previous,
                                                        live, target, &contents, &state,
                                                        &guarded.group, capacity);
        assert(guarded.group.attempted == 1);
        if (test == VALID) {
            assert(taken == total);
            assert(blend_get_word(bytes) == (UINT64_C(0x1000000000008000) | (total - 1)));
            assert(blend_get_word(bytes + 8) == 0x0e);
            assert(memcmp(bytes + 16, legacy + 16, size - 16) == 0);
            blend_check_extra_words(bytes + size, &saved.extra);
            const uint64_t address[] = {0x4c + bank, 0x4e + bank, 0x18 + bank, 0x40 + bank};
            const uint64_t data[] = {saved.frame_word, saved.zbuf, saved.xyoffset, saved.scissor};
            check_words(bytes + size + 13 * 16, address, data, 4);
            blend_group_guard(bytes + total * 16, sizeof guarded.group.packet - total * 16);
        } else {
            assert(!taken && !blend_get_word(bytes) && !blend_get_word(bytes + 8));
            /* Bad Q alone must reach the inner builder without exposing its tag. */
            const unsigned written = test == BAD_Q ? size : 16;
            if (test == BAD_Q) assert(memcmp(bytes + 16, legacy + 16, size - 16) == 0);
            blend_group_guard(bytes + written, sizeof guarded.group.packet - written);
        }
        blend_group_guard(guarded.before, sizeof guarded.before);
        blend_group_guard(guarded.after, sizeof guarded.after);
        memcpy(snapshot, &guarded, sizeof snapshot);
        assert(!split_blend_group_build(candidate, history, frame, view, previous, live, target,
                                         prior, &saved, &guarded.group, total));
        assert(memcmp(snapshot, &guarded, sizeof snapshot) == 0);
    }
}

static void blend_test_contexts(const CopiedSplit *candidate, const ViewHistory *history,
                               const LateHudFrame *frame, const LateHudView *view, unsigned previous,
                               const CsReadProof *live, const SplitBlendTargetProof *good,
                               const SplitBlendPriorProof *prior, int protect_hud, const uint8_t *legacy)
{
    static const uint8_t context2[] = {
        [0x06] = 0x07, [0x08] = 0x09, [0x14] = 0x15, [0x18] = 0x19, [0x40] = 0x41,
        [0x42] = 0x43, [0x47] = 0x48, [0x4a] = 0x4b, [0x4c] = 0x4d, [0x4e] = 0x4f,
    };
    const unsigned size = protect_hud ? SPLIT_BLEND_HUD_PACKET_BYTES : SPLIT_BLEND_PACKET_BYTES;
    BlendContextPacket out;
    SplitBlendTargetProof target = *good;
    assert(blend_test_opt_in(candidate, history, frame, view, previous, live, &target, prior, protect_hud, &out));
    assert(memcmp(&out, legacy, size) == 0);
    blend_test_extra_restore(legacy, size, 1);
    blend_test_group(candidate, history, frame, view, previous, live, &target, prior, legacy, size);

    target.context = 2;
    blend_prior_refused(candidate, history, frame, view, previous, live, &target, prior, protect_hud);
    assert(blend_test_opt_in(candidate, history, frame, view, previous, live, &target, prior, protect_hud, &out));
    const uint8_t *bytes = protect_hud ? out.protected.bytes : out.clean.bytes;
    unsigned banked = 0, prim = 0;
    for (unsigned offset = 0; offset < size; offset += 16) {
        const uint64_t old_addr = blend_get_word(legacy + offset + 8);
        const uint64_t old_data = blend_get_word(legacy + offset);
        const uint64_t mapped = old_addr < sizeof context2 ? context2[old_addr] : 0;
        const int primitive = offset && old_addr == 0;
        banked += mapped != 0;
        prim += primitive;
        assert(blend_get_word(bytes + offset + 8) == (mapped ? mapped : old_addr));
        assert(blend_get_word(bytes + offset) == (old_data ^ (primitive ? 0x200u : 0u)));
    }
    assert(banked == (protect_hud ? 19u : 13u) && prim == 1);
    blend_test_extra_restore(bytes, size, 2);
    blend_test_group(candidate, history, frame, view, previous, live, &target, prior, bytes, size);
    const uint8_t *wire[] = {legacy, bytes};
    for (unsigned i = 0; i < 2; ++i) {
        const unsigned bank = i ^ view->view;
        target.context = bank + 1;
        blend_test_z24(candidate, history, frame, view, previous, live, &target, prior, wire[bank], size);
    }
    target.context = 2;

    /* Reject without touching any byte, on the same genuine in-draw path. */
    enum { BAD_CONTEXT, MISSING_RIGHT, STALE_TARGET, WRONG_CONTENTS };
    for (unsigned fault = BAD_CONTEXT; fault <= WRONG_CONTENTS; ++fault) {
        SplitBlendTargetProof bad = target;
        CsReadProof fresh = *live;
        SplitBlendPriorProof contents = *prior;
        switch (fault) {
        case BAD_CONTEXT: bad.context = 3; break;
        case MISSING_RIGHT: fresh.rights &= ~CS_COMPATIBLE; break;
        case STALE_TARGET: --bad.frame.frame_id; break;
        case WRONG_CONTENTS:
            contents.contents = protect_hud ? SPLIT_BLEND_PRIOR_NO_OVERLAYS : SPLIT_BLEND_PRIOR_LOCAL_HP_GRIP_ONLY;
            break;
        }
        BlendContextPacket untouched;
        memset(&untouched, 0xa5, sizeof untouched);
        memset(&out, 0xa5, sizeof out);
        assert(!blend_test_opt_in(candidate, history, frame, view, previous, &fresh, &bad,
                                  &contents, protect_hud, &out));
        assert(memcmp(&out, &untouched, sizeof out) == 0);
    }
}

/* The scheduler's real test visits view 0 first. Use an independent
 * synthetic in-draw binding to also exercise the packet builders in 1,0 order. */
static void blend_test_lower_first(const CopiedSplit *candidate, const ViewHistory *history,
                                   const LateHudFrame *frame, unsigned previous, const CsReadProof *live,
                                   const SplitBlendTargetProof *target, const SplitBlendPriorProof *prior,
                                   int protect_hud)
{
    ViewHistory lower = *history;
    CopiedSplit copy = *candidate;
    copy.history = &lower;
    uint32_t render_state[0x1d0 / 4] = {0};
    LateHudView view = {frame->frame_id, frame->identity_gen, render_state, sizeof render_state,
                       1, 0x1cd000, 0x1de040, 0, LATE_HUD_ORIGIN_LOCAL};
    const VhBinding binding = {116, 238, 457, view.actor};
    lower.active = view;
    lower.begun = 3;
    lower.ready = 1;
    lower.staged[1] = lower.committed[1] = binding;
    CsReadProof read = *live;
    read.view = 1;
    read.dc = view.dc;
    read.binding = binding;
    SplitBlendTargetProof proof = *target;
    proof.view = 1;
    proof.dc = view.dc;
    proof.prior_half.page += 56;
    SplitBlendPriorProof contents = *prior;
    contents.view = 1;
    BlendContextPacket packet;
    assert(blend_test_opt_in(&copy, &lower, frame, &view, previous, &read, &proof, &contents,
                             protect_hud, &packet));
    if (protect_hud)
        blend_check_hud_words(&packet.protected, proof.color[1].page, proof.depth[1].page, proof.prior_half.page, 1);
    else
        blend_check_words(&packet.clean, proof.color[1].page, proof.depth[1].page, proof.prior_half.page);
    blend_test_contexts(&copy, &lower, frame, &view, previous, &read, &proof, &contents, protect_hud,
                        protect_hud ? packet.protected.bytes : packet.clean.bytes);
}

static void blend_cases_in_draw(const CopiedSplit *candidate, const ViewHistory *history,
                                 const LateHudFrame *frame, const LateHudView *view, unsigned previous,
                                 const CsReadProof *live, unsigned prior_page, int wanted, int protect_hud)
{
    const unsigned v = view->view;
    const SplitBlendPriorProof prior = {*frame, live->image.content_id, live->view,
        LATE_HUD_ORIGIN_LOCAL, protect_hud ? SPLIT_BLEND_PRIOR_LOCAL_HP_GRIP_ONLY : SPLIT_BLEND_PRIOR_NO_OVERLAYS};
    const uint32_t half_page = prior_page + v * 56u;
    const SplitBlendTargetProof good = {*frame, view->view, view->dc, 1, 1,
        {{prior_page + 224, 56}, {prior_page + 280, 56}},
        {{prior_page + 112, 56}, {prior_page + 168, 56}}, {half_page, 56}};
    if (!wanted) {
        blend_prior_refused(candidate, history, frame, view, previous, live, &good, &prior, protect_hud);
        return;
    }

    if (!v && prior_page && frame->frame_id == 2)
        blend_test_lower_first(candidate, history, frame, previous, live, &good, &prior, protect_hud);

    if (protect_hud) {
        SplitBlendHudPacket packet;
        assert(split_blend_hud_packet_build(candidate, history, frame, view, previous, live, &good, &prior, &packet));
        blend_check_hud_words(&packet, good.color[v].page, good.depth[v].page, half_page, v);
        blend_test_contexts(candidate, history, frame, view, previous, live, &good, &prior, 1, packet.bytes);
        blend_check_prior(candidate, history, frame, view, previous, live, &good, &prior, 1);
        for (unsigned right = CS_VISIBLE; right <= CS_COMPATIBLE; right <<= 1) {
            CsReadProof incompatible = *live;
            incompatible.rights &= ~right;
            blend_prior_refused(candidate, history, frame, view, previous, &incompatible, &good, &prior, 1);
        }
        return;
    }

    SplitBlendPacket packet;
    assert(split_blend_packet_build(candidate, history, frame, view, previous, live, &good, &prior, &packet));
    blend_check_words(&packet, good.color[v].page, good.depth[v].page, half_page);
    blend_test_contexts(candidate, history, frame, view, previous, live, &good, &prior, 0, packet.bytes);
    SplitBlendTargetProof proof = good;
    if (prior_page == 0) {
        /* The alternate Z32 span ends exactly at the VRAM ceiling. */
        proof.depth[v].page = 456;
        assert(split_blend_packet_build(candidate, history, frame, view, previous, live, &proof, &prior, &packet));
        blend_check_words(&packet, good.color[v].page, 456, half_page);
        return;
    }
    blend_check_prior(candidate, history, frame, view, previous, live, &good, &prior, 0);

    enum { FRAME, IDENTITY, PUBLICATION, VIEW, DC, CONTEXT, NOT_READY,
           SHORT_WINDOW, WRONG_HALF, WRAPPED_HALF, CASE_COUNT };
    for (unsigned fault = 0; fault < CASE_COUNT; ++fault) {
        proof = good;
        switch (fault) {
        case FRAME: --proof.frame.frame_id; break;
        case IDENTITY: ++proof.frame.identity_gen; break;
        case PUBLICATION: proof.frame.lifecycle_published = 0; break;
        case VIEW: proof.view ^= 1u; break;
        case DC: proof.dc ^= 16u; break;
        case CONTEXT: proof.context = 2; break;
        case NOT_READY: proof.ready = 0; break;
        case SHORT_WINDOW: --proof.prior_half.count; break; /* Last window loses its final page. */
        case WRONG_HALF: proof.prior_half.page = prior_page + (v ^ 1u) * 56u; break;
        case WRAPPED_HALF: proof.prior_half.page = UINT32_MAX; break;
        }
        blend_refused(candidate, history, frame, view, previous, live, &proof);
    }
    SplitBlendSpan *const spans[] = {&proof.color[0], &proof.color[1], &proof.depth[0], &proof.depth[1]};
    for (unsigned i = 0; i < 4; ++i) {
        proof = good;
        --spans[i]->count;
        blend_refused(candidate, history, frame, view, previous, live, &proof);
        proof = good;
        spans[i]->page = 457; /* One page past the maximum valid base. */
        blend_refused(candidate, history, frame, view, previous, live, &proof);
        spans[i]->page = UINT32_MAX;
        blend_refused(candidate, history, frame, view, previous, live, &proof);
        for (unsigned half = 0; half < 2; ++half) {
            proof = good;
            spans[i]->page = prior_page + half * 56u;
            blend_refused(candidate, history, frame, view, previous, live, &proof);
        }
        for (unsigned j = 0; j < i; ++j) {
            proof = good;
            spans[i]->page = spans[j]->page;
            blend_refused(candidate, history, frame, view, previous, live, &proof);
        }
    }
    for (unsigned right = CS_VISIBLE; right <= CS_COMPATIBLE; right <<= 1) {
        CsReadProof bad = *live;
        bad.rights &= ~right;
        blend_refused(candidate, history, frame, view, previous, &bad, &good);
    }
    CsReadProof stale = *live;
    --stale.image.content_id;
    blend_refused(candidate, history, frame, view, previous, &stale, &good);
    stale = *live;
    ++stale.frame.identity_gen;
    blend_refused(candidate, history, frame, view, previous, &stale, &good);
    stale = *live;
    stale.dc ^= 16u;
    blend_refused(candidate, history, frame, view, previous, &stale, &good);
    blend_refused(candidate, history, frame, view, previous ^ 1u, live, &good);
    blend_refused(candidate, history, frame, view, VH_NO_SAMPLE, live, &good);
    LateHudView wrong_origin = *view;
    wrong_origin.origin = LATE_HUD_ORIGIN_LEGACY;
    blend_refused(candidate, history, frame, &wrong_origin, previous, live, &good);
}
