/* SPDX-License-Identifier: MIT */
#define main provider_fixture_main
#include "test_provider.c"
#undef main

#include "queue_check.h"

_Static_assert(_Generic(&su_queue_admit_plan, sp_admit_plan: 1, default: 0),
               "direct checked-plan callback");

enum TileCase {
    TILE_FIT, TILE_LOW, TILE_CHURN, TILE_STALE, TILE_REVOKED, TILE_MISSING, TILE_NO_RESERVES,
    TILE_DUPLICATE, TILE_OVERFLOW, TILE_WRONG_LIFETIME, TILE_WRONG_ITERATION,
    TILE_WRONG_RETURN, TILE_CHANGED, TILE_ALIASED, PLAN_REVOKED
};

typedef struct {
    su_queue_admission proof;
    su_queue_snapshot snapshot;
    su_queue_reserves reserves;
    uint16_t ids[SU_QUEUE_SLOTS];
    unsigned gates;
    enum TileCase tile_case;
    unsigned change_at;
    uint32_t previous_epoch;
    su_queue_result last_result;
} QueueFixture;

static su_queue_snapshot partition(uint16_t *ids, uint32_t free_count, uint32_t worker_count)
{
    static uint32_t next_epoch;
    for (uint32_t i = 0; i < SU_QUEUE_SLOTS; ++i)
        ids[i] = (uint16_t)(37u * i % SU_QUEUE_SLOTS);
    return (su_queue_snapshot){
        ++next_epoch, SU_QUEUE_EXACT, {ids, free_count},
        {ids + free_count, SU_QUEUE_SLOTS - free_count - worker_count},
        {ids + SU_QUEUE_SLOTS - 1, worker_count},
    };
}

static void freeze_queue(QueueFixture *q, uint32_t free_count, uint32_t worker_count)
{
    q->snapshot = partition(q->ids, free_count, worker_count);
    q->proof = (su_queue_admission){&q->snapshot, &q->reserves, p.iteration, q->snapshot.epoch};
}

static int check_plan(void *user, const su_output *plan, uint32_t iteration,
                      uint32_t width, uint32_t height)
{
    QueueFixture *q = user;
    assert(decide_plan(&decision, plan, iteration, width, height));
    return su_queue_admit_plan(&q->proof, plan, iteration, width, height);
}

static int check_tile(void *user, const su_tile *tile, uint32_t iteration, uint32_t last)
{
    QueueFixture *q = user;
    const uint32_t lifetime = 42; /* Synthetic identity of this provider setup. */
    const uint32_t returned = q->gates ? decision.base_batches + q->gates : 0;
    const enum TileCase test = q->gates == q->change_at ? q->tile_case : TILE_FIT;
    ++q->gates;
    assert(tile == &p.tile && tile->count && decision.calls == 1);
    assert(iteration == decision.iteration && last == returned && p.batch_sequence == batch_calls);
    assert(!p.scope_active && !p.active_batch);
    if (test == PLAN_REVOKED) {
        /* This callback sees the first verified return before the second dispatch. */
        assert(q->gates == 2 && last == decision.base_batches + 1);
        q->proof.frozen_epoch = 0;
    }
    const su_queue_status plan_status =
        su_queue_check(&decision.approved, iteration, 60, 60, &q->proof).status;
    assert(plan_status == (test == PLAN_REVOKED ? SU_QUEUE_UNKNOWN : SU_QUEUE_FITS_SNAPSHOT));
    const uint32_t bound = 2u * tile->count + 15u;
    uint16_t ids[SU_QUEUE_SLOTS];
    su_queue_snapshot snapshot = partition(ids, bound - (test == TILE_LOW), 1);
    const uint32_t epoch = snapshot.epoch;
    assert(epoch > q->snapshot.epoch && epoch > q->previous_epoch);
    su_tile copy = *tile;
    su_queue_tile_reserves reserves = {1, 2, 3, 4, 5};
    su_queue_tile_evidence evidence = {&copy, &snapshot, &reserves, lifetime, iteration, returned};
    switch (test) {
    case TILE_CHURN: ++reserves.churn; break;
    case TILE_STALE:
        snapshot.epoch = q->previous_epoch ? q->previous_epoch : q->snapshot.epoch;
        break;
    case TILE_NO_RESERVES: evidence.reserves = NULL; break;
    case TILE_DUPLICATE: ids[319] = ids[snapshot.free_slots.count]; break;
    case TILE_OVERFLOW: reserves.other_producers = UINT32_MAX; break;
    case TILE_WRONG_LIFETIME: ++evidence.lifetime; break;
    case TILE_WRONG_ITERATION: ++evidence.iteration; break;
    case TILE_WRONG_RETURN: evidence.last_returned = q->gates > 1 ? q->gates - 1 : 1; break;
    case TILE_CHANGED: ++copy.coords[0].x; break;
    case TILE_ALIASED: evidence.tile = tile; break;
    default: break;
    }
    q->previous_epoch = epoch;
    const uint32_t current_epoch = test == TILE_REVOKED ? 0 : epoch;
    q->last_result = su_queue_check_tile(tile, lifetime, iteration, last, current_epoch,
                                        test == TILE_MISSING ? NULL : &evidence);
    if (test == TILE_FIT || test == TILE_LOW || test == TILE_CHURN || test == PLAN_REVOKED)
        assert(q->last_result.bound_known &&
               q->last_result.upper_slots == bound + (test == TILE_CHURN));
    if (test == TILE_REVOKED) assert(!q->last_result.bound_known);
    return plan_status == SU_QUEUE_FITS_SNAPSHOT && q->last_result.status == SU_QUEUE_FITS_SNAPSHOT;
}

