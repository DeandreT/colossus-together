#include "ownership.h"

static void set_reason(HMReason *out, HMReason reason) {
    if (out) *out = reason;
}

static int object_valid(NLObject o) {
    return o.object != 0u && o.allocation != 0u;
}

static int object_equal(NLObject a, NLObject b) {
    return a.object == b.object && a.allocation == b.allocation;
}

static int identity_equal(const HMIdentity *a, const HMIdentity *b) {
    return a->generation == b->generation &&
           a->context_generation == b->context_generation &&
           a->current_generation == b->current_generation &&
           a->canonical_generation == b->canonical_generation &&
           object_equal(a->p1, b->p1) &&
           object_equal(a->p2, b->p2) &&
           object_equal(a->horse, b->horse);
}

static int ticket_equal(const HMTicket *a, const HMTicket *b) {
    return a->serial != 0u &&
           a->serial == b->serial &&
           identity_equal(&a->identity, &b->identity) &&
           object_equal(a->actor, b->actor) &&
           object_equal(a->horse, b->horse);
}

/* Field-wise copies avoid freestanding compiler memcpy/memset dependencies. */
static void copy_identity(HMIdentity *dst, const HMIdentity *src) {
    dst->generation = src->generation;
    dst->context_generation = src->context_generation;
    dst->current_generation = src->current_generation;
    dst->canonical_generation = src->canonical_generation;
    dst->p1.object = src->p1.object;
    dst->p1.allocation = src->p1.allocation;
    dst->p2.object = src->p2.object;
    dst->p2.allocation = src->p2.allocation;
    dst->horse.object = src->horse.object;
    dst->horse.allocation = src->horse.allocation;
}

static void copy_ticket(HMTicket *dst, const HMTicket *src) {
    copy_identity(&dst->identity, &src->identity);
    dst->actor.object = src->actor.object;
    dst->actor.allocation = src->actor.allocation;
    dst->horse.object = src->horse.object;
    dst->horse.allocation = src->horse.allocation;
    dst->serial = src->serial;
}

static void clear_ticket(HMTicket *t) {
    t->identity.generation = 0u;
    t->identity.context_generation = 0u;
    t->identity.current_generation = 0u;
    t->identity.canonical_generation = 0u;
    t->identity.p1.object = 0u;
    t->identity.p1.allocation = 0u;
    t->identity.p2.object = 0u;
    t->identity.p2.allocation = 0u;
    t->identity.horse.object = 0u;
    t->identity.horse.allocation = 0u;
    t->actor.object = 0u;
    t->actor.allocation = 0u;
    t->horse.object = 0u;
    t->horse.allocation = 0u;
    t->serial = 0u;
}

static int world_core_valid(const HMWorld *w) {
    return w && !w->fault && w->canonical_verified &&
           w->id.canonical_generation != 0u &&
           w->id.generation != 0u &&
           w->id.generation == w->id.context_generation &&
           w->id.generation == w->id.current_generation &&
           object_valid(w->id.p1) &&
           object_valid(w->id.p2) &&
           object_valid(w->id.horse) &&
           w->id.p1.object != w->id.p2.object &&
           w->id.p1.object != w->id.horse.object &&
           w->id.p2.object != w->id.horse.object &&
           w->p1_lifetime == NL_LIVE &&
           w->p2_lifetime == NL_LIVE &&
           w->horse_lifetime == NL_LIVE;
}

int hm_world_valid(const HMWorld *w) {
    return w && w->active && !w->withdrawn && world_core_valid(w);
}

int hm_world_spawn_valid(const HMWorld *w) {
    return w && !w->active && !w->withdrawn && world_core_valid(w);
}

int hm_world_solo_valid(const HMWorld *w) {
    if (!w || w->fault || !w->canonical_verified) return 0;
    if (!w->id.canonical_generation || !w->id.generation) return 0;
    if (w->id.generation != w->id.context_generation ||
        w->id.generation != w->id.current_generation) return 0;
    if (!w->withdrawn && w->active) return 0;
    if (!object_valid(w->id.p1) || !object_valid(w->id.horse)) return 0;
    if (w->id.p1.object == w->id.horse.object) return 0;
    if ((w->id.p2.object == 0u) != (w->id.p2.allocation == 0u)) return 0;
    if (w->id.p2.object &&
        (w->id.p2.object == w->id.p1.object || w->id.p2.object == w->id.horse.object))
        return 0;
    if (w->p1_lifetime != NL_LIVE || w->horse_lifetime != NL_LIVE) return 0;
    if (w->foreign_rider_observed || w->p2_mounted || w->p2_riding) return 0;
    if (w->id.p2.object && w->horse_controlled_actor == w->id.p2.object) return 0;
    return 1;
}

static int registry_matches_world(const HMRegistry *r, const HMWorld *w) {
    return r->p1 == w->id.p1.object &&
           r->p2 == w->id.p2.object &&
           r->horse == w->id.horse.object;
}

static int world_idle(const HMWorld *w) {
    return w && !w->foreign_rider_observed &&
           w->id.horse.object != 0u &&
           w->horse_controlled_actor == w->id.horse.object &&
           !w->p1_mounted && !w->p2_mounted &&
           !w->p1_riding && !w->p2_riding;
}

static int world_flags_consistent(const HMWorld *w) {
    return !(w->p1_mounted && w->p1_self_controlled) &&
           !(w->p2_mounted && w->p2_self_controlled);
}

