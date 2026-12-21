/* Synthetic, asset-free regression tests for mount-ownership policy.
 * No game addresses, native hooks, emulator I/O or gameplay claims. */
#include "ownership.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static const NLObject P1 = {0x1000u, 1u};
static const NLObject P2 = {0x2000u, 8u};
static const NLObject HORSE = {0x3000u, 9u};

static HMWorld make_world(void) {
    HMWorld w;
    memset(&w, 0, sizeof(w));
    w.id.generation = 5u;
    w.id.context_generation = 5u;
    w.id.current_generation = 5u;
    w.id.canonical_generation = 1u;
    w.id.p1 = P1;
    w.id.p2 = P2;
    w.id.horse = HORSE;
    w.p1_lifetime = NL_LIVE;
    w.p2_lifetime = NL_LIVE;
    w.horse_lifetime = NL_LIVE;
    w.horse_controlled_actor = HORSE.object;
    w.canonical_verified = 1u;
    w.active = 1u;
    w.withdrawn = 0u;
    w.fault = 0u;
    w.p1_self_controlled = 1u;
    w.p2_self_controlled = 1u;
    return w;
}

static HMWorld make_next_gen(const HMWorld *base, NLObject next_p2) {
    HMWorld w = *base;
    w.id.generation = 6u;
    w.id.context_generation = 6u;
    w.id.current_generation = 6u;
    w.id.p2 = next_p2;
    w.p2_lifetime = NL_LIVE;
    w.p2_mounted = 0u;
    w.p2_riding = 0u;
    w.p2_self_controlled = 1u;
    return w;
}

static int is_actor(NLObject a, NLObject b) {
    return a.object == b.object && a.allocation == b.allocation;
}

static HMWorld world_riding_only(HMWorld w, NLObject actor) {
    if (is_actor(actor, w.id.p1)) w.p1_riding = 1u;
    else if (is_actor(actor, w.id.p2)) w.p2_riding = 1u;
    return w;
}

static HMWorld world_lag(HMWorld w, NLObject actor) {
    /* Horse names rider and riding flag is set, while actor control is still self. */
    w.horse_controlled_actor = actor.object;
    return world_riding_only(w, actor);
}

static HMWorld world_full(HMWorld w, NLObject actor) {
    w.horse_controlled_actor = actor.object;
    if (is_actor(actor, w.id.p1)) {
        w.p1_mounted = 1u;
        w.p1_riding = 1u;
        w.p1_self_controlled = 0u;
    } else if (is_actor(actor, w.id.p2)) {
        w.p2_mounted = 1u;
        w.p2_riding = 1u;
        w.p2_self_controlled = 0u;
    }
    return w;
}

static HMAttempt make_attempt(NLObject actor, NLAddress target_horse) {
    HMAttempt a;
    memset(&a, 0, sizeof(a));
    a.kind = HM_ATTEMPT_NATURAL_MOUNT;
    a.actor = actor;
    a.target_horse = target_horse;
    a.call_contract_ok = 1u;
    a.target_kind_is_mount = 1u;
    a.route_valid = 1u;
    a.profile_verified = 1u;
    return a;
}

static HMEvidence ev_drained(uint8_t clear_edges) {
    HMEvidence e;
    memset(&e, 0, sizeof(e));
    e.p1_edges_clear = clear_edges;
    e.p2_edges_clear = clear_edges;
    e.queues_drained = 1u;
    return e;
}

static void init_armed(HMCoordinator *c, HMWorld *w) {
    HMReason r = HM_REASON_INVALID_ARGUMENT;
    memset(c, 0, sizeof(*c));
    *w = make_world();
    assert(hm_init(c) == 1);
    assert(hm_arm(c, w, &r) == 1 && r == HM_REASON_OK);
    assert(hm_is_reserved(c) == 0);
}

static HMTicket do_mount(HMCoordinator *c, const HMWorld *w, NLObject actor) {
    HMAttempt a = make_attempt(actor, w->id.horse.object);
    HMTicket t;
    HMReason r = HM_REASON_INVALID_ARGUMENT;
    HMWorld lag = world_lag(*w, actor);
    HMWorld full = world_full(*w, actor);
    HMEvidence busy_ev = ev_drained(0u);

    memset(&t, 0, sizeof(t));
    assert(hm_prepare_attempt(c, w, &a, &t, &r) == HM_DECISION_RESERVED && r == HM_REASON_OK);
    assert(hm_authorize(c, w, &t, w->id.horse, &r) == 1 && r == HM_REASON_OK);
    assert(hm_begin_apply(c, &t, &r) == 1 && r == HM_REASON_OK);
    assert(hm_end_apply(c, &t, &r) == 1 && r == HM_REASON_OK);
    assert(hm_observe(c, &lag, &busy_ev) == HM_SEEN_MUTATING);
    assert(hm_invariant(c, &lag) == 1);
    assert(hm_observe(c, &full, &busy_ev) == HM_SEEN_COMMITTED);
    assert(hm_invariant(c, &full) == 1);
    return t;
}

static void test_init_arm_and_reinit_refused(void) {
    HMCoordinator c;
    HMWorld w = make_world(), bad;
    HMEvidence e = ev_drained(1u);
    HMReason r = HM_REASON_OK;

    memset(&c, 0, sizeof(c));
    assert(hm_init(0) == 0);
    assert(hm_is_reserved(0) == 1);
    assert(hm_is_reserved(&c) == 1);
    assert(hm_arm(&c, &w, &r) == 0 && r == HM_REASON_NOT_INITIALIZED);
    assert(hm_observe(&c, &w, &e) == HM_SEEN_INVALID);
    assert(hm_invariant(&c, &w) == 0);

    assert(hm_init(&c) == 1);
    assert(hm_init(&c) == 0);
    assert(hm_is_reserved(&c) == 1);
    assert(hm_observe(&c, &w, &e) == HM_SEEN_STALE);

    bad = w; bad.withdrawn = 1u;
    assert(hm_arm(&c, &bad, &r) == 0 && r == HM_REASON_INVALID_WORLD);
    bad = w; bad.fault = 1u;
    assert(hm_arm(&c, &bad, &r) == 0 && r == HM_REASON_INVALID_WORLD);
    bad = world_full(w, P1);
    assert(hm_arm(&c, &bad, &r) == 0 && r == HM_REASON_HORSE_NOT_IDLE);
    bad = world_riding_only(w, P1);
    assert(hm_arm(&c, &bad, &r) == 0 && r == HM_REASON_HORSE_NOT_IDLE);
    bad = world_riding_only(w, P2);
    assert(hm_arm(&c, &bad, &r) == 0 && r == HM_REASON_HORSE_NOT_IDLE);
    bad = w; bad.foreign_rider_observed = 1u;
    assert(hm_arm(&c, &bad, &r) == 0 && r == HM_REASON_HORSE_NOT_IDLE);

    assert(hm_arm(&c, &w, &r) == 1 && r == HM_REASON_OK);
    assert(hm_arm(&c, &w, &r) == 0 && r == HM_REASON_ALREADY_ARMED);
    assert(c.registry.p1 == P1.object && c.registry.p2 == P2.object &&
           c.registry.horse == HORSE.object && c.registry.pending_owner == 0u &&
           c.registry.committed == 0u);
    assert(hm_observe(&c, &w, &e) == HM_SEEN_IDLE);
}

static void test_both_players_commit_and_delayed_rider(void) {
    NLObject players[2] = {P1, P2};
    unsigned i, k;

    for (i = 0u; i < 2u; ++i) {
        HMCoordinator c;
        HMWorld w, lag, full, no_riding;
        HMAttempt a;
        HMTicket t;
        HMEvidence ev = ev_drained(0u);
        HMReason r = HM_REASON_INVALID_ARGUMENT;

        init_armed(&c, &w);
        a = make_attempt(players[i], HORSE.object);
        assert(hm_prepare_attempt(&c, &w, &a, &t, &r) == HM_DECISION_RESERVED);
        assert(c.phase == HM_PHASE_PREPARED);
        assert(hm_begin_apply(&c, &t, &r) == 0 && r == HM_REASON_WRONG_PHASE);
        assert(c.registry.pending_owner == players[i].object && c.registry.committed == 0u);
        assert(hm_is_reserved(&c) == 1);

        assert(hm_authorize(&c, &w, &t, HORSE, &r) == 1);
        assert(c.phase == HM_PHASE_AUTHORIZED);
        assert(hm_begin_apply(&c, &t, &r) == 1 && c.phase == HM_PHASE_MUTATING);
        assert(hm_end_apply(&c, &t, &r) == 1 && c.phase == HM_PHASE_MUTATING);

        lag = world_lag(w, players[i]);
        for (k = 0u; k < 5u; ++k) {
            assert(hm_observe(&c, &lag, &ev) == HM_SEEN_MUTATING);
            assert(c.phase == HM_PHASE_MUTATING && c.registry.committed == 0u);
            assert(hm_invariant(&c, &lag) == 1);
        }

        /* Riding-only delayed state for holder stays MUTATING and satisfies invariant. */
        {
            HMWorld ronly = world_riding_only(w, players[i]);
            assert(hm_observe(&c, &ronly, &ev) == HM_SEEN_MUTATING);
            assert(hm_invariant(&c, &ronly) == 1);
        }

        /* Full control without riding indicator still waits. */
        full = world_full(w, players[i]);
        no_riding = full;
        if (i == 0u) no_riding.p1_riding = 0u;
        else no_riding.p2_riding = 0u;
        assert(hm_observe(&c, &no_riding, &ev) == HM_SEEN_MUTATING);
        assert(c.registry.committed == 0u);

        /* Reciprocal control + riding indicator commits. */
        assert(hm_observe(&c, &full, &ev) == HM_SEEN_COMMITTED);
        assert(c.phase == HM_PHASE_COMMITTED);
        assert(c.registry.pending_owner == players[i].object && c.registry.committed == 1u);
        assert(hm_invariant(&c, &full) == 1);
        assert(hm_observe(&c, &full, &ev) == HM_SEEN_MOUNTED);
    }
}