static void submit_tiles(int fallback, const sp_batch_args *args, QueueFixture *q)
{
    if (fallback) sp_fallback_checked_tiles(&p, check_plan, check_tile, q);
    else sp_submit_checked_tiles(&p, args, check_plan, check_tile, q);
}

enum QueueCase { FIT, SHORT, DUPLICATE, NO_RESERVE, OVERFLOW, OLD_EPOCH, OLD_ITERATION };

static void checked_tiles(int fallback, enum QueueCase test)
{
    static const su_queue_status expected[] = {
        SU_QUEUE_FITS_SNAPSHOT, SU_QUEUE_BOUND_EXCEEDS_FREE, SU_QUEUE_INVALID,
        SU_QUEUE_UNKNOWN, SU_QUEUE_INVALID, SU_QUEUE_UNKNOWN, SU_QUEUE_UNKNOWN,
    };
    QueueFixture q = {.reserves = {5, 3}};
    sp_config config = setup();
    const sp_batch_args args = explicit_square();
    config.batch = verified_batch;
    assert(sp_init(&p, &config));
    position(P2 + 0xa0, 31.2f, 31.2f);
    sp_begin(&p);
    expected_decision(47, 1);
    freeze_queue(&q, test == SHORT ? 101u : 102u, 1);
    if (test == DUPLICATE) q.ids[319] = q.ids[102]; /* Pending and worker; counts intact. */
    if (test == NO_RESERVE) q.proof.reserves = NULL;
    if (test == OVERFLOW) q.reserves.other_producers = UINT32_MAX;
    if (test == OLD_EPOCH) --q.proof.frozen_epoch;
    if (test == OLD_ITERATION) ++q.proof.iteration;
    const su_queue_admission original = q.proof;
    submit_tiles(fallback, &args, &q);
    assert(decision.calls == 1 && decision.approved.desired_count == 47);
    const su_queue_result result = su_queue_check(&decision.approved, 1, 60, 60, &original);
    assert(result.status == expected[test]);
    assert(result.bound_known == (test != NO_RESERVE && test != OVERFLOW));
    assert(result.upper_slots == (result.bound_known ? 102u : 0u));
    assert(p.fault == SP_OK && !p.scope_active && !p.active_batch && !p.busy && !notices);
    if (test == FIT) {
        assert(p.submitted && p.admission_denied == SP_ADMISSION_OPEN);
        assert(batch_calls == 4 && q.gates == 4 && decision.seen == 47 && submitted_cells == 47);
        return;
    }

    const sp_admission_state hold = SP_ADMISSION_DENIED;
    assert(!p.submitted && p.admission_denied == hold);
    assert(!batch_calls && !q.gates && !decision.seen);
    position(P2 + 0xa0, 30.2f, 30.2f);
    sp_refresh_keep(&p);
    assert(p.admission_denied == hold && sp_keep_record(&p, UINT32_MAX) == 1);
    if (test == SHORT) {
        const su_queue_result refreshed = su_queue_check(&p.plan, 1, 60, 60, &q.proof);
        assert(refreshed.status == SU_QUEUE_FITS_SNAPSHOT && refreshed.upper_slots == 80);
    }
    submit_tiles(0, &args, &q);
    submit_tiles(1, &args, &q);
    sp_submit(&p, &args);
    sp_fallback(&p);
    assert(p.fault == SP_OK && p.admission_denied == hold && !p.submitted);
    assert(!batch_calls && !q.gates && decision.calls == 1);
}

