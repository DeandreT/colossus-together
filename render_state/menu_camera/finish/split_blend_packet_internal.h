/* SPDX-License-Identifier: MIT */
#ifndef MENU_SPLIT_BLEND_PACKET_INTERNAL_H
#define MENU_SPLIT_BLEND_PACKET_INTERNAL_H

#include "split_blend_packet.h"

enum { SPLIT_BLEND_Z32_PSM = 0, SPLIT_BLEND_Z24_PSM = 1u << 24 };

/* Internal encoder. Callers supply checked storage for the selected payload
 * and vouch for the uniform depth format through their public entry point. */
#if defined(__GNUC__)
__attribute__((visibility("hidden")))
#endif
int split_blend_encode_payload(const CopiedSplit *, const ViewHistory *,
                               const LateHudFrame *, const LateHudView *, unsigned previous,
                               const CsReadProof *, const SplitBlendTargetProof *,
                               const SplitBlendPriorProof *, SplitBlendPriorContents expected,
                               unsigned zbuf_psm, uint8_t *out);

#endif