/* Regression for Finding 1: single-use apply permission, never restored by
 * end_apply or granted/carried across a delayed P1 MUTATING rebind. */
static void test_single_use_apply_permission_and_rebind(void) {
    HMCoordinator c;
    HMWorld w, lag_old, lag_new, full_new;
    HMAttempt a;
    HMTicket t, rebound;
    HMEvidence ev = ev_drained(0u);
    HMPublishEvidence pev = {1u, 0u};
    HMReason r = HM_REASON_OK;
    unsigned apply_calls = 0u;
    NLObject p2_new = {0x2400u, 11u};

    /* 1a. Second begin_apply after end_apply before commit is refused; reservation kept. */
    init_armed(&c, &w);
    a = make_attempt(P1, HORSE.object);
    assert(hm_prepare_attempt(&c, &w, &a, &t, &r) == HM_DECISION_RESERVED);
    assert(hm_authorize(&c, &w, &t, HORSE, &r) == 1);
    if (hm_begin_apply(&c, &t, &r)) {
        ++apply_calls;
        assert(hm_end_apply(&c, &t, &r) == 1);
    }
    assert(apply_calls == 1u);
    assert(hm_begin_apply(&c, &t, &r) == 0 && r == HM_REASON_APPLY_CONSUMED);
    assert(apply_calls == 1u);
    assert(c.phase == HM_PHASE_MUTATING && !c.in_apply &&
           c.registry.pending_owner == P1.object && c.registry.committed == 0u);
    {
        HMWorld full = world_full(w, P1);
        assert(hm_observe(&c, &full, &ev) == HM_SEEN_COMMITTED);
    }

    /* 1b. Delayed P1 MUTATING rebind after apply ran grants NO fresh apply permission. */
    apply_calls = 0u;
    init_armed(&c, &w);
    a = make_attempt(P1, HORSE.object);
    assert(hm_prepare_attempt(&c, &w, &a, &t, &r) == HM_DECISION_RESERVED);
    assert(hm_authorize(&c, &w, &t, HORSE, &r) == 1 && c.phase == HM_PHASE_AUTHORIZED);
    assert(hm_begin_apply(&c, &t, &r) == 1 && c.phase == HM_PHASE_MUTATING);
    ++apply_calls;
    assert(hm_end_apply(&c, &t, &r) == 1);
    lag_old = world_lag(w, P1);
    lag_new = world_lag(make_next_gen(&w, p2_new), P1);
    assert(hm_publish_generation(&c, &lag_old, &lag_new, &pev, &r) == HM_PUBLISH_REBOUND);
    rebound = c.ticket;
    assert(rebound.serial > t.serial && c.phase == HM_PHASE_MUTATING);
    assert(hm_begin_apply(&c, &rebound, &r) == 0 && r == HM_REASON_APPLY_CONSUMED);
    assert(hm_begin_apply(&c, &t, &r) == 0 && r == HM_REASON_STALE_TICKET);
    assert(apply_calls == 1u);
    assert(c.phase == HM_PHASE_MUTATING && c.registry.pending_owner == P1.object &&
           c.registry.committed == 0u);
    full_new = world_full(make_next_gen(&w, p2_new), P1);
    assert(hm_observe(&c, &full_new, &ev) == HM_SEEN_COMMITTED);
}

/* Unstarted HM_PHASE_AUTHORIZED tickets (ZERO hm_begin_apply calls) must never
 * validate, commit, or rebind on rider evidence; conflicting evidence revokes
 * apply permission; drained idle publish revokes cleanly; legitimate retry works. */
static void test_unstarted_authorization_never_validates_commits_or_rebinds(void) {
    NLObject players[2] = {P1, P2};
    NLObject p2_new = {0x2400u, 11u};
    HMEvidence ev_clear = ev_drained(1u), ev_busy = ev_drained(0u);
    HMPublishEvidence pev = {1u, 1u};
    unsigned i;

    for (i = 0u; i < 2u; ++i) {
        HMCoordinator c;
        HMWorld w, ronly, lag, full, next_idle, next_ronly, next_full, torn;
        HMAttempt a;
        HMTicket t;
        HMReason r = HM_REASON_OK;
        unsigned apply_calls = 0u;

        /* Path 1: reserve -> authorize -> ZERO begin_apply -> external rider arises. */
        init_armed(&c, &w);
        a = make_attempt(players[i], HORSE.object);
        assert(hm_prepare_attempt(&c, &w, &a, &t, &r) == HM_DECISION_RESERVED);
        assert(hm_authorize(&c, &w, &t, HORSE, &r) == 1 && c.phase == HM_PHASE_AUTHORIZED);
        ronly = world_riding_only(w, players[i]);
        lag = world_lag(w, players[i]);
        full = world_full(w, players[i]);
        assert(hm_invariant(&c, &ronly) == 0);
        assert(hm_invariant(&c, &lag) == 0);
        assert(hm_invariant(&c, &full) == 0);
        assert(hm_commit(&c, &full, &t, &r) == 0 && r == HM_REASON_WRONG_PHASE);
        assert(c.phase == HM_PHASE_PREPARED);
        assert(hm_begin_apply(&c, &t, &r) == 0 && r == HM_REASON_WRONG_PHASE);

        /* Same via hm_observe: flags UNTICKETED_MOUNT, never commits, revokes auth. */
        init_armed(&c, &w);
        assert(hm_prepare_attempt(&c, &w, &a, &t, &r) == HM_DECISION_RESERVED);
        assert(hm_authorize(&c, &w, &t, HORSE, &r) == 1 && c.phase == HM_PHASE_AUTHORIZED);
        assert(hm_observe(&c, &full, &ev_busy) == HM_SEEN_UNTICKETED_MOUNT);
        assert(c.phase == HM_PHASE_PREPARED && c.registry.committed == 0u);
        assert(hm_begin_apply(&c, &t, &r) == 0 && r == HM_REASON_WRONG_PHASE);
        assert(apply_calls == 0u);
        /* Once horse returns idle, old auth stays unusable; observe cancels and retry works. */
        assert(hm_observe(&c, &w, &ev_clear) == HM_SEEN_CANCELLED && !c.has_ticket);
        assert(hm_prepare_attempt(&c, &w, &a, &t, &r) == HM_DECISION_RESERVED);
        assert(hm_authorize(&c, &w, &t, HORSE, &r) == 1);
        assert(hm_begin_apply(&c, &t, &r) == 1);
        ++apply_calls;
        assert(hm_end_apply(&c, &t, &r) == 1);
        assert(hm_observe(&c, &lag, &ev_busy) == HM_SEEN_MUTATING);
        assert(hm_observe(&c, &full, &ev_busy) == HM_SEEN_COMMITTED && apply_calls == 1u);

        /* Path 2: reserve -> authorize -> ZERO begin_apply -> drained P2 replacement
         * with only riding flag set -> REFUSED (never REBOUND), auth revoked. */
        init_armed(&c, &w);
        assert(hm_prepare_attempt(&c, &w, &a, &t, &r) == HM_DECISION_RESERVED);
        assert(hm_authorize(&c, &w, &t, HORSE, &r) == 1 && c.phase == HM_PHASE_AUTHORIZED);
        next_idle = make_next_gen(&w, p2_new);
        next_ronly = world_riding_only(next_idle, i == 0u ? P1 : p2_new);
        next_full = world_full(next_idle, i == 0u ? P1 : p2_new);
        assert(hm_publish_generation(&c, &w, &next_ronly, &pev, &r) == HM_PUBLISH_REFUSED);
        assert(r == (i == 0u ? HM_REASON_PREPARED_WITH_RIDER : HM_REASON_NEW_P2_RIDING));
        assert(c.phase == HM_PHASE_PREPARED);
        assert(hm_begin_apply(&c, &t, &r) == 0 && r == HM_REASON_WRONG_PHASE);
        assert(hm_observe(&c, &next_full, &ev_busy) == HM_SEEN_UNTICKETED_MOUNT);
        assert(hm_invariant(&c, &next_full) == 0);
        assert(c.registry.committed == 0u);

        /* Path 3: drained idle replacement revokes unused authorization cleanly;
         * old ticket cannot start on the new generation, fresh attempt succeeds. */
        init_armed(&c, &w);
        assert(hm_prepare_attempt(&c, &w, &a, &t, &r) == HM_DECISION_RESERVED);
        assert(hm_authorize(&c, &w, &t, HORSE, &r) == 1 && c.phase == HM_PHASE_AUTHORIZED);
        assert(hm_publish_generation(&c, &w, &next_idle, &pev, &r) == HM_PUBLISH_CLEARED);
        assert(c.phase == HM_PHASE_NONE && !c.has_ticket &&
               c.registry.pending_owner == 0u && c.registry.committed == 0u);
        assert(hm_begin_apply(&c, &t, &r) == 0 && r == HM_REASON_STALE_TICKET);
        assert(do_mount(&c, &next_idle, i == 0u ? P1 : p2_new).serial > t.serial);

        /* Path 4: current idle observe/cancel, stale observe, undrained publish revoke auth. */
        init_armed(&c, &w);
        assert(hm_prepare_attempt(&c, &w, &a, &t, &r) == HM_DECISION_RESERVED);
        assert(hm_authorize(&c, &w, &t, HORSE, &r) == 1 && c.phase == HM_PHASE_AUTHORIZED);
        assert(hm_observe(&c, &w, &ev_clear) == HM_SEEN_CANCELLED && c.phase == HM_PHASE_NONE);
        assert(hm_begin_apply(&c, &t, &r) == 0 && r == HM_REASON_STALE_TICKET);

        assert(hm_prepare_attempt(&c, &w, &a, &t, &r) == HM_DECISION_RESERVED);
        assert(hm_authorize(&c, &w, &t, HORSE, &r) == 1);
        assert(hm_cancel(&c, &w, &t, &r) == 1 && c.phase == HM_PHASE_NONE);

        assert(hm_prepare_attempt(&c, &w, &a, &t, &r) == HM_DECISION_RESERVED);
        assert(hm_authorize(&c, &w, &t, HORSE, &r) == 1);
        torn = w; torn.id.current_generation = 6u;
        assert(hm_observe(&c, &torn, &ev_clear) == HM_SEEN_STALE && c.phase == HM_PHASE_PREPARED);
        assert(hm_begin_apply(&c, &t, &r) == 0 && r == HM_REASON_WRONG_PHASE);
        assert(hm_observe(&c, &w, &ev_clear) == HM_SEEN_CANCELLED);

        assert(hm_prepare_attempt(&c, &w, &a, &t, &r) == HM_DECISION_RESERVED);
        assert(hm_authorize(&c, &w, &t, HORSE, &r) == 1);
        {
            HMPublishEvidence undrained = {0u, 1u};
            assert(hm_publish_generation(&c, &w, &next_idle, &undrained, &r) == HM_PUBLISH_REFUSED &&
                   r == HM_REASON_NOT_DRAINED && c.phase == HM_PHASE_PREPARED);
            assert(hm_begin_apply(&c, &t, &r) == 0 && r == HM_REASON_WRONG_PHASE);
        }
    }
}

