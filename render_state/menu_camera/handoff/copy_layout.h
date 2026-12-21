#ifndef COPY_LAYOUT_H
#define COPY_LAYOUT_H

#include "frame_handoff.h"

typedef enum {
    COPY_LAYOUT_UNKNOWN = 0,
    COPY_LAYOUT_SPLIT_CT32,
    COPY_LAYOUT_SEPARATE
} CopyLayoutKind;

/* Freeze these values with the actual submission. For SPLIT_CT32, both
 * surfaces have this width and height; source pages are ordered P1, P2.
 * Page numbers are in 8192-byte units. SEPARATE carries no split geometry. */
typedef struct {
    MchSubmission submitted;
    CopyLayoutKind layout;
    uint32_t width;
    uint32_t height;
    uint32_t source_page[2];
    uint32_t destination_page;
} CopySurface;

/* Both source origins and destination X are zero. No scaling or blending. */
typedef struct {
    uint32_t source_page;
    uint32_t destination_page;
    uint32_t destination_y;
    uint32_t width;
    uint32_t height;
} CopyRectangle;

typedef struct {
    CopyRectangle view[2];
} CopySplitPlan;

typedef enum {
    COPY_ROUTE_REJECTED = 0,
    COPY_ROUTE_SPLIT,
    COPY_ROUTE_FULLSCREEN,
    COPY_ROUTE_FADE_ONLY
} CopyRoute;

/* Call while the real handoff is awaiting acknowledgment of the issued copy.
 * Inputs must stay immutable during the call, and out must not alias them.
 * Only SPLIT writes out. FULLSCREEN and FADE_ONLY identify distinct prior
 * outcomes for separate handling; neither attests geometry for that path. */
CopyRoute copy_layout_plan(const MchState *handoff, const MchSourceLease *lease,
                           const CopySurface *surface, CopySplitPlan *out);

#endif
