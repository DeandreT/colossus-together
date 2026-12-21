#include "controller.h"

static int equal(NLObject a, NLObject b) {
    return (a.object & 0x1fffffffu) == (b.object & 0x1fffffffu) &&
           a.allocation == b.allocation;
}
/* Deliberately do NOT call lifetime(): even its LIVE path reads object memory.
 * Native final-free events, not an absent address or speculative read, decide. */
static NLLifetime observed(const NLController *d, NLObject o) {
    uint32_t i;
    if (!o.object || !o.allocation || d->bridge->count > NL_BRIDGE_CAPACITY)
        return NL_MISMATCH;
    for (i = 0; i < d->bridge->count; ++i) {
        const NLBridgeAllocation *r = &d->bridge->allocations[i];
        NLObject p = {r->object, r->id};
        if (equal(o, p)) return r->state;
    }
    return NL_MISMATCH;
}
static NLResult fault(NLController *d, NLResult r) {
    if (!d->fault) d->fault = r;
    return r;
}
static int empty(const NLContext *c) {
    uint32_t i;
    if (c->actor.object || c->actor.allocation || c->child_count ||
        c->pending_creations || c->held || c->parent_requested) return 0;
    for (i = 0; i < NL_VISUALS; ++i)
        if (c->visuals[i].owned.object || c->visuals[i].owned.allocation) return 0;
    return 1;
}
static int merge_visuals(NLContext *c) {
    uint32_t i, j;
    if (c->child_count > NL_MAX_CHILDREN) return 0;
    for (i = 0; i < NL_VISUALS; ++i) {
        NLObject o = c->visuals[i].owned;
        if (!o.object && !o.allocation) continue;
        for (j = 0; j < c->child_count; ++j)
            if (equal(o, c->children[j])) break;
        if (j == c->child_count) {
            if (j == NL_MAX_CHILDREN) return 0;
            c->children[c->child_count++] = o;
        }
    }
    return 1;
}
/* Returns -1 on unknown, 0 if any live, 1 only on positive final-free evidence. */
static int children_final(NLController *d) {
    uint32_t i;
    int all = 1;
    if (d->ctx->child_count > NL_MAX_CHILDREN) return -1;
    for (i = 0; i < d->ctx->child_count; ++i) {
        NLLifetime s = observed(d, d->ctx->children[i]);
        if (s == NL_MISMATCH) return -1;
        if (s != NL_FREED) all = 0;
    }
    return all;
}
static int owns(NLContext *c, NLBridgeAllocation *r) {
    uint32_t i;
    NLObject o = {r->object, r->id};
    if (equal(c->actor, o)) return 1;
    for (i = 0; i < c->child_count; ++i)
        if (equal(c->children[i], o)) return 1;
    return 0;
}
static NLResult acknowledge(NLController *d) {
    NLContext *c = d->ctx;
    uint32_t i, kept = 0;
    if (c->pending_creations || children_final(d) != 1 ||
        ((c->actor.object || c->actor.allocation) && observed(d, c->actor) != NL_FREED))
        return fault(d, NL_STALE);
    if (!d->fn.on_retired(d->fn.user, c)) return NL_OK;
    /* No generation-wide eviction: unrelated P1/other-owner tombstones stay. */
    for (i = 0; i < d->bridge->count; ++i) {
        NLBridgeAllocation r = d->bridge->allocations[i];
        if (r.state == NL_FREED && owns(c, &r)) continue;
        d->bridge->allocations[kept++] = r;
    }
    d->bridge->count = kept;
    d->retirement_ack = 1;
    d->retiring = 0;
    return NL_OK;
}
static NLResult withdraw(NLController *d) {
    if (d->withdrawal_attempted) return fault(d, NL_CALLBACK_FAILED);
    d->withdrawal_attempted = 1;
    if (!d->fn.withdraw_view(d->fn.user, d->ctx)) return fault(d, NL_CALLBACK_FAILED);
    d->withdrawn = d->ctx->withdrawn = 1;
    d->withdrawn_render = d->input.completed_render;
    return NL_OK;
}
enum { TRAVEL_NONE, TRAVEL_READINESS, TRAVEL_ARMED, TRAVEL_SAVED, TRAVEL_PUBLISHED, TRAVEL_BLOCKED };

