/* Offline synthetic memory and trusted callbacks; no emulator or game hooks. */
#include "controller.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static struct {
    NLController d;
    NLContext c;
    NLBridge b;
    NLControllerInput in;
    NLTravelState travel;
    uint32_t episode;
    float max_hp, max_grip;
    uint32_t memory[32768];
    unsigned creates, prepare, withdraw, validate, published, retired, restart;
    unsigned locks, unlocks, requests, reads, fail_create;
    int intrinsic_result, allow_ack, fail_prepare, reenter, add_intrinsic;
    NLObject unlisted_child;
    int travel_enabled;
    NLAddress next;
} m;
static uint32_t physical(NLAddress a) { return a & 0x1fffffffu; }
static int read32(void *u, NLAddress a, uint32_t *v) {
    uint32_t i; (void)u; a = physical(a);
    assert(a / 4 < sizeof(m.memory) / sizeof(m.memory[0]));
    for (i = 0; i < m.b.count; ++i) {
        NLBridgeAllocation *r = &m.b.allocations[i];
        if (a >= physical(r->object) && a < physical(r->object) + 0x40)
            assert(r->state != NL_FREED); /* never inspect freed object memory */
    }
    ++m.reads; *v = m.memory[a / 4]; return 1;
}
static int write32(void *u, NLAddress a, uint32_t v) {
    (void)u; a = physical(a);
    assert(a / 4 < sizeof(m.memory) / sizeof(m.memory[0]));
    m.memory[a / 4] = v; return 1;
}
static float maximum_hp(NLAddress a) { (void)a; return m.max_hp; }
static float maximum_grip(NLAddress a) { (void)a; return m.max_grip; }
static NLAddress work(NLAddress a) { (void)a; return 0x7000; }
static NLAddress create(NLAddress def, NLAddress params) {
    NLAddress a; (void)def; (void)params;
    ++m.creates;
    if (m.reenter) assert(nl_controller_pump(&m.d, &m.in) == NL_REJECTED);
    if (m.fail_create == m.creates) return 0;
    a = m.next; m.next += 0x100;
    m.memory[a / 4] = a;
    return a;
}
static NLAddress alias(NLAddress part, NLAddress def, NLAddress params,
                       NLAddress script, NLAddress parent, uint32_t zero, uint32_t one) {
    assert(part && script && parent == m.c.actor.object && !zero && one == 1);
    return create(def, params);
}
static void lock(NLAddress a) { assert(a == m.c.actor.object); ++m.locks; }
static void unlock(NLAddress a) {
    uint32_t i; assert(a == m.c.actor.object);
    for (i = 0; i < m.c.child_count; ++i)
        assert(nl_bridge_lifetime(&m.b, m.c.children[i].object,
                                  m.c.children[i].allocation) == NL_FREED);
    ++m.unlocks; /* deliberately NOT synchronous free */
}
static void request(NLAddress a) {
    assert(a != m.c.canonical_p1.object);
    ++m.requests; m.memory[(a + 4) / 4] |= NL_PENDING_DELETE;
}
static int publish(void *u, NLContext *c) {
    uint32_t i;
    assert(c->intrinsics_validated && m.validate);
    for (i = 0; i < NL_VISUALS; ++i)
        assert(c->visuals[i].attempted && c->visuals[i].owned.allocation);
    ++m.published;
    return nl_bridge_publish_view(u, c);
}
static int prepare(void *u, NLController *d, NLContext *c) {
    uint32_t i, generation = m.b.generation + 1; (void)u;
    assert(d->retirement_ack); ++m.prepare;
    if (m.fail_prepare) return 0;
    memset(c, 0, sizeof(*c));
    assert(nl_bridge_set_generation(&m.b, generation));
    c->generation = c->current_generation = generation;
    c->phase = NL_READY; c->readiness = c->canonical_p1_verified = 1;
    c->canonical_p1 = m.in.canonical_p1;
    c->actor_definition = 0x3000; c->actor_parameters = 0x4000;
    c->header_flags_offset = 4;
    c->fn.create_character = create; c->fn.create_alias = alias;
    c->fn.delete_lock = lock; c->fn.delete_unlock = unlock; c->fn.request_delete = request;
    assert(nl_bridge_bind(&m.b, c)); c->fn.publish_view = publish;
    for (i = 0; i < NL_VISUALS; ++i) {
        c->visuals[i].kind = i == 1 ? NL_ALIAS : NL_CHARACTER;
        c->visuals[i].definition = 0x3000;
        c->visuals[i].parameters = 0x4100 + i * 0x100;
        c->visuals[i].partition = 0x3000; c->visuals[i].script = 0x3000;
        m.memory[(c->visuals[i].parameters + NL_PARAMETER_GP_OFFSET) / 4] = 0x5000 + i * 4;
    }
    return 1;
}
static int withdraw(void *u, NLContext *c) {
    (void)u; assert(c == &m.c); ++m.withdraw;
    /* External render selection/bypass only; bank withdrawal happens in retire. */
    m.memory[(m.b.config.view + 0x144) / 4] = 0;
    return 1;
}
static int validate(void *u, NLContext *c) {
    (void)u; ++m.validate;
    assert(!m.published || c->error || c->phase == NL_ACTIVE);
    if (m.add_intrinsic) {
        NLAddress a = m.next; m.next += 0x100; m.memory[a / 4] = a;
        c->children[c->child_count].object = a;
        c->children[c->child_count++].allocation = nl_bridge_new_allocation(&m.b, a);
        m.add_intrinsic = 0;
    }
    if (m.unlisted_child.allocation) {
        assert(c->child_count < NL_MAX_CHILDREN);
        c->children[c->child_count++] = m.unlisted_child;
        m.unlisted_child = (NLObject){0};
    }
    return m.intrinsic_result;
}
static int retired(void *u, const NLContext *c) {
    uint32_t i; (void)u;
    assert(c->phase == NL_QUIESCENT);
    for (i = 0; i < c->child_count; ++i)
        assert(nl_bridge_lifetime(&m.b, c->children[i].object, c->children[i].allocation) == NL_FREED);
    ++m.retired; return m.allow_ack;
}
static int restart(void *u, uint32_t epoch) {
    (void)u; assert(epoch && m.d.retirement_ack && m.c.phase == NL_QUIESCENT);
    ++m.restart; return 1;
}
static void setup(void) {
    NLBridgeConfig cfg = {0};
    NLControllerFunctions f = {0};
    memset(&m, 0, sizeof(m)); m.next = 0x10000;
    m.max_hp = m.max_grip = 100.0f;
    m.intrinsic_result = m.allow_ack = 1;
    cfg.read32 = read32; cfg.write32 = write32;
    cfg.get_max_hp = maximum_hp; cfg.get_max_grip = maximum_grip; cfg.get_ai_work = work;
    cfg.survival = 0x1000; cfg.survival_bank = 0x1100;
    cfg.charge = 0x1200; cfg.charge_bank = 0x1300;
    cfg.horse = 0x1400; cfg.routing = 0x1500; cfg.view = 0x1600;
    assert(nl_bridge_init(&m.b, &cfg, 1));
    m.memory[0x6000 / 4] = 0x6000;
    m.memory[cfg.survival / 4] = m.memory[cfg.charge / 4] = m.memory[cfg.horse / 4] = 0x6000;
    m.memory[(cfg.charge + 16) / 4] = 1;
    assert(nl_bridge_adopt_canonical(&m.b, 0x6000, 1));
    m.in.canonical_p1.object = m.b.canonical_object;
    m.in.canonical_p1.allocation = m.b.canonical_id;
    m.in.desired_active = m.in.gameplay_ready = 1;
    f.prepare_spawn = prepare; f.withdraw_view = withdraw; f.validate_intrinsics = validate;
    f.on_retired = retired; f.request_team_restart = restart;
    assert(nl_controller_init(&m.d, &m.c, &m.b, &f));
}
static NLResult pump(void) {
    return m.travel_enabled ?
        nl_controller_pump_travel(&m.d, &m.in, &m.travel, m.episode) :
        nl_controller_pump(&m.d, &m.in);
}
static void activate(void) {
    assert(nl_controller_resource_permit(&m.d));
    assert(pump() == NL_OK);
    assert(m.c.phase == NL_BUILDING && m.creates == 4 && !m.validate && !m.published);
    assert(!nl_controller_resource_permit(&m.d));
    assert(pump() == NL_OK);
    assert(m.c.phase == NL_ACTIVE && m.published == 1 && m.c.child_count == 3);
}
static void free_children(void) {
    uint32_t i;
    for (i = 0; i < m.c.child_count; ++i)
        assert(nl_bridge_mark_final_free(&m.b, m.c.children[i].object) == 1);
}
static void drain(void) {
    assert(pump() == NL_OK && m.withdraw == 1 && !m.locks);
    assert(pump() == NL_OK && !m.locks); /* same render boundary */
    ++m.in.completed_render;
    assert(pump() == NL_OK && m.c.phase == NL_DRAINING && m.locks == 1);
    assert(pump() == NL_OK && !m.unlocks);
    free_children();
    m.c.pending_creations = 1;
    assert(pump() == NL_OK && !m.unlocks && !nl_controller_resource_permit(&m.d));
    m.c.pending_creations = 0;
    assert(pump() == NL_OK && m.c.phase == NL_WAIT_PARENT_FREE && m.unlocks == 1);
    assert(pump() == NL_OK && !m.retired && !nl_controller_resource_permit(&m.d));
    assert(nl_bridge_mark_final_free(&m.b, m.c.actor.object) == 1);
    assert(pump() == NL_OK && m.c.phase == NL_QUIESCENT);
}
static void normal(void) {
    setup(); m.reenter = 1; activate(); m.in.resource_barrier = 1;
    m.allow_ack = 0; drain();
    assert(!nl_controller_resource_permit(&m.d) && m.b.count == 5);
    m.allow_ack = 1; assert(pump() == NL_OK);
    assert(nl_controller_resource_permit(&m.d) && m.b.count == 1);
    assert(pump() == NL_OK && m.prepare == 1);
}
static void death(void) {
    setup(); activate(); m.in.team_death = 1; m.in.death_epoch = 42;
    drain(); assert(!m.restart);
    assert(pump() == NL_OK && m.restart == 1);
    assert(pump() == NL_OK && m.restart == 1);
    m.in.death_epoch = 43; m.in.p1_transition = 1;
    assert(pump() == NL_OK && m.restart == 1);
    assert(pump() == NL_OK && m.restart == 1);
}
static void replacement(void) {
    NLObject old;
    setup(); activate(); old = m.c.canonical_p1;
    m.memory[0x6100 / 4] = 0x6100;
    nl_bridge_canonical_admitted(&m.b, 0x6100);
    assert(!m.b.fault);
    m.in.canonical_p1.object = m.b.canonical_object;
    m.in.canonical_p1.allocation = m.b.canonical_id;
    assert(nl_bridge_mark_final_free(&m.b, old.object) == 1);
    drain(); assert(m.c.canonical_p1.object == old.object);
    assert(m.b.count == 2); /* old P1 tombstone NOT ours to acknowledge */
    assert(pump() == NL_OK && m.c.canonical_p1.object == 0x6100 && m.prepare == 2);
}
static void failed_visual(void) {
    NLResult original;
    setup(); m.fail_create = 3;
    assert(pump() == NL_CONSTRUCTOR_FAILED);
    original = m.c.error;
    assert(m.c.phase == NL_DRAINING && m.c.child_count == 1 && !m.published);
    assert(!nl_controller_resource_permit(&m.d));
    free_children(); assert(pump() == NL_OK && m.unlocks == 1);
    assert(nl_bridge_mark_final_free(&m.b, m.c.actor.object) == 1);
    assert(pump() == NL_OK && m.d.retirement_ack && m.c.error == original);
    assert(pump() == NL_LATCHED && m.prepare == 1);
    assert(nl_controller_reprepare(&m.d));
    m.fail_create = 0; assert(pump() == NL_OK && m.prepare == 2 && m.c.phase == NL_BUILDING);
}
static void unknown(void) {
    unsigned reads;
    setup(); activate(); m.in.resource_barrier = 1;
    assert(pump() == NL_OK); ++m.in.completed_render;
    assert(pump() == NL_OK); free_children();
    m.b.allocations[2].id += 100;
    reads = m.reads;
    assert(pump() == NL_STALE && !m.unlocks && !nl_controller_resource_permit(&m.d));
    assert(m.reads == reads);
}
static void intrinsics(void) {
    setup(); m.intrinsic_result = 0; m.add_intrinsic = 1;
    assert(pump() == NL_OK && m.creates == 4);
    assert(pump() == NL_OK && !m.published && m.c.child_count == 4);
    assert(pump() == NL_OK && !m.published);
    m.intrinsic_result = -1;
    assert(pump() == NL_CALLBACK_FAILED && m.c.phase == NL_DRAINING && !m.published);
    free_children(); assert(pump() == NL_OK);
    assert(nl_bridge_mark_final_free(&m.b, m.c.actor.object) == 1);
    assert(pump() == NL_OK && nl_controller_resource_permit(&m.d));
    setup(); m.intrinsic_result = 0; assert(pump() == NL_OK);
    assert(pump() == NL_OK && !m.published);
    m.intrinsic_result = 1; assert(pump() == NL_OK && m.published == 1);
    setup(); assert(pump() == NL_OK);
    m.intrinsic_result = -2;
    assert(pump() != NL_OK && m.c.phase == NL_BUILDING);
    assert(!m.locks && !m.requests && !m.published);
    assert(!nl_controller_resource_permit(&m.d));
}
static void preparation(void) {
    setup(); m.fail_prepare = 1;
    assert(pump() == NL_CALLBACK_FAILED && !m.creates && !m.published);
    assert(pump() == NL_LATCHED && m.prepare == 1);
    assert(nl_controller_reprepare(&m.d));
    m.fail_prepare = 0; assert(pump() == NL_OK && m.creates == 4);
}
static void delayed_cleanup(void) {
    setup(); m.fail_create = 3; m.intrinsic_result = 0; m.add_intrinsic = 1;
    assert(pump() == NL_CONSTRUCTOR_FAILED && m.c.phase == NL_BUILDING);
    assert(!m.locks && !m.published && !nl_controller_resource_permit(&m.d));
    assert(pump() == NL_OK && !m.locks);
    m.intrinsic_result = -1;
    assert(pump() == NL_OK && m.c.phase == NL_DRAINING && m.c.child_count == 2);
    free_children(); assert(pump() == NL_OK);
    assert(nl_bridge_mark_final_free(&m.b, m.c.actor.object) == 1);
    assert(pump() == NL_OK && nl_controller_resource_permit(&m.d));
}
static void empty_failure(void) {
    setup(); m.in.gameplay_ready = 0;
    assert(pump() == NL_OK && !m.creates);
    m.in.gameplay_ready = 1; m.in.resource_barrier = 1;
    assert(pump() == NL_OK && !m.creates);
    m.in.resource_barrier = 0; m.fail_create = 1;
    assert(pump() == NL_CONSTRUCTOR_FAILED && m.c.phase == NL_QUIESCENT);
    assert(!nl_controller_resource_permit(&m.d) && !m.published);
    assert(pump() == NL_OK && nl_controller_resource_permit(&m.d));
    assert(pump() == NL_LATCHED && m.prepare == 1);
}
static void adopt_fixture(void) {
    setup();
    assert(nl_bridge_set_generation(&m.b, 3));
    activate();
    assert(m.c.generation == 4 && m.c.current_generation == 4 && m.b.generation == 4);
}
static void adoption(void) {
    static unsigned char before[sizeof(m)];
    NLController out, prior;
    NLControllerFunctions f;
    NLAddress published;
    unsigned n;
    adopt_fixture(); f = m.d.fn;
    memset(&out, 0, sizeof(out));
    memcpy(before, &m, sizeof(m));
    assert(nl_controller_adopt_active(&out, &m.c, &m.b, &f, m.c.actor.object));
    /* Includes callback counters, object memory, context and bridge. */
    assert(!memcmp(before, &m, sizeof(m)));
    assert(out.initialized == 1 && out.busy == 0 && out.last_generation == 4);
    assert(out.view_exposed == 1 && !out.withdrawal_attempted && !out.withdrawn);
    assert(!out.retirement_ack && !nl_controller_resource_permit(&out));
    assert(out.ctx == &m.c && out.bridge == &m.b);
    assert(nl_controller_pump(&out, &m.in) == NL_OK);
    assert(!memcmp(before, &m, sizeof(m))); /* ACTIVE pump does not recreate */
    for (n = 0; n < 22; ++n) {
        adopt_fixture(); f = m.d.fn; published = m.c.actor.object;
        switch (n) {
        case 0: published += 4; break;
        case 1: --m.c.child_count; break;
        case 2: ++m.c.actor.allocation; break;
        case 3: ++m.c.current_generation; break;
        case 4: m.c.pending_creations = 1; break;
        case 5: m.c.error = NL_CALLBACK_FAILED; break;
        case 6: m.c.withdrawn = 1; break;
        case 7: m.c.busy = 1; break;
        case 8: m.c.held = 1; break;
        case 9: m.c.parent_requested = 1; break;
        case 10: m.c.readiness = 0; break;
        case 11: m.c.resource_barrier = 1; break;
        case 12: m.c.intrinsics_validated = 0; break;
        case 13: ++m.c.canonical_p1.allocation; break;
        case 14: ++m.c.children[0].allocation; break;
        case 15: m.c.fn.delete_unlock = 0; break;
        case 16: f.withdraw_view = 0; break;
        case 17: m.c.phase = NL_QUIESCENT; break;
        case 18: m.c.visuals[1].owned = m.c.visuals[0].owned; break;
        case 19: m.b.allocations[1].state = NL_FREED; break;
        case 20: m.c.cleanup_error = NL_STALE; break;
        case 21: published ^= 0x80000000u; break; /* exact, not physical alias */
        default: assert(0);
        }
        memset(&out, 0xa5, sizeof(out)); out.initialized = 0;
        memcpy(&prior, &out, sizeof(out));
        memcpy(before, &m, sizeof(m));
        assert(!nl_controller_adopt_active(&out, &m.c, &m.b, &f, published));
        assert(!memcmp(&prior, &out, sizeof(out)));
        assert(!memcmp(before, &m, sizeof(m)));
    }
}
static void active_inventory(void) {
    unsigned validates;
    setup(); activate(); m.in.desired_active = 0; m.intrinsic_result = 0;
    assert(pump() == NL_OK && m.withdraw == 1);
    validates = m.validate;
    assert(pump() == NL_OK && m.validate == validates && !m.locks);
    ++m.in.completed_render;
    assert(pump() == NL_OK && m.validate == validates + 1 && !m.locks);
    assert(pump() == NL_OK && m.validate == validates + 2 && !m.locks);
    m.intrinsic_result = 1; m.add_intrinsic = 1;
    assert(pump() == NL_OK && m.c.phase == NL_DRAINING);
    assert(m.c.child_count == 4 && m.withdraw == 1 && m.locks == 1);
    free_children(); assert(pump() == NL_OK);
    assert(nl_bridge_mark_final_free(&m.b, m.c.actor.object) == 1);
    assert(pump() == NL_OK && m.d.retirement_ack);

    setup(); activate(); m.in.desired_active = 0;
    assert(pump() == NL_OK); ++m.in.completed_render;
    m.intrinsic_result = -1;
    assert(pump() == NL_CALLBACK_FAILED && !m.locks && !m.requests);
    validates = m.validate; m.intrinsic_result = 1;
    assert(pump() == NL_LATCHED && !m.locks && m.validate == validates && m.withdraw == 1);
}
static void finish_cancel(void) {
    uint32_t i;
    assert(m.c.phase == NL_DRAINING && m.c.failed_build_retirement);
    assert(m.c.error == NL_OK && m.d.fault == NL_OK && m.locks == 1);
    assert(pump() == NL_OK && !m.unlocks);
    for (i = 1; i < m.c.child_count; ++i)
        assert(nl_bridge_mark_final_free(&m.b, m.c.children[i].object) == 1);
    assert(pump() == NL_OK && !m.unlocks && !nl_controller_resource_permit(&m.d));
    assert(nl_bridge_mark_final_free(&m.b, m.c.children[0].object) == 1);
    m.c.pending_creations = 1;
    assert(pump() == NL_OK && !m.unlocks);
    m.c.pending_creations = 0;
    assert(pump() == NL_OK && m.unlocks == 1 && m.c.phase == NL_WAIT_PARENT_FREE);
    assert(pump() == NL_OK && !m.retired && !nl_controller_resource_permit(&m.d));
    assert(nl_bridge_mark_final_free(&m.b, m.c.actor.object) == 1);
    m.allow_ack = 0;
    assert(pump() == NL_OK && m.c.phase == NL_QUIESCENT);
    assert(!nl_controller_resource_permit(&m.d));
    m.allow_ack = 1;
    assert(pump() == NL_OK && nl_controller_resource_permit(&m.d));
    assert(!m.c.error && !m.c.cleanup_error && !m.d.fault && !m.published);
}
static void building_cancellation(void) {
    unsigned reason;
    for (reason = 0; reason < 5; ++reason) {
        NLObject canonical;
        uint32_t generation;
        setup();
        assert(pump() == NL_OK && m.creates == 4 && m.c.phase == NL_BUILDING);
        assert(!m.validate && !m.published);
        generation = m.c.generation; canonical = m.c.canonical_p1;
        switch (reason) {
        case 0: m.in.resource_barrier = 1; break;
        case 1: m.in.desired_active = 0; break;
        case 2:
            m.memory[0x6100 / 4] = 0x6100;
            nl_bridge_canonical_admitted(&m.b, 0x6100);
            assert(!m.b.fault);
            m.in.canonical_p1.object = m.b.canonical_object;
            m.in.canonical_p1.allocation = m.b.canonical_id;
            assert(nl_bridge_mark_final_free(&m.b, canonical.object) == 1);
            break;
        case 3: m.in.team_death = 1; m.in.death_epoch = 7; break;
        default: m.in.gameplay_ready = 0; break;
        }
        m.intrinsic_result = 0; m.add_intrinsic = 1;
        assert(pump() == NL_OK && m.c.phase == NL_BUILDING && m.withdraw == 1);
        assert(m.d.retiring && m.c.teardown_needed && !m.d.fault && !m.c.error);
        assert(!m.locks && !m.requests && !m.restart && !m.published);
        assert(pump() == NL_OK && !m.locks && !nl_controller_resource_permit(&m.d));
        /* Clearing a stop does not abandon an already-started cancellation. */
        if (reason == 1) m.in.desired_active = 1;
        m.intrinsic_result = 1; m.c.pending_creations = 1;
        assert(pump() == NL_OK && !m.locks && m.c.phase == NL_BUILDING);
        m.c.pending_creations = 0;
        assert(pump() == NL_OK && m.c.phase == NL_DRAINING && m.c.child_count == 4);
        assert(m.c.generation == generation && m.c.canonical_p1.object == canonical.object);
        finish_cancel();
        if (reason == 3) {
            assert(!m.restart);
            assert(pump() == NL_OK && m.restart == 1);
            assert(pump() == NL_OK && m.restart == 1 && m.prepare == 1);
        } else if (reason != 1 && reason != 2) {
            assert(pump() == NL_OK && m.prepare == 1);
        }
        m.in.resource_barrier = m.in.team_death = 0;
        m.in.desired_active = m.in.gameplay_ready = 1;
        assert(pump() == NL_OK && m.c.phase == NL_BUILDING);
        assert(m.c.generation == generation + 1 && m.prepare == 2 && m.creates == 8);
        assert(!m.c.error && !m.d.fault && !m.published);
        assert(pump() == NL_OK && m.c.phase == NL_ACTIVE && m.published == 1);
    }
}
static int fail_unpublish(void *u, NLContext *c) {
    (void)u; (void)c;
    return 0;
}
static void cancellation_faults(void) {
    unsigned validates;
    setup(); assert(pump() == NL_OK);
    m.in.resource_barrier = 1; m.intrinsic_result = -2;
    assert(pump() == NL_CALLBACK_FAILED && m.c.phase == NL_BUILDING);
    assert(m.c.error == NL_CALLBACK_FAILED && m.d.fault == NL_CALLBACK_FAILED);
    assert(!m.locks && !m.requests && !m.published && !nl_controller_resource_permit(&m.d));
    validates = m.validate; m.intrinsic_result = 1;
    assert(pump() == NL_LATCHED && m.validate == validates && !m.locks);
    assert(!nl_controller_reprepare(&m.d));
    setup(); assert(pump() == NL_OK);
    m.in.desired_active = 0; m.intrinsic_result = -1;
    assert(pump() == NL_CALLBACK_FAILED && m.c.phase == NL_DRAINING);
    assert(m.c.error == NL_CALLBACK_FAILED && m.d.fault == NL_CALLBACK_FAILED);
    free_children(); assert(pump() == NL_OK);
    assert(nl_bridge_mark_final_free(&m.b, m.c.actor.object) == 1);
    assert(pump() == NL_OK && m.d.retirement_ack);
    m.in.desired_active = 1;
    assert(pump() == NL_LATCHED && m.prepare == 1);
    setup(); assert(pump() == NL_OK);
    m.c.error = NL_CONSTRUCTOR_FAILED; m.c.teardown_needed = 1;
    m.in.resource_barrier = 1;
    assert(cancel_build(&m.c) == NL_LATCHED && m.c.error == NL_CONSTRUCTOR_FAILED);
    assert(pump() == NL_OK && m.c.phase == NL_DRAINING);
    assert(m.d.fault == NL_CONSTRUCTOR_FAILED && m.c.error == NL_CONSTRUCTOR_FAILED);
    free_children(); assert(pump() == NL_OK);
    assert(nl_bridge_mark_final_free(&m.b, m.c.actor.object) == 1);
    assert(pump() == NL_OK && m.d.retirement_ack);
    m.in.resource_barrier = 0;
    assert(pump() == NL_LATCHED && m.prepare == 1);
    setup(); assert(pump() == NL_OK);
    m.in.resource_barrier = 1;
    ++m.c.visuals[0].owned.allocation;
    assert(pump() == NL_STALE && !m.locks && !m.requests && !m.published);
    assert(m.c.error == NL_STALE && !nl_controller_resource_permit(&m.d));
    assert(pump() == NL_LATCHED && !m.locks);

    setup(); assert(pump() == NL_OK);
    m.in.resource_barrier = 1; m.c.fn.unpublish_actor = fail_unpublish;
    assert(pump() == NL_CALLBACK_FAILED && m.c.cleanup_error == NL_CALLBACK_FAILED);
    assert(m.locks == 1 && m.requests == 4 && !m.unlocks);
    validates = m.validate;
    assert(pump() == NL_LATCHED && m.validate == validates);
    assert(m.locks == 1 && m.requests == 4 && !nl_controller_resource_permit(&m.d));
}
/* Finalization registers the child before the next controller invocation, but
 * only the inventory callback learns that this exact child belongs to P2. */