/* Regression for Finding 2: unified riding flags in HMWorld block publish, arm,
 * competing reserve, fresh authorize, release and invariant for both actors. */
static void test_unified_riding_flags_block_competing_admission(void) {
    HMCoordinator c;
    HMWorld w, next_w, ronly;
    HMAttempt a;
    HMTicket t;
    HMEvidence ev = ev_drained(1u);
    HMPublishEvidence pev = {1u, 1u};
    HMReason r = HM_REASON_OK;
    NLObject p2_new = {0x2400u, 11u};

    /* 2a. Replacement P2 has p2_riding=1 while links look idle -> publish REFUSED,
     *     observe UNTICKETED_MOUNT, invariant false, P1 cannot reserve/authorize. */
    init_armed(&c, &w);
    next_w = world_riding_only(make_next_gen(&w, p2_new), p2_new);
    assert(hm_publish_generation(&c, &w, &next_w, &pev, &r) == HM_PUBLISH_REFUSED &&
           r == HM_REASON_NEW_P2_RIDING);
    assert(hm_observe(&c, &next_w, &ev) == HM_SEEN_UNTICKETED_MOUNT);
    assert(hm_invariant(&c, &next_w) == 0);

    /* Same published generation: P2 riding-only blocks P1 reserve and fresh authorize. */
    ronly = world_riding_only(w, P2);
    assert(hm_observe(&c, &ronly, &ev) == HM_SEEN_UNTICKETED_MOUNT);
    assert(hm_invariant(&c, &ronly) == 0);
    a = make_attempt(P1, HORSE.object);
    assert(hm_prepare_attempt(&c, &ronly, &a, &t, &r) == HM_DECISION_DENY &&
           r == HM_REASON_HORSE_NOT_IDLE);
    assert(hm_reserve(&c, &ronly, P1, HORSE, &t, &r) == 0 && r == HM_REASON_HORSE_NOT_IDLE);

    /* P1 reserves while idle, then P2 riding-only appears before fresh authorize. */
    assert(hm_prepare_attempt(&c, &w, &a, &t, &r) == HM_DECISION_RESERVED);
    assert(hm_authorize(&c, &ronly, &t, HORSE, &r) == 0 && r == HM_REASON_HORSE_NOT_IDLE);
    assert(hm_cancel(&c, &ronly, &t, &r) == 0 && r == HM_REASON_HORSE_NOT_IDLE);
    assert(hm_observe(&c, &ronly, &ev) == HM_SEEN_UNTICKETED_MOUNT);
    assert(hm_observe(&c, &w, &ev) == HM_SEEN_CANCELLED);

    /* Solo validity also rejects P2 riding-only. */
    ronly.withdrawn = 1u;
    assert(hm_world_solo_valid(&ronly) == 0);

    /* 2b. Symmetric P1 riding-only blocks P2 reserve, fresh authorize, and publish. */
    init_armed(&c, &w);
    ronly = world_riding_only(w, P1);
    assert(hm_observe(&c, &ronly, &ev) == HM_SEEN_UNTICKETED_MOUNT);
    assert(hm_invariant(&c, &ronly) == 0);
    a = make_attempt(P2, HORSE.object);
    assert(hm_prepare_attempt(&c, &ronly, &a, &t, &r) == HM_DECISION_DENY &&
           r == HM_REASON_HORSE_NOT_IDLE);
    assert(hm_reserve(&c, &ronly, P2, HORSE, &t, &r) == 0 && r == HM_REASON_HORSE_NOT_IDLE);
    assert(hm_prepare_attempt(&c, &w, &a, &t, &r) == HM_DECISION_RESERVED);
    assert(hm_authorize(&c, &ronly, &t, HORSE, &r) == 0 && r == HM_REASON_HORSE_NOT_IDLE);
    assert(hm_observe(&c, &w, &ev) == HM_SEEN_CANCELLED);

    next_w = world_riding_only(make_next_gen(&w, p2_new), P1);
    assert(hm_publish_generation(&c, &w, &next_w, &pev, &r) == HM_PUBLISH_REFUSED &&
           r == HM_REASON_UNTICKETED_MOUNT);
}

static void test_non_mount_unknown_riders_and_forced_precedence(void) {
    HMCoordinator c;
    HMWorld w, moved;
    HMAttempt a;
    HMTicket t;
    HMReason r = HM_REASON_OK;
    NLObject stranger = {0x5000u, 2u};
    NLObject stale_p2 = {P2.object, 3u};
    NLObject stale_p1 = {P1.object, 99u};

    init_armed(&c, &w);
    memset(&t, 0, sizeof(t));

    /* Out-of-contract takes precedence over kind (including FORCED_MOUNT). */
    a = make_attempt(P1, HORSE.object); a.call_contract_ok = 0u;
    assert(hm_prepare_attempt(&c, &w, &a, &t, &r) == HM_DECISION_PASS_THROUGH &&
           r == HM_REASON_CONTRACT_MISMATCH);
    a.kind = HM_ATTEMPT_FORCED_MOUNT;
    assert(hm_prepare_attempt(&c, &w, &a, &t, &r) == HM_DECISION_PASS_THROUGH &&
           r == HM_REASON_CONTRACT_MISMATCH);

    /* Non-mount / non-mount target kind / unrelated target pass through cleanly. */
    a = make_attempt(P1, HORSE.object); a.kind = HM_ATTEMPT_NON_MOUNT;
    assert(hm_prepare_attempt(&c, &w, &a, &t, &r) == HM_DECISION_PASS_THROUGH &&
           r == HM_REASON_NOT_MOUNT);
    a = make_attempt(P1, HORSE.object); a.target_kind_is_mount = 0u;
    assert(hm_prepare_attempt(&c, &w, &a, &t, &r) == HM_DECISION_PASS_THROUGH &&
           r == HM_REASON_NOT_MOUNT);
    a = make_attempt(P1, 0x4000u);
    assert(hm_prepare_attempt(&c, &w, &a, &t, &r) == HM_DECISION_PASS_THROUGH &&
           r == HM_REASON_OTHER_TARGET);
    a = make_attempt(stranger, 0x4000u);
    assert(hm_prepare_attempt(&c, &w, &a, &t, &r) == HM_DECISION_PASS_THROUGH &&
           r == HM_REASON_OTHER_TARGET);
    a = make_attempt(P1, 0u);
    assert(hm_prepare_attempt(&c, &w, &a, &t, &r) == HM_DECISION_PASS_THROUGH);
    assert(!c.has_ticket && c.registry.pending_owner == 0u && c.registry.committed == 0u);

    /* In-contract forced mounts and unknown kinds fail closed. */
    a = make_attempt(P1, HORSE.object); a.kind = HM_ATTEMPT_FORCED_MOUNT;
    assert(hm_prepare_attempt(&c, &w, &a, &t, &r) == HM_DECISION_DENY &&
           r == HM_REASON_FORCED_MOUNT);
    a = make_attempt(P1, 0x4000u); a.kind = HM_ATTEMPT_FORCED_MOUNT;
    assert(hm_prepare_attempt(&c, &w, &a, &t, &r) == HM_DECISION_DENY &&
           r == HM_REASON_FORCED_MOUNT);
    a = make_attempt(P1, HORSE.object); a.kind = (HMAttemptKind)99;
    assert(hm_prepare_attempt(&c, &w, &a, &t, &r) == HM_DECISION_DENY &&
           r == HM_REASON_INVALID_ARGUMENT);

    /* Unknown actors and stale allocations targeting registered horse are DENIED. */
    a = make_attempt(stranger, HORSE.object);
    assert(hm_prepare_attempt(&c, &w, &a, &t, &r) == HM_DECISION_DENY &&
           r == HM_REASON_FOREIGN_HORSE_TARGET);
    a = make_attempt(stale_p2, HORSE.object);
    assert(hm_prepare_attempt(&c, &w, &a, &t, &r) == HM_DECISION_DENY &&
           r == HM_REASON_FOREIGN_HORSE_TARGET);
    a = make_attempt(stale_p1, HORSE.object);
    assert(hm_prepare_attempt(&c, &w, &a, &t, &r) == HM_DECISION_DENY &&
           r == HM_REASON_FOREIGN_HORSE_TARGET);

    /* Snapshot moved horse, but attempt still targets registered/published horse. */
    moved = w;
    moved.id.horse.object = 0x3800u;
    moved.id.horse.allocation = 10u;
    moved.horse_controlled_actor = 0x3800u;
    a = make_attempt(P1, HORSE.object);
    assert(hm_prepare_attempt(&c, &moved, &a, &t, &r) == HM_DECISION_DENY &&
           r == HM_REASON_FOREIGN_HORSE_TARGET);
    assert(!c.has_ticket && c.registry.pending_owner == 0u && c.registry.committed == 0u);
}