static void clear_travel(NLTravelState *t, uint32_t state) {
    t->state = state;
    t->canonical_id = t->actor_id = t->generation = t->vitals.hp_bits = t->vitals.grip_bits = 0;
}

static void invalidate_travel(NLTravelState *t) {
    if (t && t->state != TRAVEL_NONE)
        clear_travel(t, t->state == TRAVEL_READINESS ? TRAVEL_NONE : TRAVEL_BLOCKED);
}

static int travel_p1_live(const NLController *d) {
    NLObject p1 = {d->bridge->canonical_object, d->bridge->canonical_id};
    return equal(d->input.canonical_p1, p1) && equal(d->ctx->canonical_p1, p1) &&
        observed(d, p1) == NL_LIVE;
}

static NLResult cleanup(NLController *d, NLTravelState *travel) {
    NLResult r, discovery_error = NL_OK;
    int discovered;
    if (d->cleanup_discovered == 2 || d->ctx->cleanup_error) return NL_LATCHED;
    if (!d->withdrawn) {
        r = withdraw(d);
        if (r) return r;
    }
    if (d->view_exposed && d->input.completed_render <= d->withdrawn_render) return NL_OK;
    /* A child can finish creating between pumps. Only discovery at this
     * post-withdrawal boundary can authorize deletion; never reuse a snapshot. */
    d->cleanup_discovered = 0;
    if (observed(d, d->ctx->actor) == NL_LIVE) {
        discovered = d->fn.validate_intrinsics(d->fn.user, d->ctx);
        if (!discovered) return NL_OK;
        if (discovered != 1 && discovered != -1) {
            d->cleanup_discovered = 2;
            if (!d->ctx->error) d->ctx->error = NL_CALLBACK_FAILED;
            return fault(d, NL_CALLBACK_FAILED);
        }
        d->cleanup_discovered = !d->ctx->pending_creations;
        if (discovered == -1) {
            if (!d->ctx->error) {
                d->ctx->error = NL_CALLBACK_FAILED;
                discovery_error = NL_CALLBACK_FAILED;
            }
            fault(d, NL_CALLBACK_FAILED);
        }
    }
    if (d->ctx->pending_creations) return discovery_error;
    if (!merge_visuals(d->ctx) || children_final(d) < 0) {
        d->cleanup_discovered = 2;
        if (!d->ctx->error) d->ctx->error = NL_STALE;
        return fault(d, NL_STALE);
    }
    if (travel && travel->state == TRAVEL_PUBLISHED) {
        /* A cancelled, protected spawn consumed its old pair. Read only this
         * generation's new pair, after withdrawal and all ownership checks. */
        if (!d->view_exposed && d->cleanup_discovered == 1 && !d->fault &&
            travel_p1_live(d) && nl_bridge_capture_travel_vitals(d->bridge, d->ctx, &travel->vitals))
            travel->state = TRAVEL_SAVED;
        else clear_travel(travel, TRAVEL_BLOCKED);
    }
    r = d->ctx->error ? retire_failed_build(d->ctx) : cancel_build(d->ctx);
    if (r) return fault(d, r);
    return discovery_error;
}
static NLResult build_failure(NLController *d, NLResult r) {
    fault(d, r);
    if (!d->ctx->error) d->ctx->error = r;
    d->ctx->teardown_needed = 1;
    d->retiring = 1;
    /* A failed atomic constructor batch never returns without attempting safe
     * cleanup. An uncertain/unknown ownership failure remains quarantined. */
    return cleanup(d, 0) == NL_OK ? r : d->fault;
}
int nl_controller_init(NLController *d, NLContext *c, NLBridge *b,
                       const NLControllerFunctions *f) {
    uint32_t i;
    volatile unsigned char *bytes;
    if (!d || d->initialized || !c || !b || !b->initialized || !f ||
        c->phase != NL_QUIESCENT || !empty(c) || !f->prepare_spawn ||
        !f->withdraw_view || !f->validate_intrinsics || !f->on_retired ||
        !f->request_team_restart) return 0;
    /* Volatile byte stores keep EE GCC from introducing a libc memset call. */
    bytes = (volatile unsigned char *)d;
    for (i = 0; i < sizeof(*d); ++i) bytes[i] = 0;
    d->ctx = c; d->bridge = b; d->fn = *f;
    d->initialized = d->retirement_ack = 1;
    d->last_generation = c->generation;
    return 1;
}
static int adopt_live(const NLBridge *b, NLObject o, uint32_t generation) {
    uint32_t i;
    if (!nl_address_valid(o.object, 4) || !o.allocation) return 0;
    for (i = 0; i < b->count; ++i) {
        const NLBridgeAllocation *r = &b->allocations[i];
        NLObject p = {r->object, r->id};
        if (equal(o, p))
            return r->state == NL_LIVE && r->generation == generation;
    }
    return 0;
}
int nl_controller_adopt_active(NLController *d, NLContext *c, NLBridge *b,
                              const NLControllerFunctions *f,
                              NLAddress published_actor) {
    uint32_t i, j;
    volatile unsigned char *bytes;
    if (!d || d->initialized || !c || !b || !f || !b->initialized || b->fault ||
        b->count > NL_BRIDGE_CAPACITY || c->phase != NL_ACTIVE ||
        !c->generation || c->generation != c->current_generation ||
        c->generation != b->generation || c->user != b ||
        c->error || c->cleanup_error || c->busy || c->held || c->parent_requested ||
        c->pending_creations || c->withdrawn || c->teardown_needed ||
        c->failed_build_retirement || c->readiness != 1 || c->resource_barrier ||
        c->intrinsics_validated != 1 || c->canonical_p1_verified != 1 ||
        c->child_count > NL_MAX_CHILDREN || published_actor != c->actor.object ||
        (c->actor.object & 0x1fffffffu) == (c->canonical_p1.object & 0x1fffffffu) ||
        c->canonical_p1.allocation != b->canonical_id ||
        (c->canonical_p1.object & 0x1fffffffu) != (b->canonical_object & 0x1fffffffu) ||
        !f->prepare_spawn || !f->withdraw_view || !f->validate_intrinsics ||
        !f->on_retired || !f->request_team_restart ||
        !c->fn.delete_lock || !c->fn.delete_unlock || !c->fn.request_delete ||
        !c->fn.create_character || !c->fn.create_alias || !c->fn.lifetime ||
        !c->fn.new_allocation || !c->fn.publish_actor || !c->fn.unpublish_actor ||
        !c->fn.publish_view ||
        !adopt_live(b, c->actor, c->generation) ||
        !adopt_live(b, c->canonical_p1, b->canonical_generation)) return 0;
#ifdef NL_HOST_TEST
    if (!c->fn.read32 || !c->fn.write32) return 0;
#endif
    for (i = 0; i < c->child_count; ++i) {
        NLObject o = c->children[i];
        if (!adopt_live(b, o, c->generation) ||
            (o.object & 0x1fffffffu) == (c->actor.object & 0x1fffffffu) ||
            (o.object & 0x1fffffffu) == (c->canonical_p1.object & 0x1fffffffu)) return 0;
        for (j = 0; j < i; ++j)
            if ((o.object & 0x1fffffffu) == (c->children[j].object & 0x1fffffffu)) return 0;
    }
    for (i = 0; i < NL_VISUALS; ++i) {
        NLObject o = c->visuals[i].owned;
        if (c->visuals[i].attempted != 1 || !adopt_live(b, o, c->generation)) return 0;
        for (j = 0; j < c->child_count; ++j)
            if (equal(o, c->children[j])) break;
        if (j == c->child_count) return 0;
        for (j = 0; j < i; ++j)
            if (equal(o, c->visuals[j].owned)) return 0;
    }
    /* Commit output only after every validation; no calls or context writes. */
    bytes = (volatile unsigned char *)d;
    for (i = 0; i < sizeof(*d); ++i) bytes[i] = 0;
    d->ctx = c; d->bridge = b; d->fn = *f;
    d->initialized = d->view_exposed = 1;
    d->last_generation = c->current_generation;
    return 1;
}
int nl_controller_resource_permit(const NLController *d) {
    return d && d->initialized && !d->busy && d->retirement_ack &&
           d->ctx->phase == NL_QUIESCENT && !d->ctx->pending_creations &&
           !d->ctx->held && !d->ctx->cleanup_error;
}
int nl_controller_reprepare(NLController *d) {
    if (!d || d->busy || !nl_controller_resource_permit(d)) return 0;
    d->fault = NL_OK;
    return 1;
}
static int travel_active_live(const NLController *d) {
    const NLContext *c = d->ctx;
    return c->phase == NL_ACTIVE && c->canonical_p1_verified &&
        c->generation && c->generation == c->current_generation &&
        c->generation == d->bridge->generation && !c->held && !c->parent_requested &&
        !equal(c->actor, c->canonical_p1) && observed(d, c->actor) == NL_LIVE &&
        travel_p1_live(d) && !c->error && !c->cleanup_error && !d->fault && !d->bridge->fault;
}