static NLObject complete_child(void) {
    NLObject child = {m.next, 0};
    assert(m.c.pending_creations == 1);
    m.next += 0x100;
    m.memory[child.object / 4] = child.object;
    child.allocation = nl_bridge_new_allocation(&m.b, child.object);
    assert(child.allocation);
    m.unlisted_child = child;
    m.c.pending_creations = 0;
    return child;
}
static void finish_inventory_retirement(NLObject late) {
    uint32_t i;
    assert(m.c.phase == NL_DRAINING && m.locks == 1 && !m.unlocks);
    assert(!nl_controller_resource_permit(&m.d));
    for (i = 0; i < m.c.child_count; ++i) {
        NLObject child = m.c.children[i];
        if (child.allocation != late.allocation)
            assert(nl_bridge_mark_final_free(&m.b, child.object) == 1);
    }
    m.allow_ack = 0;
    assert(pump() == NL_OK);
    if (late.allocation && m.unlocks) {
        /* Complete the old path to prove the externally visible failure. */
        assert(nl_bridge_mark_final_free(&m.b, m.c.actor.object) == 1);
        assert(pump() == NL_OK && !nl_controller_resource_permit(&m.d));
        m.allow_ack = 1;
        assert(pump() == NL_OK);
        fprintf(stderr, "stale inventory: enumerations=%u, unlocks=%u, permit=%d, late child live=%d\n",
                m.validate, m.unlocks, nl_controller_resource_permit(&m.d),
                nl_bridge_lifetime(&m.b, late.object, late.allocation) == NL_LIVE);
        assert(!m.unlocks);
    }
    if (late.allocation) {
        assert(!m.unlocks && !nl_controller_resource_permit(&m.d));
        assert(m.memory[(late.object + 4) / 4] & NL_PENDING_DELETE);
        assert(m.requests == 5); /* parent, three visuals, exact late child */
        assert(nl_bridge_mark_final_free(&m.b, late.object) == 1);
        assert(pump() == NL_OK);
    }
    assert(m.unlocks == 1 && m.c.phase == NL_WAIT_PARENT_FREE);
    assert(!m.retired && !nl_controller_resource_permit(&m.d));
    assert(nl_bridge_mark_final_free(&m.b, m.c.actor.object) == 1);
    assert(pump() == NL_OK && m.retired == 1);
    assert(!nl_controller_resource_permit(&m.d));
    m.allow_ack = 1;
    assert(pump() == NL_OK && nl_controller_resource_permit(&m.d));
    assert(m.retired == 2 && !m.restart);
    assert(pump() == NL_OK && m.locks == 1 && m.unlocks == 1 && m.retired == 2);
}
enum { BEFORE_CANCEL, WHILE_CANCEL_PENDING, FIRST_INVENTORY_IN_CLEANUP };
static void building_inventory_settlement(int timing) {
    NLObject late = {0};
    setup();
    assert(pump() == NL_OK && m.c.phase == NL_BUILDING);
    m.c.pending_creations = 1;
    if (timing != FIRST_INVENTORY_IN_CLEANUP)
        assert(pump() == NL_OK && m.c.phase == NL_BUILDING && m.validate == 1);
    if (timing == BEFORE_CANCEL) late = complete_child();

    m.in.resource_barrier = 1;
    assert(pump() == NL_OK && m.withdraw == 1);
    if (timing != BEFORE_CANCEL) {
        assert(m.c.phase == NL_BUILDING && !m.locks && !m.requests);
        if (timing == FIRST_INVENTORY_IN_CLEANUP) assert(m.validate == 1);
        assert(!nl_controller_resource_permit(&m.d));
        late = complete_child();
        assert(pump() == NL_OK);
    }
    finish_inventory_retirement(late);
}
static void active_inventory_settlement(int has_late_child) {
    NLObject late = {0};
    unsigned early_lock;
    setup(); activate();
    m.in.resource_barrier = 1;
    assert(pump() == NL_OK && m.withdraw == 1 && !m.locks);
    m.c.pending_creations = 1;
    ++m.in.completed_render;
    assert(pump() == NL_OK);
    early_lock = m.locks;
    if (early_lock)
        fprintf(stderr, "early ACTIVE retirement: pending=%u, locks=%u, bank READY=%u\n",
                m.c.pending_creations, m.locks, m.memory[(m.b.config.survival_bank + 16) / 4]);
    else {
        assert(m.c.phase == NL_ACTIVE && !m.requests && !nl_controller_resource_permit(&m.d));
        assert(m.memory[(m.b.config.survival_bank + 16) / 4] == 1);
    }
    if (has_late_child) late = complete_child();
    else m.c.pending_creations = 0;
    if (!early_lock) assert(pump() == NL_OK);
    finish_inventory_retirement(late);
    assert(!early_lock);
}
static void travel_bank(uint32_t hp, uint32_t grip) {
    m.memory[(m.b.config.survival_bank + 8) / 4] = hp;
    m.memory[(m.b.config.survival_bank + 12) / 4] = grip;
}
static void assert_travel_bank(uint32_t hp, uint32_t grip) {
    assert(m.memory[(m.b.config.survival_bank + 8) / 4] == hp);
    assert(m.memory[(m.b.config.survival_bank + 12) / 4] == grip);
}
static void travel_inputs(int barrier, int ready) {
    m.in.resource_barrier = barrier;
    m.in.desired_active = !barrier;
    m.in.gameplay_ready = ready;
}
static void activate_for_travel(void) {
    setup();
    m.travel_enabled = 1; /* Use the opt-in pump from the first tick with episode=0. */
    activate();
    m.episode = 1;
}
static void spawn_after_travel(float max_hp, float max_grip, uint32_t grip) {
    activate_for_travel();
    travel_bank(0x41700000u, grip); /* HP 15 */
    travel_inputs(1, 0);
    drain();
    assert(nl_controller_resource_permit(&m.d));
    m.max_hp = max_hp;
    m.max_grip = max_grip;
    m.withdraw = m.locks = m.unlocks = m.requests = m.retired = m.published = 0;
    travel_inputs(0, 1);
    assert(pump() == NL_OK && m.c.phase == NL_BUILDING && m.creates == 8);
    assert(!m.travel.vitals.hp_bits && !m.travel.vitals.grip_bits);
}
static void provisional_travel(void) {
    spawn_after_travel(100.0f, 100.0f, 0x41a00000u);
    assert_travel_bank(0x41700000u, 0x41a00000u);
}
static void travel_uninterrupted(void) {
    static const struct {
        float max_hp, max_grip;
        uint32_t grip, expected_hp, expected_grip;
    } cases[] = {
        {100.0f, 100.0f, 0x41a00000u, 0x41700000u, 0x41a00000u}, /* unchanged */
        {150.0f, 150.0f, 0x41a00000u, 0x41700000u, 0x41a00000u}, /* raised maxima */
        {10.0f, 150.0f, 0x41a00000u, 0x41200000u, 0x41a00000u}, /* clamp HP only */
        {150.0f, 5.0f, 0x41a00000u, 0x41700000u, 0x40a00000u}, /* clamp grip only */
        {150.0f, 150.0f, 0, 0x41700000u, 0}, /* preserve zero grip */
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        spawn_after_travel(cases[i].max_hp, cases[i].max_grip, cases[i].grip);
        assert_travel_bank(cases[i].expected_hp, cases[i].expected_grip);
        assert(pump() == NL_OK && m.c.phase == NL_ACTIVE && m.published == 1);
        assert(m.creates == 8 && !m.restart);
    }
}
static void travel_active_settlement(int has_late_child) {
    NLObject late = {0};
    uint32_t old_generation;
    activate_for_travel();
    old_generation = m.c.generation;
    travel_bank(0x41700000u, 0x41a00000u); /* HP 15, grip 20 on withdrawal */
    travel_inputs(1, 0);
    assert(pump() == NL_OK && m.withdraw == 1 && !m.locks);
    m.c.pending_creations = 1;
    ++m.in.completed_render;
    assert(pump() == NL_OK && m.c.phase == NL_ACTIVE && !m.locks);
    assert(!m.travel.vitals.hp_bits && !m.travel.vitals.grip_bits);
    assert(m.memory[(m.b.config.survival_bank + 16) / 4] == 1);
    travel_bank(0x41400000u, 0x40a00000u); /* HP 12, grip 5 at settlement */
    if (has_late_child) late = complete_child();
    else m.c.pending_creations = 0;
    assert(pump() == NL_OK && m.c.phase == NL_DRAINING);
    finish_inventory_retirement(late);
    m.published = 0;
    travel_inputs(0, 1);
    assert(pump() == NL_OK && m.c.phase == NL_BUILDING && m.c.generation == old_generation + 1);
    assert_travel_bank(0x41400000u, 0x40a00000u);
    assert(pump() == NL_OK && m.c.phase == NL_ACTIVE && m.creates == 8);
}
static void travel_barrier_order(int readiness_first) {
    NLObject late;
    uint32_t generation;
    setup(); m.travel_enabled = 1;
    activate();
    generation = m.c.generation;
    travel_bank(0x41700000u, 0x41a00000u);
    if (readiness_first) {
        travel_inputs(0, 0);
        assert(pump() == NL_OK && m.withdraw == 1 && !m.locks);
        assert(!m.travel.episode && !m.travel.vitals.hp_bits);
    }
    m.episode = 1;
    travel_inputs(1, 0);
    m.c.pending_creations = 1;
    assert(pump() == NL_OK && m.c.phase == NL_ACTIVE && m.withdraw == 1 && !m.locks);
    ++m.in.completed_render;
    assert(pump() == NL_OK && m.c.phase == NL_ACTIVE && !m.locks);
    assert(!m.travel.vitals.hp_bits && !m.travel.vitals.grip_bits);
    assert(m.memory[(m.b.config.survival_bank + 16) / 4] == 1);
    travel_bank(0x41400000u, 0x40a00000u); /* HP 12, grip 5 at the final sample */
    late = complete_child();
    if (!readiness_first) travel_inputs(0, 1); /* barrier dips at the safe point */
    assert(pump() == NL_OK && m.c.phase == NL_DRAINING);
    if (!readiness_first) travel_inputs(0, 0);
    finish_inventory_retirement(late);
    travel_inputs(0, 1);
    m.published = 0;
    assert(pump() == NL_OK && m.c.phase == NL_BUILDING && m.c.generation == generation + 1);
    assert_travel_bank(0x41400000u, 0x40a00000u);
    assert(pump() == NL_OK && m.c.phase == NL_ACTIVE && m.creates == 8);
}
static void readiness_only(void) {
    setup(); m.travel_enabled = 1;
    activate();
    travel_bank(0x41700000u, 0x41a00000u);
    travel_inputs(0, 0);
    assert(pump() == NL_OK && m.withdraw == 1 && !m.locks);
    ++m.in.completed_render;
    assert(pump() == NL_OK && m.c.phase == NL_DRAINING);
    finish_inventory_retirement((NLObject){0});
    m.published = 0;
    travel_inputs(0, 1);
    assert(pump() == NL_OK && m.c.phase == NL_BUILDING && m.creates == 8);
    assert_travel_bank(0x42c80000u, 0x42c80000u); /* ordinary creation, no trip */
    assert(pump() == NL_OK && m.c.phase == NL_ACTIVE && !m.restart);
}
static void travel_ineligible_withdrawal(void) {
    enum { DISABLED_FIRST, DISABLED_LATER, UNAUTHORIZED_BARRIER, P1_EXIT, P1_CHANGED, AFTER_DELETE };
    unsigned reason;
    for (reason = DISABLED_FIRST; reason <= AFTER_DELETE; ++reason) {
        setup(); m.travel_enabled = 1;
        activate();
        travel_bank(0x41700000u, 0x41a00000u);
        travel_inputs(0, 0);
        if (reason == DISABLED_FIRST) m.in.desired_active = 0;
        assert(pump() == NL_OK && m.withdraw == 1 && !m.locks);
        if (reason == DISABLED_LATER) m.in.desired_active = 0;
        if (reason == UNAUTHORIZED_BARRIER) travel_inputs(1, 0);
        if (reason == P1_EXIT) m.in.p1_transition = 1;
        if (reason == P1_CHANGED) {
            NLObject old = m.in.canonical_p1;
            m.memory[0x6100 / 4] = 0x6100;
            nl_bridge_canonical_admitted(&m.b, 0x6100);
            assert(!m.b.fault && nl_bridge_mark_final_free(&m.b, old.object) == 1);
            m.in.canonical_p1 = (NLObject){m.b.canonical_object, m.b.canonical_id};
        }
        if (reason == AFTER_DELETE) ++m.in.completed_render;
        assert(pump() == NL_OK);
        m.in.p1_transition = 0;
        m.episode = 1;
        travel_inputs(1, 0);
        ++m.in.completed_render;
        assert(pump() == NL_OK && m.c.phase == NL_DRAINING);
        assert(!m.travel.vitals.hp_bits && !m.travel.vitals.grip_bits);
        finish_inventory_retirement((NLObject){0});
        travel_inputs(0, 1);
        assert(pump() == NL_OK && m.c.phase == NL_QUIESCENT && m.creates == 4);
    }
}
static void assert_vitals_unavailable(const NLActiveP2VitalsBinding *binding) {
    NLActiveP2Vitals sample = {1, 2, 3, 4};
    assert(!nl_bridge_read_active_p2_vitals(&m.b, &m.c, binding, &sample));
    assert(sample.hp_bits == 1 && sample.hp_max_bits == 2 &&
           sample.grip_bits == 3 && sample.grip_max_bits == 4);
}
static void travel_interrupted(int barrier, int revoke) {
    NLObject late;
    uint32_t provisional_generation, validates;
    provisional_travel();
    const uint32_t max_bits = 0x42c80000u; /* 100 */
    const NLActiveP2VitalsBinding provisional = {m.c.actor, m.c.generation, max_bits, max_bits};
    const NLAddress view = m.b.config.view;
    const NLAddress bank = m.b.config.survival_bank;
    m.memory[(view + 0x140) / 4] = m.c.canonical_p1.object;
    assert_vitals_unavailable(&provisional);
    provisional_generation = m.c.generation;
    m.c.pending_creations = 1;
    validates = m.validate;
    assert(pump() == NL_OK && m.c.phase == NL_BUILDING && m.validate == validates + 1);
    assert(!m.locks && !m.published); /* complete discovery, but still pending */
    travel_inputs(barrier, 0);
    m.intrinsic_result = 0;
    assert(pump() == NL_OK && m.c.phase == NL_BUILDING && m.withdraw == 1 && !m.locks);
    assert_vitals_unavailable(&provisional);
    assert(!m.travel.vitals.hp_bits && !m.travel.vitals.grip_bits);
    travel_bank(0x41200000u, 0x41000000u); /* HP 10, grip 8 while inventory pending */
    m.intrinsic_result = 1;
    assert(pump() == NL_OK && m.c.phase == NL_BUILDING && !m.locks);
    assert(!m.travel.vitals.hp_bits && !m.travel.vitals.grip_bits);
    if (revoke) {
        m.episode = 0; /* revocation must not bypass common fresh inventory */
        assert(pump() == NL_OK && m.c.phase == NL_BUILDING && !m.locks);
    }
    late = complete_child();
    travel_bank(0x41400000u, 0x40a00000u); /* HP 12, grip 5 at cancellation */
    if (!barrier) travel_inputs(0, 1); /* readiness may recover before the drain */
    assert(pump() == NL_OK && m.c.phase == NL_DRAINING);
    assert(m.c.generation == provisional_generation && !m.published);
    if (revoke) assert(!m.travel.vitals.hp_bits && !m.travel.vitals.grip_bits);
    travel_inputs(0, 0);
    finish_inventory_retirement(late);
    travel_bank(0, 0x7f800000u); /* Invalidated old storage is no longer a source. */
    travel_inputs(0, 1);
    assert(pump() == NL_OK);
    if (revoke) {
        assert(m.c.phase == NL_QUIESCENT && m.creates == 8 && !m.published);
        return;
    }
    assert(m.c.phase == NL_BUILDING && m.creates == 12);
    assert(m.c.generation == provisional_generation + 1 && m.episode == 1);
    assert_travel_bank(0x41400000u, 0x40a00000u);
    assert(pump() == NL_OK && m.c.phase == NL_ACTIVE && m.creates == 12 && m.published == 1);
    assert(!m.restart && !m.d.handled_death);

    const NLActiveP2VitalsBinding active = {m.c.actor, m.c.generation, max_bits, max_bits};
    NLActiveP2Vitals sample;
    assert_vitals_unavailable(&provisional);
    assert(nl_bridge_read_active_p2_vitals(&m.b, &m.c, &active, &sample));
    assert(sample.hp_bits == 0x41400000u && sample.grip_bits == 0x40a00000u);
    assert(sample.hp_max_bits == max_bits && sample.grip_max_bits == max_bits);
    travel_bank(0x41400000u, 0x80000000u);
    assert(nl_bridge_read_active_p2_vitals(&m.b, &m.c, &active, &sample));
    assert(sample.hp_bits == 0x41400000u && sample.grip_bits == 0x80000000u);
    m.memory[(bank + 16) / 4] = 0;
    assert_vitals_unavailable(&active);
}
static void travel_blocked(void) {
    unsigned reason;
    for (reason = 0; reason < 7; ++reason) {
        provisional_travel();
        travel_inputs(1, 0);
        if (reason == 0) m.episode = 0; /* explicit revoke hidden by a barrier */
        if (reason == 1) m.in.resource_barrier = 0; /* desired=0 outside barrier */
        if (reason == 2) travel_bank(0x41700000u, 0xbf800000u);
        if (reason == 3) m.memory[(m.b.config.survival_bank + 16) / 4] = 0;
        if (reason == 4) {
            /* Even successful withdrawal cannot make an exposed build eligible. */
            m.d.view_exposed = 1;
            m.memory[(m.b.config.view + 0x144) / 4] = m.c.actor.object;
            assert(pump() == NL_OK && m.c.phase == NL_BUILDING && !m.locks);
            ++m.in.completed_render;
        }
        if (reason == 5) {
            NLObject old = m.in.canonical_p1;
            m.memory[0x6100 / 4] = 0x6100;
            nl_bridge_canonical_admitted(&m.b, 0x6100);
            assert(!m.b.fault && nl_bridge_mark_final_free(&m.b, old.object) == 1);
            m.in.canonical_p1 = (NLObject){m.b.canonical_object, m.b.canonical_id};
        }
        if (reason == 6) m.memory[(m.b.config.charge_bank + 8) / 4] = 0;
        assert(pump() == NL_OK && m.c.phase == NL_DRAINING);
        assert(!m.travel.vitals.hp_bits && !m.travel.vitals.grip_bits);
        finish_cancel();
        travel_inputs(0, 1);
        assert(pump() == NL_OK && m.c.phase == NL_QUIESCENT && m.creates == 8);
        assert(!m.restart && !m.d.handled_death);
    }
}
static void travel_death_or_exit(void) {
    unsigned exiting;
    for (exiting = 0; exiting < 2; ++exiting) {
        provisional_travel();
        /* Even with ready=desired=1, P1 exit must not commit or spawn. */
        m.in.p1_transition = exiting;
        m.in.team_death = !exiting;
        m.in.death_epoch = 37;
        assert(pump() == NL_OK && m.c.phase == NL_DRAINING && !m.published);
        assert(!m.travel.vitals.hp_bits && !m.travel.vitals.grip_bits);
        finish_cancel();
        assert(pump() == NL_OK && m.c.phase == NL_QUIESCENT && m.restart == !exiting);
        m.in.team_death = m.in.p1_transition = m.episode = 0;
        assert(pump() == NL_OK && m.c.phase == NL_BUILDING);
        assert_travel_bank(0x42c80000u, 0x42c80000u); /* no carry into fresh start */
    }
}
static void travel_active_exit(void) {
    setup();
    activate();
    m.in.p1_transition = 1;
    assert(pump() == NL_OK && m.c.phase == NL_ACTIVE && !m.withdraw);
    assert(m.memory[(m.b.config.view + 0x144) / 4] == m.c.actor.object);

    for (int persistent = 0; persistent <= 1; ++persistent) {
        setup();
        m.travel_enabled = 1;
        m.in.completed_render = 9;
        activate();
        const NLObject actor = m.c.actor, p1 = m.c.canonical_p1;
        const NLAddress view = m.b.config.view + 0x144;
        const unsigned validates = m.validate, creates = m.creates;
        assert(m.in.desired_active && m.in.gameplay_ready && !m.in.resource_barrier &&
               !m.in.team_death && m.memory[view / 4] == actor.object);
        travel_bank(0x41700000u, 0x41a00000u); /* 15 HP / 20 grip */
        m.in.p1_transition = 1;
        assert(pump() == NL_OK && m.c.phase == NL_ACTIVE && m.withdraw == 1);
        assert(!m.memory[view / 4] && m.d.retiring && m.d.withdrawn_render == 9);

        m.in.p1_transition = persistent;
        assert(pump() == NL_OK && m.c.phase == NL_ACTIVE && m.withdraw == 1 &&
               m.validate == validates && !m.locks && !nl_controller_resource_permit(&m.d));
        ++m.in.completed_render;
        m.c.pending_creations = 1;
        assert(pump() == NL_OK && m.c.phase == NL_ACTIVE && m.validate == validates + 1 &&
               !m.locks && !nl_controller_resource_permit(&m.d));
        const NLObject late = complete_child();
        assert(pump() == NL_OK && m.c.phase == NL_DRAINING && m.c.child_count == 4);
        assert(!m.travel.vitals.hp_bits && !m.travel.vitals.grip_bits);
        m.in.gameplay_ready = 0;
        finish_inventory_retirement(late);
        assert(m.c.phase == NL_QUIESCENT && m.creates == creates && !m.memory[view / 4]);
        assert(nl_bridge_lifetime(&m.b, p1.object, p1.allocation) == NL_LIVE);

        if (persistent) {
            m.in.gameplay_ready = 1;
            assert(pump() == NL_OK && m.c.phase == NL_QUIESCENT && m.creates == creates);
            m.in.gameplay_ready = 0;
            m.in.p1_transition = 0;
        }
        assert(pump() == NL_OK && m.c.phase == NL_QUIESCENT && m.creates == creates);
        m.in.gameplay_ready = 1;
        m.published = 0;
        assert(pump() == NL_OK && m.c.phase == NL_BUILDING && m.creates == creates + 4 &&
               m.c.actor.allocation != actor.allocation && !m.memory[view / 4]);
        assert_travel_bank(0x42c80000u, 0x42c80000u); /* Fresh 100/100, no carry. */
        assert(pump() == NL_OK && m.c.phase == NL_ACTIVE && m.published == 1);
        assert(m.memory[view / 4] == m.c.actor.object && m.withdraw == 1 &&
               !m.d.pending_death && !m.d.handled_death && !m.restart);
    }
}
static void travel_failed_inventory(void) {
    provisional_travel();
    travel_inputs(1, 0);
    m.intrinsic_result = -1; /* complete inventory, but not a normal cancellation */
    assert(pump() == NL_CALLBACK_FAILED && m.c.error && m.d.fault);
    assert(m.c.phase == NL_DRAINING && !m.travel.vitals.hp_bits && !m.travel.vitals.grip_bits);
}
int main(int argc, char **argv) {
    assert(argc == 2);
    if (!strcmp(argv[1], "normal")) normal();
    else if (!strcmp(argv[1], "death")) death();
    else if (!strcmp(argv[1], "replacement")) replacement();
    else if (!strcmp(argv[1], "failed-visual")) failed_visual();
    else if (!strcmp(argv[1], "unknown")) unknown();
    else if (!strcmp(argv[1], "intrinsics")) intrinsics();
    else if (!strcmp(argv[1], "preparation")) preparation();
    else if (!strcmp(argv[1], "delayed-cleanup")) delayed_cleanup();
    else if (!strcmp(argv[1], "empty-failure")) empty_failure();
    else if (!strcmp(argv[1], "adoption")) adoption();
    else if (!strcmp(argv[1], "active-inventory")) active_inventory();
    else if (!strcmp(argv[1], "building-cancellation")) building_cancellation();
    else if (!strcmp(argv[1], "cancellation-faults")) cancellation_faults();
    else if (!strcmp(argv[1], "inventory-settles-before-cancel"))
        building_inventory_settlement(BEFORE_CANCEL);
    else if (!strcmp(argv[1], "inventory-settles-after-cancel"))
        building_inventory_settlement(WHILE_CANCEL_PENDING);
    else if (!strcmp(argv[1], "inventory-settles-during-cleanup"))
        building_inventory_settlement(FIRST_INVENTORY_IN_CLEANUP);
    else if (!strcmp(argv[1], "active-inventory-settles-with-child")) active_inventory_settlement(1);
    else if (!strcmp(argv[1], "active-inventory-settles-without-child")) active_inventory_settlement(0);
    else if (!strcmp(argv[1], "travel-uninterrupted")) travel_uninterrupted();
    else if (!strcmp(argv[1], "travel-active-settlement")) {
        travel_active_settlement(0);
        travel_active_settlement(1);
    }
    else if (!strcmp(argv[1], "travel-readiness-before-barrier")) travel_barrier_order(1);
    else if (!strcmp(argv[1], "travel-barrier-dips-at-capture")) travel_barrier_order(0);
    else if (!strcmp(argv[1], "travel-readiness-only")) readiness_only();
    else if (!strcmp(argv[1], "travel-ineligible-withdrawal")) travel_ineligible_withdrawal();
    else if (!strcmp(argv[1], "travel-second-barrier")) travel_interrupted(1, 0);
    else if (!strcmp(argv[1], "travel-readiness-loss")) travel_interrupted(0, 0);
    else if (!strcmp(argv[1], "travel-revoke-with-pending-child")) travel_interrupted(1, 1);
    else if (!strcmp(argv[1], "travel-blocked")) travel_blocked();
    else if (!strcmp(argv[1], "travel-death-or-exit")) travel_death_or_exit();
    else if (!strcmp(argv[1], "travel-active-exit")) travel_active_exit();
    else if (!strcmp(argv[1], "travel-failed-inventory")) travel_failed_inventory();
    else assert(0);
    puts("ok"); return 0;
}