/* Regression for Finding 4: targeted distinct transition schedules testing
 * competing attempts at EVERY phase (PREPARED, authorized, applying, lag,
 * commit, release) in both directions plus successful competing retry. */
static void test_targeted_transition_schedules(void) {
    NLObject pairs[2][2] = {{P1, P2}, {P2, P1}};
    unsigned dir;

    for (dir = 0u; dir < 2u; ++dir) {
        NLObject first = pairs[dir][0], second = pairs[dir][1];
        HMCoordinator c;
        HMWorld w, lag, full;
        HMAttempt a1, a2;
        HMTicket t1, t2;
        HMEvidence ev_busy = ev_drained(0u), ev_clear = ev_drained(1u);
        HMReason r = HM_REASON_OK;
        unsigned apply_calls = 0u;

        /* Schedule A: full lifecycle with competing attempts at every intermediate stage. */
        init_armed(&c, &w);
        a1 = make_attempt(first, HORSE.object);
        a2 = make_attempt(second, HORSE.object);

        /* Stage 1: PREPARED */
        assert(hm_prepare_attempt(&c, &w, &a1, &t1, &r) == HM_DECISION_RESERVED &&
               c.phase == HM_PHASE_PREPARED);
        assert(hm_prepare_attempt(&c, &w, &a2, &t2, &r) == HM_DECISION_DENY &&
               r == HM_REASON_TICKET_HELD && c.phase == HM_PHASE_PREPARED);
        assert(hm_prepare_attempt(&c, &w, &a1, &t2, &r) == HM_DECISION_DENY &&
               r == HM_REASON_TICKET_HELD);
        assert(c.registry.pending_owner == first.object && c.registry.committed == 0u);

        /* Stage 2: authorized (HM_PHASE_AUTHORIZED before begin_apply) */
        assert(hm_authorize(&c, &w, &t1, HORSE, &r) == 1 &&
               c.phase == HM_PHASE_AUTHORIZED);
        assert(hm_prepare_attempt(&c, &w, &a2, &t2, &r) == HM_DECISION_DENY &&
               r == HM_REASON_TICKET_HELD && c.phase == HM_PHASE_AUTHORIZED);

        /* Stage 3: applying (HM_PHASE_MUTATING, in_apply == 1) */
        assert(hm_begin_apply(&c, &t1, &r) == 1 &&
               c.phase == HM_PHASE_MUTATING && c.in_apply == 1u);
        ++apply_calls;
        assert(hm_prepare_attempt(&c, &w, &a2, &t2, &r) == HM_DECISION_DENY &&
               r == HM_REASON_REENTRANT_APPLY);
        assert(hm_prepare_attempt(&c, &w, &a1, &t2, &r) == HM_DECISION_DENY &&
               r == HM_REASON_REENTRANT_APPLY);
        assert(hm_observe(&c, &w, &ev_clear) == HM_SEEN_BUSY);
        assert(hm_end_apply(&c, &t1, &r) == 1 && !c.in_apply && c.phase == HM_PHASE_MUTATING);
        assert(hm_begin_apply(&c, &t1, &r) == 0 && r == HM_REASON_APPLY_CONSUMED);
        assert(apply_calls == 1u);

        /* Stage 4: lag (delayed rider) */
        lag = world_lag(w, first);
        assert(hm_observe(&c, &lag, &ev_busy) == HM_SEEN_MUTATING &&
               c.phase == HM_PHASE_MUTATING && hm_invariant(&c, &lag) == 1);
        assert(hm_prepare_attempt(&c, &lag, &a2, &t2, &r) == HM_DECISION_DENY &&
               r == HM_REASON_TICKET_HELD);
        assert(c.registry.pending_owner == first.object && c.registry.committed == 0u);

        /* Stage 5: commit */
        full = world_full(w, first);
        assert(hm_observe(&c, &full, &ev_busy) == HM_SEEN_COMMITTED &&
               c.phase == HM_PHASE_COMMITTED && hm_invariant(&c, &full) == 1);
        assert(c.registry.pending_owner == first.object && c.registry.committed == 1u);
        assert(hm_prepare_attempt(&c, &full, &a2, &t2, &r) == HM_DECISION_DENY &&
               r == HM_REASON_TICKET_HELD);

        /* Stage 6: release + one successful competing retry */
        assert(hm_observe(&c, &w, &ev_clear) == HM_SEEN_DETACHED &&
               c.phase == HM_PHASE_NONE && !c.has_ticket);
        assert(c.registry.pending_owner == 0u && c.registry.committed == 0u);
        assert(hm_prepare_attempt(&c, &w, &a2, &t2, &r) == HM_DECISION_RESERVED &&
               t2.serial > t1.serial);
        assert(hm_authorize(&c, &w, &t2, HORSE, &r) == 1);
        assert(hm_begin_apply(&c, &t2, &r) == 1);
        ++apply_calls;
        assert(hm_end_apply(&c, &t2, &r) == 1);
        assert(apply_calls == 2u);
        full = world_full(w, second);
        assert(hm_observe(&c, &full, &ev_busy) == HM_SEEN_COMMITTED &&
               c.ticket.actor.object == second.object && hm_invariant(&c, &full) == 1);

        /* Schedule B: pre-mutation cancellation immediately admits competing retry. */
        init_armed(&c, &w);
        assert(hm_prepare_attempt(&c, &w, &a1, &t1, &r) == HM_DECISION_RESERVED);
        assert(hm_prepare_attempt(&c, &w, &a2, &t2, &r) == HM_DECISION_DENY &&
               r == HM_REASON_TICKET_HELD);
        assert(hm_cancel(&c, &w, &t1, &r) == 1 && c.phase == HM_PHASE_NONE);
        t2 = do_mount(&c, &w, second);
        assert(t2.actor.object == second.object && t2.serial > t1.serial);

        /* Schedule C: authorized MUTATING with proven abort releases and admits retry. */
        init_armed(&c, &w);
        assert(hm_prepare_attempt(&c, &w, &a1, &t1, &r) == HM_DECISION_RESERVED);
        assert(hm_authorize(&c, &w, &t1, HORSE, &r) == 1);
        assert(hm_begin_apply(&c, &t1, &r) == 1);
        assert(hm_end_apply(&c, &t1, &r) == 1);
        assert(hm_prepare_attempt(&c, &w, &a2, &t2, &r) == HM_DECISION_DENY &&
               r == HM_REASON_TICKET_HELD);
        {
            HMEvidence abort_ev = ev_drained(1u);
            abort_ev.uncommitted_abort_proven = 1u;
            assert(hm_observe(&c, &w, &abort_ev) == HM_SEEN_DETACHED &&
                   c.phase == HM_PHASE_NONE);
        }
        t2 = do_mount(&c, &w, second);
        assert(t2.actor.object == second.object && t2.serial > t1.serial);
    }
}

