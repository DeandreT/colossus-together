/* SPDX-License-Identifier: MIT */
#ifndef COOP_HUD_TARGET_GROUP_H
#define COOP_HUD_TARGET_GROUP_H

#include "hud_ct32.h"
#include "late_hud.h"

enum { HUD_TARGET_GROUP_MAX_QWORDS = HUD_CT32_MAX_QWORDS + 8 };

typedef LateHudBinding HudTargetBinding;

typedef struct {
    HudTargetBinding binding;
    HudCt32Proof hud;
    /* Each base names a separately proven 56-page span. Color is CT32
     * in adjacent view order; depth is Z32 for default entries. Both
     * are pitched at 512 pixels. */
    uint16_t color_page[2], depth_page[2];
} HudTargetProof;

/* Non-null only with independently attested current, legal full words
 * for the selected context, even if they differ from the HUD target. */
typedef struct {
    HudTargetBinding binding;
    uint64_t frame, zbuf, xyoffset, scissor;
    unsigned context;
} HudSavedTargets;

/* Caller-owned; fields private. Use separate, aligned packet storage. */
typedef struct {
    HudPacketWriter writer;
    HudTargetBinding binding;
    unsigned stage;
} HudTargetGroup;

/* At the actual LOCAL split draw, before the finish window opens. Pass
 * offsets verified for this DC. Storage must be 16-byte aligned, private,
 * and disjoint from all inputs, bookkeeping and other live groups.
 * Capacity includes the single final tag. Reuse only after the last read. */
int hud_target_group_prepare(HudTargetGroup *, void *storage, unsigned capacity_qw,
                             const LateHudView *, uint16_t offset_x, uint16_t offset_y);

/* Forward both chain_dc calls and the complete begin/reg/end stream
 * in original order. These calls stage bytes only. */
void hud_target_group_chain(HudTargetGroup *, uint32_t dc);
void hud_target_group_begin(HudTargetGroup *);
void hud_target_group_reg(HudTargetGroup *, uint64_t reg, uint64_t value);
void hud_target_group_end(HudTargetGroup *);

/* One take at the verified drain with fresh view and target evidence.
 * The caller attests exclusive ownership/lifetimes, current effective
 * shadows, exact format, actual offsets and legal full saved target words.
 * Setup, HUD, and restore form one ordered GIF packet at an empty primitive
 * boundary. No interleaved writes or issue by these helpers. Positive is
 * the exact QW count including the tag; 0 is a clean no-HUD skip. On -1 hold
 * the entire attempted frame private, with no retry or fallback. */
int hud_target_group_take(HudTargetGroup *, const LateHudView *finished,
                          const HudTargetProof *, const HudSavedTargets *);

/* Use instead of the legacy take. Pass this finish's unmodified attempt
 * record from the ordinary or staged checked-HUD finish. A proven no-draw snapshot and
 * no stream permits skipping without target/shadow proof; missing evidence
 * fails. Same ownership and one-take rules. Keep both views private, even
 * after one take succeeds, until the pair validates. */
int hud_target_group_take_checked(HudTargetGroup *, const LateHudView *finished,
                                  const HudTargetProof *, const HudSavedTargets *,
                                  const LateHudAttempt *);

/* Same checked take. On a draw this entry attests both independently verified
 * 56-page depth spans are Z24 and the selected context uses that format.
 * Temporary Z24 depth writes are masked. Independently attest the selected
 * context's canonical saved Z24 ZBUF; it is restored unchanged. A proven
 * no-stream skip still needs no target or saved-state proof. */
int hud_target_group_take_checked_z24(HudTargetGroup *, const LateHudView *finished,
                                      const HudTargetProof *, const HudSavedTargets *,
                                      const LateHudAttempt *);

#endif
