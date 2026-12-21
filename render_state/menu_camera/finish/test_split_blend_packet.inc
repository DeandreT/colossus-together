/* SPDX-License-Identifier: MIT */
#include "split_blend_packet.h"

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

    if (protect_hud) {
        SplitBlendHudPacket packet;
        assert(split_blend_hud_packet_build(candidate, history, frame, view, previous, live, &good, &prior, &packet));
        blend_check_hud_words(&packet, good.color[v].page, good.depth[v].page, half_page, v);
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
