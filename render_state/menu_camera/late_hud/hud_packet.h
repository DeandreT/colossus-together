/* SPDX-License-Identifier: MIT */
#ifndef COOP_HUD_PACKET_H
#define COOP_HUD_PACKET_H

#include <stdint.h>
#include "hud.h"

enum { HUD_PACKET_QWORD_BYTES = 16, HUD_PACKET_MAX_QWORDS = 24 };

/* Caller-owned bookkeeping; do not modify these fields between calls. */
typedef struct {
    uint8_t *bytes;
    unsigned capacity_qw, writes, view, phase;
    uint16_t offset_x, offset_y;
} HudPacketWriter;

/* Prepare a separate writer and storage before every view attempt, even if
 * the HUD may skip. The caller attests a current LOCAL 512x224 view and
 * supplies the active DC's XYOFFSET by value. Storage must be writable,
 * 16-byte aligned and disjoint from the writer, live bindings and any
 * in-flight packet. Capacity includes the tag. Preparation invalidates
 * the old tag in usable storage. */
void hud_packet_prepare(HudPacketWriter *, void *storage, unsigned capacity_qw,
                        unsigned view, uint16_t offset_x, uint16_t offset_y);

/* A stable binding must forward the actual complete HudCallbacks
 * begin/reg/end sequence in order. A dropped whole optional fill is
 * indistinguishable from a zero-width fill. Defer both chain_dc callbacks
 * as a private full setup -> reserved HUD -> full restoration group.
 * Never issue on either chain callback or move HUD past restoration. */
void hud_packet_begin(HudPacketWriter *);
void hud_packet_reg(HudPacketWriter *, uint64_t reg, uint64_t value);
void hud_packet_end(HudPacketWriter *);

/* Take once at the verified drain for independently verified context 1.
 * A positive QW count includes the tag
 * (P1 15/18/21, P2 18/21/24); set the actual length in place before any
 * exposure. Zero means no HUD began (a normal skip, e.g. no snapshot).
 * On -1, withhold the whole group and fail via drain. Reuse storage only
 * after the last reader. This encodes bytes only and grants no issue authority. */
int hud_packet_take(HudPacketWriter *);

/* Same take contract with a caller-verified context (1 or 2). Authorize the
 * exact local HUD context, DC, offsets and target masks independently of the
 * scene and view index. Protect global and selected-context state through
 * full setup, the reserved HUD and full restoration. Forward the complete,
 * unmodified original callback stream: this validates it before retargeting
 * TEST, ALPHA and PRIM.CTXT. An unproved/invalid context (pass 0 if unknown)
 * fails begun work without a valid tag; no HUD begun still skips. There is
 * no retry, cache, resource lifetime or issue authority. */
int hud_packet_take_for_context(HudPacketWriter *, unsigned context);

/* Target-group plumbing: NULL preserves grammar-only validation. Otherwise
 * match both fill identities, including absence for each zero width. */
int hud_packet_take_matching(HudPacketWriter *, unsigned context, const HudFillWidths *);

#endif