static void test_reentry_profile_cancel_and_torn_snapshot(void) {
    HMCoordinator c;
    HMWorld w, torn, next_gen;
    HMAttempt a;
    HMTicket t, t2;
    HMEvidence ev = ev_drained(1u);
    HMPublishEvidence pev = {1u, 1u};
    HMReason r = HM_REASON_OK;

    init_armed(&c, &w);

    /* Outside profile / invalid route cancels cleanly and retries advance serial. */
    a = make_attempt(P1, HORSE.object); a.route_valid = 0u;
    assert(hm_prepare_attempt(&c, &w, &a, &t, &r) == HM_DECISION_DENY &&
           r == HM_REASON_OUTSIDE_PROFILE);
    assert(!c.has_ticket && c.registry.pending_owner == 0u && c.registry.committed == 0u);

    a = make_attempt(P2, HORSE.object); a.profile_verified = 0u;
    assert(hm_prepare_attempt(&c, &w, &a, &t, &r) == HM_DECISION_DENY &&
           r == HM_REASON_OUTSIDE_PROFILE);
    assert(!c.has_ticket && c.registry.pending_owner == 0u);

    t = do_mount(&c, &w, P1);
    assert(t.serial == 3u);

    /* Reentry inside apply is denied across every entry point. */
    init_armed(&c, &w);
    a = make_attempt(P1, HORSE.object);
    assert(hm_prepare_attempt(&c, &w, &a, &t, &r) == HM_DECISION_RESERVED);
    assert(hm_authorize(&c, &w, &t, HORSE, &r) == 1);
    assert(hm_begin_apply(&c, &t, &r) == 1);

    a = make_attempt(P2, HORSE.object);
    assert(hm_prepare_attempt(&c, &w, &a, &t2, &r) == HM_DECISION_DENY &&
           r == HM_REASON_REENTRANT_APPLY);
    assert(hm_observe(&c, &w, &ev) == HM_SEEN_BUSY);
    next_gen = make_next_gen(&w, (NLObject){0x2400u, 11u});
    assert(hm_publish_generation(&c, &w, &next_gen, &pev, &r) == HM_PUBLISH_REFUSED &&
           r == HM_REASON_REENTRANT_APPLY);
    assert(hm_set_reservation_fence(&c, 0u, 1u) == 0);
    assert(hm_begin_apply(&c, &t, &r) == 0 && r == HM_REASON_REENTRANT_APPLY);
    assert(hm_cancel(&c, &w, &t, &r) == 0 && r == HM_REASON_REENTRANT_APPLY);
    assert(hm_commit(&c, &w, &t, &r) == 0 && r == HM_REASON_REENTRANT_APPLY);
    assert(hm_acknowledge_detached(&c, &w, &t, &ev, &r) == 0 && r == HM_REASON_REENTRANT_APPLY);
    assert(hm_acknowledge_retired(&c, &t, &t.identity, 1u, &r) == 0 && r == HM_REASON_REENTRANT_APPLY);

    assert(hm_end_apply(&c, &t, &r) == 1);
    assert(!c.in_apply && c.phase == HM_PHASE_MUTATING &&
           c.registry.pending_owner == P1.object && c.registry.committed == 0u);
    assert(hm_cancel(&c, &w, &t, &r) == 0 && r == HM_REASON_WRONG_PHASE);

    /* Torn snapshot at authorization leaves PREPARED fenced until current pump cancels. */
    init_armed(&c, &w);
    a = make_attempt(P1, HORSE.object);
    assert(hm_prepare_attempt(&c, &w, &a, &t, &r) == HM_DECISION_RESERVED);
    torn = w; torn.id.current_generation = 6u;
    assert(hm_authorize(&c, &torn, &t, HORSE, &r) == 0 && r == HM_REASON_STALE_TICKET);
    assert(hm_cancel(&c, &torn, &t, &r) == 0 && r == HM_REASON_STALE_TICKET);
    assert(c.phase == HM_PHASE_PREPARED);
    assert(hm_observe(&c, &torn, &ev) == HM_SEEN_STALE);

    /* Rider appearing during PREPARED fails cancel and flags UNTICKETED_MOUNT. */
    {
        HMWorld forced = world_full(w, P1);
        assert(hm_cancel(&c, &forced, &t, &r) == 0 && r == HM_REASON_HORSE_NOT_IDLE);
        assert(hm_observe(&c, &forced, &ev) == HM_SEEN_UNTICKETED_MOUNT);
        assert(hm_invariant(&c, &forced) == 0);
    }

    assert(hm_observe(&c, &w, &ev) == HM_SEEN_CANCELLED);
    assert(!c.has_ticket && c.registry.pending_owner == 0u && c.registry.committed == 0u);
    assert(do_mount(&c, &w, P2).actor.object == P2.object);

    /* Reservation fence raised after reserve blocks authorize and cancels cleanly. */
    init_armed(&c, &w);
    a = make_attempt(P2, HORSE.object);
    assert(hm_prepare_attempt(&c, &w, &a, &t, &r) == HM_DECISION_RESERVED);
    assert(hm_set_reservation_fence(&c, 0u, 1u) == 1);
    assert(hm_authorize(&c, &w, &t, HORSE, &r) == 0 && r == HM_REASON_RESERVATION_BLOCKED);
    assert(hm_cancel(&c, &w, &t, &r) == 1 && !c.has_ticket);
    assert(do_mount(&c, &w, P1).actor.object == P1.object);
}

static void test_getoff_ack_external_owner_and_no_timeout_release(void) {
    HMCoordinator c;
    HMWorld w, full, not_self, still_riding;
    HMAttempt a;
    HMTicket t;
    HMEvidence ev;
    HMReason r = HM_REASON_OK;
    unsigned k;

    init_armed(&c, &w);
    t = do_mount(&c, &w, P1);
    full = world_full(w, P1);

    /* Partial get-off / undrained queues / uncleared links / riding flag stay MOUNTED. */
    ev = ev_drained(1u); ev.p1_edges_clear = 0u;
    assert(hm_observe(&c, &w, &ev) == HM_SEEN_MOUNTED);
    ev = ev_drained(1u); ev.queues_drained = 0u;
    assert(hm_observe(&c, &w, &ev) == HM_SEEN_MOUNTED);
    still_riding = world_riding_only(w, P1);
    ev = ev_drained(1u);
    assert(hm_observe(&c, &still_riding, &ev) == HM_SEEN_MOUNTED);
    not_self = w; not_self.p1_self_controlled = 0u;
    assert(hm_observe(&c, &not_self, &ev) == HM_SEEN_MOUNTED);
    assert(hm_observe(&c, &full, &ev) == HM_SEEN_MOUNTED);

    /* External detach owner defers observer auto-ack for that exact serial. */
    ev = ev_drained(1u);
    ev.external_detach_serial = t.serial;
    assert(hm_observe(&c, &w, &ev) == HM_SEEN_EXTERNAL_OWNED);
    assert(c.phase == HM_PHASE_COMMITTED);

    /* Foreign rider still detected even when externally owned. */
    {
        HMWorld p2_on = world_full(w, P2);
        assert(hm_observe(&c, &p2_on, &ev) == HM_SEEN_UNTICKETED_MOUNT);
    }

    /* External owner acknowledges directly, then P2 mounts and detaches cleanly. */
    ev = ev_drained(1u);
    assert(hm_acknowledge_detached(&c, &w, &t, &ev, &r) == 1 && r == HM_REASON_OK);
    assert(!c.has_ticket && c.registry.pending_owner == 0u && c.registry.committed == 0u);
    assert(hm_is_reserved(&c) == 0);
    t = do_mount(&c, &w, P2);
    assert(hm_observe(&c, &w, &ev) == HM_SEEN_DETACHED);
    assert(!c.has_ticket && c.registry.pending_owner == 0u && c.registry.committed == 0u);

    /* Uncommitted MUTATING NEVER releases on elapsed pumps / timeout alone. */
    init_armed(&c, &w);
    a = make_attempt(P1, HORSE.object);
    assert(hm_prepare_attempt(&c, &w, &a, &t, &r) == HM_DECISION_RESERVED);
    assert(hm_authorize(&c, &w, &t, HORSE, &r) == 1);
    assert(hm_begin_apply(&c, &t, &r) == 1);
    assert(hm_end_apply(&c, &t, &r) == 1);

    ev = ev_drained(1u);
    for (k = 0u; k < 1000u; ++k) {
        assert(hm_observe(&c, &w, &ev) == HM_SEEN_MUTATING);
    }
    assert(c.phase == HM_PHASE_MUTATING && c.registry.pending_owner == P1.object);
    assert(hm_acknowledge_detached(&c, &w, &t, &ev, &r) == 0 && r == HM_REASON_UNPROVEN_ABORT);

    /* Even with uncommitted_abort_proven=1, missing drain/links or riding stays fenced. */
    ev = ev_drained(1u); ev.uncommitted_abort_proven = 1u; ev.queues_drained = 0u;
    for (k = 0u; k < 50u; ++k) assert(hm_observe(&c, &w, &ev) == HM_SEEN_MUTATING);
    ev = ev_drained(1u); ev.uncommitted_abort_proven = 1u; ev.p1_edges_clear = 0u;
    assert(hm_observe(&c, &w, &ev) == HM_SEEN_MUTATING);
    ev = ev_drained(1u); ev.uncommitted_abort_proven = 1u;
    assert(hm_observe(&c, &still_riding, &ev) == HM_SEEN_MUTATING);

    /* Releases ONLY on explicit proven abort + idle world + clear links + drained queues. */
    assert(hm_observe(&c, &w, &ev) == HM_SEEN_DETACHED);
    assert(!c.has_ticket && c.registry.pending_owner == 0u && c.registry.committed == 0u);
}

/* Regression for Finding 3: hm_invariant enforces current live ticket, live
 * actor/horse lifetimes, matching canonical generation, and matching phase/registry
 * words while preserving legitimate P1 withdrawal and P2 replacement continuity. */