static int is_current(const HMCoordinator *c, const HMWorld *w, const HMTicket *t) {
    if (!c || !c->initialized || !c->published || !w || !t || !c->has_ticket)
        return 0;
    if (!identity_equal(&w->id, &c->published_id))
        return 0;
    if (!ticket_equal(&c->ticket, t) || !identity_equal(&t->identity, &w->id))
        return 0;
    if (c->registry.pending_owner != t->actor.object)
        return 0;
    if (hm_world_valid(w))
        return registry_matches_world(&c->registry, w);
    if (object_equal(t->actor, w->id.p1) && hm_world_solo_valid(w))
        return c->registry.p1 == w->id.p1.object &&
               c->registry.horse == w->id.horse.object;
    return 0;
}

int hm_init(HMCoordinator *c) {
    uint32_t i;
    volatile unsigned char *bytes;
    if (!c || c->initialized) return 0;
    bytes = (volatile unsigned char *)c;
    for (i = 0u; i < (uint32_t)sizeof(*c); ++i) bytes[i] = 0u;
    c->initialized = 1u;
    return 1;
}

int hm_arm(HMCoordinator *c, const HMWorld *world, HMReason *reason) {
    if (!c || !world) {
        set_reason(reason, HM_REASON_INVALID_ARGUMENT);
        return 0;
    }
    if (!c->initialized) {
        set_reason(reason, HM_REASON_NOT_INITIALIZED);
        return 0;
    }
    if (c->in_apply) {
        set_reason(reason, HM_REASON_REENTRANT_APPLY);
        return 0;
    }
    if (c->published) {
        set_reason(reason, HM_REASON_ALREADY_ARMED);
        return 0;
    }
    if (c->has_ticket || c->phase != HM_PHASE_NONE ||
        c->registry.pending_owner != 0u || c->registry.committed != 0u) {
        set_reason(reason, HM_REASON_REGISTRY_MISMATCH);
        return 0;
    }
    if (!hm_world_valid(world) || !world_flags_consistent(world)) {
        set_reason(reason, HM_REASON_INVALID_WORLD);
        return 0;
    }
    if (!world_idle(world)) {
        set_reason(reason, HM_REASON_HORSE_NOT_IDLE);
        return 0;
    }
    c->registry.p1 = world->id.p1.object;
    c->registry.p2 = world->id.p2.object;
    c->registry.horse = world->id.horse.object;
    c->registry.pending_owner = 0u;
    c->registry.committed = 0u;
    copy_identity(&c->published_id, &world->id);
    c->published_horse = world->id.horse.object;
    c->published = 1u;
    set_reason(reason, HM_REASON_OK);
    return 1;
}

int hm_set_reservation_fence(HMCoordinator *c, uint8_t block_p1, uint8_t block_p2) {
    if (!c || !c->initialized || c->in_apply) return 0;
    c->block_p1_reserve = block_p1 ? 1u : 0u;
    c->block_p2_reserve = block_p2 ? 1u : 0u;
    return 1;
}

int hm_is_known_horse_address(const HMCoordinator *c, const HMWorld *world,
                              NLAddress address) {
    if (!address) return 0;
    if (world && world->id.horse.object == address) return 1;
    if (c && c->initialized) {
        if (c->registry.horse == address) return 1;
        if (c->published &&
            (c->published_horse == address || c->published_id.horse.object == address))
            return 1;
        if (c->has_ticket && c->ticket.horse.object == address) return 1;
    }
    return 0;
}

HMClassification hm_classify_attempt(const HMCoordinator *c,
                                     const HMWorld *world,
                                     const HMAttempt *attempt,
                                     HMReason *reason) {
    if (!c || !c->initialized || !world || !attempt) {
        set_reason(reason, HM_REASON_INVALID_ARGUMENT);
        return HM_CLASS_DENY;
    }
    /* Out-of-contract calls pass through before kind decoding: fields cannot be
     * relied upon outside the reviewed call-site contract. */
    if (!attempt->call_contract_ok) {
        set_reason(reason, HM_REASON_CONTRACT_MISMATCH);
        return HM_CLASS_PASS_THROUGH;
    }
    if (attempt->kind == HM_ATTEMPT_NON_MOUNT) {
        set_reason(reason, HM_REASON_NOT_MOUNT);
        return HM_CLASS_PASS_THROUGH;
    }
    if (attempt->kind == HM_ATTEMPT_FORCED_MOUNT) {
        /* In-contract forced rides are never ticketed by natural admission. */
        set_reason(reason, HM_REASON_FORCED_MOUNT);
        return HM_CLASS_DENY;
    }
    if (attempt->kind != HM_ATTEMPT_NATURAL_MOUNT) {
        set_reason(reason, HM_REASON_INVALID_ARGUMENT);
        return HM_CLASS_DENY;
    }
    if (!attempt->target_kind_is_mount) {
        set_reason(reason, HM_REASON_NOT_MOUNT);
        return HM_CLASS_PASS_THROUGH;
    }
    if (!hm_is_known_horse_address(c, world, attempt->target_horse)) {
        set_reason(reason, HM_REASON_OTHER_TARGET);
        return HM_CLASS_PASS_THROUGH;
    }
    if (attempt->target_horse != world->id.horse.object ||
        !object_valid(attempt->actor) ||
        (!object_equal(attempt->actor, world->id.p1) &&
         !object_equal(attempt->actor, world->id.p2))) {
        set_reason(reason, HM_REASON_FOREIGN_HORSE_TARGET);
        return HM_CLASS_DENY;
    }
    set_reason(reason, HM_REASON_OK);
    return HM_CLASS_MOUNT_CANDIDATE;
}

