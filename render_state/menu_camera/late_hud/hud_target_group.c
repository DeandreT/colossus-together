/* SPDX-License-Identifier: MIT */
#include "hud_target_group.h"

enum { QW = HUD_PACKET_QWORD_BYTES, TARGET_WORDS = 4, PAGE_COUNT = 512, HALF_PAGES = 56, Z24_PSM = 1u << 24 };
enum { NO_CHAIN, SETUP_CHAIN, STREAM, STREAM_DONE, BOTH_CHAINS, INVALID, TAKEN };

static void ad(uint8_t *p, unsigned reg, uint64_t word)
{
    for (unsigned i = 0; i < 8; ++i, word >>= 8) p[i] = (uint8_t)word;
    p[8] = (uint8_t)reg;
    for (unsigned i = 9; i < QW; ++i) p[i] = 0;
}

static int is_local(const LateHudView *v, unsigned open)
{
    return v && v->frame_id && v->identity_gen && v->view < 2u && v->actor &&
           v->dc && !(v->dc & 15u) && v->finish_window_open == open &&
           v->origin == LATE_HUD_ORIGIN_LOCAL && v->render_state &&
           !((uintptr_t)v->render_state & 3u) && v->render_state_bytes >= 0x1cu &&
           v->render_state[0x14 / 4] == 512u && v->render_state[0x18 / 4] == 448u;
}

static HudTargetBinding binding_of(const LateHudView *view)
{
    return (HudTargetBinding){view->frame_id, view->identity_gen, view->view, view->actor, view->dc};
}

static int same_binding(const HudTargetBinding *a, const HudTargetBinding *b)
{
    return a->frame_id == b->frame_id && a->identity_gen == b->identity_gen &&
           a->view == b->view && a->actor == b->actor && a->dc == b->dc;
}

static int valid_layout(const HudTargetProof *p)
{
    const uint16_t pages[] = {p->color_page[0], p->color_page[1], p->depth_page[0], p->depth_page[1]};
    if (pages[1] != pages[0] + HALF_PAGES) return 0;
    for (unsigned i = 0; i < 4; ++i) {
        if (pages[i] > PAGE_COUNT - HALF_PAGES) return 0;
        for (unsigned j = 0; j < i; ++j)
            if (pages[i] < pages[j] + HALF_PAGES && pages[j] < pages[i] + HALF_PAGES) return 0;
    }
    return 1;
}

int hud_target_group_prepare(HudTargetGroup *g, void *storage, unsigned capacity_qw,
                             const LateHudView *view, uint16_t offset_x, uint16_t offset_y)
{
    if (!g) return 0;
    g->stage = TAKEN;
    if (!storage || ((uintptr_t)storage & 15u) || !capacity_qw) return 0;
    ad(storage, 0, 0);
    if (capacity_qw <= TARGET_WORDS || !is_local(view, 0)) return 0;
    g->binding = binding_of(view);
    hud_packet_prepare(&g->writer, (uint8_t *)storage + TARGET_WORDS * QW,
                       capacity_qw - TARGET_WORDS, view->view, offset_x, offset_y);
    g->stage = NO_CHAIN;
    return 1;
}

static int at(HudTargetGroup *g, unsigned stage)
{
    if (g->stage == stage) return 1;
    if (g->stage != TAKEN) g->stage = INVALID;
    return 0;
}

void hud_target_group_chain(HudTargetGroup *g, uint32_t dc)
{
    if (g->stage == TAKEN) return;
    if (g->binding.dc != dc) g->stage = INVALID;
    if (g->stage == NO_CHAIN) g->stage = SETUP_CHAIN;
    else if (at(g, STREAM_DONE)) g->stage = BOTH_CHAINS;
}

void hud_target_group_begin(HudTargetGroup *g)
{
    if (!at(g, SETUP_CHAIN)) return;
    hud_packet_begin(&g->writer);
    g->stage = STREAM;
}

void hud_target_group_reg(HudTargetGroup *g, uint64_t reg, uint64_t value)
{
    if (at(g, STREAM)) hud_packet_reg(&g->writer, reg, value);
}

void hud_target_group_end(HudTargetGroup *g)
{
    if (!at(g, STREAM)) return;
    hud_packet_end(&g->writer);
    g->stage = STREAM_DONE;
}

