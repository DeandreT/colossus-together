/* SPDX-License-Identifier: MIT */
#include "split_blend_group.h"
#include "split_blend_packet_internal.h"

enum { QW = 16, FRAME_1 = 0x4c, ZBUF_1 = 0x4e, XYOFFSET_1 = 0x18, SCISSOR_1 = 0x40 };

_Static_assert(sizeof(SplitBlendGroupPacket) == SPLIT_BLEND_GROUP_HUD_QWORDS * QW, "packet extent");

static void ad(unsigned char *p, unsigned reg, uint64_t word)
{
    for (unsigned i = 0; i < 8; ++i, word >>= 8) p[i] = (unsigned char)word;
    p[8] = (unsigned char)reg;
    for (unsigned i = 9; i < QW; ++i) p[i] = 0;
}

static int current_saved(const LateHudFrame *frame, const LateHudView *view,
                         const SplitBlendTargetProof *target, const SplitBlendSaved *s)
{
    return frame && view && target && s && frame->lifecycle_published == 1u &&
           s->frame.frame_id == frame->frame_id && s->frame.identity_gen == frame->identity_gen &&
           s->frame.lifecycle_published == frame->lifecycle_published &&
           s->view == view->view && s->actor == view->actor && s->dc == view->dc &&
           s->extra.context == target->context;
}

static int canonical_targets(const SplitBlendSaved *s, unsigned zbuf_psm)
{
    /* Outside ZBP and ZMSK, require exactly the selected wire PSM.
     * This also rejects internal format identifiers and reserved bits. */
    const uint64_t scissor = s->scissor;
    return !(s->frame_word & ~UINT64_C(0xffffffff003f01ff)) &&
           (s->frame_word & UINT64_C(0x003f0000)) &&
           (s->frame_word & UINT64_C(0x003f0000)) <= UINT64_C(0x00200000) &&
           (s->zbuf & ~UINT64_C(0x00000001000001ff)) == zbuf_psm &&
           !(s->xyoffset & ~UINT64_C(0x0000ffff0000ffff)) &&
           !(scissor & ~UINT64_C(0x07ff07ff07ff07ff)) &&
           (scissor & 2047u) <= ((scissor >> 16) & 2047u) &&
           ((scissor >> 32) & 2047u) <= (scissor >> 48);
}

static int begin_group(SplitBlendGroup *out)
{
    if (!out || ((uintptr_t)out & 15u) || out->attempted) return 0;
    out->attempted = 1;
    ad((unsigned char *)&out->packet, 0, 0);
    return 1;
}

static unsigned encode_group(const CopiedSplit *copy, const ViewHistory *history,
                             const LateHudFrame *frame, const LateHudView *view, unsigned previous,
                             const CsReadProof *live, const SplitBlendTargetProof *target,
                             const SplitBlendPriorProof *prior, const SplitBlendSaved *saved,
                             SplitBlendGroup *out, unsigned capacity_qw, unsigned zbuf_psm)
{
    unsigned char *const bytes = (unsigned char *)&out->packet;
    if (!prior || capacity_qw > SPLIT_BLEND_GROUP_HUD_QWORDS ||
        !current_saved(frame, view, target, saved) || !canonical_targets(saved, zbuf_psm)) return 0;

    unsigned total;
    switch (prior->contents) {
    case SPLIT_BLEND_PRIOR_NO_OVERLAYS:
        total = SPLIT_BLEND_GROUP_CLEAN_QWORDS;
        break;
    case SPLIT_BLEND_PRIOR_LOCAL_HP_GRIP_ONLY:
        total = SPLIT_BLEND_GROUP_HUD_QWORDS;
        break;
    default:
        return 0;
    }
    if (capacity_qw < total ||
        !split_blend_encode_payload(copy, history, frame, view, previous, live, target, prior,
                                    prior->contents, zbuf_psm, bytes)) return 0;

    /* The existing builder supplied the payload in its final position.
     * Invalidate its tag until the complete restoration is present. */
    ad(bytes, 0, 0);
    unsigned char *tail = bytes + QW * (total - SPLIT_BLEND_GROUP_EXTRA_QWORDS);
    if (blend_extra_restore(tail, BLEND_EXTRA_RESTORE_QWORDS, target->context, &saved->extra) !=
        BLEND_EXTRA_RESTORE_QWORDS) return 0;
    tail += QW * BLEND_EXTRA_RESTORE_QWORDS;
    const unsigned bank = target->context - 1u;
    ad(tail, FRAME_1 + bank, saved->frame_word);
    ad(tail + QW, ZBUF_1 + bank, saved->zbuf);
    ad(tail + 2 * QW, XYOFFSET_1 + bank, saved->xyoffset);
    ad(tail + 3 * QW, SCISSOR_1 + bank, saved->scissor);
    ad(bytes, 0x0e, UINT64_C(0x1000000000008000) | (total - 1u));
    return total;
}

unsigned split_blend_group_build(const CopiedSplit *copy, const ViewHistory *history,
                                 const LateHudFrame *frame, const LateHudView *view, unsigned previous,
                                 const CsReadProof *live, const SplitBlendTargetProof *target,
                                 const SplitBlendPriorProof *prior, const SplitBlendSaved *saved,
                                 SplitBlendGroup *out, unsigned capacity_qw)
{
    if (!begin_group(out)) return 0;
    return encode_group(copy, history, frame, view, previous, live, target, prior, saved, out,
                        capacity_qw, SPLIT_BLEND_Z32_PSM);
}

unsigned split_blend_group_build_z24(const CopiedSplit *copy, const ViewHistory *history,
                                     const LateHudFrame *frame, const LateHudView *view, unsigned previous,
                                     const CsReadProof *live, const SplitBlendTargetProof *target,
                                     const SplitBlendPriorProof *prior, const SplitBlendSaved *saved,
                                     SplitBlendGroup *out, unsigned capacity_qw)
{
    if (!begin_group(out)) return 0;
    return encode_group(copy, history, frame, view, previous, live, target, prior, saved, out,
                        capacity_qw, SPLIT_BLEND_Z24_PSM);
}

#ifdef MENU_FINISH_HAS_SPLIT_COLOR_BLEND_MATCH
unsigned split_blend_group_build_for_color(
    const SplitColorPass *pass, SplitColorDepth depth, const CopiedSplit *copy, const ViewHistory *history,
    const LateHudFrame *frame, const LateHudView *view, unsigned previous, const CsReadProof *live,
    const SplitBlendTargetProof *target, const SplitBlendPriorProof *prior, const SplitBlendSaved *saved,
    SplitBlendGroup *out, unsigned capacity_qw)
{
    if (!begin_group(out) || !target ||
        !split_color_matches_blend(pass, frame, view, depth, target->color[0].page, target->color[1].page))
        return 0;
    return encode_group(copy, history, frame, view, previous, live, target, prior, saved, out,
                        capacity_qw, depth == SPLIT_COLOR_Z24 ? SPLIT_BLEND_Z24_PSM : SPLIT_BLEND_Z32_PSM);
}
#endif