int hm_reserve(HMCoordinator *c, const HMWorld *world, NLObject actor,
               NLObject candidate_horse, HMTicket *out_ticket, HMReason *reason) {
    HMTicket next;
    int full_valid, solo_valid, is_p1, is_p2;
    NLAddress owner;
    uint32_t committed;

    if (!c || !world || !out_ticket) {
        set_reason(reason, HM_REASON_INVALID_ARGUMENT);
        return 0;
    }
    if (!c->initialized) {
        set_reason(reason, HM_REASON_NOT_INITIALIZED);
        return 0;
    }
    if (c->in_apply) {
        set_reason(reason, HM_REASON_REENTRANT_APPLY);
        return 0;
    }
    if (!c->published) {
        set_reason(reason, HM_REASON_NOT_ARMED);
        return 0;
    }
    if (!identity_equal(&world->id, &c->published_id)) {
        set_reason(reason, HM_REASON_UNPUBLISHED_LIFECYCLE);
        return 0;
    }
    full_valid = hm_world_valid(world);
    solo_valid = !full_valid && hm_world_solo_valid(world);
    if ((!full_valid && !solo_valid) || !world_flags_consistent(world)) {
        set_reason(reason, HM_REASON_INVALID_WORLD);
        return 0;
    }
    if (!object_equal(candidate_horse, world->id.horse)) {
        set_reason(reason, HM_REASON_FOREIGN_HORSE_TARGET);
        return 0;
    }
    is_p1 = object_equal(actor, world->id.p1);
    is_p2 = full_valid && object_equal(actor, world->id.p2);
    if (!is_p1 && !is_p2) {
        if (object_valid(actor) && object_equal(actor, world->id.p2))
            set_reason(reason, HM_REASON_RESERVATION_BLOCKED);
        else
            set_reason(reason, HM_REASON_FOREIGN_HORSE_TARGET);
        return 0;
    }
    if ((is_p1 && c->block_p1_reserve) || (is_p2 && c->block_p2_reserve)) {
        set_reason(reason, HM_REASON_RESERVATION_BLOCKED);
        return 0;
    }
    if (c->has_ticket || c->phase != HM_PHASE_NONE) {
        if (c->has_ticket && c->phase == HM_PHASE_AUTHORIZED && !world_idle(world))
            c->phase = HM_PHASE_PREPARED;
        set_reason(reason, HM_REASON_TICKET_HELD);
        return 0;
    }
    if (!world_idle(world)) {
        set_reason(reason, HM_REASON_HORSE_NOT_IDLE);
        return 0;
    }
    if (!(is_p1 ? world->p1_self_controlled : world->p2_self_controlled)) {
        set_reason(reason, HM_REASON_ACTOR_NOT_READY);
        return 0;
    }
    owner = c->registry.pending_owner;
    committed = c->registry.committed;
    if (full_valid) {
        if (!registry_matches_world(&c->registry, world)) {
            set_reason(reason, HM_REASON_REGISTRY_MISMATCH);
            return 0;
        }
        if (owner) {
            int prev_self = (owner == world->id.p1.object) ? world->p1_self_controlled
                          : (owner == world->id.p2.object) ? world->p2_self_controlled
                          : 0;
            if (!committed || !prev_self) {
                set_reason(reason, HM_REASON_REGISTRY_MISMATCH);
                return 0;
            }
        } else if (committed) {
            set_reason(reason, HM_REASON_REGISTRY_MISMATCH);
            return 0;
        }
    } else {
        if (c->registry.p1 != world->id.p1.object ||
            c->registry.horse != world->id.horse.object) {
            set_reason(reason, HM_REASON_REGISTRY_MISMATCH);
            return 0;
        }
        if (owner == world->id.p1.object) {
            if (!committed) {
                set_reason(reason, HM_REASON_REGISTRY_MISMATCH);
                return 0;
            }
        } else if (world->id.p2.object && owner == world->id.p2.object) {
            /* Reclaiming a dead P2 owner word requires committed flag AND
             * positive final-free proof (never NL_LIVE or unknown NL_MISMATCH). */
            if (!committed) {
                set_reason(reason, HM_REASON_REGISTRY_MISMATCH);
                return 0;
            }
            if (world->p2_lifetime != NL_FREED) {
                set_reason(reason, HM_REASON_DEAD_OWNER_NOT_FREED);
                return 0;
            }
        } else if (owner || committed) {
            set_reason(reason, HM_REASON_REGISTRY_MISMATCH);
            return 0;
        }
    }
    if (c->serial == UINT32_MAX) {
        set_reason(reason, HM_REASON_SERIAL_EXHAUSTED);
        return 0;
    }
    c->serial += 1u;
    copy_identity(&next.identity, &world->id);
    next.actor.object = actor.object;
    next.actor.allocation = actor.allocation;
    next.horse.object = candidate_horse.object;
    next.horse.allocation = candidate_horse.allocation;
    next.serial = c->serial;
    copy_ticket(&c->ticket, &next);
    c->registry.pending_owner = actor.object;
    c->registry.committed = 0u;
    c->has_ticket = 1u;
    c->phase = HM_PHASE_PREPARED;
    copy_ticket(out_ticket, &next);
    set_reason(reason, HM_REASON_OK);
    return 1;
}

HMDecision hm_prepare_attempt(HMCoordinator *c, const HMWorld *world,
                              const HMAttempt *attempt, HMTicket *out_ticket,
                              HMReason *reason) {
    HMClassification cls;
    HMTicket reserved;

    if (!c || !c->initialized || !world || !attempt || !out_ticket) {
        set_reason(reason, HM_REASON_INVALID_ARGUMENT);
        return HM_DECISION_DENY;
    }
    cls = hm_classify_attempt(c, world, attempt, reason);
    if (cls == HM_CLASS_PASS_THROUGH) return HM_DECISION_PASS_THROUGH;
    if (cls == HM_CLASS_DENY) return HM_DECISION_DENY;
    if (!hm_reserve(c, world, attempt->actor, world->id.horse, &reserved, reason))
        return HM_DECISION_DENY;
    if (!attempt->route_valid || !attempt->profile_verified) {
        (void)hm_cancel(c, world, &reserved, 0);
        set_reason(reason, HM_REASON_OUTSIDE_PROFILE);
        return HM_DECISION_DENY;
    }
    copy_ticket(out_ticket, &reserved);
    set_reason(reason, HM_REASON_OK);
    return HM_DECISION_RESERVED;
}

