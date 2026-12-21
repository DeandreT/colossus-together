#include "late_hud.h"

enum {
    LOCAL_ORIGIN_WORD = 0xe0 / 4,
    ACTIVE_DC_WORD = 0xe4 / 4,
    FIRST_ACTOR_WORD = 0x140 / 4,
    ACTIVE_VIEW_WORD = 0x14c / 4,
    REQUIRED_STATE_BYTES = 0x150
};

int late_hud_draw_recording(LateHudState *hud, const McdState *decision,
                            const LateHudFrame *current, const LateHudView *view,
                            const HudCallbacks *callbacks, LateHudAttempt *attempt) {
    uint32_t bit;
    const uint32_t *state;

    if (!hud || !decision || !current || !view || !callbacks ||
        view->finish_window_open != 1u || view->view > 1u ||
        (view->origin != LATE_HUD_ORIGIN_LEGACY && view->origin != LATE_HUD_ORIGIN_LOCAL) ||
        (attempt && view->origin != LATE_HUD_ORIGIN_LOCAL) ||
        view->frame_id != current->frame_id ||
        view->identity_gen != current->identity_gen ||
        current->frame_id < hud->attempted_frame ||
        decision->phase != MCD_PHASE_RENDERING ||
        mcd_query_effective_mode(decision, current->frame_id,
                                 current->lifecycle_published,
                                 current->identity_gen) != MCD_MODE_SPLIT) return 0;

    bit = 1u << view->view;
    if (hud->attempted_frame == current->frame_id &&
        (hud->attempted_views & bit) != 0u) return 0;

    state = view->render_state;
    if (!state || ((uintptr_t)state & 3u) ||
        view->render_state_bytes < REQUIRED_STATE_BYTES || !view->actor ||
        !view->dc || (view->dc & 15u) ||
        (state[LOCAL_ORIGIN_WORD] != 0u) != (view->origin == LATE_HUD_ORIGIN_LOCAL) ||
        state[ACTIVE_VIEW_WORD] != view->view ||
        state[FIRST_ACTOR_WORD + view->view] != view->actor ||
        state[ACTIVE_DC_WORD] != view->dc) return 0;

    if (hud->attempted_frame != current->frame_id) {
        hud->attempted_frame = current->frame_id;
        hud->attempted_views = 0u;
    }
    hud->attempted_views |= bit;
    if (attempt) {
        attempt->binding = (LateHudBinding){current->frame_id, current->identity_gen,
                                            view->view, view->actor, view->dc};
    }
    return coop_draw_hud_recording(callbacks, state, attempt ? &attempt->snapshot : NULL);
}

int late_hud_draw(LateHudState *hud, const McdState *decision,
                  const LateHudFrame *current, const LateHudView *view,
                  const HudCallbacks *callbacks) {
    return late_hud_draw_recording(hud, decision, current, view, callbacks, NULL);
}
