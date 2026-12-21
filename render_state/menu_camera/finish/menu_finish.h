#ifndef MENU_FINISH_H
#define MENU_FINISH_H

#include "frame_handoff.h"
#include "late_hud.h"

/* Initialize decision with mcd_init and zero the remaining fields at a
 * quiescent boundary. One serialized owner; treat the fields as read-only. */
typedef struct {
    McdState decision;
    LateHudState hud;
    MchState handoff;
    uint32_t busy; /* Internal call/terminal hold state; no caller reset. */
} MenuFinishState;

typedef struct {
    void *user;
    McdCallbacks decision;
    const HudCallbacks *hud;

    /* Read fresh authoritative frame/publication/identity; return 0 when
     * current evidence or continued eligibility cannot be attested. */
    int (*current)(void *user, LateHudFrame *out);

    /* A successful draw_view returns the actual current view bindings with a
     * closed finish window. finish_view must check those bindings against
     * the active view before issuing anything. Return 1 only after exactly
     * that finish succeeds synchronously and opens the post-finish window.
     * drain_view is called once for that confirmed finish even if HUD is
     * vetoed. It must independently verify the same active ownership and
     * live bindings before any work, close the window and confirm the drain.
     * Refuse without touching an unverified or changed owner. Keep the
     * verified evidence stable throughout each call. */
    int (*draw_view)(void *user, const LateHudFrame *, uint32_t view, LateHudView *out);
    int (*finish_view)(void *user, const LateHudView *);
    int (*drain_view)(void *user, const LateHudView *);
    int (*draw_fullscreen)(void *user, const LateHudFrame *);

    /* Confirm the ordinary late slot and its valid packets/context. For
     * SKIPPED, independently confirm fade-only packets that can finish
     * without the scene or unsafe shadow-bank access. For SPLIT, account
     * for any late work and confirm no extra original finish is needed.
     * This callback must not itself issue the outer finish. */
    int (*late_packets)(void *user, const LateHudFrame *, MchBuildMode);
    int (*finish_outer)(void *user, const LateHudFrame *, MchBuildMode);

    /* At the ordinary copy point, obtain independent completion and
     * retention evidence for the previous submission. The exact source
     * must stay retained through the copy's confirmed last read. */
    int (*copy_proof)(void *user, uint64_t handoff_frame, MchCopyProof *out);
    uint32_t (*copy)(void *user, const MchSubmission *, const MchSourceLease *);

    /* Read the actual finalized binding. Dispatch only the reservation and
     * report the exact observed attempt and authoritative outcome. */
    int (*submission)(void *user, const LateHudFrame *, MchBuildMode, MchSubmission *out);
    MchSubmitResult (*submit)(void *user, const MchSubmission *, MchSubmission *actual);
} MenuFinishCallbacks;

typedef enum {
    MENU_FINISH_OK = 0,
    MENU_FINISH_REFUSED,
    MENU_FINISH_BUILD_FAILED,
    MENU_FINISH_COPY_FAILED,
    MENU_FINISH_SUBMIT_FAILED
} MenuFinishStatus;

/* One ordinary scheduler pass. fade_skipped is affirmative evidence that the
 * scene was skipped at full fade, not a request to recover a failed scene.
 * Callbacks do not reenter or alias state; only the decision drain and
 * restore callbacks may yield as documented. The top-level callbacks
 * confirm success with exactly 1, except submit, which reports an enum.
 * Nested McdCallbacks follow mcd_prepare_render: read_evidence succeeds
 * with nonzero, and drain and restore_fullscreen succeed with zero.
 * Missing decision drain/restore callbacks refuse that operation.
 * Nested HudCallbacks follow the HUD contract: snapshot reports failure
 * with zero, get_layer returns a layer, and drawing callbacks are void.
 * A failed pass that started or may have staged graphics work leaves a
 * terminal hold. No retry or reset; a new owner requires independent
 * proof of quiescence and resolution of every outstanding handoff. */
MenuFinishStatus menu_finish_frame(MenuFinishState *, uint64_t frame_id,
                                   uint32_t camera, uint32_t fade_skipped,
                                   const MenuFinishCallbacks *);

#endif