int hm_cancel(HMCoordinator *c, const HMWorld *world, const HMTicket *ticket,
              HMReason *reason) {
    if (!c || !world || !ticket) {
        set_reason(reason, HM_REASON_INVALID_ARGUMENT);
        return 0;
    }
    if (!c->initialized) {
        set_reason(reason, HM_REASON_NOT_INITIALIZED);
        return 0;
    }
    if (c->in_apply) {
        set_reason(reason, HM_REASON_REENTRANT_APPLY);
        return 0;
    }
    if (!is_current(c, world, ticket)) {
        if (c->has_ticket && c->phase == HM_PHASE_AUTHORIZED &&
            ticket_equal(&c->ticket, ticket))
            c->phase = HM_PHASE_PREPARED;
        set_reason(reason, HM_REASON_STALE_TICKET);
        return 0;
    }
    if ((c->phase != HM_PHASE_PREPARED && c->phase != HM_PHASE_AUTHORIZED) ||
        c->registry.committed != 0u) {
        set_reason(reason, HM_REASON_WRONG_PHASE);
        return 0;
    }
    if (!world_idle(world) || !world_flags_consistent(world)) {
        if (c->phase == HM_PHASE_AUTHORIZED) c->phase = HM_PHASE_PREPARED;
        set_reason(reason, HM_REASON_HORSE_NOT_IDLE);
        return 0;
    }
    c->registry.pending_owner = 0u;
    c->registry.committed = 0u;
    c->has_ticket = 0u;
    c->phase = HM_PHASE_NONE;
    clear_ticket(&c->ticket);
    set_reason(reason, HM_REASON_OK);
    return 1;
}

int hm_authorize(HMCoordinator *c, const HMWorld *fresh_world,
                 const HMTicket *ticket, NLObject candidate_horse,
                 HMReason *reason) {
    int is_p1;

    if (!c || !fresh_world || !ticket) {
        set_reason(reason, HM_REASON_INVALID_ARGUMENT);
        return 0;
    }
    if (!c->initialized) {
        set_reason(reason, HM_REASON_NOT_INITIALIZED);
        return 0;
    }
    if (c->in_apply) {
        set_reason(reason, HM_REASON_REENTRANT_APPLY);
        return 0;
    }
    if (!c->published) {
        set_reason(reason, HM_REASON_NOT_ARMED);
        return 0;
    }
    if (!is_current(c, fresh_world, ticket)) {
        set_reason(reason, HM_REASON_STALE_TICKET);
        return 0;
    }
    if (c->phase != HM_PHASE_PREPARED || c->registry.committed != 0u) {
        set_reason(reason, HM_REASON_WRONG_PHASE);
        return 0;
    }
    if (!object_equal(candidate_horse, ticket->horse)) {
        set_reason(reason, HM_REASON_FOREIGN_HORSE_TARGET);
        return 0;
    }
    if (!world_idle(fresh_world) || !world_flags_consistent(fresh_world)) {
        set_reason(reason, HM_REASON_HORSE_NOT_IDLE);
        return 0;
    }
    is_p1 = object_equal(ticket->actor, fresh_world->id.p1);
    if ((is_p1 && c->block_p1_reserve) || (!is_p1 && c->block_p2_reserve)) {
        set_reason(reason, HM_REASON_RESERVATION_BLOCKED);
        return 0;
    }
    if (!(is_p1 ? fresh_world->p1_self_controlled : fresh_world->p2_self_controlled)) {
        set_reason(reason, HM_REASON_ACTOR_NOT_READY);
        return 0;
    }
    /* Enter unstarted pre-apply phase; hm_begin_apply must immediately consume
     * this single-use permission before any mutation or rider authority exists. */
    c->phase = HM_PHASE_AUTHORIZED;
    set_reason(reason, HM_REASON_OK);
    return 1;
}

int hm_begin_apply(HMCoordinator *c, const HMTicket *ticket, HMReason *reason) {
    if (!c || !ticket) {
        set_reason(reason, HM_REASON_INVALID_ARGUMENT);
        return 0;
    }
    if (!c->initialized) {
        set_reason(reason, HM_REASON_NOT_INITIALIZED);
        return 0;
    }
    if (!c->published) {
        set_reason(reason, HM_REASON_NOT_ARMED);
        return 0;
    }
    if (c->in_apply) {
        set_reason(reason, HM_REASON_REENTRANT_APPLY);
        return 0;
    }
    if (!c->has_ticket || !ticket_equal(&c->ticket, ticket)) {
        set_reason(reason, HM_REASON_STALE_TICKET);
        return 0;
    }
    if (c->phase == HM_PHASE_MUTATING) {
        set_reason(reason, HM_REASON_APPLY_CONSUMED);
        return 0;
    }
    if (c->phase != HM_PHASE_AUTHORIZED || c->registry.committed != 0u ||
        c->registry.pending_owner != ticket->actor.object) {
        set_reason(reason, HM_REASON_WRONG_PHASE);
        return 0;
    }
    /* Consume single-use apply permission by transitioning to HM_PHASE_MUTATING. */
    c->phase = HM_PHASE_MUTATING;
    c->in_apply = 1u;
    set_reason(reason, HM_REASON_OK);
    return 1;
}