static void track_travel_actor(const NLController *d, NLTravelState *t, uint32_t state) {
    t->state = state;
    t->generation = d->ctx->generation;
    t->canonical_id = d->bridge->canonical_id;
    t->actor_id = d->ctx->actor.allocation;
}

static void update_travel(NLController *d, NLTravelState *t, uint32_t episode) {
    NLContext *c = d->ctx;
    const NLControllerInput *s = &d->input;
    int fresh = episode > t->episode;
    int before_withdrawal = c->phase == NL_ACTIVE && !d->retiring && !d->withdrawn && !c->withdrawn;
    if (s->team_death || s->p1_transition || d->pending_death) {
        if (fresh) t->episode = episode;
        clear_travel(t, TRAVEL_NONE);
        return;
    }
    if (t->state == TRAVEL_READINESS) {
        /* A readiness-only stop is not a trip. Only the first positively
         * authorized barrier can promote this still-live withdrawal. */
        if (d->retiring && d->withdrawn && c->withdrawn && travel_active_live(d) &&
            t->generation == c->generation && t->canonical_id == d->bridge->canonical_id &&
            t->actor_id == c->actor.allocation) {
            if (s->resource_barrier && fresh) {
                t->episode = episode;
                t->state = TRAVEL_ARMED;
                return;
            }
            if (!s->resource_barrier && !episode && s->desired_active) return;
        }
        clear_travel(t, TRAVEL_NONE);
    }
    if (t->state != TRAVEL_NONE) {
        if (t->state != TRAVEL_BLOCKED &&
            (episode != t->episode || t->generation != c->generation ||
             t->generation != d->bridge->generation || t->canonical_id != d->bridge->canonical_id ||
             (!s->desired_active && !s->resource_barrier) || c->error || c->cleanup_error ||
             !travel_p1_live(d) || d->fault || d->bridge->fault ||
             (t->state == TRAVEL_ARMED &&
              (t->actor_id != c->actor.allocation || !travel_active_live(d)))))
            clear_travel(t, TRAVEL_BLOCKED);
        if (fresh) t->episode = episode;
        return;
    }
    if (!episode) {
        if (before_withdrawal && s->desired_active && !s->gameplay_ready &&
            !s->resource_barrier && travel_active_live(d))
            track_travel_actor(d, t, TRAVEL_READINESS);
        return;
    }
    /* A consumed episode can linger on the same ACTIVE player, but cannot
     * authorize another retirement or a spawn reached without a capture. */
    if (!fresh && c->phase == NL_ACTIVE && !d->retiring && !s->resource_barrier) return;
    if (fresh) t->episode = episode;
    if (!fresh || !before_withdrawal || !s->resource_barrier || !travel_active_live(d)) {
        clear_travel(t, TRAVEL_BLOCKED);
        return;
    }
    track_travel_actor(d, t, TRAVEL_ARMED);
}