static void test_invariant_checks_lifetime_epoch_phase_and_registry(void) {
    HMCoordinator c;
    HMWorld w, full_p1, full_p2, bad, next_p1;
    HMAttempt a;
    HMTicket t;
    HMReason r = HM_REASON_OK;
    NLObject p2_new = {0x2400u, 11u};

    /* P1 committed rider checks. */
    init_armed(&c, &w);
    (void)do_mount(&c, &w, P1);
    full_p1 = world_full(w, P1);
    assert(hm_invariant(&c, &full_p1) == 1);

    /* Legitimate P1 withdrawal, freed P2 (retaining published P2 id), and
     * unpublished P2 replacement (pre-ACTIVE or ACTIVE) all preserve invariant. */
    bad = full_p1; bad.withdrawn = 1u;
    assert(hm_invariant(&c, &bad) == 1);
    bad = full_p1; bad.active = 0u; bad.p2_lifetime = NL_FREED; bad.p2_self_controlled = 0u;
    assert(hm_invariant(&c, &bad) == 1);
    next_p1 = world_full(make_next_gen(&w, p2_new), P1);
    assert(hm_invariant(&c, &next_p1) == 1);
    next_p1.active = 0u;
    assert(hm_invariant(&c, &next_p1) == 1);

    /* Invalid lifetimes, canonical epoch, torn/regressed generation, fault fail. */
    bad = full_p1; bad.p1_lifetime = NL_FREED;
    assert(hm_invariant(&c, &bad) == 0);
    bad = full_p1; bad.p1_lifetime = NL_MISMATCH;
    assert(hm_invariant(&c, &bad) == 0);
    bad = full_p1; bad.horse_lifetime = NL_FREED;
    assert(hm_invariant(&c, &bad) == 0);
    bad = full_p1; bad.horse_lifetime = NL_MISMATCH;
    assert(hm_invariant(&c, &bad) == 0);
    bad = full_p1; bad.id.canonical_generation = 2u;
    assert(hm_invariant(&c, &bad) == 0);
    bad = full_p1; bad.id.current_generation = 6u;
    assert(hm_invariant(&c, &bad) == 0);
    bad = full_p1; bad.id.generation = 4u; bad.id.context_generation = 4u; bad.id.current_generation = 4u;
    assert(hm_invariant(&c, &bad) == 0);
    bad = full_p1; bad.fault = 1u;
    assert(hm_invariant(&c, &bad) == 0);
    bad = full_p1; bad.canonical_verified = 0u;
    assert(hm_invariant(&c, &bad) == 0);
    bad = full_p1; bad.p2_lifetime = NL_FREED; /* active && !withdrawn && freed P2 */
    assert(hm_invariant(&c, &bad) == 0);
    bad = full_p1; bad.id.p2 = p2_new; /* unbumped P2 mutation in same generation */
    assert(hm_invariant(&c, &bad) == 0);

    /* Mismatched registry owner/commit/slot words fail invariant. */
    c.registry.pending_owner = 0u;
    assert(hm_invariant(&c, &full_p1) == 0);
    c.registry.pending_owner = P2.object;
    assert(hm_invariant(&c, &full_p1) == 0);
    c.registry.pending_owner = P1.object;
    c.registry.committed = 0u;
    assert(hm_invariant(&c, &full_p1) == 0);
    c.registry.committed = 1u;
    c.registry.horse = 0x3800u;
    assert(hm_invariant(&c, &full_p1) == 0);
    c.registry.horse = HORSE.object;
    c.registry.p1 = 0x1800u;
    assert(hm_invariant(&c, &full_p1) == 0);
    c.registry.p1 = P1.object;
    assert(hm_invariant(&c, &full_p1) == 1);

    /* MUTATING rider with mismatched committed=1 fails invariant. */
    init_armed(&c, &w);
    a = make_attempt(P1, HORSE.object);
    assert(hm_prepare_attempt(&c, &w, &a, &t, &r) == HM_DECISION_RESERVED);
    assert(hm_authorize(&c, &w, &t, HORSE, &r) == 1);
    assert(hm_begin_apply(&c, &t, &r) == 1);
    assert(hm_end_apply(&c, &t, &r) == 1);
    bad = world_lag(w, P1);
    assert(hm_invariant(&c, &bad) == 1);
    c.registry.committed = 1u;
    assert(hm_invariant(&c, &bad) == 0);

    /* P2 committed rider checks: NL_FREED, canonical change, unpublished gen, registry fail. */
    init_armed(&c, &w);
    (void)do_mount(&c, &w, P2);
    full_p2 = world_full(w, P2);
    assert(hm_invariant(&c, &full_p2) == 1);
    bad = full_p2; bad.withdrawn = 1u; /* same published gen, still LIVE during hold */
    assert(hm_invariant(&c, &bad) == 1);
    bad = full_p2; bad.p2_lifetime = NL_FREED;
    assert(hm_invariant(&c, &bad) == 0);
    bad = full_p2; bad.horse_lifetime = NL_FREED;
    assert(hm_invariant(&c, &bad) == 0);
    bad = full_p2; bad.id.canonical_generation = 2u;
    assert(hm_invariant(&c, &bad) == 0);
    bad = world_full(make_next_gen(&w, P2), P2); /* gen advanced without publish */
    assert(hm_invariant(&c, &bad) == 0);
    c.registry.committed = 0u;
    assert(hm_invariant(&c, &full_p2) == 0);
}

static void test_unticketed_and_foreign_riders_fail_closed(void) {
    HMCoordinator c;
    HMWorld w, bad, next_gen;
    HMTicket t;
    HMEvidence ev = ev_drained(1u);
    HMPublishEvidence pev = {1u, 0u};
    HMReason r = HM_REASON_OK;

    /* Unticketed mount and unknown controller with no ticket held. */
    init_armed(&c, &w);
    bad = world_full(w, P2);
    assert(hm_observe(&c, &bad, &ev) == HM_SEEN_UNTICKETED_MOUNT);
    assert(hm_invariant(&c, &bad) == 0);
    assert(hm_reserve(&c, &bad, P1, HORSE, &t, &r) == 0 && r == HM_REASON_HORSE_NOT_IDLE);
    next_gen = world_full(make_next_gen(&w, (NLObject){0x2400u, 11u}), P1);
    assert(hm_publish_generation(&c, &w, &next_gen, &pev, &r) == HM_PUBLISH_REFUSED &&
           r == HM_REASON_UNTICKETED_MOUNT);

    bad = w; bad.horse_controlled_actor = 0x5000u;
    assert(hm_observe(&c, &bad, &ev) == HM_SEEN_UNTICKETED_MOUNT);
    assert(hm_invariant(&c, &bad) == 0);

    /* Foreign/second rider, recycled horse, or contradictory flags while P1 holds ticket. */
    init_armed(&c, &w);
    (void)do_mount(&c, &w, P1);

    bad = world_full(w, P1);
    bad.p2_mounted = 1u; bad.p2_riding = 1u; bad.p2_self_controlled = 0u;
    assert(hm_observe(&c, &bad, &ev) == HM_SEEN_UNTICKETED_MOUNT);
    assert(hm_invariant(&c, &bad) == 0);

    bad = world_full(w, P2);
    assert(hm_observe(&c, &bad, &ev) == HM_SEEN_UNTICKETED_MOUNT);
    assert(hm_invariant(&c, &bad) == 0);

    bad = world_full(w, P1); bad.p2_riding = 1u;
    assert(hm_observe(&c, &bad, &ev) == HM_SEEN_UNTICKETED_MOUNT);
    assert(hm_invariant(&c, &bad) == 0);

    bad = w; bad.horse_controlled_actor = 0x5000u;
    assert(hm_observe(&c, &bad, &ev) == HM_SEEN_UNTICKETED_MOUNT);
    assert(hm_invariant(&c, &bad) == 0);

    bad = world_full(w, P1); bad.id.horse.allocation = 77u;
    assert(hm_observe(&c, &bad, &ev) == HM_SEEN_UNTICKETED_MOUNT);
    assert(hm_invariant(&c, &bad) == 0);

    assert(c.phase == HM_PHASE_COMMITTED && c.ticket.actor.object == P1.object);

    bad = world_full(w, P1); bad.p1_self_controlled = 1u;
    assert(hm_invariant(&c, &bad) == 0);
}

static void test_p1_solo_hidden_freed_and_dead_p2_owner(void) {
    HMCoordinator c;
    HMWorld w, hw, freed, mismatch;
    HMTicket t;
    HMEvidence ev = ev_drained(1u);
    HMReason r = HM_REASON_OK;

    /* P1 mounts and dismounts while P2 view is withdrawn; P2 blocked. */
    init_armed(&c, &w);
    hw = w; hw.withdrawn = 1u;
    assert(hm_world_valid(&hw) == 0 && hm_world_solo_valid(&hw) == 1);
    assert(hm_reserve(&c, &hw, P2, HORSE, &t, &r) == 0 && r == HM_REASON_RESERVATION_BLOCKED);
    t = do_mount(&c, &hw, P1);
    assert(t.actor.object == P1.object);
    assert(hm_observe(&c, &hw, &ev) == HM_SEEN_DETACHED);

    /* P1 mounts after P2 is freed (retaining published P2 id) before recreation. */
    freed = w; freed.active = 0u; freed.p2_lifetime = NL_FREED; freed.p2_self_controlled = 0u;
    assert(hm_world_solo_valid(&freed) == 1);
    assert(do_mount(&c, &freed, P1).actor.object == P1.object);
    assert(hm_observe(&c, &freed, &ev) == HM_SEEN_DETACHED);

    /* Committed P1 ticket survives P2 withdrawal and dismounts while hidden. */
    init_armed(&c, &w);
    (void)do_mount(&c, &w, P1);
    hw = world_full(w, P1); hw.withdrawn = 1u;
    assert(hm_observe(&c, &hw, &ev) == HM_SEEN_MOUNTED);
    hw = w; hw.withdrawn = 1u;
    assert(hm_observe(&c, &hw, &ev) == HM_SEEN_DETACHED);

    /* Dead P2 owner word reclaimed ONLY after positive NL_FREED proof. */
    init_armed(&c, &w);
    t = do_mount(&c, &w, P2);
    hw = w; hw.withdrawn = 1u;
    assert(hm_observe(&c, &hw, &ev) == HM_SEEN_STALE);
    assert(hm_reserve(&c, &hw, P1, HORSE, &t, &r) == 0 && r == HM_REASON_TICKET_HELD);
    assert(hm_acknowledge_retired(&c, &t, &t.identity, 0u, &r) == 0 && r == HM_REASON_NOT_DRAINED);
    assert(hm_acknowledge_retired(&c, &t, &t.identity, 1u, &r) == 1);
    assert(hm_acknowledge_retired(&c, &t, &t.identity, 1u, &r) == 0);
    assert(c.registry.pending_owner == P2.object && c.registry.committed == 1u);
    assert(hm_is_reserved(&c) == 1);

    assert(hm_reserve(&c, &hw, P1, HORSE, &t, &r) == 0 && r == HM_REASON_DEAD_OWNER_NOT_FREED);
    mismatch = hw; mismatch.p2_lifetime = NL_MISMATCH; mismatch.p2_self_controlled = 0u;
    assert(hm_reserve(&c, &mismatch, P1, HORSE, &t, &r) == 0 && r == HM_REASON_DEAD_OWNER_NOT_FREED);
    freed = hw; freed.p2_lifetime = NL_FREED; freed.p2_self_controlled = 0u;
    c.registry.committed = 0u;
    assert(hm_reserve(&c, &freed, P1, HORSE, &t, &r) == 0 && r == HM_REASON_REGISTRY_MISMATCH);
    c.registry.committed = 1u;
    assert(hm_reserve(&c, &freed, P1, HORSE, &t, &r) == 1);
    assert(c.registry.pending_owner == P1.object && c.registry.committed == 0u);
}