int hm_end_apply(HMCoordinator *c, const HMTicket *ticket, HMReason *reason) {
    if (!c || !ticket) {
        set_reason(reason, HM_REASON_INVALID_ARGUMENT);
        return 0;
    }
    if (!c->initialized) {
        set_reason(reason, HM_REASON_NOT_INITIALIZED);
        return 0;
    }
    if (!c->in_apply || c->phase != HM_PHASE_MUTATING) {
        set_reason(reason, HM_REASON_WRONG_PHASE);
        return 0;
    }
    if (!c->has_ticket || !ticket_equal(&c->ticket, ticket)) {
        set_reason(reason, HM_REASON_STALE_TICKET);
        return 0;
    }
    c->in_apply = 0u;
    set_reason(reason, HM_REASON_OK);
    return 1;
}

int hm_commit(HMCoordinator *c, const HMWorld *world, const HMTicket *ticket,
              HMReason *reason) {
    int is_p1;
    uint8_t holder_mounted, holder_self, holder_riding, other_mounted, other_riding;

    if (!c || !world || !ticket) {
        set_reason(reason, HM_REASON_INVALID_ARGUMENT);
        return 0;
    }
    if (!c->initialized) {
        set_reason(reason, HM_REASON_NOT_INITIALIZED);
        return 0;
    }
    if (c->in_apply) {
        set_reason(reason, HM_REASON_REENTRANT_APPLY);
        return 0;
    }
    if (!is_current(c, world, ticket)) {
        if (c->has_ticket && c->phase == HM_PHASE_AUTHORIZED &&
            ticket_equal(&c->ticket, ticket) && !world_idle(world))
            c->phase = HM_PHASE_PREPARED;
        set_reason(reason, HM_REASON_STALE_TICKET);
        return 0;
    }
    if (c->phase != HM_PHASE_MUTATING || c->registry.committed != 0u) {
        if (c->phase == HM_PHASE_AUTHORIZED && !world_idle(world))
            c->phase = HM_PHASE_PREPARED;
        set_reason(reason, HM_REASON_WRONG_PHASE);
        return 0;
    }
    if (world->foreign_rider_observed || !world_flags_consistent(world)) {
        set_reason(reason, HM_REASON_UNTICKETED_MOUNT);
        return 0;
    }
    is_p1 = object_equal(ticket->actor, world->id.p1);
    holder_mounted = is_p1 ? world->p1_mounted : world->p2_mounted;
    holder_self = is_p1 ? world->p1_self_controlled : world->p2_self_controlled;
    holder_riding = is_p1 ? world->p1_riding : world->p2_riding;
    other_mounted = is_p1 ? world->p2_mounted : world->p1_mounted;
    other_riding = is_p1 ? world->p2_riding : world->p1_riding;
    if (other_mounted || other_riding) {
        set_reason(reason, HM_REASON_UNTICKETED_MOUNT);
        return 0;
    }
    if (world->horse_controlled_actor != ticket->actor.object ||
        !holder_mounted || holder_self || !holder_riding) {
        set_reason(reason, HM_REASON_NOT_RECIPROCAL);
        return 0;
    }
    c->registry.committed = 1u;
    c->phase = HM_PHASE_COMMITTED;
    set_reason(reason, HM_REASON_OK);
    return 1;
}

int hm_acknowledge_detached(HMCoordinator *c, const HMWorld *world,
                            const HMTicket *ticket, const HMEvidence *evidence,
                            HMReason *reason) {
    int is_p1;
    uint8_t holder_self, holder_edges_clear;

    if (!c || !world || !ticket || !evidence) {
        set_reason(reason, HM_REASON_INVALID_ARGUMENT);
        return 0;
    }
    if (!c->initialized) {
        set_reason(reason, HM_REASON_NOT_INITIALIZED);
        return 0;
    }
    if (c->in_apply) {
        set_reason(reason, HM_REASON_REENTRANT_APPLY);
        return 0;
    }
    if (!is_current(c, world, ticket)) {
        if (c->has_ticket && c->phase == HM_PHASE_AUTHORIZED &&
            ticket_equal(&c->ticket, ticket) && !world_idle(world))
            c->phase = HM_PHASE_PREPARED;
        set_reason(reason, HM_REASON_STALE_TICKET);
        return 0;
    }
    if (c->phase == HM_PHASE_MUTATING) {
        if (c->registry.committed != 0u) {
            set_reason(reason, HM_REASON_REGISTRY_MISMATCH);
            return 0;
        }
        if (!evidence->uncommitted_abort_proven) {
            set_reason(reason, HM_REASON_UNPROVEN_ABORT);
            return 0;
        }
    } else if (c->phase == HM_PHASE_COMMITTED) {
        if (c->registry.committed == 0u) {
            set_reason(reason, HM_REASON_REGISTRY_MISMATCH);
            return 0;
        }
    } else {
        if (c->phase == HM_PHASE_AUTHORIZED && !world_idle(world))
            c->phase = HM_PHASE_PREPARED;
        set_reason(reason, HM_REASON_WRONG_PHASE);
        return 0;
    }
    if (!world_idle(world) || !world_flags_consistent(world)) {
        set_reason(reason, HM_REASON_HORSE_NOT_IDLE);
        return 0;
    }
    is_p1 = object_equal(ticket->actor, world->id.p1);
    holder_self = is_p1 ? world->p1_self_controlled : world->p2_self_controlled;
    holder_edges_clear = is_p1 ? evidence->p1_edges_clear : evidence->p2_edges_clear;
    if (!holder_self) {
        set_reason(reason, HM_REASON_ACTOR_NOT_READY);
        return 0;
    }
    if (!holder_edges_clear) {
        set_reason(reason, HM_REASON_EDGES_NOT_CLEAR);
        return 0;
    }
    if (!evidence->queues_drained) {
        set_reason(reason, HM_REASON_NOT_DRAINED);
        return 0;
    }
    c->registry.pending_owner = 0u;
    c->registry.committed = 0u;
    c->has_ticket = 0u;
    c->phase = HM_PHASE_NONE;
    clear_ticket(&c->ticket);
    set_reason(reason, HM_REASON_OK);
    return 1;
}

