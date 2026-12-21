/* SPDX-License-Identifier: MIT */
#ifndef MENU_SPLIT_BLEND_GROUP_H
#define MENU_SPLIT_BLEND_GROUP_H

#include "blend_extra_restore.h"
#include "split_blend_packet.h"
#ifdef MENU_FINISH_HAS_SPLIT_COLOR_BLEND_MATCH
#include "split_color.h"
#endif

enum {
    SPLIT_BLEND_GROUP_EXTRA_QWORDS = BLEND_EXTRA_RESTORE_QWORDS + 4,
    SPLIT_BLEND_GROUP_CLEAN_QWORDS = SPLIT_BLEND_PACKET_BYTES / 16 + SPLIT_BLEND_GROUP_EXTRA_QWORDS,
    SPLIT_BLEND_GROUP_HUD_QWORDS = SPLIT_BLEND_HUD_PACKET_BYTES / 16 + SPLIT_BLEND_GROUP_EXTRA_QWORDS
};

/* Independently observed and legal pre-blend state for this exact active
 * binding. The context in extra applies to all banked words below as well.
 * FRAME must be CT32. ZBUF must be canonical wire Z32 or Z24 as required
 * by the entry point; observe it independently of the temporary setup. */
typedef struct {
    LateHudFrame frame;
    uint32_t view, actor, dc;
    BlendExtraShadow extra;
    uint64_t frame_word, zbuf, xyoffset, scissor;
} SplitBlendSaved;

typedef union {
    SplitBlendPacket clean;
    SplitBlendHudPacket protected_hud;
    _Alignas(16) unsigned char bytes[SPLIT_BLEND_GROUP_HUD_QWORDS * 16];
} SplitBlendGroupPacket;

typedef struct {
    SplitBlendGroupPacket packet;
    unsigned attempted;
} SplitBlendGroup;

/* Inside the actual split draw between vh_begin_view and vh_stage_view.
 * Use one fresh attempt (attempted = 0), with stable independently verified
 * proofs and private aligned storage disjoint from all inputs and live
 * groups. Reuse only in a different draw after all readers release it.
 * The existing copied-image, continuity, target and classification contracts
 * still apply. This entry point requires two attested Z32 depth spans
 * and the saved Z32 ZBUF for the touched context.
 * The owner supplies an empty primitive boundary, exact
 * ordering and ownership through completion, without interleaved writes.
 *
 * A positive return is the exact QW count at &out->packet (read as bytes)
 * including the single packed tag. capacity_qw is the permitted packet size,
 * at most SPLIT_BLEND_GROUP_HUD_QWORDS. Zero skips before issue: a fresh
 * refusal invalidates the tag, and a repeated call changes nothing. The
 * helper neither issues nor recovers work. Later work starts with a fresh
 * tag and fresh vertex attributes. */
unsigned split_blend_group_build(const CopiedSplit *, const ViewHistory *,
                                 const LateHudFrame *, const LateHudView *, unsigned previous,
                                 const CsReadProof *, const SplitBlendTargetProof *,
                                 const SplitBlendPriorProof *, const SplitBlendSaved *,
                                 SplitBlendGroup *out, unsigned capacity_qw);

/* Same contract and footprint. Calling this entry point explicitly attests
 * that both independently verified depth spans are Z24 for this use, with
 * the exact current canonical Z24 ZBUF separately observed for the selected
 * context. Do not infer either span's format from the saved ZBUF or pages. */
unsigned split_blend_group_build_z24(const CopiedSplit *, const ViewHistory *,
                                     const LateHudFrame *, const LateHudView *, unsigned previous,
                                     const CsReadProof *, const SplitBlendTargetProof *,
                                     const SplitBlendPriorProof *, const SplitBlendSaved *,
                                     SplitBlendGroup *out, unsigned capacity_qw);

#ifdef MENU_FINISH_HAS_SPLIT_COLOR_BLEND_MATCH
/* Complete blend for an actual draw in the checked direct color pass. In
 * addition to the standalone contracts, bind both ordered color pages and
 * the explicit depth format to its checked scene. Target depth spans,
 * context and saved words still need independent proof. Before issue, a
 * mismatch consumes the fresh group with a zero tag and leaves the pass
 * unchanged. Never retry issued or uncertain work. */
unsigned split_blend_group_build_for_color(
    const SplitColorPass *, SplitColorDepth, const CopiedSplit *, const ViewHistory *,
    const LateHudFrame *, const LateHudView *, unsigned previous, const CsReadProof *,
    const SplitBlendTargetProof *, const SplitBlendPriorProof *, const SplitBlendSaved *,
    SplitBlendGroup *out, unsigned capacity_qw);
#endif

#endif