static void test_lifecycle_publish_rebind_dismount_and_recycled_addresses(void) {
    HMCoordinator c, snap;
    HMWorld w, old_full, next_w, next_full, spawned, active, lag_old, lag_new;
    HMTicket old_t, new_t;
    HMAttempt a;
    HMEvidence ev = ev_drained(1u), ev_busy = ev_drained(0u);
    HMPublishEvidence pev;
    HMReason r = HM_REASON_OK;
    NLObject p2_new = {0x2400u, 11u};
    NLObject p2_recycled = {P2.object, 99u};

    /* 1. Committed P1 rebinds across P2 recreation; old ticket dies. */
    init_armed(&c, &w);
    old_t = do_mount(&c, &w, P1);
    old_full = world_full(w, P1);
    next_w = make_next_gen(&w, p2_new);
    next_full = world_full(next_w, P1);

    assert(hm_observe(&c, &next_full, &ev_busy) == HM_SEEN_STALE);
    assert(hm_reserve(&c, &next_full, p2_new, HORSE, &new_t, &r) == 0 &&
           r == HM_REASON_UNPUBLISHED_LIFECYCLE);

    pev = (HMPublishEvidence){0u, 0u};
    assert(hm_publish_generation(&c, &old_full, &next_full, &pev, &r) == HM_PUBLISH_REFUSED &&
           r == HM_REASON_NOT_DRAINED);
    pev.old_lifecycle_drained = 1u;
    assert(hm_publish_generation(&c, &old_full, &next_full, &pev, &r) == HM_PUBLISH_REBOUND &&
           r == HM_REASON_OK);
    assert(c.phase == HM_PHASE_COMMITTED && c.ticket.serial > old_t.serial &&
           c.ticket.identity.generation == 6u && c.ticket.actor.object == P1.object);
    assert(c.registry.p1 == P1.object && c.registry.p2 == p2_new.object &&
           c.registry.horse == HORSE.object && c.registry.pending_owner == P1.object &&
           c.registry.committed == 1u);

    assert(hm_acknowledge_detached(&c, &next_w, &old_t, &ev, &r) == 0 &&
           r == HM_REASON_STALE_TICKET);
    assert(hm_reserve(&c, &next_full, p2_new, HORSE, &new_t, &r) == 0 &&
           r == HM_REASON_TICKET_HELD);
    assert(hm_observe(&c, &next_w, &ev) == HM_SEEN_DETACHED);
    assert(do_mount(&c, &next_w, p2_new).actor.allocation == p2_new.allocation);

    /* 2. MUTATING P1 (delayed rider) rebinds and commits on new generation. */
    init_armed(&c, &w);
    a = make_attempt(P1, HORSE.object);
    assert(hm_prepare_attempt(&c, &w, &a, &old_t, &r) == HM_DECISION_RESERVED);
    assert(hm_authorize(&c, &w, &old_t, HORSE, &r) == 1);
    assert(hm_begin_apply(&c, &old_t, &r) == 1);
    assert(hm_end_apply(&c, &old_t, &r) == 1);
    lag_old = world_lag(w, P1);
    lag_new = world_lag(make_next_gen(&w, p2_new), P1);
    pev = (HMPublishEvidence){1u, 0u};
    assert(hm_publish_generation(&c, &lag_old, &lag_new, &pev, &r) == HM_PUBLISH_REBOUND);
    assert(c.phase == HM_PHASE_MUTATING && c.registry.committed == 0u);
    next_full = world_full(make_next_gen(&w, p2_new), P1);
    assert(hm_observe(&c, &next_full, &ev_busy) == HM_SEEN_COMMITTED);

    /* 3. Same-address P2 reallocation requires publish; stale allocation denied. */
    init_armed(&c, &w);
    next_w = make_next_gen(&w, p2_recycled);
    assert(c.registry.p2 == next_w.id.p2.object);
    assert(hm_reserve(&c, &next_w, P1, HORSE, &new_t, &r) == 0 &&
           r == HM_REASON_UNPUBLISHED_LIFECYCLE);
    assert(hm_reserve(&c, &next_w, p2_recycled, HORSE, &new_t, &r) == 0 &&
           r == HM_REASON_UNPUBLISHED_LIFECYCLE);
    a = make_attempt(P2, HORSE.object);
    assert(hm_prepare_attempt(&c, &next_w, &a, &new_t, &r) == HM_DECISION_DENY &&
           r == HM_REASON_FOREIGN_HORSE_TARGET);
    pev = (HMPublishEvidence){1u, 1u};
    assert(hm_publish_generation(&c, &w, &next_w, &pev, &r) == HM_PUBLISH_CLEARED);
    assert(do_mount(&c, &next_w, p2_recycled).actor.allocation == p2_recycled.allocation);

    /* 4. P2 ticket is retired, NEVER rebound (even at same recycled address). */
    init_armed(&c, &w);
    (void)do_mount(&c, &w, P2);
    old_full = world_full(w, P2);
    next_w = make_next_gen(&w, p2_recycled);
    {
        HMWorld recycled_riding = world_full(next_w, p2_recycled);
        assert(hm_observe(&c, &recycled_riding, &ev_busy) == HM_SEEN_UNTICKETED_MOUNT);
        assert(hm_invariant(&c, &recycled_riding) == 0);
        assert(hm_publish_generation(&c, &old_full, &recycled_riding, &pev, &r) == HM_PUBLISH_REFUSED &&
               r == HM_REASON_NEW_P2_RIDING);
    }
    pev = (HMPublishEvidence){0u, 0u};
    assert(hm_publish_generation(&c, &old_full, &next_w, &pev, &r) == HM_PUBLISH_REFUSED &&
           r == HM_REASON_NOT_DRAINED);
    pev.old_lifecycle_drained = 1u;
    assert(hm_publish_generation(&c, &old_full, &next_w, &pev, &r) == HM_PUBLISH_CLEARED);
    assert(!c.has_ticket && c.registry.pending_owner == 0u && c.registry.committed == 0u);

    /* 5. Documented pre-ACTIVE spawn publish (idle clear and P1 rebind). */
    init_armed(&c, &w);
    spawned = make_next_gen(&w, p2_new);
    spawned.active = 0u;
    assert(hm_world_valid(&spawned) == 0 && hm_world_spawn_valid(&spawned) == 1);
    pev = (HMPublishEvidence){1u, 1u};
    assert(hm_publish_generation(&c, &w, &spawned, &pev, &r) == HM_PUBLISH_CLEARED);
    assert(hm_reserve(&c, &spawned, p2_new, HORSE, &new_t, &r) == 0 &&
           r == HM_REASON_RESERVATION_BLOCKED);
    assert(do_mount(&c, &spawned, P1).actor.object == P1.object);
    assert(hm_observe(&c, &spawned, &ev) == HM_SEEN_DETACHED);
    active = spawned; active.active = 1u;
    assert(do_mount(&c, &active, p2_new).actor.object == p2_new.object);

    init_armed(&c, &w);
    (void)do_mount(&c, &w, P1);
    old_full = world_full(w, P1);
    spawned = world_full(make_next_gen(&w, p2_new), P1);
    spawned.active = 0u;
    assert(hm_publish_generation(&c, &old_full, &spawned, &pev, &r) == HM_PUBLISH_REBOUND);
    assert(hm_observe(&c, &spawned, &ev_busy) == HM_SEEN_MOUNTED);

    /* 6. P1 dismounts during unpublished window -> recovers safely on publish. */
    init_armed(&c, &w);
    (void)do_mount(&c, &w, P1);
    old_full = world_full(w, P1);
    next_w = make_next_gen(&w, p2_new);
    assert(hm_observe(&c, &next_w, &ev) == HM_SEEN_STALE);
    assert(hm_acknowledge_detached(&c, &next_w, &c.ticket, &ev, &r) == 0);
    pev = (HMPublishEvidence){1u, 0u};
    assert(hm_publish_generation(&c, &old_full, &next_w, &pev, &r) == HM_PUBLISH_REFUSED &&
           r == HM_REASON_UNRETIRED_RIDER);
    {
        HMWorld still_riding = world_riding_only(next_w, P1);
        HMWorld half = world_lag(next_w, P1);
        HMWorld trans = next_w;
        trans.p1_self_controlled = 0u;
        pev = (HMPublishEvidence){1u, 1u};
        assert(hm_publish_generation(&c, &old_full, &still_riding, &pev, &r) == HM_PUBLISH_REFUSED &&
               r == HM_REASON_UNRETIRED_RIDER);
        assert(hm_publish_generation(&c, &old_full, &half, &pev, &r) == HM_PUBLISH_REFUSED &&
               r == HM_REASON_UNRETIRED_RIDER);
        assert(hm_publish_generation(&c, &old_full, &trans, &pev, &r) == HM_PUBLISH_REFUSED &&
               r == HM_REASON_UNRETIRED_RIDER);
    }
    pev = (HMPublishEvidence){1u, 1u};
    assert(hm_publish_generation(&c, &old_full, &next_w, &pev, &r) == HM_PUBLISH_CLEARED);
    assert(!c.has_ticket && c.registry.pending_owner == 0u && c.registry.committed == 0u);
    assert(do_mount(&c, &next_w, p2_new).actor.object == p2_new.object);

    /* 7. Refused publishes leave HMCoordinator byte-for-byte unchanged. */
    init_armed(&c, &w);
    (void)do_mount(&c, &w, P1);
    old_full = world_full(w, P1);
    snap = c;
    pev = (HMPublishEvidence){1u, 0u};

    {
        HMWorld bad_cases[6];
        unsigned i;
        bad_cases[0] = make_next_gen(&w, p2_new);
        bad_cases[1] = world_full(make_next_gen(&w, p2_new), P1);
        bad_cases[1].id.horse.allocation = 77u;
        bad_cases[2] = world_full(make_next_gen(&w, p2_new), P1);
        bad_cases[2].id.canonical_generation = 2u;
        bad_cases[3] = world_full(make_next_gen(&w, p2_new), P1);
        bad_cases[3].id.p1.allocation = 42u;
        bad_cases[4] = world_full(make_next_gen(&w, p2_new), P1);
        bad_cases[4].withdrawn = 1u;
        bad_cases[5] = world_full(w, P1);
        bad_cases[5].id.generation = 4u;
        bad_cases[5].id.context_generation = 4u;
        bad_cases[5].id.current_generation = 4u;

        for (i = 0u; i < 6u; ++i) {
            assert(hm_publish_generation(&c, &old_full, &bad_cases[i], &pev, &r) ==
                   HM_PUBLISH_REFUSED);
            assert(memcmp(&c, &snap, sizeof(c)) == 0);
        }
    }
    {
        HMWorld wrong_old = make_next_gen(&w, p2_new);
        wrong_old.id.generation = 7u;
        wrong_old.id.context_generation = 7u;
        wrong_old.id.current_generation = 7u;
        assert(hm_publish_generation(&c, &wrong_old, &next_full, &pev, &r) ==
               HM_PUBLISH_REFUSED && r == HM_REASON_UNPUBLISHED_LIFECYCLE);
        assert(memcmp(&c, &snap, sizeof(c)) == 0);
    }

    /* 8. Stale PREPARED ticket dropped at publish once drained + idle;
     *    same identity, canonical idle change, unknown controller during MUTATING. */
    init_armed(&c, &w);
    a = make_attempt(P1, HORSE.object);
    assert(hm_prepare_attempt(&c, &w, &a, &old_t, &r) == HM_DECISION_RESERVED);
    next_w = make_next_gen(&w, p2_new);
    pev = (HMPublishEvidence){0u, 1u};
    assert(hm_publish_generation(&c, &w, &next_w, &pev, &r) == HM_PUBLISH_REFUSED &&
           r == HM_REASON_NOT_DRAINED);
    pev.old_lifecycle_drained = 1u;
    next_full = world_full(next_w, P1);
    assert(hm_publish_generation(&c, &w, &next_full, &pev, &r) == HM_PUBLISH_REFUSED &&
           r == HM_REASON_PREPARED_WITH_RIDER);
    assert(hm_publish_generation(&c, &w, &next_w, &pev, &r) == HM_PUBLISH_CLEARED);
    assert(!c.has_ticket && c.registry.pending_owner == 0u && c.registry.committed == 0u);

    init_armed(&c, &w);
    assert(hm_publish_generation(&c, &w, &w, &pev, &r) == HM_PUBLISH_REFUSED &&
           r == HM_REASON_SAME_IDENTITY);
    (void)do_mount(&c, &w, P1);
    assert(hm_observe(&c, &w, &ev) == HM_SEEN_DETACHED);
    next_w = make_next_gen(&w, p2_new);
    next_w.id.canonical_generation = 2u;
    assert(hm_publish_generation(&c, &w, &next_w, &pev, &r) == HM_PUBLISH_CLEARED);

    init_armed(&c, &w);
    a = make_attempt(P1, HORSE.object);
    assert(hm_prepare_attempt(&c, &w, &a, &old_t, &r) == HM_DECISION_RESERVED);
    assert(hm_authorize(&c, &w, &old_t, HORSE, &r) == 1);
    assert(hm_begin_apply(&c, &old_t, &r) == 1);
    assert(hm_end_apply(&c, &old_t, &r) == 1);
    next_w = make_next_gen(&w, p2_new);
    next_w.horse_controlled_actor = 0x5000u;
    assert(hm_publish_generation(&c, &w, &next_w, &pev, &r) == HM_PUBLISH_REFUSED &&
           r == HM_REASON_UNTICKETED_MOUNT);
}