int hm_acknowledge_retired(HMCoordinator *c, const HMTicket *old_ticket,
                           const HMIdentity *retired_identity,
                           uint8_t drained, HMReason *reason) {
    if (!c || !old_ticket || !retired_identity) {
        set_reason(reason, HM_REASON_INVALID_ARGUMENT);
        return 0;
    }
    if (!c->initialized) {
        set_reason(reason, HM_REASON_NOT_INITIALIZED);
        return 0;
    }
    if (c->in_apply) {
        set_reason(reason, HM_REASON_REENTRANT_APPLY);
        return 0;
    }
    if (!drained) {
        set_reason(reason, HM_REASON_NOT_DRAINED);
        return 0;
    }
    if (!c->has_ticket || !ticket_equal(&c->ticket, old_ticket) ||
        !identity_equal(retired_identity, &c->ticket.identity)) {
        set_reason(reason, HM_REASON_STALE_TICKET);
        return 0;
    }
    c->has_ticket = 0u;
    c->phase = HM_PHASE_NONE;
    clear_ticket(&c->ticket);
    set_reason(reason, HM_REASON_OK);
    return 1;
}

static int has_unknown_controller(const HMWorld *w) {
    NLAddress ctrl = w->horse_controlled_actor;
    if (ctrl == w->id.horse.object) return 0;
    if (w->id.p1.object && ctrl == w->id.p1.object) return 0;
    if (w->id.p2.object && ctrl == w->id.p2.object) return 0;
    return 1;
}

static int player_is_rider(const HMWorld *w, int is_p1) {
    NLAddress addr = is_p1 ? w->id.p1.object : w->id.p2.object;
    uint8_t mounted = is_p1 ? w->p1_mounted : w->p2_mounted;
    uint8_t riding = is_p1 ? w->p1_riding : w->p2_riding;
    return mounted || riding || (addr != 0u && w->horse_controlled_actor == addr);
}

HMSeen hm_observe(HMCoordinator *c, const HMWorld *world,
                  const HMEvidence *evidence) {
    int p1_rider, p2_rider, unknown_ctrl, unstarted;

    if (!c || !c->initialized || !world || !evidence || !world->id.horse.object)
        return HM_SEEN_INVALID;
    if (c->in_apply)
        return HM_SEEN_BUSY;

    p1_rider = player_is_rider(world, 1);
    p2_rider = player_is_rider(world, 0);
    unknown_ctrl = has_unknown_controller(world);

    if (!c->has_ticket || c->phase == HM_PHASE_NONE) {
        if (world->foreign_rider_observed || unknown_ctrl || p1_rider || p2_rider)
            return HM_SEEN_UNTICKETED_MOUNT;
        if (!c->published || !identity_equal(&world->id, &c->published_id) ||
            (!hm_world_valid(world) && !hm_world_solo_valid(world)))
            return HM_SEEN_STALE;
        return HM_SEEN_IDLE;
    }

    unstarted = (c->phase == HM_PHASE_PREPARED || c->phase == HM_PHASE_AUTHORIZED);

    /* Check foreign, mismatched-allocation, mismatched-horse, or unstarted
     * (PREPARED/AUTHORIZED) riders BEFORE stale-lifecycle classification.
     * Any conflicting rider evidence revokes unstarted HM_PHASE_AUTHORIZED. */
    if (world->foreign_rider_observed ||
        (unstarted && (p1_rider || p2_rider || unknown_ctrl)) ||
        ((p1_rider || p2_rider) && !object_equal(world->id.horse, c->ticket.horse)) ||
        (p1_rider && !object_equal(world->id.p1, c->ticket.actor)) ||
        (p2_rider && !object_equal(world->id.p2, c->ticket.actor)) ||
        (world->horse_controlled_actor != world->id.horse.object &&
         world->horse_controlled_actor != c->ticket.actor.object)) {
        if (c->phase == HM_PHASE_AUTHORIZED) c->phase = HM_PHASE_PREPARED;
        return HM_SEEN_UNTICKETED_MOUNT;
    }

    if (!is_current(c, world, &c->ticket)) {
        if (c->phase == HM_PHASE_AUTHORIZED) c->phase = HM_PHASE_PREPARED;
        return HM_SEEN_STALE;
    }

    if (unstarted) {
        HMTicket active;
        copy_ticket(&active, &c->ticket);
        if (hm_cancel(c, world, &active, 0))
            return HM_SEEN_CANCELLED;
        if (c->phase == HM_PHASE_AUTHORIZED) c->phase = HM_PHASE_PREPARED;
        return HM_SEEN_PREPARED;
    }

    if (c->phase == HM_PHASE_MUTATING) {
        HMTicket active;
        copy_ticket(&active, &c->ticket);
        if (hm_commit(c, world, &active, 0))
            return HM_SEEN_COMMITTED;
        if (evidence->uncommitted_abort_proven &&
            hm_acknowledge_detached(c, world, &active, evidence, 0))
            return HM_SEEN_DETACHED;
        return HM_SEEN_MUTATING;
    }

    if (c->phase == HM_PHASE_COMMITTED) {
        HMTicket active;
        if (evidence->external_detach_serial != 0u &&
            evidence->external_detach_serial == c->ticket.serial)
            return HM_SEEN_EXTERNAL_OWNED;
        copy_ticket(&active, &c->ticket);
        if (hm_acknowledge_detached(c, world, &active, evidence, 0))
            return HM_SEEN_DETACHED;
        return HM_SEEN_MOUNTED;
    }

    return HM_SEEN_INVALID;
}