static int take(HudTargetGroup *g, const LateHudView *finished, const HudTargetProof *proof,
                const HudSavedTargets *saved, const LateHudAttempt *attempt, int checked, uint32_t depth_psm)
{
    if (!g || g->stage == TAKEN) return -1;
    const unsigned stage = g->stage;
    g->stage = TAKEN;
    if (stage == NO_CHAIN && !checked) return hud_ct32_take(&g->writer, NULL);
    if ((stage != BOTH_CHAINS && stage != NO_CHAIN) || !is_local(finished, 1)) return -1;
    const HudTargetBinding live = binding_of(finished);
    if (!same_binding(&g->binding, &live)) return -1;
    const HudFillWidths *fills = NULL;
    if (checked) {
        if (!attempt || !same_binding(&live, &attempt->binding)) return -1;
        const HudSnapshotResult *snapshot = &attempt->snapshot;
        if (stage == NO_CHAIN) {
            const HudSnapshotOutcome skip = snapshot->returned ?
                                            HUD_SNAPSHOT_INVALID : HUD_SNAPSHOT_UNAVAILABLE;
            if (snapshot->outcome != skip) return -1;
            return hud_ct32_take(&g->writer, NULL);
        }
        if (!snapshot->returned || snapshot->outcome != HUD_SNAPSHOT_DRAW) return -1;
        fills = &snapshot->fills;
    }
    if (!proof || !saved || !same_binding(&live, &proof->binding) ||
        !same_binding(&live, &saved->binding) || saved->context != proof->hud.context ||
        !valid_layout(proof)) return -1;
    /* A Z24 restore may use a different ZBP or mask than temporary setup.
     * All bits other than ZBP and ZMSK must be exactly the Z24 wire nibble. */
    if (depth_psm && (saved->zbuf & ~UINT64_C(0x00000001000001ff)) != depth_psm) return -1;

    const int count = hud_ct32_take_matching(&g->writer, &proof->hud, fills);
    if (count <= 0) return -1;
    uint8_t *hud = g->writer.bytes;
    if (g->writer.capacity_qw - (unsigned)count < TARGET_WORDS) {
        ad(hud, 0, 0); /* Even the inner tag must stay unusable on refusal. */
        return -1;
    }

    const unsigned bank = proof->hud.context - 1u;
    const unsigned view = live.view;
    uint8_t *base = hud - TARGET_WORDS * QW;
    uint8_t *restore = hud + (unsigned)count * QW;
    /* Use the old HUD tag slot for the last setup write. The already
     * validated HUD payload stays where hud_ct32_take left it. */
    ad(base + QW, 0x4c + bank, proof->color_page[view] | (UINT64_C(8) << 16) |
                               (UINT64_C(0xff000000) << 32));
    ad(base + 2 * QW, 0x4e + bank, proof->depth_page[view] | depth_psm | (UINT64_C(1) << 32));
    ad(base + 3 * QW, 0x18 + bank, proof->hud.offset_x | ((uint64_t)proof->hud.offset_y << 32));
    ad(hud, 0x40 + bank, (UINT64_C(511) << 16) | (UINT64_C(223) << 48));
    ad(restore, 0x4c + bank, saved->frame);
    ad(restore + QW, 0x4e + bank, saved->zbuf);
    ad(restore + 2 * QW, 0x18 + bank, saved->xyoffset);
    ad(restore + 3 * QW, 0x40 + bank, saved->scissor);
    const unsigned total = (unsigned)count + 2 * TARGET_WORDS;
    ad(base, 0x0e, UINT64_C(0x1000000000008000) | (total - 1u));
    return (int)total;
}

int hud_target_group_take(HudTargetGroup *g, const LateHudView *finished,
                          const HudTargetProof *proof, const HudSavedTargets *saved)
{
    return take(g, finished, proof, saved, NULL, 0, 0);
}

static int take_checked(HudTargetGroup *g, const LateHudView *finished,
                         const HudTargetProof *proof, const HudSavedTargets *saved,
                         const LateHudAttempt *attempt, uint32_t depth_psm)
{
    if (!g || g->stage == TAKEN) return -1;
    const int count = take(g, finished, proof, saved, attempt, 1, depth_psm);
    /* Consume the inner writer even when binding or outcome refused early. */
    if (count < 0) (void)hud_ct32_take(&g->writer, NULL);
    return count;
}

int hud_target_group_take_checked(HudTargetGroup *g, const LateHudView *finished,
                                  const HudTargetProof *proof, const HudSavedTargets *saved,
                                  const LateHudAttempt *attempt)
{
    return take_checked(g, finished, proof, saved, attempt, 0);
}

int hud_target_group_take_checked_z24(HudTargetGroup *g, const LateHudView *finished,
                                      const HudTargetProof *proof, const HudSavedTargets *saved,
                                      const LateHudAttempt *attempt)
{
    return take_checked(g, finished, proof, saved, attempt, Z24_PSM);
}
