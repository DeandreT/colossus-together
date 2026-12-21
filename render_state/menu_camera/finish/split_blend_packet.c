/* SPDX-License-Identifier: MIT */
#include "split_blend_packet_internal.h"

enum {
    WIDTH = 512, HEIGHT = 224, PITCH_UNITS = WIDTH / 64,
    PAGE_ROWS = 32, PAGES_PER_ROW = PITCH_UNITS, TARGET_PAGES = 56,
    PRIOR_PAGES = 2 * TARGET_PAGES, VRAM_PAGES = 512,
    WINDOW_ROWS = 128, SECOND_WINDOW_ROW = HEIGHT - WINDOW_ROWS,
    WINDOW_PAGES = WINDOW_ROWS / PAGE_ROWS * PAGES_PER_ROW,
    SECOND_WINDOW_PAGES = SECOND_WINDOW_ROW / PAGE_ROWS * PAGES_PER_ROW,
    XY_ORIGIN = 2048 * 16, QUARTER_TEXEL = 4,
    HUD_RIGHT = 136, HUD_TOP = 200, HUD_BOTTOM = 217,
    STATE_WRITES = 14, RECTANGLE_WRITES = 7,
    GIF_AD = 0x0e,
    GS_PRIM = 0x00, GS_RGBAQ = 0x01, GS_UV = 0x03, GS_XYZ2 = 0x05,
    GS_TEX0_1 = 0x06, GS_CLAMP_1 = 0x08, GS_TEX1_1 = 0x14,
    GS_PRMODECONT = 0x1a, GS_SCANMSK = 0x22, GS_SCISSOR_1 = 0x40,
    GS_ALPHA_1 = 0x42, GS_DTHE = 0x45, GS_COLCLAMP = 0x46, GS_TEST_1 = 0x47,
    GS_PABE = 0x49, GS_FBA_1 = 0x4a, GS_FRAME_1 = 0x4c, GS_ZBUF_1 = 0x4e,
    GS_XYOFFSET_1 = 0x18
};

static const CsFootprint clean_rects[] = {
    {0, 0, WIDTH, WINDOW_ROWS}, {0, WINDOW_ROWS, WIDTH, HEIGHT},
};
static const CsFootprint hud_rects[] = {
    {0, 0, WIDTH, WINDOW_ROWS}, {0, WINDOW_ROWS, WIDTH, HUD_TOP},
    {HUD_RIGHT, HUD_TOP, WIDTH, HUD_BOTTOM}, {0, HUD_BOTTOM, WIDTH, HEIGHT},
};

#define RECT_COUNT(rects) (sizeof(rects) / sizeof((rects)[0]))
_Static_assert((1 + STATE_WRITES + RECTANGLE_WRITES * RECT_COUNT(clean_rects)) * 16 ==
               SPLIT_BLEND_PACKET_BYTES, "clean GIF packet length");
_Static_assert((1 + STATE_WRITES + RECTANGLE_WRITES * RECT_COUNT(hud_rects)) * 16 ==
               SPLIT_BLEND_HUD_PACKET_BYTES, "HUD GIF packet length");
_Static_assert(HEIGHT / PAGE_ROWS * PAGES_PER_ROW == TARGET_PAGES, "view page footprint");
_Static_assert(SECOND_WINDOW_ROW % PAGE_ROWS == 0 && WINDOW_PAGES == 32 &&
               SECOND_WINDOW_PAGES == 24 && SECOND_WINDOW_PAGES + WINDOW_PAGES == TARGET_PAGES,
               "both texture windows are backed by the active half");

static int disjoint(SplitBlendSpan a, SplitBlendSpan b)
{
    return a.page + a.count <= b.page || b.page + b.count <= a.page;
}