static void fresh_tile_gate(int fallback, enum TileCase test, unsigned at)
{
    QueueFixture q = {.reserves = {5, 3}};
    sp_config config = setup();
    const sp_batch_args args = explicit_square();
    config.batch = verified_batch;
    assert(sp_init(&p, &config));
    position(P2 + 0xa0, 31.2f, 31.2f);
    sp_begin(&p);
    expected_decision(47, 1);
    freeze_queue(&q, 102, 1);
    submit_tiles(fallback, &args, &q);
    assert(p.submitted && batch_calls == 4 && submitted_cells == 47 && q.gates == 4);

    sp_begin(&p);
    assert(p.iteration == 2 && p.batch_sequence == 4 && p.fault == SP_OK);
    expected_decision(47, 1);
    freeze_queue(&q, 102, 1);
    q.gates = 0;
    q.tile_case = test;
    q.change_at = at;
    submit_tiles(fallback, &args, &q);
    assert(p.fault == SP_OK && !p.scope_active && !notices && decision.calls == 1);
    if (test == TILE_FIT) {
        assert(p.submitted && p.admission_denied == SP_ADMISSION_OPEN);
        assert(q.gates == 4 && batch_calls == 8 && decision.seen == 47 && submitted_cells == 47);
        return;
    }

    const su_queue_status wanted =
        test == PLAN_REVOKED ? SU_QUEUE_FITS_SNAPSHOT :
        test == TILE_LOW || test == TILE_CHURN ? SU_QUEUE_BOUND_EXCEEDS_FREE :
        test == TILE_DUPLICATE || test == TILE_OVERFLOW ? SU_QUEUE_INVALID : SU_QUEUE_UNKNOWN;
    const sp_admission_state hold = at ? SP_ADMISSION_PARTIAL : SP_ADMISSION_DENIED;
    assert(q.last_result.status == wanted && q.gates == at + 1);
    assert(!p.submitted && p.admission_denied == hold &&
           p.batch_sequence == 4 + at && batch_calls == 4 + at);
    assert(at ? decision.seen > 0 && decision.seen < 47 : !decision.seen);
    assert(submitted_cells == 47); /* The first iteration left the same cells queued. */
    sp_refresh_keep(&p);
    assert(sp_keep_record(&p, UINT32_MAX) == 1);
    submit_tiles(!fallback, &args, &q);
    sp_submit(&p, &args);
    sp_fallback(&p);
    assert(p.fault == SP_OK && p.admission_denied == hold && !p.submitted);
    assert(batch_calls == 4 + at && q.gates == at + 1 && decision.calls == 1);
    sp_begin(&p); /* No synthetic receipt: a partial hold cannot clear. */
    assert(p.iteration == (at ? 2u : 3u));
    assert(p.admission_denied == (at ? SP_ADMISSION_PARTIAL : SP_ADMISSION_OPEN));
}

