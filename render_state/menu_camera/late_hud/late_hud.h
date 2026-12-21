#ifndef COOP_LATE_HUD_H
#define COOP_LATE_HUD_H

#include "hud.h"
#include "menu_camera_decision.h"

/* Zero once per decision owner. Share this state between both views. */
typedef struct {
    uint64_t attempted_frame;
    uint32_t attempted_views;
} LateHudState;

/* Fresh, authoritative caller evidence, independent of the view's bindings. */
typedef struct {
    uint64_t frame_id;
    uint64_t identity_gen;
    uint32_t lifecycle_published;
} LateHudFrame;

typedef enum {
    LATE_HUD_ORIGIN_UNKNOWN = 0,
    LATE_HUD_ORIGIN_LEGACY,
    LATE_HUD_ORIGIN_LOCAL
} LateHudOrigin;

typedef struct {
    uint64_t frame_id;
    uint64_t identity_gen;
    const uint32_t *render_state;
    size_t render_state_bytes;
    uint32_t view;
    uint32_t actor;
    uint32_t dc;
    /* Fresh proof: this view finished successfully, has not started draining,
     * still owns its active DC, and no builder is open. */
    uint32_t finish_window_open;
    /* Trusted convention of the active DC and viewport. Do not infer it from
     * the DC address or state +0xe0; supply UNKNOWN if it cannot be attested. */
    LateHudOrigin origin;
} LateHudView;

typedef struct {
    uint64_t frame_id, identity_gen;
    uint32_t view, actor, dc;
} LateHudBinding;

typedef struct {
    LateHudBinding binding;
    HudSnapshotResult snapshot;
} LateHudAttempt;

/* The caller supplies the actual state of this consumed split render. The frame,
 * finish window, viewport, DC, origin, bindings and lifetimes must be stable
 * through the entire serialized call. Callbacks cannot yield or reenter. Invalidate
 * the decision/window on any veto, fallback or lost view ownership; advance
 * identity on replacement or retirement. snapshot still independently validates
 * the exact actor's current bank.
 *
 * Returns 1 when coop_draw_hud draws, 0 on a skip. At most one helper attempt
 * per eligible view/frame, even if snapshot then reports an invalid bank. */
int late_hud_draw(LateHudState *, const McdState *, const LateHudFrame *,
                  const LateHudView *, const HudCallbacks *);

/* As above, for LOCAL views only when attempt is supplied. Use a zeroed,
 * disjoint record for this view. Inspect it read-only after the call. */
int late_hud_draw_recording(LateHudState *, const McdState *, const LateHudFrame *,
                            const LateHudView *, const HudCallbacks *, LateHudAttempt *attempt);

#endif