static int valid_targets(const SplitBlendTargetProof *proof, SplitBlendSpan prior)
{
    const SplitBlendSpan spans[] = {proof->color[0], proof->color[1], proof->depth[0], proof->depth[1]};
    for (unsigned i = 0; i < sizeof spans / sizeof spans[0]; ++i) {
        if (spans[i].count != TARGET_PAGES || spans[i].page > VRAM_PAGES - TARGET_PAGES ||
            !disjoint(spans[i], prior))
            return 0;
        /* Every earlier span is already bounded, so neither end wraps. */
        for (unsigned j = 0; j < i; ++j)
            if (!disjoint(spans[i], spans[j])) return 0;
    }
    return 1;
}

static uint8_t *quadword(uint8_t *p, uint64_t data, uint64_t address)
{
#if defined(__has_builtin)
#if __has_builtin(__builtin_assume_aligned) && __has_builtin(__builtin_memcpy) && \
    defined(__BYTE_ORDER__) && defined(__ORDER_LITTLE_ENDIAN__) && \
    __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    /* Both packet builders require 16-byte alignment; each write advances 16. */
    uint8_t *aligned = __builtin_assume_aligned(p, 16);
    __builtin_memcpy(aligned, &data, sizeof data);
    __builtin_memcpy(aligned + 8, &address, sizeof address);
    return p + 16;
#endif
#endif
    for (unsigned i = 0; i < 8; ++i) {
        p[i] = (uint8_t)(data >> (8 * i));
        p[i + 8] = (uint8_t)(address >> (8 * i));
    }
    return p + 16;
}

static uint8_t *put_rect(uint8_t *p, uint32_t half_page, const CsFootprint *rect, unsigned bank)
{
    const uint32_t window_row = rect->y0 < WINDOW_ROWS ? 0 : SECOND_WINDOW_ROW;
    const uint32_t page = half_page + window_row / PAGE_ROWS * PAGES_PER_ROW;
    const uint64_t left = rect->x0, right = rect->x1, top = rect->y0, bottom = rect->y1;
    const uint64_t first_v = top - window_row, end_v = bottom - window_row;
    /* 512x128 CT32 at this window's block base, 512 pitch, RGB decal. */
    const uint64_t texture = (page * 32u) | ((uint64_t)PITCH_UNITS << 14) |
                             (UINT64_C(9) << 26) | (UINT64_C(7) << 30) | (UINT64_C(1) << 35);
    const uint64_t clamp = 2u | (2u << 2) | (left << 4) | ((right - 1) << 14) |
                           (first_v << 24) | ((end_v - 1) << 34);
    const uint64_t scissor = left | ((right - 1) << 16) | (top << 32) | ((bottom - 1) << 48);
    p = quadword(p, texture, GS_TEX0_1 + bank);
    p = quadword(p, clamp, GS_CLAMP_1 + bank);
    p = quadword(p, scissor, GS_SCISSOR_1 + bank);
    p = quadword(p, (16u * left + QUARTER_TEXEL) | ((16u * first_v + QUARTER_TEXEL) << 16), GS_UV);
    p = quadword(p, (XY_ORIGIN + 16u * left) | ((XY_ORIGIN + 16u * top) << 16), GS_XYZ2);
    p = quadword(p, (16u * right + QUARTER_TEXEL) | ((16u * end_v + QUARTER_TEXEL) << 16), GS_UV);
    return quadword(p, (XY_ORIGIN + 16u * right) | ((XY_ORIGIN + 16u * bottom) << 16), GS_XYZ2);
}

