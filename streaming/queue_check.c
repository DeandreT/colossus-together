/* SPDX-License-Identifier: MIT */
#include "queue_check.h"

/* The caller of this helper has already bounded each count. */
static int mark_slots(uint32_t *seen, const su_queue_slot_set *set)
{
    if (set->count && !set->ids) return 0;
    for (uint32_t i = 0; i < set->count; ++i) {
        const uint32_t id = set->ids[i];
        if (id >= SU_QUEUE_SLOTS) return 0;
        const uint32_t bit = UINT32_C(1) << (id % 32u);
        if (seen[id / 32u] & bit) return 0;
        seen[id / 32u] |= bit;
    }
    return 1;
}

static int exact_partition(const su_queue_snapshot *snapshot)
{
    uint32_t seen[(SU_QUEUE_SLOTS + 31u) / 32u] = {0};
    const uint32_t free_count = snapshot->free_slots.count;
    const uint32_t worker_count = snapshot->in_flight.count;
    if (free_count > SU_QUEUE_SLOTS || worker_count > 1u ||
        worker_count > SU_QUEUE_SLOTS - free_count ||
        snapshot->pending.count != SU_QUEUE_SLOTS - free_count - worker_count) return 0;
    /* Exactly 320 distinct IDs in a domain of 320 proves coverage. */
    return mark_slots(seen, &snapshot->free_slots) &&
           mark_slots(seen, &snapshot->pending) &&
           mark_slots(seen, &snapshot->in_flight);
}

su_queue_result su_queue_check(const su_output *plan, uint32_t iteration,
                               uint32_t width, uint32_t height,
                               const su_queue_admission *admission)
{
    su_queue_result result = {SU_QUEUE_INVALID, 0, 0};
    uint32_t desired = 0;
    if (!plan || !width || !height || width > SU_MAX_CELLS / height ||
        plan->cell_count != width * height || plan->candidate_count > plan->cell_count ||
        plan->desired_count > plan->candidate_count) return result;
    for (uint32_t i = 0; i < plan->cell_count; ++i) {
        if (plan->desired[i] == SU_NONE) continue;
        if (plan->desired[i] > 1u) return result;
        ++desired;
    }
    if (desired != plan->desired_count) return result;

    const su_queue_reserves *reserves = admission ? admission->reserves : 0;
    if (reserves) {
        uint32_t slots = 2u * desired;
        if (reserves->evictions > UINT32_MAX - slots) return result;
        slots += reserves->evictions;
        if (reserves->other_producers > UINT32_MAX - slots) return result;
        result.upper_slots = slots + reserves->other_producers;
        result.bound_known = 1;
    }

    result.status = SU_QUEUE_UNKNOWN;
    const su_queue_snapshot *snapshot = admission ? admission->snapshot : 0;
    if (!snapshot || snapshot->proof == SU_QUEUE_UNVERIFIED) return result;
    if (snapshot->proof != SU_QUEUE_EXACT || !snapshot->epoch) {
        result.status = SU_QUEUE_INVALID;
        return result;
    }
    if (!iteration || iteration != admission->iteration ||
        snapshot->epoch != admission->frozen_epoch) return result;
    if (!exact_partition(snapshot)) {
        result.status = SU_QUEUE_INVALID;
    } else if (result.bound_known) {
        result.status = result.upper_slots <= snapshot->free_slots.count
            ? SU_QUEUE_FITS_SNAPSHOT : SU_QUEUE_BOUND_EXCEEDS_FREE;
    }
    return result;
}

int su_queue_admit_plan(void *user, const su_output *plan, uint32_t iteration,
                        uint32_t width, uint32_t height)
{
    return su_queue_check(plan, iteration, width, height, user).status == SU_QUEUE_FITS_SNAPSHOT;
}