static int publish_travel(void *user, NLContext *c) {
    return nl_bridge_publish_travel_actor(c->user, c, user);
}

static NLResult pump(NLController *d, NLTravelState *travel, uint32_t episode) {
    NLContext *c = d->ctx;
    const NLControllerInput *s = &d->input;
    NLResult r;
    uint32_t i;
    int stop, valid, restoring;
    int travel_exit = travel && s->p1_transition;
    if (s->team_death) {
        if (!s->death_epoch || s->death_epoch < d->handled_death ||
            (d->pending_death && s->death_epoch != d->pending_death))
            return fault(d, NL_STALE);
        if (s->death_epoch > d->handled_death) d->pending_death = s->death_epoch;
    }
    if (travel) update_travel(d, travel, episode);
    stop = !s->desired_active || !s->gameplay_ready || s->resource_barrier ||
           s->team_death || d->pending_death || d->bridge->fault ||
           !equal(s->canonical_p1, c->canonical_p1) ||
           s->canonical_p1.allocation != d->bridge->canonical_id ||
           (s->canonical_p1.object & 0x1fffffffu) !=
               (d->bridge->canonical_object & 0x1fffffffu);
    /* Do not replace ctx canonical/epoch/readiness while the old P2 drains. */
    if (c->phase == NL_ACTIVE) {
        if (!stop && !travel_exit && !d->fault && !d->retiring) return NL_OK;
        d->retiring = 1;
        if (!d->withdrawn) return withdraw(d);
        if (s->completed_render <= d->withdrawn_render) return NL_OK;
        /* Withdrawal is one-shot; complete ownership discovery is not. Do not
         * hold/delete an ACTIVE parent until post-render inventory is complete.
         * A failed inventory is quarantined, not retried or treated as empty. */
        if (d->fault) return NL_LATCHED;
        valid = d->fn.validate_intrinsics(d->fn.user, c);
        if (!valid) return NL_OK;
        if (valid != 1) return fault(d, NL_CALLBACK_FAILED);
        if (c->pending_creations) return NL_OK;
        if (!merge_visuals(c)) return fault(d, NL_STALE);
        if (children_final(d) < 0 || observed(d, c->actor) != NL_LIVE)
            return fault(d, NL_STALE);
        if (travel && travel->state == TRAVEL_ARMED) {
            if (c->fn.publish_actor == nl_bridge_publish_actor &&
                travel->actor_id == c->actor.allocation && travel_p1_live(d) &&
                nl_bridge_capture_travel_vitals(d->bridge, c, &travel->vitals)) {
                travel->state = TRAVEL_SAVED;
                travel->actor_id = 0;
            } else clear_travel(travel, TRAVEL_BLOCKED);
        }
        if (travel && travel->state == TRAVEL_READINESS) clear_travel(travel, TRAVEL_NONE);
        r = begin_retire(c);
        return r ? fault(d, r) : NL_OK;
    }
    if (c->phase == NL_DRAINING) {
        valid = children_final(d);
        if (valid < 0 || observed(d, c->actor) != NL_LIVE) return fault(d, NL_STALE);
        if (!valid || c->pending_creations) return NL_OK;
        c->allchild_final = 1;
        r = release_parent(c);
        return r ? fault(d, r) : NL_OK;
    }
    if (c->phase == NL_WAIT_PARENT_FREE) {
        NLLifetime life = observed(d, c->actor);
        if (life == NL_MISMATCH) return fault(d, NL_STALE);
        if (life != NL_FREED || c->pending_creations) return NL_OK;
        if (children_final(d) != 1) return fault(d, NL_STALE);
        c->phase = NL_QUIESCENT;
        return acknowledge(d);
    }
    if (c->phase == NL_BUILDING) {
        if (c->error) {
            fault(d, c->error);
            return cleanup(d, 0);
        }
        if (d->fault || d->bridge->fault)
            return build_failure(d, d->fault ? d->fault : d->bridge->fault);
        if (stop || d->retiring || travel_exit || (travel && travel->state == TRAVEL_BLOCKED)) {
            d->retiring = c->teardown_needed = 1;
            return cleanup(d, travel);
        }
        valid = d->fn.validate_intrinsics(d->fn.user, c);
        if (valid < -1 || valid > 1) d->cleanup_discovered = 2;
        if (!merge_visuals(c)) return build_failure(d, NL_STALE);
        if (valid < 0) return build_failure(d, NL_CALLBACK_FAILED);
        if (!valid || c->pending_creations) return NL_OK;
        if (valid != 1 || children_final(d) < 0) return build_failure(d, NL_STALE);
        c->intrinsics_validated = 1;
        d->cleanup_discovered = 1;
        if (!nl_bridge_refresh_actor_work(d->bridge, c))
            return build_failure(d, NL_CALLBACK_FAILED);
        d->view_exposed = 1; /* even a failed publication can be partial */
        r = commit_active(c);
        if (!r && travel && travel->state == TRAVEL_PUBLISHED) clear_travel(travel, TRAVEL_NONE);
        return r ? build_failure(d, r) : NL_OK;
    }
    if (c->phase != NL_QUIESCENT) return fault(d, NL_REJECTED);
    if (!d->retirement_ack) return acknowledge(d);
    if (d->pending_death) {
        uint32_t epoch = d->pending_death;
        d->pending_death = 0;
        d->handled_death = epoch; /* latch BEFORE uncertain external call */
        if (!s->p1_transition && !d->fn.request_team_restart(d->fn.user, epoch))
            return fault(d, NL_CALLBACK_FAILED);
        return NL_OK;
    }
    if (d->fault) return NL_LATCHED;
    if (!s->desired_active || !s->gameplay_ready || s->resource_barrier || s->team_death || travel_exit ||
        d->bridge->fault || observed(d, s->canonical_p1) != NL_LIVE ||
        s->canonical_p1.allocation != d->bridge->canonical_id ||
        (s->canonical_p1.object & 0x1fffffffu) !=
            (d->bridge->canonical_object & 0x1fffffffu)) return NL_OK;
    if (travel && travel->state != TRAVEL_NONE && travel->state != TRAVEL_SAVED) return NL_OK;
    if (!d->fn.prepare_spawn(d->fn.user, d, c)) {
        if (empty(c)) c->phase = NL_QUIESCENT;
        return fault(d, NL_CALLBACK_FAILED);
    }
    if (c->phase != NL_READY || !empty(c) || c->error || c->cleanup_error ||
        !c->generation || c->generation <= d->last_generation ||
        c->generation != c->current_generation || c->generation != d->bridge->generation ||
        !equal(c->canonical_p1, s->canonical_p1) || !c->canonical_p1_verified ||
        !c->readiness || c->resource_barrier || c->user != d->bridge ||
        (travel && travel->state == TRAVEL_SAVED &&
         (c->fn.publish_actor != nl_bridge_publish_actor || !travel_p1_live(d)))) {
        if (empty(c)) c->phase = NL_QUIESCENT;
        return fault(d, NL_REJECTED);
    }
    d->last_generation = c->generation;
    d->retirement_ack = d->retiring = d->withdrawal_attempted = d->withdrawn = 0;
    d->view_exposed = d->cleanup_discovered = 0;
    restoring = travel && travel->state == TRAVEL_SAVED;
    if (restoring) {
        NLTravelVitals vitals = travel->vitals;
        /* Consume before the constructor or any potentially partial publication. */
        travel->state = TRAVEL_BLOCKED;
        travel->generation = c->generation;
        travel->vitals.hp_bits = travel->vitals.grip_bits = 0;
        r = nl_spawn_actor_with_publisher(c, publish_travel, &vitals);
    } else r = spawn_actor(c);
    if (r) {
        if (c->phase == NL_BUILDING) return build_failure(d, r);
        return fault(d, r);
    }
    for (i = 0; i < NL_VISUALS; ++i) {
        r = spawn_visual(c, i);
        if (r) return build_failure(d, r);
    }
    if (restoring) travel->state = TRAVEL_PUBLISHED;
    return NL_OK; /* intrinsics MUST wait for a later pump */
}
static NLResult pump_input(NLController *d, const NLControllerInput *s,
                           NLTravelState *travel, uint32_t episode) {
    NLResult r;
    if (!d || !d->initialized || !s || d->busy || d->ctx->busy) return NL_REJECTED;
    if (s->completed_render < d->input.completed_render) {
        invalidate_travel(travel);
        return fault(d, NL_STALE);
    }
    d->busy = 1;
    d->input = *s;
    r = pump(d, travel, episode);
    if (r) invalidate_travel(travel);
    d->busy = 0;
    return r;
}

NLResult nl_controller_pump(NLController *d, const NLControllerInput *s) {
    return pump_input(d, s, 0, 0);
}

NLResult nl_controller_pump_travel(NLController *d, const NLControllerInput *s,
                                   NLTravelState *travel, uint32_t episode) {
    return travel ? pump_input(d, s, travel, episode) : NL_REJECTED;
}