static int prepare_blend(const CopiedSplit *candidate, const ViewHistory *history,
                         const LateHudFrame *frame, const LateHudView *view,
                         unsigned previous, const CsReadProof *live,
                         const SplitBlendTargetProof *proof, const SplitBlendPriorProof *prior,
                         SplitBlendPriorContents expected, const CsFootprint *rects, unsigned count,
                         uint32_t *half_page)
{
    if (!frame || !view || !proof || !prior || !live ||
        view->view >= VH_VIEWS || view->origin != LATE_HUD_ORIGIN_LOCAL || !view->dc || (view->dc & 15u) ||
        proof->ready != 1 || (proof->context != 1 && proof->context != 2) ||
        proof->view != view->view || proof->dc != view->dc ||
        proof->frame.frame_id != frame->frame_id || proof->frame.identity_gen != frame->identity_gen ||
        proof->frame.lifecycle_published != frame->lifecycle_published ||
        prior->contents != expected || prior->origin != LATE_HUD_ORIGIN_LOCAL ||
        !prior->content_id || prior->content_id != live->image.content_id || prior->view != live->view ||
        prior->frame.frame_id != frame->frame_id || prior->frame.identity_gen != frame->identity_gen ||
        prior->frame.lifecycle_published != frame->lifecycle_published) return 0;

    const uint32_t origin = view->view * HEIGHT;
    CsRegion region = {0};
    for (unsigned i = 0; i < count; ++i) {
        /* Fixed nearest has exactly this footprint. Validate every emitted
         * rectangle in whole-image coordinates before writing any bytes. */
        const CsFootprint whole = {rects[i].x0, origin + rects[i].y0, rects[i].x1, origin + rects[i].y1};
        if (!copied_split_view(candidate, history, frame, view, previous, live, &whole, &region)) return 0;
    }
    if (region.page > VRAM_PAGES - PRIOR_PAGES || region.pitch != WIDTH || region.width != WIDTH ||
        region.height != HEIGHT || region.origin_y != origin) return 0;
    /* Select the half by page rebase once; both bands use window-local V. */
    const uint32_t base = region.page + origin / PAGE_ROWS * PAGES_PER_ROW;
    if (proof->prior_half.page != base || proof->prior_half.count != TARGET_PAGES ||
        !valid_targets(proof, (SplitBlendSpan){region.page, PRIOR_PAGES})) return 0;
    *half_page = base;
    return 1;
}

static void write_blend(uint8_t *out, const SplitBlendTargetProof *proof,
                        uint32_t half_page, const CsFootprint *rects, unsigned count,
                        unsigned zbuf_psm)
{
    const unsigned v = proof->view, bank = proof->context - 1u;
    /* CT32 frame writes spare alpha. The all-pass depth test masks depth writes. */
    const uint64_t color = proof->color[v].page | ((uint64_t)PITCH_UNITS << 16) | (UINT64_C(255) << 56);
    const uint64_t depth = proof->depth[v].page | zbuf_psm | (UINT64_C(1) << 32);
    const uint64_t offset = XY_ORIGIN | ((uint64_t)XY_ORIGIN << 32);
    const uint64_t alpha = (UINT64_C(64) << 32) | (1u << 6) | (2u << 4) | (1u << 2);
    /* Sprite, texture, blend, fixed UV, selected context. */
    const uint64_t prim = 6u | (1u << 4) | (1u << 6) | (1u << 8) | (bank << 9);
    const uint64_t rgbaq = (UINT64_C(0x3f800000) << 32) | UINT64_C(0x80808080);

    /* Normal-mode GIF: one packed A+D descriptor and EOP. */
    const unsigned writes = STATE_WRITES + count * RECTANGLE_WRITES;
    uint8_t *p = quadword(out, (UINT64_C(1) << 60) | (1u << 15) | writes, GIF_AD);
    p = quadword(p, color, GS_FRAME_1 + bank);
    p = quadword(p, depth, GS_ZBUF_1 + bank);
    p = quadword(p, offset, GS_XYOFFSET_1 + bank);
    p = quadword(p, (1u << 16) | (1u << 17), GS_TEST_1 + bank);
    p = quadword(p, 1, GS_PRMODECONT);
    p = quadword(p, 1, GS_COLCLAMP);
    p = quadword(p, 0, GS_PABE);
    p = quadword(p, 0, GS_FBA_1 + bank);
    p = quadword(p, 0, GS_DTHE);
    p = quadword(p, 0, GS_SCANMSK);
    p = quadword(p, alpha, GS_ALPHA_1 + bank);
    p = quadword(p, 1, GS_TEX1_1 + bank); /* Constant LOD zero, nearest, no mipmaps. */
    p = quadword(p, prim, GS_PRIM);
    p = quadword(p, rgbaq, GS_RGBAQ);
    for (unsigned i = 0; i < count; ++i)
        p = put_rect(p, half_page, &rects[i], bank);
}

