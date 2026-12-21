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

static su_queue_result check_capacity(uint32_t slots, const uint32_t *bounds,
                                      uint32_t bound_count,
                                      const su_queue_snapshot *snapshot, uint32_t epoch)
{
    su_queue_result result = {SU_QUEUE_INVALID, 0, 0};
    if (bounds) {
        for (uint32_t i = 0; i < bound_count; ++i) {
            if (bounds[i] > UINT32_MAX - slots) return result;
            slots += bounds[i];
        }
        result.upper_slots = slots;
        result.bound_known = 1;
    }

    result.status = SU_QUEUE_UNKNOWN;
    if (!snapshot || snapshot->proof == SU_QUEUE_UNVERIFIED) return result;
    if (snapshot->proof != SU_QUEUE_EXACT || !snapshot->epoch) {
        result.status = SU_QUEUE_INVALID;
        return result;
    }
    if (snapshot->epoch != epoch) return result;
    if (!exact_partition(snapshot)) {
        result.status = SU_QUEUE_INVALID;
    } else if (result.bound_known) {
        result.status = result.upper_slots <= snapshot->free_slots.count
            ? SU_QUEUE_FITS_SNAPSHOT : SU_QUEUE_BOUND_EXCEEDS_FREE;
    }
    return result;
}

su_queue_result su_queue_check(const su_output *plan, uint32_t iteration,
                               uint32_t width, uint32_t height,
                               const su_queue_admission *admission)
{
    const su_queue_result invalid = {SU_QUEUE_INVALID, 0, 0};
    uint32_t desired = 0;
    if (!plan || !width || !height || width > SU_MAX_CELLS / height ||
        plan->cell_count != width * height || plan->candidate_count > plan->cell_count ||
        plan->desired_count > plan->candidate_count) return invalid;
    for (uint32_t i = 0; i < plan->cell_count; ++i) {
        if (plan->desired[i] == SU_NONE) continue;
        if (plan->desired[i] > 1u) return invalid;
        ++desired;
    }
    if (desired != plan->desired_count) return invalid;

    const su_queue_reserves *reserves = admission ? admission->reserves : 0;
    uint32_t bounds[2];
    if (reserves) {
        bounds[0] = reserves->evictions;
        bounds[1] = reserves->other_producers;
    }
    const uint32_t epoch = admission && iteration && iteration == admission->iteration
        ? admission->frozen_epoch : 0;
    return check_capacity(2u * desired, reserves ? bounds : 0, 2u,
                          admission ? admission->snapshot : 0, epoch);
}

int su_queue_admit_plan(void *user, const su_output *plan, uint32_t iteration,
                        uint32_t width, uint32_t height)
{
    return su_queue_check(plan, iteration, width, height, user).status == SU_QUEUE_FITS_SNAPSHOT;
}

static int same_prepared_tile(const su_tile *tile, const su_tile *copy)
{
    if (!copy || copy == tile || copy->count != tile->count ||
        copy->x != tile->x || copy->z != tile->z ||
        copy->width != tile->width || copy->height != tile->height) return 0;
    for (uint32_t i = 0; i < tile->count; ++i)
        if (copy->coords[i].x != tile->coords[i].x ||
            copy->coords[i].z != tile->coords[i].z) return 0;
    return 1;
}

su_queue_result su_queue_check_tile(const su_tile *tile, uint32_t lifetime,
                                    uint32_t iteration, uint32_t last_returned,
                                    uint32_t current_epoch, const su_queue_tile_evidence *evidence)
{
    if (!tile || !tile->count || tile->count > SU_TILE_SIDE * SU_TILE_SIDE)
        return (su_queue_result){SU_QUEUE_INVALID, 0, 0};
    if (!evidence || !lifetime || !iteration || !current_epoch ||
        evidence->lifetime != lifetime || evidence->iteration != iteration ||
        evidence->last_returned != last_returned || !same_prepared_tile(tile, evidence->tile))
        return (su_queue_result){SU_QUEUE_UNKNOWN, 0, 0};

    const su_queue_tile_reserves *reserves = evidence->reserves;
    uint32_t bounds[5];
    if (reserves) {
        bounds[0] = reserves->deferred;
        bounds[1] = reserves->churn;
        bounds[2] = reserves->evictions;
        bounds[3] = reserves->unmaterialized;
        bounds[4] = reserves->other_producers;
    }
    return check_capacity(2u * tile->count, reserves ? bounds : 0, 5u,
                          evidence->snapshot, current_epoch);
}
