#ifndef MENU_CAMERA_SHADOW_GEOMETRY_H
#define MENU_CAMERA_SHADOW_GEOMETRY_H

#include "menu_camera_decision.h"

enum { MCD_SHADOW_BANKS = 2, MCD_SHADOW_CONTEXTS = 2 };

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

#endif