int split_blend_encode_payload(const CopiedSplit *candidate, const ViewHistory *history,
                               const LateHudFrame *frame, const LateHudView *view,
                               unsigned previous, const CsReadProof *live,
                               const SplitBlendTargetProof *proof, const SplitBlendPriorProof *prior,
                               SplitBlendPriorContents expected, unsigned zbuf_psm, uint8_t *out)
{
    static const CsFootprint whole_view = {0, 0, WIDTH, HEIGHT};
    const int clean = expected == SPLIT_BLEND_PRIOR_NO_OVERLAYS;
    const CsFootprint *rects = clean ? clean_rects : hud_rects;
    const unsigned count = clean ? RECT_COUNT(clean_rects) : RECT_COUNT(hud_rects);
    uint32_t half_page;
    if (!out || ((uintptr_t)out & 15u) ||
        !prepare_blend(candidate, history, frame, view, previous, live, proof, prior,
                       expected, clean ? &whole_view : rects, clean ? 1u : count, &half_page))
        return 0;
    write_blend(out, proof, half_page, rects, count, zbuf_psm);
    return 1;
}

int split_blend_packet_build_for_context(const CopiedSplit *candidate, const ViewHistory *history,
                                         const LateHudFrame *frame, const LateHudView *view,
                                         unsigned previous, const CsReadProof *live,
                                         const SplitBlendTargetProof *proof, const SplitBlendPriorProof *prior,
                                         SplitBlendPacket *out)
{
    return split_blend_encode_payload(candidate, history, frame, view, previous, live, proof, prior,
                                      SPLIT_BLEND_PRIOR_NO_OVERLAYS, SPLIT_BLEND_Z32_PSM, (uint8_t *)out);
}

int split_blend_hud_packet_build_for_context(const CopiedSplit *candidate, const ViewHistory *history,
                                             const LateHudFrame *frame, const LateHudView *view,
                                             unsigned previous, const CsReadProof *live,
                                             const SplitBlendTargetProof *proof, const SplitBlendPriorProof *prior,
                                             SplitBlendHudPacket *out)
{
    return split_blend_encode_payload(candidate, history, frame, view, previous, live, proof, prior,
                                      SPLIT_BLEND_PRIOR_LOCAL_HP_GRIP_ONLY, SPLIT_BLEND_Z32_PSM, (uint8_t *)out);
}

int split_blend_packet_build(const CopiedSplit *candidate, const ViewHistory *history,
                             const LateHudFrame *frame, const LateHudView *view,
                             unsigned previous, const CsReadProof *live,
                             const SplitBlendTargetProof *proof, const SplitBlendPriorProof *prior,
                             SplitBlendPacket *out)
{
    return proof && proof->context == 1 &&
           split_blend_packet_build_for_context(candidate, history, frame, view, previous, live, proof, prior, out);
}

int split_blend_hud_packet_build(const CopiedSplit *candidate, const ViewHistory *history,
                                 const LateHudFrame *frame, const LateHudView *view,
                                 unsigned previous, const CsReadProof *live,
                                 const SplitBlendTargetProof *proof, const SplitBlendPriorProof *prior,
                                 SplitBlendHudPacket *out)
{
    return proof && proof->context == 1 &&
           split_blend_hud_packet_build_for_context(candidate, history, frame, view, previous, live, proof, prior, out);
}
