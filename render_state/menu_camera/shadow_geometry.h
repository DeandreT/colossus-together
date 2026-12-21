#ifndef MENU_CAMERA_SHADOW_GEOMETRY_H
#define MENU_CAMERA_SHADOW_GEOMETRY_H

#include "menu_camera_decision.h"

enum {
    MCD_SHADOW_BANKS = 2, MCD_SHADOW_CONTEXTS = 2,
    MCD_SHADOW_ALL_BANKS_MASK = (1u << MCD_SHADOW_BANKS) - 1u
};

/* Logical labels established by the reader, not native GS register numbers. */
typedef enum {
    MCD_SHADOW_FRAME = 1,
    MCD_SHADOW_ZBUF,
    MCD_SHADOW_XYOFFSET,
    MCD_SHADOW_SCISSOR
} McdShadowRegister;

typedef struct {
    uint64_t data;
    McdShadowRegister reg;
    uint32_t context; /* drawing context 1 or 2; zero means absent */
} McdShadowWord;

typedef struct {
    uint64_t frame_id, evidence_seq, identity_gen;
    uint64_t binding_id; /* opaque, nonzero ID for the exact bank binding */
} McdShadowStamp;

typedef struct {
    McdShadowStamp stamp;
    McdShadowWord frame, zbuf, xyoffset, scissor;
} McdShadowContextRead;

typedef struct {
    McdShadowStamp stamp; /* applies to the complete bank metadata below */
    uint32_t fbp, zbp, width, height;
    McdShadowContextRead context[MCD_SHADOW_CONTEXTS];
} McdShadowBankRead;

typedef struct {
    McdShadowBankRead bank[MCD_SHADOW_BANKS];
} McdShadowRead;

typedef struct {
    uint64_t frame, zbuf; /* whole expected data words, not derived here */
} McdShadowTargets;

typedef struct {
    uint64_t binding_id;
    uint32_t fbp, zbp, width, height;
    McdShadowTargets context[MCD_SHADOW_CONTEXTS];
} McdShadowBankExpectation;

typedef struct {
    McdShadowBankExpectation bank[MCD_SHADOW_BANKS];
} McdShadowExpectation;

typedef struct {
    McdShadowTargets targets;
    uint64_t xyoffset, scissor;
} McdShadowContextValues;

typedef struct {
    uint32_t fbp, zbp, width, height;
    McdShadowContextValues context[MCD_SHADOW_CONTEXTS];
} McdShadowBankValues;

typedef struct {
    McdShadowBankValues bank[MCD_SHADOW_BANKS];
} McdShadowRebuild;

/*
 * Compute numeric replacements only, in the given bank/context order, for
 * the current dirty post-drain evidence in a qualified fullscreen restore.
 * Each bit in expected_bank_mask attests that bank's independently supplied
 * metadata and both complete target-word pairs; zero is a valid target word.
 * All inputs and output must be initialized as applicable and non-overlapping.
 * Returns 1 with a complete rebuild or 0 leaving out untouched.
 *
 * The caller establishes the restore slot, exact prior completion, current
 * bindings and lifetimes, coherent observations, targets, complete coverage
 * and exclusive destinations through application. This is not permission to
 * write or readback evidence. Apply only to the validated bindings, then
 * acquire fresh observations for mcd_confirm_fullscreen_geometry.
 */
int mcd_rebuild_fullscreen_geometry(
    const McdEvidence *post_drain,
    const McdShadowExpectation *expected,
    uint32_t expected_bank_mask,
    const McdShadowRead *observed,
    McdShadowRebuild *out);

/*
 * Optional read_evidence helper for the full-origin viewport profile. Inputs
 * are separate, initialized caller-owned values, in decision-bank order and
 * drawing-context order. Fill expectations independently of observed data.
 * Supply a stamp and register labels only after that complete record has been
 * read and associated with this evidence read. Leave missing records zero.
 *
 * Clears both fullscreen_bank_seq fields on entry (when ev is non-null).
 * Returns 1 and sets both to evidence_seq only if all observations match,
 * or returns 0 leaving both cleared. It changes no other evidence.
 *
 * The caller still proves binding/incarnation identity, packet and context
 * identity, ownership/lifetime/exclusion, targets, and synchronization. This
 * does not parse a packet, attest a hardware read, or establish GPU completion.
 */
int mcd_confirm_fullscreen_geometry(
    McdEvidence *ev,
    const McdShadowExpectation *expected,
    const McdShadowRead *observed);

/* Packet-only counterparts for an affirmative MCD_EV_FADE_SKIPPED frame.
 * No camera is needed. Both require independent full-origin expectations
 * for both banks and all four contexts, with the same completeness mask
 * as the scene rebuild (zero targets are valid). The caller ties each
 * coherent read to the exact reserved pass, live bindings and unchanged
 * lifecycle and identity, and owns completion, lifetime and exclusion.
 * The rebuild computes values only, leaving out unchanged on refusal. */
int mcd_rebuild_fade_geometry(const McdEvidence *post_drain, const McdShadowExpectation *expected,
                             uint32_t expected_bank_mask, const McdShadowRead *observed,
                             McdShadowRebuild *out);

/* Verify fresh actual readback before staging packets. after_evidence_seq
 * is at least the last read before applying a repair (or the previous read
 * when no write was needed). A still-set shadow_local_dirty is allowed;
 * this does not attest scene readiness or update any evidence. */
int mcd_check_fade_geometry(const McdEvidence *ev, uint64_t after_evidence_seq,
                           const McdShadowExpectation *expected, uint32_t expected_bank_mask,
                           const McdShadowRead *observed);

#endif
