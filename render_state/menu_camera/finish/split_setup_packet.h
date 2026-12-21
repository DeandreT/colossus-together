/* SPDX-License-Identifier: MIT */
#ifndef MENU_SPLIT_SETUP_PACKET_H
#define MENU_SPLIT_SETUP_PACKET_H

#include "late_hud.h"

enum { SPLIT_SETUP_PACKET_BYTES = 112 };

typedef struct {
    _Alignas(16) uint8_t bytes[SPLIT_SETUP_PACKET_BYTES];
} SplitSetupPacket;

_Static_assert(sizeof(SplitSetupPacket) == SPLIT_SETUP_PACKET_BYTES, "split setup packet length");
_Static_assert(_Alignof(SplitSetupPacket) >= 16, "split setup packet alignment");

typedef struct {
    uint32_t page, count; /* In 8192-byte GS pages. */
} SplitSetupSpan;

typedef enum {
    SPLIT_SETUP_MASKED = 1,
    SPLIT_SETUP_WRITES_ALLOWED = 2
} SplitSetupWrites;

typedef struct {
    LateHudFrame frame;
    uint32_t view, actor, dc, context;
    LateHudOrigin origin;
    uint32_t ready; /* Exactly 1 only with independently verified current rights. */
    SplitSetupSpan color[2], depth[2];
    uint32_t frame_mask; /* Exact FRAME.FBMSK, including alpha. */
    SplitSetupWrites alpha, z;
    uint32_t prim; /* Exact 11-bit GS PRIM, including CTXT. */
} SplitSetupExpectation;

/* Call in the actual draw_view after binding LOCAL state and before issuing
 * the first scene draw. requested_view is the scheduler's argument, not a
 * value inferred from active. Expectation independently names the current
 * frame, actor/DC, view and context, the exact two owned CT32/Z32 pairs and
 * the permitted mask/primitive policy. Both color halves are adjacent in
 * view order. MASKED alpha requires the full alpha byte masked; permitting
 * alpha writes requires at least one alpha bit unmasked. z selects ZMSK.
 *
 * The caller owns the consumed base camera and private poses, actual
 * render_state storage, allocations, exclusion from all prior/other surfaces,
 * vertex convention, transport, and ordering. No copy, scene, finish or HUD
 * rights are granted here. Keep output separate from the inputs. On refusal
 * the builder leaves out unchanged.
 *
 * Immediately before issuing, refresh current, active and expectation
 * independently and check the actual immutable 16-byte-aligned payload,
 * with its exact length; the checker writes nothing. Recheck or reestablish
 * setup across any reset or setup change. Keep data coherent and prevent
 * intervening GS writes or interleaved paths through its use. The packet is
 * just normal-mode packed A+D setup, with no DMA tag or vertex kick. */
int split_setup_packet_build(const McdState *, const LateHudFrame *current,
                             uint32_t requested_view, const LateHudView *active,
                             const SplitSetupExpectation *, SplitSetupPacket *out);
int split_setup_packet_check(const McdState *, const LateHudFrame *current,
                             uint32_t requested_view, const LateHudView *active,
                             const SplitSetupExpectation *, const void *bytes, size_t length);

/* Same contracts, except these entries attest independently verified CT32/Z24
 * pairs: both depth spans are Z24, and the selected context uses that format.
 * Use fresh evidence for each call. Each span still occupies 56 GS pages. */
int split_setup_packet_build_z24(const McdState *, const LateHudFrame *current,
                                 uint32_t requested_view, const LateHudView *active,
                                 const SplitSetupExpectation *, SplitSetupPacket *out);
int split_setup_packet_check_z24(const McdState *, const LateHudFrame *current,
                                 uint32_t requested_view, const LateHudView *active,
                                 const SplitSetupExpectation *, const void *bytes, size_t length);

#endif