static HMPublishResult finish_publish(HMCoordinator *c, const HMWorld *new_world,
                                      NLAddress pending_owner, uint32_t committed,
                                      const HMTicket *new_ticket, HMPhase new_phase,
                                      HMReason *reason) {
    c->registry.p1 = new_world->id.p1.object;
    c->registry.p2 = new_world->id.p2.object;
    c->registry.horse = new_world->id.horse.object;
    c->registry.pending_owner = pending_owner;
    c->registry.committed = committed;
    copy_identity(&c->published_id, &new_world->id);
    c->published_horse = new_world->id.horse.object;
    c->published = 1u;
    if (new_ticket) {
        copy_ticket(&c->ticket, new_ticket);
        c->has_ticket = 1u;
        c->phase = new_phase;
        set_reason(reason, HM_REASON_OK);
        return HM_PUBLISH_REBOUND;
    }
    clear_ticket(&c->ticket);
    c->has_ticket = 0u;
    c->phase = HM_PHASE_NONE;
    set_reason(reason, HM_REASON_OK);
    return HM_PUBLISH_CLEARED;
}

HMPublishResult hm_publish_generation(HMCoordinator *c,
                                      const HMWorld *old_world,
                                      const HMWorld *new_world,
                                      const HMPublishEvidence *evidence,
                                      HMReason *reason) {
    int idle, same_canonical_p1;

    if (!c || !old_world || !new_world || !evidence) {
        set_reason(reason, HM_REASON_INVALID_ARGUMENT);
        return HM_PUBLISH_REFUSED;
    }
    if (!c->initialized) {
        set_reason(reason, HM_REASON_NOT_INITIALIZED);
        return HM_PUBLISH_REFUSED;
    }
    if (c->in_apply) {
        set_reason(reason, HM_REASON_REENTRANT_APPLY);
        return HM_PUBLISH_REFUSED;
    }
    if (!c->published || !identity_equal(&old_world->id, &c->published_id)) {
        set_reason(reason, HM_REASON_UNPUBLISHED_LIFECYCLE);
        return HM_PUBLISH_REFUSED;
    }
    if ((!hm_world_valid(new_world) && !hm_world_spawn_valid(new_world)) ||
        !world_flags_consistent(new_world)) {
        set_reason(reason, HM_REASON_INVALID_WORLD);
        return HM_PUBLISH_REFUSED;
    }
    if (identity_equal(&new_world->id, &old_world->id)) {
        set_reason(reason, HM_REASON_SAME_IDENTITY);
        return HM_PUBLISH_REFUSED;
    }
    if (new_world->id.generation < old_world->id.generation ||
        new_world->id.canonical_generation < old_world->id.canonical_generation) {
        set_reason(reason, HM_REASON_EPOCH_REGRESSION);
        return HM_PUBLISH_REFUSED;
    }
    idle = world_idle(new_world);
    /* Observing a new lifecycle generation while an authorization is still
     * unstarted revokes apply permission so it cannot start without fresh checks. */
    if (c->has_ticket && c->phase == HM_PHASE_AUTHORIZED)
        c->phase = HM_PHASE_PREPARED;
    if (new_world->p2_mounted || new_world->p2_riding ||
        new_world->horse_controlled_actor == new_world->id.p2.object) {
        set_reason(reason, HM_REASON_NEW_P2_RIDING);
        return HM_PUBLISH_REFUSED;
    }
    if (new_world->foreign_rider_observed ||
        (new_world->horse_controlled_actor != new_world->id.horse.object &&
         new_world->horse_controlled_actor != new_world->id.p1.object)) {
        set_reason(reason, HM_REASON_UNTICKETED_MOUNT);
        return HM_PUBLISH_REFUSED;
    }
    if (!evidence->old_lifecycle_drained) {
        set_reason(reason, HM_REASON_NOT_DRAINED);
        return HM_PUBLISH_REFUSED;
    }
    if (c->has_ticket) {
        if (!identity_equal(&c->ticket.identity, &old_world->id)) {
            set_reason(reason, HM_REASON_STALE_TICKET);
            return HM_PUBLISH_REFUSED;
        }
        if (c->registry.pending_owner != c->ticket.actor.object ||
            (c->phase == HM_PHASE_COMMITTED && c->registry.committed == 0u) ||
            ((c->phase == HM_PHASE_PREPARED || c->phase == HM_PHASE_AUTHORIZED ||
              c->phase == HM_PHASE_MUTATING) && c->registry.committed != 0u)) {
            set_reason(reason, HM_REASON_REGISTRY_MISMATCH);
            return HM_PUBLISH_REFUSED;
        }
    }

    if (!c->has_ticket || c->phase == HM_PHASE_NONE) {
        if (!idle) {
            set_reason(reason, HM_REASON_UNTICKETED_MOUNT);
            return HM_PUBLISH_REFUSED;
        }
        return finish_publish(c, new_world, 0u, 0u, 0, HM_PHASE_NONE, reason);
    }

    /* Unstarted PREPARED or AUTHORIZED tickets are never rebound as active rides;
     * a drained idle publication revokes them cleanly. */
    if (c->phase == HM_PHASE_PREPARED || c->phase == HM_PHASE_AUTHORIZED) {
        if (!idle) {
            set_reason(reason, HM_REASON_PREPARED_WITH_RIDER);
            return HM_PUBLISH_REFUSED;
        }
        return finish_publish(c, new_world, 0u, 0u, 0, HM_PHASE_NONE, reason);
    }

    same_canonical_p1 =
        object_equal(c->ticket.actor, old_world->id.p1) &&
        object_equal(new_world->id.p1, old_world->id.p1) &&
        new_world->id.canonical_generation == old_world->id.canonical_generation &&
        object_equal(new_world->id.horse, old_world->id.horse) &&
        object_equal(c->ticket.horse, old_world->id.horse);

    if (same_canonical_p1) {
        HMTicket rebound;
        if (c->phase == HM_PHASE_COMMITTED) {
            int p1_reciprocal =
                new_world->horse_controlled_actor == new_world->id.p1.object &&
                new_world->p1_mounted && !new_world->p1_self_controlled &&
                new_world->p1_riding;
            if (!p1_reciprocal) {
                /* P1 dismounted during the unpublished window: retire cleanly
                 * only on full idle (including !p1_riding), self-controlled
                 * and clear links. */
                if (!idle || !new_world->p1_self_controlled ||
                    !evidence->p1_edges_clear) {
                    set_reason(reason, HM_REASON_UNRETIRED_RIDER);
                    return HM_PUBLISH_REFUSED;
                }
                return finish_publish(c, new_world, 0u, 0u, 0, HM_PHASE_NONE, reason);
            }
        } else if (c->phase != HM_PHASE_MUTATING) {
            set_reason(reason, HM_REASON_WRONG_PHASE);
            return HM_PUBLISH_REFUSED;
        }
        if (c->serial == UINT32_MAX) {
            set_reason(reason, HM_REASON_SERIAL_EXHAUSTED);
            return HM_PUBLISH_REFUSED;
        }
        c->serial += 1u;
        copy_identity(&rebound.identity, &new_world->id);
        rebound.actor.object = new_world->id.p1.object;
        rebound.actor.allocation = new_world->id.p1.allocation;
        rebound.horse.object = new_world->id.horse.object;
        rebound.horse.allocation = new_world->id.horse.allocation;
        rebound.serial = c->serial;
        return finish_publish(c, new_world, new_world->id.p1.object,
                              c->phase == HM_PHASE_COMMITTED ? 1u : 0u,
                              &rebound, c->phase, reason);
    }

    /* Retiring P2's ticket, changed canonical P1, or changed horse: never rebound. */
    if (!idle) {
        set_reason(reason, HM_REASON_NON_REBINDABLE_ACTIVE);
        return HM_PUBLISH_REFUSED;
    }
    return finish_publish(c, new_world, 0u, 0u, 0, HM_PHASE_NONE, reason);
}

