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

enum { MENU_CURRENT_UNAVAILABLE = 2 };

typedef struct {
    void *user;
    McdCallbacks decision;
    const HudCallbacks *hud;

    /* Return 1 for fresh authoritative frame/publication/identity, or 0 for
     * failure (including known ineligibility). Return MENU_CURRENT_UNAVAILABLE
     * only when no evidence was obtained; leave the zero-initialized output
     * untouched. Only the first read in an exact pending-copy pass can defer
     * entry on that result. Later reads still require 1. */
    int (*current)(void *user, LateHudFrame *out);

    /* Both draw callbacks must use base_camera, the exact incoming camera
     * consumed for this frame, and independently establish ownership and
     * lifetime for its use. For draw_view it is the split builder's base input,
     * never a replacement for either private view camera or P2 pose. */

    /* A successful draw_view returns the actual current view bindings with a
     * closed finish window. finish_view must check those bindings against
     * the active view before issuing anything. Return 1 only after exactly
     * that finish succeeds synchronously and opens the post-finish window.
     * drain_view is called once for that confirmed finish even if HUD is
     * vetoed. It must independently verify the same active ownership and
     * live bindings before any work, close the window and confirm the drain.
     * Refuse without touching an unverified or changed owner. Keep the
     * verified evidence stable throughout each call. */
    int (*draw_view)(void *user, const LateHudFrame *, uint32_t base_camera,
                     uint32_t view, LateHudView *out);
    int (*finish_view)(void *user, const LateHudView *);
    int (*drain_view)(void *user, const LateHudView *);
    int (*draw_fullscreen)(void *user, const LateHudFrame *, uint32_t base_camera);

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

typedef struct {
    const MchEarlyCopyGrant *grant;
    /* Independently check this exact grant, including the retained source,
     * the reserved destination/window and suppression of the later slot.
     * Read-only verification of rights already held by the scheduler; no
     * copy, change of ownership, work staging or yield. Return 1 on success. */
    int (*verify)(void *user, const MchEarlyCopyGrant *, MchEarlyCopyCheck *out);
    /* Use only the issued source and the exact verified destination. Return
     * 1 only after completed copy including last source read. Do not reenter
     * or yield. The caller holds both bindings and the window throughout. */
    uint32_t (*copy)(void *user, const MchSubmission *, const MchSourceLease *,
                     const MchDisplayWindow *destination);
} MenuEarlyCopy;

typedef enum {
    MENU_FINISH_OK = 0,
    MENU_FINISH_REFUSED,
    MENU_FINISH_BUILD_FAILED,
    MENU_FINISH_COPY_FAILED,
    MENU_FINISH_SUBMIT_FAILED,
    MENU_FINISH_NOT_READY,
    MENU_FINISH_MORE /* Staged API only: the pass remains reserved. */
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
 * MENU_FINISH_NOT_READY permits a caller-driven retry with fresh evidence
 * only within the same scheduler pass. If that pass lapses, resolve the
 * pending copy independently; this API does not retry or recover it.
 * A failed pass that started or may have staged graphics work leaves a
 * terminal hold. No retry or reset; a new owner requires independent
 * proof of quiescence and resolution of every outstanding handoff. */
MenuFinishStatus menu_finish_frame(MenuFinishState *, uint64_t frame_id,
                                   uint32_t camera, uint32_t fade_skipped,
                                   const MenuFinishCallbacks *);

/* Ordinary pass with checked LOCAL split HUD groups. Supply two disjoint
 * attempt records, initialized by this entry on acceptance. drain_view must
 * independently verify ownership and use hud_target_group_take_checked with
 * attempts[view->view]; return failure on refusal after closing the verified
 * finish. Keep the records read-only in callbacks, and both groups private
 * through validation of both drains. On failure withhold both; no fallback. */
MenuFinishStatus menu_finish_frame_checked_hud(MenuFinishState *, uint64_t frame_id,
                                               uint32_t camera, uint32_t fade_skipped,
                                               const MenuFinishCallbacks *, LateHudAttempt attempts[2]);

/* Opt in only when the scheduler owns both display slots and can keep the
 * earlier one safe and the later one suppressed for the exact N+1 pass.
 * With a pending image, the grant and both callbacks are required to copy;
 * without one, pass non-null early with a null grant (no copy callbacks).
 * Same initial NOT_READY rule; no defer or ordinary fallback after entry. */
MenuFinishStatus menu_finish_frame_early_copy(MenuFinishState *, uint64_t frame_id,
                                             uint32_t camera, uint32_t fade_skipped,
                                             const MenuFinishCallbacks *,
                                             const MenuEarlyCopy *early);

typedef enum { MENU_SLOT_LATE, MENU_SLOT_COPY, MENU_SLOT_SUBMIT } MenuFinishSlot;

/* Return 1 only with fresh authority over the exact pass's live packet
 * set, context and render ownership for this slot. For LATE this includes
 * ownership after independent UI. Keep these facts stable through the call.
 * Read-only, non-yielding, no reentry. Copy still needs its own proof. */
typedef int (*MenuSlotOwner)(void *, const LateHudFrame *, MchBuildMode, MenuFinishSlot);

/* Zero initially. One serialized owner; do not copy or modify a live
 * continuation or independently drive its decision or handoff. Keep the
 * callback table and referenced objects alive through completion or
 * abandonment. early is consumed inside begin and is not retained. */
typedef struct {
    MenuFinishState *state;
    const MenuFinishCallbacks *calls;
    MenuSlotOwner owns;
    LateHudFrame frame;
    MchBuildMode build;
    uint32_t early;
} MenuFinishSlots;

/* Start at the scene slot or with affirmative full-fade skip before UI.
 * MORE allows the caller's separately owned UI; it grants no packet or
 * optional bank authority. Handle any open bank before UI can touch it.
 * Initial NOT_READY has exactly the synchronous retry contract. */
MenuFinishStatus menu_finish_slots_begin(MenuFinishSlots *, MenuFinishState *,
                                         uint64_t frame_id, uint32_t camera, uint32_t fade_skipped,
                                         const MenuFinishCallbacks *, const MenuEarlyCopy *early,
                                         MenuSlotOwner owns);
#define MENU_FINISH_HAS_CHECKED_HUD_SLOTS 1
#define MENU_FINISH_HAS_SPLIT_COLOR_BLEND_MATCH 1
/* Same slots and early-copy rules, with the checked HUD drain contract above.
 * Two disjoint records are required; initialized after successful entry and
 * used only within begin. Initial NOT_READY leaves them untouched. A refused
 * drain holds the pass and grants no continuation. Keep both groups private
 * until the owned SUBMIT slot; keep packet storage through its last reader. */
MenuFinishStatus menu_finish_slots_begin_checked_hud(
    MenuFinishSlots *, MenuFinishState *, uint64_t frame_id, uint32_t camera, uint32_t fade_skipped,
    const MenuFinishCallbacks *, const MenuEarlyCopy *early, MenuSlotOwner owns,
    LateHudAttempt attempts[2]);

/* LATE, COPY, SUBMIT in order. Only SUBMIT can complete with OK. Stale,
 * duplicate or out-of-order calls are refused without advancing the pass.
 * Failure of the required continuation holds even a skipped scene, since
 * intervening UI may have staged work. No later NOT_READY. */
MenuFinishStatus menu_finish_slots_next(MenuFinishSlots *, uint64_t frame_id, MenuFinishSlot);
/* Hold an abandoned live pass without issuing any operation or changing
 * its handoff. Returns 1 for the exact waiting pass, 0 on refusal. */
int menu_finish_slots_abandon(MenuFinishSlots *, uint64_t frame_id);

#endif
