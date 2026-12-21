/* SPDX-License-Identifier: MIT */
#ifndef MENU_SPLIT_COLOR_H
#define MENU_SPLIT_COLOR_H

#include "copy_layout.h"
#include "hud_target_group.h"
#include "split_setup_packet.h"

/* One serialized direct-to-copy LOCAL split pass. Zero for each new pass;
 * keep fields private. No pointers or rights are carried by this record. */
typedef struct {
    LateHudBinding drawn[2];
    uint16_t color_page[2];
    unsigned step;
} SplitColorPass;

/* Use in draw_view instead of the standalone check, after independently
 * refreshing the actual setup expectation. Only issue the exact checked
 * bytes with those rights and bindings held. A refusal fails the draw. */
int split_color_check_scene(SplitColorPass *, const McdState *, const LateHudFrame *,
                            uint32_t requested, const LateHudView *, const SplitSetupExpectation *,
                            const void *bytes, size_t length);

/* Use in the verified drain instead of the standalone checked HUD take.
 * Same ownership and one-shot rules. Close the verified finish even on
 * refusal; hold both groups private and fail the pass on a negative result. */
int split_color_take_hud(SplitColorPass *, HudTargetGroup *, const LateHudView *,
                        const HudTargetProof *, const HudSavedTargets *, const LateHudAttempt *);

/* In submission, compare the independently finalized direct split surface
 * with the exact candidate before reservation. Output is separate immutable
 * provisional storage; keep it only for that exact acknowledged submission.
 * Later copy uses it with the issued lease and independently verified
 * destination. This grants no retention, completion or destination rights. */
int split_color_freeze(SplitColorPass *, const LateHudFrame *, const CopySurface *final,
                       const MchSubmission *candidate, CopySurface *provisional);

#endif