int hm_invariant(const HMCoordinator *c, const HMWorld *world) {
    int p1_rider, p2_rider, is_p1;
    NLObject rider;
    NLLifetime rider_life;

    if (!c || !c->initialized || !world || !world->id.horse.object) return 0;
    if (!world_flags_consistent(world) ||
        world->foreign_rider_observed || has_unknown_controller(world))
        return 0;

    p1_rider = player_is_rider(world, 1);
    p2_rider = player_is_rider(world, 0);

    if (!p1_rider && !p2_rider)
        return world->horse_controlled_actor == world->id.horse.object;
    if (p1_rider && p2_rider)
        return 0;

    is_p1 = p1_rider;
    rider = is_p1 ? world->id.p1 : world->id.p2;
    rider_life = is_p1 ? world->p1_lifetime : world->p2_lifetime;

    if (!c->published || !c->has_ticket) return 0;
    if (c->phase != HM_PHASE_MUTATING && c->phase != HM_PHASE_COMMITTED) return 0;
    if (c->ticket.serial == 0u ||
        !identity_equal(&c->ticket.identity, &c->published_id))
        return 0;
    if (!object_valid(rider) || !object_valid(world->id.horse)) return 0;
    if (rider.object == world->id.horse.object) return 0;
    if (world->id.p1.object && world->id.p2.object &&
        world->id.p1.object == world->id.p2.object)
        return 0;
    if (world->id.p2.object && world->id.p2.object == world->id.horse.object)
        return 0;
    if (rider_life != NL_LIVE || world->horse_lifetime != NL_LIVE) return 0;
    if (world->fault || !world->canonical_verified) return 0;
    if (!world->id.canonical_generation || !world->id.generation ||
        world->id.generation != world->id.context_generation ||
        world->id.generation != world->id.current_generation)
        return 0;
    if (world->id.canonical_generation != c->ticket.identity.canonical_generation)
        return 0;
    if (!object_equal(c->ticket.actor, rider) ||
        !object_equal(c->ticket.horse, world->id.horse))
        return 0;
    if (c->registry.horse != world->id.horse.object ||
        c->registry.pending_owner != rider.object)
        return 0;
    if (c->phase == HM_PHASE_MUTATING && c->registry.committed != 0u) return 0;
    if (c->phase == HM_PHASE_COMMITTED && c->registry.committed == 0u) return 0;

    if (is_p1) {
        if (c->registry.p1 != world->id.p1.object) return 0;
        if (!hm_world_valid(world) && !hm_world_spawn_valid(world) &&
            !hm_world_solo_valid(world))
            return 0;
        if (identity_equal(&world->id, &c->published_id))
            return !hm_world_valid(world) || c->registry.p2 == world->id.p2.object;
        return world->id.generation > c->published_id.generation;
    }

    if (c->registry.p1 != world->id.p1.object ||
        c->registry.p2 != world->id.p2.object)
        return 0;
    return identity_equal(&world->id, &c->published_id);
}

int hm_is_reserved(const HMCoordinator *c) {
    if (!c || !c->initialized || !c->published) return 1;
    if (c->in_apply || c->has_ticket || c->phase != HM_PHASE_NONE ||
        c->registry.pending_owner != 0u || c->registry.committed != 0u)
        return 1;
    return 0;
}
