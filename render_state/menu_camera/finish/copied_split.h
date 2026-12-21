#ifndef MENU_COPIED_SPLIT_H
#define MENU_COPIED_SPLIT_H

#include "copy_layout.h"
#include "view_history.h"

typedef struct {
    uint64_t submission_id, lease_id, window_id;
} CsCopyId;

/* Independently observed destination, not the retained copy source.
 * content_id names the exact completed output and must never be reused,
 * even when the destination allocation has not changed. */
typedef struct {
    uint64_t binding_id, incarnation, content_id;
    uint32_t ct32, page, width, height, pitch;
} CsImage;

typedef struct {
    CsCopyId copy;
    CsImage image;
    uint32_t complete; /* 1 only after independently confirmed completion. */
} CsCompleted;

/* Fresh zeroed caller storage for each scheduled pass. Use only after capture
 * succeeds; on failure ignore the unchanged output. Keep the owner, ViewHistory,
 * and exact borrowed MenuFinishSlots alive through all uses. Discard before
 * any of that storage ends or resets; never carry into another pass. Treat
 * fields as private; the candidate conveys no read or ownership rights. */
typedef struct {
    const MenuFinishState *owner;
    const ViewHistory *history;
    const MenuFinishSlots *slots;
    MchSubmission prior;
    CsCopyId copy;
    CsImage image;
} CopiedSplit;

/* Call only inside the actual earlier-copy callback of vh_slots_begin,
 * with its issued values and fresh evidence for the completed destination.
 * A rejection leaves out untouched and does not affect the copy outcome. */
int copied_split_capture(CopiedSplit *out, const ViewHistory *, const MenuFinishSlots *,
                         const MchSubmission *issued, const MchSourceLease *, const CopySurface *,
                         const MchDisplayWindow *, const CsCompleted *);

enum {
    CS_VISIBLE = 1u << 0,
    CS_RETAINED = 1u << 1,
    CS_EXCLUDED = 1u << 2,
    CS_COMPATIBLE = 1u << 3,
    CS_READ_READY = CS_VISIBLE | CS_RETAINED | CS_EXCLUDED | CS_COMPATIBLE
};

/* Fresh, independent evidence at this exact view use. copy identifies the
 * producing copy, not a still-open display window. Attest visibility,
 * retained exact contents through the actual last read (including queued
 * work), exclusion from current draw targets and conflicting users, and
 * compatibility with final displayed contents including any HUD/overlays. */
typedef struct {
    LateHudFrame frame;
    VhBinding binding;
    CsCopyId copy;
    CsImage image;
    uint32_t view, dc, rights;
} CsReadProof;

/* Whole-image integer texel bounds, half-open. The caller must expand the
 * complete finite footprint, including filtering taps, before calling. */
typedef struct {
    uint32_t x0, y0, x1, y1;
} CsFootprint;

typedef struct {
    uint32_t page, pitch, width, height, origin_y;
    CsFootprint local;
} CsRegion;

/* Inside the actual draw_view, after vh_begin_view and before any read.
 * previous is that call's result. On refusal out is untouched. A successful
 * result is numeric only: keep all evidence valid through the last read.
 * All inputs and output are separate, serialized caller storage. */
int copied_split_view(const CopiedSplit *, const ViewHistory *, const LateHudFrame *, const LateHudView *,
                      unsigned previous, const CsReadProof *, const CsFootprint *, CsRegion *out);

#endif
