/* SPDX-License-Identifier: MIT */
#ifndef MENU_SPLIT_BLEND_PACKET_H
#define MENU_SPLIT_BLEND_PACKET_H

#include "copied_split.h"

enum { SPLIT_BLEND_PACKET_BYTES = 464, SPLIT_BLEND_HUD_PACKET_BYTES = 688 };

typedef struct {
    _Alignas(16) uint8_t bytes[SPLIT_BLEND_PACKET_BYTES];
} SplitBlendPacket;

typedef struct {
    _Alignas(16) uint8_t bytes[SPLIT_BLEND_HUD_PACKET_BYTES];
} SplitBlendHudPacket;

_Static_assert(sizeof(SplitBlendPacket) == SPLIT_BLEND_PACKET_BYTES, "blend packet size");
_Static_assert(_Alignof(SplitBlendPacket) >= 16, "blend packet alignment");
_Static_assert(sizeof(SplitBlendHudPacket) == SPLIT_BLEND_HUD_PACKET_BYTES, "HUD blend packet size");
_Static_assert(_Alignof(SplitBlendHudPacket) >= 16, "HUD blend packet alignment");

typedef enum {
    SPLIT_BLEND_PRIOR_UNKNOWN = 0,
    SPLIT_BLEND_PRIOR_NO_OVERLAYS,
    SPLIT_BLEND_PRIOR_LOCAL_HP_GRIP_ONLY
} SplitBlendPriorContents;

/* Fresh, independent classification of the exact final copied contents
 * for this read's frame and view. origin describes the prior coordinates.
 * LOCAL_HP_GRIP_ONLY attests the known local HP/grip HUD bounds (including
 * player ticks) and no other overlay. CPU history or a HUD attempt is not
 * evidence of the final overlay set. */
typedef struct {
    LateHudFrame frame;
    uint64_t content_id;
    uint32_t view;
    LateHudOrigin origin;
    SplitBlendPriorContents contents;
} SplitBlendPriorProof;

typedef struct {
    uint32_t page, count; /* Exact nominated span in 8192-byte GS pages. */
} SplitBlendSpan;

/* Independently verify the actual local target for this frame/view/DC.
 * Supply both 512x224 CT32 color spans (512 pitch), both distinct masked
 * 512x224 depth spans in the format required by the entry point (Z32 for
 * the packet builders), and separately attest the exact active 56-page half
 * of the preceding image's actual backing. Do not infer that span from the
 * copied image dimensions. context is the independently verified GS context (1 or 2). Set ready to
 * 1 only with those bindings and exclusive target ownership through the
 * ordered work and restoration. */
typedef struct {
    LateHudFrame frame;
    uint32_t view, dc, context, ready;
    SplitBlendSpan color[VH_VIEWS], depth[VH_VIEWS], prior_half;
} SplitBlendTargetProof;

/* In the actual draw_view, after vh_begin_view and before stage, pass its
 * exact previous result and the same fresh evidence as copied_split_view.
 * Here CS_VISIBLE includes copy completion and ordered texture-cache
 * visibility after the last write; CS_RETAINED/EXCLUDED cover the entire
 * backing through the last queued read. CS_COMPATIBLE affirms the final
 * contents of all sampled pixels are suitable for this operation.
 * The clean builder requires NO_OVERLAYS with prior LOCAL origin.
 *
 * Inputs and aligned output are separate serialized storage. Returns 1
 * with a 29-QW normal GIF packet (no DMA tag), or 0 without changing out.
 * Missing evidence skips the blend. The packet neither submits work nor
 * restores state; the owning caller holds on uncertain work or restoration. */
int split_blend_packet_build(const CopiedSplit *, const ViewHistory *, const LateHudFrame *,
                             const LateHudView *, unsigned previous, const CsReadProof *,
                             const SplitBlendTargetProof *, const SplitBlendPriorProof *,
                             SplitBlendPacket *out);

/* Same contract, for LOCAL_HP_GRIP_ONLY. Emits 43 QWs and does not blend
 * local [0,136) x [200,217): current scene pixels there, including the
 * margin, stay untouched. Issue, if authorized, before the new HUD. */
int split_blend_hud_packet_build(const CopiedSplit *, const ViewHistory *, const LateHudFrame *,
                                 const LateHudView *, unsigned previous, const CsReadProof *,
                                 const SplitBlendTargetProof *, const SplitBlendPriorProof *,
                                 SplitBlendHudPacket *out);

/* Opt in to either verified GS context (proof->context is exactly 1 or 2).
 * All other proof and storage requirements above apply. The original
 * entry points accept only context 1. The caller independently owns the
 * real source rights and full blend setup and restoration; the HUD-only
 * restore does not restore texture or other blend state. */
int split_blend_packet_build_for_context(const CopiedSplit *, const ViewHistory *,
                                         const LateHudFrame *, const LateHudView *, unsigned previous, const CsReadProof *,
                                         const SplitBlendTargetProof *, const SplitBlendPriorProof *,
                                         SplitBlendPacket *out);

int split_blend_hud_packet_build_for_context(const CopiedSplit *, const ViewHistory *,
                                             const LateHudFrame *, const LateHudView *, unsigned previous, const CsReadProof *,
                                             const SplitBlendTargetProof *, const SplitBlendPriorProof *,
                                             SplitBlendHudPacket *out);

#endif
