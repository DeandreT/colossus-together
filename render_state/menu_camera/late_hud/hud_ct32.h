/* SPDX-License-Identifier: MIT */
#ifndef COOP_HUD_CT32_H
#define COOP_HUD_CT32_H

#include "hud_extra_restore.h"
#include "hud_packet.h"

enum {
    HUD_CT32_EXTRA_QWORDS = 4 + HUD_EXTRA_RESTORE_QWORDS,
    HUD_CT32_MAX_QWORDS = HUD_PACKET_MAX_QWORDS + HUD_CT32_EXTRA_QWORDS
};

/* A non-null proof attests this exact active LOCAL 512x224 CT32 HUD target,
 * its DC and offsets, FBMSK=0xff000000 and masked depth writes. The caller
 * independently verifies the context (1 or 2) and a current, legal shadow
 * of the selected context and global words. PABE is 0 or 1; SCANMSK is 0,
 * 2 or 3. Pass NULL when target or state evidence is missing. */
typedef struct {
    const HudExtraShadow *shadow;
    unsigned context, pabe, scanmsk;
    uint16_t offset_x, offset_y;
} HudCt32Proof;

/* Use instead of the legacy take, at the verified drain. Prepare and
 * forward the original HUD callbacks unchanged. Use the same writer buffer
 * with capacity for its legacy packet plus HUD_CT32_EXTRA_QWORDS. This
 * replaces the private packet in place: a positive result is its exact QW
 * count including one tag. Zero is a normal no-HUD skip, needing no proof.
 * On -1, withhold the private group, with no fallback or retry. Repeated
 * takes cannot change an already accepted packet.
 *
 * Keep this buffer aligned, private and disjoint from writer, proof,
 * shadow, targets and all other live group storage. Keep it private until
 * a positive take and avoid reuse through the last reader. The caller
 * owns full FRAME/ZBUF/SCISSOR/XYOFFSET setup and restore outside the
 * packet, a serialized empty primitive boundary and the fresh tag for
 * subsequent work. This entry only encodes bytes. */
int hud_ct32_take(HudPacketWriter *, const HudCt32Proof *);

/* Target-group plumbing: the same take with optional exact fill widths. */
int hud_ct32_take_matching(HudPacketWriter *, const HudCt32Proof *, const HudFillWidths *);

#endif
