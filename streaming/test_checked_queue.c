/* SPDX-License-Identifier: MIT */
#define main provider_fixture_main
#include "test_provider.c"
#undef main

#include "queue_check.h"

_Static_assert(_Generic(&su_queue_admit_plan, sp_admit_plan: 1, default: 0),
               "direct checked-plan callback");

typedef struct {
    su_queue_admission proof;
    su_queue_snapshot snapshot;
    su_queue_reserves reserves;
    uint16_t ids[SU_QUEUE_SLOTS];
    unsigned gates;
} QueueFixture;

static void freeze_queue(QueueFixture *q, uint32_t free_count, uint32_t worker_count)
{
    static uint32_t next_epoch;
    for (uint32_t i = 0; i < SU_QUEUE_SLOTS; ++i)
        q->ids[i] = (uint16_t)(37u * i % SU_QUEUE_SLOTS);
    q->snapshot = (su_queue_snapshot){
        ++next_epoch, SU_QUEUE_EXACT, {q->ids, free_count},
        {q->ids + free_count, SU_QUEUE_SLOTS - free_count - worker_count},
        {q->ids + SU_QUEUE_SLOTS - 1, worker_count},
    };
    q->proof = (su_queue_admission){&q->snapshot, &q->reserves, p.iteration, next_epoch};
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
    assert(tile == &p.tile && tile->count && decision.calls == 1);
    assert(iteration == decision.iteration && last == q->gates++);
    assert(!p.scope_active && !p.active_batch);
    /* Synthetic authority expires after the first verified batch if requested. */
    return q->proof.frozen_epoch == q->snapshot.epoch;
}

static QueueFixture *expiring_queue;

static uint32_t queue_batch(const sp_batch_args *args)
{
    const uint32_t result = verified_batch(args);
    if (expiring_queue) expiring_queue->proof.frozen_epoch = 0;
    return result;
}

static void submit_tiles(int fallback, const sp_batch_args *args, QueueFixture *q)
{
    if (fallback) sp_fallback_checked_tiles(&p, check_plan, check_tile, q);
    else sp_submit_checked_tiles(&p, args, check_plan, check_tile, q);
}

enum QueueCase { FIT, SHORT, DUPLICATE, NO_RESERVE, OVERFLOW, OLD_EPOCH, OLD_ITERATION, EXPIRES };

static void checked_tiles(int fallback, enum QueueCase test)
{
    static const su_queue_status expected[] = {
        SU_QUEUE_FITS_SNAPSHOT, SU_QUEUE_BOUND_EXCEEDS_FREE, SU_QUEUE_INVALID,
        SU_QUEUE_UNKNOWN, SU_QUEUE_INVALID, SU_QUEUE_UNKNOWN, SU_QUEUE_UNKNOWN,
        SU_QUEUE_FITS_SNAPSHOT,
    };
    QueueFixture q = {.reserves = {5, 3}};
    sp_config config = setup();
    const sp_batch_args args = explicit_square();
    config.batch = queue_batch;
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
    expiring_queue = test == EXPIRES ? &q : NULL;
    submit_tiles(fallback, &args, &q);
    expiring_queue = NULL;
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

    const unsigned prefix = test == EXPIRES;
    const sp_admission_state hold = prefix ? SP_ADMISSION_PARTIAL : SP_ADMISSION_DENIED;
    assert(!p.submitted && p.admission_denied == hold);
    assert(batch_calls == prefix && q.gates == 2 * prefix);
    assert(prefix ? decision.seen > 0 && decision.seen < 47 : !decision.seen);
    if (prefix)
        assert(su_queue_check(&decision.approved, 1, 60, 60, &q.proof).status == SU_QUEUE_UNKNOWN);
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
    assert(batch_calls == prefix && q.gates == 2 * prefix && decision.calls == 1);
    if (prefix) {
        sp_begin(&p); /* No reconciliation receipt: even begin cannot clear the hold. */
        assert(p.iteration == 1 && p.admission_denied == SP_ADMISSION_PARTIAL);
    }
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
    for (int fallback = 0; fallback <= 1; ++fallback)
        for (enum QueueCase test = FIT; test <= EXPIRES; ++test)
            checked_tiles(fallback, test);
    direct_plan(160, 320);
    direct_plan(161, 320);
    direct_plan(160, 319);
    puts("frozen queue checks passed");
    return 0;
}
