/* SPDX-License-Identifier: MIT */
#include "split_setup_packet.h"

enum {
    WIDTH = 512, HEIGHT = 224, PITCH_UNITS = WIDTH / 64,
    VRAM_PAGES = 512, HALF_PAGES = PITCH_UNITS * (HEIGHT / 32),
    XY_X = (2048 - WIDTH / 2) * 16, XY_Y = (2048 - HEIGHT / 2) * 16,
    STATE_WIDTH = 0x14 / 4, STATE_HEIGHT = 0x18 / 4, STATE_LOCAL = 0xe0 / 4,
    STATE_DC = 0xe4 / 4, STATE_ACTOR = 0x140 / 4, STATE_VIEW = 0x14c / 4,
    GS_PRIM = 0x00, GS_XYOFFSET_1 = 0x18, GS_PRMODECONT = 0x1a,
    GS_SCISSOR_1 = 0x40, GS_FRAME_1 = 0x4c, GS_ZBUF_1 = 0x4e,
    PRIM_CTXT_SHIFT = 9, GIF_AD = 0x0e, SETUP_WRITES = 6, LANES = 2 * (1 + SETUP_WRITES),
    Z24_PSM = 1u << 24
};
#define ALPHA_MASK UINT32_C(0xff000000)
_Static_assert(LANES * 8 == SPLIT_SETUP_PACKET_BYTES && HALF_PAGES == 56, "setup geometry");
_Static_assert(XY_X + WIDTH * 16 <= UINT16_MAX && XY_Y + HEIGHT * 16 <= UINT16_MAX, "12.4 XY");

static int valid_layout(const SplitSetupExpectation *e)
{
    const SplitSetupSpan spans[] = {e->color[0], e->color[1], e->depth[0], e->depth[1]};
    for (unsigned i = 0; i < sizeof spans / sizeof spans[0]; ++i) {
        const uint32_t page = spans[i].page;
        if (spans[i].count != HALF_PAGES || page > VRAM_PAGES - HALF_PAGES) return 0;
        for (unsigned j = 0; j < i; ++j)
            if (page < spans[j].page + HALF_PAGES && spans[j].page < page + HALF_PAGES) return 0;
    }
    return e->color[1].page == e->color[0].page + HALF_PAGES;
}

static int valid_active(const LateHudView *view, const SplitSetupExpectation *e)
{
    if (!view->render_state || ((uintptr_t)view->render_state & 3u) ||
        view->render_state_bytes < (STATE_VIEW + 1) * sizeof(uint32_t) ||
        view->frame_id != e->frame.frame_id || view->identity_gen != e->frame.identity_gen ||
        view->view != e->view || view->actor != e->actor || view->dc != e->dc ||
        view->origin != e->origin || view->finish_window_open != 0u) return 0;

    const uint32_t *state = view->render_state;
    return state[STATE_WIDTH] == WIDTH && state[STATE_HEIGHT] == 2 * HEIGHT &&
           state[STATE_LOCAL] != 0u && state[STATE_DC] == view->dc &&
           state[STATE_ACTOR + e->view] == view->actor && state[STATE_VIEW] == e->view;
}