static void failed_batch_stays_sticky(int fallback)
{
    QueueFixture q = {.reserves = {5, 3}};
    sp_config config = setup();
    const sp_batch_args args = explicit_square();
    config.batch = verified_batch;
    assert(sp_init(&p, &config));
    position(P2 + 0xa0, 31.2f, 31.2f);
    sp_begin(&p);
    expected_decision(47, 1);
    freeze_queue(&q, 102, 1);
    action = 3; /* Existing synthetic batch returns failure after possible issue. */
    submit_tiles(fallback, &args, &q);
    assert(p.fault == SP_BATCH && !p.submitted && q.gates == 1 && batch_calls == 1);
    const uint32_t issued = submitted_cells;
    sp_begin(&p);
    submit_tiles(!fallback, &args, &q);
    assert(p.fault == SP_BATCH && p.iteration == 1 && notices == 1);
    assert(q.gates == 1 && batch_calls == 1 && submitted_cells == issued);
    assert(sp_keep_record(&p, UINT32_MAX) == 1);
}

static int first_layer(uint32_t x, uint32_t z, uint32_t layer, uint32_t rx,
                       uint32_t rz, uint32_t cx, uint32_t cz)
{
    (void)x; (void)z; (void)rx; (void)rz; (void)cx; (void)cz;
    return layer == 0;
}

static uint32_t count_tile(const sp_batch_args *args)
{
    static const unsigned counts[] = {8, 32, 24, 96};
    assert(batch_calls < sizeof counts / sizeof counts[0]);
    assert(args->count == counts[batch_calls]);
    return batch(args);
}

static void direct_plan(uint32_t desired, uint32_t free_count)
{
    QueueFixture q = {0}; /* Proved zero additional demand in this fixture. */
    sp_config config = setup();
    config.policy = first_layer;
    config.batch = count_tile;
    assert(sp_init(&p, &config));
    position(P2 + 0xa0, 35.2f, 35.2f);
    sp_batch_args args = {COORDS, 0, 16, 16, 32, 32, 30, 30, 30, 30};
    const uint32_t counts[] = {8, 32, 24, desired - 64};
    for (uint32_t tile = 0; tile < 4; ++tile) {
        for (uint32_t i = 0; i < counts[tile]; ++i) {
            put(COORDS + args.count * 16u, 16u + (tile % 2u) * 16u + i % 16u);
            put(COORDS + args.count * 16u + 4u, 16u + (tile / 2u) * 16u + i / 16u);
            ++args.count;
        }
    }
    sp_begin(&p);
    freeze_queue(&q, free_count, 0);
    sp_submit_checked(&p, &args, su_queue_admit_plan, &q.proof);
    assert(p.fault == SP_OK && p.plan.desired_count == desired);
    const uint32_t fits = desired * 2u <= free_count;
    const su_queue_result verdict = su_queue_check(&p.plan, p.iteration, 60, 60, &q.proof);
    assert(verdict.bound_known && verdict.upper_slots == desired * 2u);
    assert(verdict.status == (fits ? SU_QUEUE_FITS_SNAPSHOT : SU_QUEUE_BOUND_EXCEEDS_FREE));
    assert(batch_calls == (fits ? 4u : 0u) && submitted_cells == (fits ? desired : 0u));
    assert(p.submitted == fits && p.admission_denied == (fits ? SP_ADMISSION_OPEN : SP_ADMISSION_DENIED));
    const su_output selection = p.plan;
    sp_begin(&p);
    assert(p.iteration == 2 && !p.plan_valid);
    assert(su_queue_check(&selection, p.iteration, 60, 60, &q.proof).status == SU_QUEUE_UNKNOWN);
}

int main(void)
{
    for (int fallback = 0; fallback <= 1; ++fallback) {
        for (enum QueueCase test = FIT; test <= OLD_ITERATION; ++test)
            checked_tiles(fallback, test);
        fresh_tile_gate(fallback, TILE_FIT, 0);
        for (enum TileCase test = TILE_LOW; test <= TILE_ALIASED; ++test) {
            fresh_tile_gate(fallback, test, 0);
            fresh_tile_gate(fallback, test, 1);
        }
        fresh_tile_gate(fallback, PLAN_REVOKED, 1);
        failed_batch_stays_sticky(fallback);
    }
    direct_plan(160, 320);
    direct_plan(161, 320);
    direct_plan(160, 319);
    puts("frozen queue checks passed");
    return 0;
}
