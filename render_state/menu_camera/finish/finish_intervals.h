#ifndef FINISH_INTERVALS_H
#define FINISH_INTERVALS_H

#include "menu_finish.h"

typedef enum {
    MFT_P1_WORK, MFT_P1_DRAIN, MFT_P2_WORK, MFT_P2_DRAIN, MFT_COPY, MFT_SPAN_COUNT
} MftInterval;

typedef enum { MFT_CLOCK_OK, MFT_NO_CLOCK, MFT_READ_FAILED, MFT_CLOCK_REGRESSED } MftClockStatus;
typedef enum { MFT_NO_COPY, MFT_ORDINARY_COPY, MFT_EARLY_COPY } MftCopySlot;
typedef struct { uint64_t begin, end; } MftSpan;

typedef struct {
    uint64_t frame_id; /* Requested current pass, even on refusal. */
    uint64_t copy_frame_id, copy_submission_id; /* Issued prior source, if any. */
    MftSpan pass, spans[MFT_SPAN_COUNT];
    uint64_t remaining;
    uint32_t entered, closed; /* Bits indexed by MftInterval, independent of clock validity. */
    uint32_t copy_result; /* Raw adapter result; only meaningful if the copy callback returned. */
    MftCopySlot copy_slot;
    MftClockStatus clock_status;
    MenuFinishStatus status;
} MftRecord;

/* Successful read writes monotonic uint64_t ticks and returns 1. Read-only and
 * non-yielding; must not alter evidence, schedule work, or use a renderer clock.
 * No timestamp or remainder is usable unless clock_status == MFT_CLOCK_OK;
 * only closed spans can be subtracted. Equal ticks are allowed. */
typedef int (*MftReadTicks)(void *, uint64_t *);

/* NULL early selects ordinary; non-NULL selects the existing early entry.
 * NULL record calls the original entry directly, without any clock reads.
 * Otherwise the serialized caller owns disjoint record storage for this call.
 * All existing callback, lifetime and scheduler contracts still apply. */
MenuFinishStatus mft_run(MenuFinishState *, uint64_t frame_id, uint32_t camera,
                         uint32_t fade_skipped, const MenuFinishCallbacks *,
                         const MenuEarlyCopy *early, MftReadTicks, void *clock_user,
                         MftRecord *);

#endif