static int setup_words(const McdState *decision, const LateHudFrame *current, uint32_t requested_view,
                       const LateHudView *active, const SplitSetupExpectation *e,
                       uint64_t words[LANES], uint32_t depth_psm)
{
    if (!decision || !current || !active || !e || e->ready != 1u ||
        requested_view >= 2u || e->view != requested_view ||
        !e->actor || !e->dc || (e->dc & 15u) || e->origin != LATE_HUD_ORIGIN_LOCAL ||
        e->frame.frame_id != current->frame_id || e->frame.identity_gen != current->identity_gen ||
        e->frame.lifecycle_published != 1u || current->lifecycle_published != 1u ||
        decision->phase != MCD_PHASE_RENDERING || decision->render_consumed != 1u ||
        decision->render_approved != 0u ||
        mcd_query_effective_mode(decision, current->frame_id, current->lifecycle_published,
                                 current->identity_gen) != MCD_MODE_SPLIT) return 0;

    const unsigned context = e->context - 1u;
    if (context > 1u || e->prim >= (1u << 11) || (e->prim & 7u) == 7u ||
        ((e->prim >> PRIM_CTXT_SHIFT) & 1u) != context ||
        e->alpha != ((e->frame_mask & ALPHA_MASK) == ALPHA_MASK ? SPLIT_SETUP_MASKED : SPLIT_SETUP_WRITES_ALLOWED) ||
        (e->z != SPLIT_SETUP_MASKED && e->z != SPLIT_SETUP_WRITES_ALLOWED) ||
        !valid_active(active, e) || !valid_layout(e)) return 0;

    /* Exact normal packed tag: EOP, no PRE, one A+D register descriptor. */
    words[0] = (UINT64_C(1) << 60) | (1u << 15) | SETUP_WRITES;
    words[1] = GIF_AD;
    words[2] = 1;
    words[3] = GS_PRMODECONT;
    /* CT32 FRAME encodes PSM as zero. ZBUF uses the caller's opted-in wire format. */
    words[4] = e->color[e->view].page | ((uint64_t)PITCH_UNITS << 16) | ((uint64_t)e->frame_mask << 32);
    words[5] = GS_FRAME_1 + context;
    words[6] = e->depth[e->view].page | depth_psm | ((uint64_t)(e->z == SPLIT_SETUP_MASKED) << 32);
    words[7] = GS_ZBUF_1 + context;
    words[8] = XY_X | ((uint64_t)XY_Y << 32);
    words[9] = GS_XYOFFSET_1 + context;
    words[10] = ((uint64_t)(WIDTH - 1) << 16) | ((uint64_t)(HEIGHT - 1) << 48);
    words[11] = GS_SCISSOR_1 + context;
    words[12] = e->prim;
    words[13] = GS_PRIM;
    return 1;
}

static int build(const McdState *decision, const LateHudFrame *current, uint32_t requested_view,
                 const LateHudView *active, const SplitSetupExpectation *e, SplitSetupPacket *out,
                 uint32_t depth_psm)
{
    uint64_t words[LANES];
    if (!out || ((uintptr_t)out & 15u) ||
        !setup_words(decision, current, requested_view, active, e, words, depth_psm))
        return 0;
    for (unsigned i = 0; i < LANES; ++i)
        for (unsigned j = 0; j < 8; ++j)
            out->bytes[8 * i + j] = (uint8_t)(words[i] >> (8 * j));
    return 1;
}

static int check(const McdState *decision, const LateHudFrame *current, uint32_t requested_view,
                 const LateHudView *active, const SplitSetupExpectation *e,
                 const void *bytes, size_t length, uint32_t depth_psm)
{
    uint64_t words[LANES];
    if (!bytes || ((uintptr_t)bytes & 15u) || length != SPLIT_SETUP_PACKET_BYTES ||
        !setup_words(decision, current, requested_view, active, e, words, depth_psm)) return 0;
    const uint8_t *data = bytes;
    for (unsigned i = 0; i < LANES; ++i)
        for (unsigned j = 0; j < 8; ++j)
            if (data[8 * i + j] != (uint8_t)(words[i] >> (8 * j))) return 0;
    return 1;
}

int split_setup_packet_build(const McdState *decision, const LateHudFrame *current,
                             uint32_t requested_view, const LateHudView *active,
                             const SplitSetupExpectation *e, SplitSetupPacket *out)
{
    return build(decision, current, requested_view, active, e, out, 0);
}

int split_setup_packet_check(const McdState *decision, const LateHudFrame *current,
                             uint32_t requested_view, const LateHudView *active,
                             const SplitSetupExpectation *e, const void *bytes, size_t length)
{
    return check(decision, current, requested_view, active, e, bytes, length, 0);
}

int split_setup_packet_build_z24(const McdState *decision, const LateHudFrame *current,
                                 uint32_t requested_view, const LateHudView *active,
                                 const SplitSetupExpectation *e, SplitSetupPacket *out)
{
    return build(decision, current, requested_view, active, e, out, Z24_PSM);
}

int split_setup_packet_check_z24(const McdState *decision, const LateHudFrame *current,
                                 uint32_t requested_view, const LateHudView *active,
                                 const SplitSetupExpectation *e, const void *bytes, size_t length)
{
    return check(decision, current, requested_view, active, e, bytes, length, Z24_PSM);
}
