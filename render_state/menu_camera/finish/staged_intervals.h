/* SPDX-License-Identifier: MIT */
#ifndef STAGED_INTERVALS_H
#define STAGED_INTERVALS_H

#include "menu_finish.h"

typedef enum {
    MST_SCENE, MST_LATE, MST_COPY_SLOT, MST_SUBMIT, MST_CALL_COUNT,
    MST_P1_WORK = MST_CALL_COUNT, MST_P1_DRAIN, MST_P2_WORK, MST_P2_DRAIN,
    MST_PRIOR_COPY, MST_SPAN_COUNT
} MstInterval;

typedef enum { MST_NO_COPY, MST_ORDINARY_COPY, MST_EARLY_COPY } MstCopy;
typedef enum { MST_CLOCK_OK, MST_NO_CLOCK, MST_READ_FAILED, MST_CLOCK_REGRESSED } MstClock;
typedef enum { MST_OPEN, MST_COMPLETED, MST_NOT_READY, MST_REFUSED, MST_FAILED, MST_ABANDONED } MstOutcome;
typedef struct { uint64_t begin, end; } MstSpan;

/* Return exactly 1 with monotonic ticks; equal ticks are allowed. Like #26's
 * clock, this must be read-only, non-yielding, without renderer side effects. */
typedef int (*MstReadTicks)(void *, uint64_t *);

typedef struct {
    uint64_t frame_id, copy_frame_id, copy_submission_id;
    MstSpan spans[MST_SPAN_COUNT];
    uint32_t entered, closed; /* Interval bits, meaningful independently of the clock. */
    uint32_t copy_result; /* Raw callback result only when PRIOR_COPY is closed. */
    MenuFinishStatus finish_status; /* Last non-discarded call result, if a call closed. */
    MstCopy copy, expected_copy;
    MstClock clock;
    MstOutcome outcome;
    MchBuildMode build;
    unsigned torn, saw_refusal;

    /* Recorder bookkeeping; private to this module. */
    MstReadTicks read;
    void *clock_user;
    uint64_t last_tick, call_start, call_frame;
    unsigned calling, call, next, child, children_at_entry;
} MstRecord;

typedef struct {
    uint64_t elapsed, scheduler_elapsed, gap_elapsed;
    uint64_t gaps[MST_CALL_COUNT - 1]; /* After scene, after late, after copy slot. */
    uint64_t scene_other, copy_slot_other;
} MstTotals;

/* Stable, disjoint, serialized caller-owned storage for one attempt. NULL
 * record disables all marking. Initialize anew for a real retry, using the
 * actual route and whether the caller enters with a pending prior image. */
void mst_start(MstRecord *, uint64_t frame, MstCopy expected, MstReadTicks, void *clock_user);
/* Bracket the actual raw or history-managed call. Pass the original status
 * unchanged; build is used only on SCENE/MORE (from the live continuation).
 * A refusal during an open pass is discarded as a slot, not as elapsed time. */
void mst_call_begin(MstRecord *, uint64_t frame, MstInterval call);
void mst_call_end(MstRecord *, MenuFinishStatus, MchBuildMode build);
/* Report the scheduler's actual abandon result. Never abandons a slot itself. */
void mst_abandon(MstRecord *, uint64_t frame, int abandoned);

/* Mark only the real callback path. Work starts at draw_view entry and ends
 * at drain_view entry (includes finish and HUD); drain ends on its return.
 * View is a value, not a borrowed view pointer. */
void mst_view_begin(MstRecord *, unsigned view);
void mst_drain_begin(MstRecord *, unsigned view);
void mst_drain_end(MstRecord *, unsigned view);
/* At actual copy entry/return, record the issued source by value and the raw
 * completion result. The containing slot distinguishes early from ordinary. */
void mst_copy_begin(MstRecord *, uint64_t source_frame, uint64_t source_submission);
void mst_copy_end(MstRecord *, uint32_t result);

/* Return 1 only for a complete, consistent, clocked pass; otherwise leave
 * out untouched. Slot and child durations are elapsed, not CPU busy time. */
int mst_totals(const MstRecord *, MstTotals *out);

#endif
