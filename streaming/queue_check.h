/* SPDX-License-Identifier: MIT */
#ifndef SU_QUEUE_CHECK_H
#define SU_QUEUE_CHECK_H

#include "planner.h"

#define SU_QUEUE_SLOTS 320u

typedef enum {
    SU_QUEUE_UNVERIFIED = 0,
    SU_QUEUE_EXACT,
    SU_QUEUE_BAD_ACCOUNTING
} su_queue_proof;

typedef struct {
    const uint16_t *ids; /* count readable IDs in [0, SU_QUEUE_SLOTS). */
    uint32_t count;
} su_queue_slot_set;

typedef struct {
    uint32_t epoch;
    su_queue_proof proof;
    su_queue_slot_set free_slots, pending, in_flight;
} su_queue_snapshot;

typedef struct {
    uint32_t evictions, other_producers;
} su_queue_reserves;

typedef struct {
    const su_queue_snapshot *snapshot;
    const su_queue_reserves *reserves;
    uint32_t iteration, frozen_epoch;
} su_queue_admission;

typedef enum {
    SU_QUEUE_UNKNOWN = 0,
    SU_QUEUE_INVALID,
    SU_QUEUE_FITS_SNAPSHOT,
    SU_QUEUE_BOUND_EXCEEDS_FREE
} su_queue_status;

typedef struct {
    su_queue_status status;
    uint32_t upper_slots, bound_known;
} su_queue_result;

/* Borrow the complete selected su_plan output and all inputs for this call.
 * EXACT attests coherent, trusted category and record/link provenance;
 * this function independently checks the partition by slot identity.
 * NULL reserves mean at least one bound is unknown. Use zero reserves only
 * when proved. The epoch must still cover the same plan, baseline and
 * bounds, in the exact provider lifetime and iteration. Revoke it (pass
 * zero) on any loss of authority. This neither reserves nor recycles slots. */
su_queue_result su_queue_check(const su_output *, uint32_t iteration,
                               uint32_t width, uint32_t height,
                               const su_queue_admission *);

/* Matches sp_admit_plan; user points to a stable su_queue_admission.
 * Returns 1 only for FITS_SNAPSHOT; every other verdict is a veto (0).
 * This is not a tile check or authority to proceed during a batch. */
int su_queue_admit_plan(void *user, const su_output *, uint32_t iteration,
                        uint32_t width, uint32_t height);

typedef struct {
    uint32_t deferred, churn, evictions, unmaterialized, other_producers;
} su_queue_tile_reserves;

typedef struct {
    const su_tile *tile; /* Independent copy of the exact prepared tile. */
    const su_queue_snapshot *snapshot;
    const su_queue_tile_reserves *reserves; /* NULL if any additional bound is unknown. */
    uint32_t lifetime, iteration, last_returned;
} su_queue_tile_evidence;

/* Call at sp_admit_tile with its borrowed tile, iteration and last_returned.
 * The caller supplies the nonzero provider lifetime and independently current,
 * nonreused epoch (zero if revoked). Borrow disjoint, stable evidence for this
 * call only. Reserves bound all other additions until the batch ends, without
 * credit for recycling. FITS_SNAPSHOT is only a numeric veto result; neither
 * the required whole-plan check nor external authority is replaced. */
su_queue_result su_queue_check_tile(const su_tile *, uint32_t lifetime,
                                    uint32_t iteration, uint32_t last_returned,
                                    uint32_t current_epoch, const su_queue_tile_evidence *);

#endif