static void test_direct_api_guards(void) {
    HMCoordinator c;
    HMWorld w, bad;
    HMAttempt a;
    HMTicket t;
    HMIdentity wrong_id;
    HMPublishEvidence pev = {1u, 1u};
    HMReason r = HM_REASON_OK;

    init_armed(&c, &w);
    a = make_attempt(P1, HORSE.object);
    assert(hm_classify_attempt(&c, &w, &a, &r) == HM_CLASS_MOUNT_CANDIDATE && r == HM_REASON_OK);
    assert(!c.has_ticket && c.registry.pending_owner == 0u);

    assert(hm_reserve(&c, &w, P1, (NLObject){HORSE.object, 77u}, &t, &r) == 0 &&
           r == HM_REASON_FOREIGN_HORSE_TARGET);
    bad = w; bad.p1_self_controlled = 0u;
    assert(hm_reserve(&c, &bad, P1, HORSE, &t, &r) == 0 && r == HM_REASON_ACTOR_NOT_READY);

    assert(hm_reserve(&c, &w, P1, HORSE, &t, &r) == 1);
    assert(hm_authorize(&c, &w, &t, (NLObject){HORSE.object, 77u}, &r) == 0 &&
           r == HM_REASON_FOREIGN_HORSE_TARGET);
    assert(hm_authorize(&c, &bad, &t, HORSE, &r) == 0 && r == HM_REASON_ACTOR_NOT_READY);
    bad = world_lag(w, P2);
    assert(hm_authorize(&c, &bad, &t, HORSE, &r) == 0 && r == HM_REASON_HORSE_NOT_IDLE);

    assert(hm_cancel(&c, &w, &t, &r) == 1);
    assert(hm_set_reservation_fence(&c, 1u, 0u) == 1);
    assert(hm_reserve(&c, &w, P1, HORSE, &t, &r) == 0 && r == HM_REASON_RESERVATION_BLOCKED);
    assert(hm_reserve(&c, &w, P2, HORSE, &t, &r) == 1);
    assert(hm_set_reservation_fence(&c, 0u, 0u) == 1);

    wrong_id = t.identity; wrong_id.generation = 99u;
    assert(hm_acknowledge_retired(&c, &t, &wrong_id, 1u, &r) == 0 && r == HM_REASON_STALE_TICKET);
    {
        HMTicket bad_t = t;
        bad_t.serial += 1u;
        assert(hm_acknowledge_retired(&c, &bad_t, &t.identity, 1u, &r) == 0 &&
               r == HM_REASON_STALE_TICKET);
    }

    bad = w; bad.withdrawn = 1u; bad.id.p2.object = 0u;
    assert(hm_world_solo_valid(&bad) == 0);
    c.registry.committed = 1u;
    bad = make_next_gen(&w, (NLObject){0x2400u, 11u});
    assert(hm_publish_generation(&c, &w, &bad, &pev, &r) == HM_PUBLISH_REFUSED &&
           r == HM_REASON_REGISTRY_MISMATCH);
}

static void test_serial_exhaustion_and_malformed_registry(void) {
    HMCoordinator c, snap;
    HMWorld w, old_full, next_full;
    HMTicket t;
    HMPublishEvidence pev = {1u, 0u};
    HMReason r = HM_REASON_OK;

    init_armed(&c, &w);
    c.serial = UINT32_MAX;
    assert(hm_reserve(&c, &w, P1, HORSE, &t, &r) == 0 && r == HM_REASON_SERIAL_EXHAUSTED);
    assert(!c.has_ticket && c.serial == UINT32_MAX);

    init_armed(&c, &w);
    (void)do_mount(&c, &w, P1);
    c.serial = UINT32_MAX;
    old_full = world_full(w, P1);
    next_full = world_full(make_next_gen(&w, (NLObject){0x2400u, 11u}), P1);
    snap = c;
    assert(hm_publish_generation(&c, &old_full, &next_full, &pev, &r) == HM_PUBLISH_REFUSED &&
           r == HM_REASON_SERIAL_EXHAUSTED);
    assert(memcmp(&c, &snap, sizeof(c)) == 0);

    init_armed(&c, &w);
    c.registry.committed = 1u;
    assert(hm_is_reserved(&c) == 1);
    assert(hm_reserve(&c, &w, P1, HORSE, &t, &r) == 0 && r == HM_REASON_REGISTRY_MISMATCH);

    c.registry.pending_owner = 0x7777u; c.registry.committed = 1u;
    assert(hm_reserve(&c, &w, P1, HORSE, &t, &r) == 0 && r == HM_REASON_REGISTRY_MISMATCH);

    c.registry.pending_owner = P1.object; c.registry.committed = 0u;
    assert(hm_reserve(&c, &w, P2, HORSE, &t, &r) == 0 && r == HM_REASON_REGISTRY_MISMATCH);

    c.registry.pending_owner = P2.object; c.registry.committed = 1u;
    {
        HMWorld p2_busy = w;
        p2_busy.p2_self_controlled = 0u;
        assert(hm_reserve(&c, &p2_busy, P1, HORSE, &t, &r) == 0 &&
               r == HM_REASON_REGISTRY_MISMATCH);
    }
    assert(hm_reserve(&c, &w, P1, HORSE, &t, &r) == 1 &&
           c.registry.pending_owner == P1.object && c.registry.committed == 0u);
}

int main(void) {
    test_init_arm_and_reinit_refused();
    test_both_players_commit_and_delayed_rider();
    test_single_use_apply_permission_and_rebind();
    test_unstarted_authorization_never_validates_commits_or_rebinds();
    test_unified_riding_flags_block_competing_admission();
    test_non_mount_unknown_riders_and_forced_precedence();
    test_targeted_transition_schedules();
    test_reentry_profile_cancel_and_torn_snapshot();
    test_getoff_ack_external_owner_and_no_timeout_release();
    test_invariant_checks_lifetime_epoch_phase_and_registry();
    test_unticketed_and_foreign_riders_fail_closed();
    test_p1_solo_hidden_freed_and_dead_p2_owner();
    test_lifecycle_publish_rebind_dismount_and_recycled_addresses();
    test_direct_api_guards();
    test_serial_exhaustion_and_malformed_registry();
    puts("horse_mount_ownership: ok");
    return 0;
}
