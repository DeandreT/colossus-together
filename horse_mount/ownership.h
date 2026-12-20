/* Authored, game-independent mount-ownership admission and lifecycle state.
 * No game addresses, native memory writes, hooks, allocation or timers. */
#ifndef COOP_HORSE_MOUNT_OWNERSHIP_H
#define COOP_HORSE_MOUNT_OWNERSHIP_H

#include "../native_lifecycle/lifecycle.h"

typedef enum {
    HM_PHASE_NONE = 0,
    HM_PHASE_PREPARED = 1,
    HM_PHASE_AUTHORIZED = 2,
    HM_PHASE_MUTATING = 3,
    HM_PHASE_COMMITTED = 4
} HMPhase;

typedef enum {
    HM_REASON_OK = 0,
    HM_REASON_INVALID_ARGUMENT,
    HM_REASON_NOT_INITIALIZED,
    HM_REASON_ALREADY_ARMED,
    HM_REASON_NOT_ARMED,
    HM_REASON_REENTRANT_APPLY,
    HM_REASON_APPLY_CONSUMED,
    HM_REASON_CONTRACT_MISMATCH,
    HM_REASON_NOT_MOUNT,
    HM_REASON_OTHER_TARGET,
    HM_REASON_FORCED_MOUNT,
    HM_REASON_FOREIGN_HORSE_TARGET,
    HM_REASON_UNPUBLISHED_LIFECYCLE,
    HM_REASON_INVALID_WORLD,
    HM_REASON_RESERVATION_BLOCKED,
    HM_REASON_HORSE_NOT_IDLE,
    HM_REASON_ACTOR_NOT_READY,
    HM_REASON_TICKET_HELD,
    HM_REASON_REGISTRY_MISMATCH,
    HM_REASON_DEAD_OWNER_NOT_FREED,
    HM_REASON_OUTSIDE_PROFILE,
    HM_REASON_STALE_TICKET,
    HM_REASON_WRONG_PHASE,
    HM_REASON_SERIAL_EXHAUSTED,
    HM_REASON_NOT_RECIPROCAL,
    HM_REASON_NOT_DRAINED,
    HM_REASON_EDGES_NOT_CLEAR,
    HM_REASON_UNPROVEN_ABORT,
    HM_REASON_UNTICKETED_MOUNT,
    HM_REASON_NEW_P2_RIDING,
    HM_REASON_PREPARED_WITH_RIDER,
    HM_REASON_UNRETIRED_RIDER,
    HM_REASON_NON_REBINDABLE_ACTIVE,
    HM_REASON_EPOCH_REGRESSION,
    HM_REASON_SAME_IDENTITY
} HMReason;

typedef enum {
    HM_ATTEMPT_NON_MOUNT = 0,
    HM_ATTEMPT_NATURAL_MOUNT = 1,
    HM_ATTEMPT_FORCED_MOUNT = 2
} HMAttemptKind;

typedef enum {
    HM_CLASS_PASS_THROUGH = 0,
    HM_CLASS_DENY = 1,
    HM_CLASS_MOUNT_CANDIDATE = 2
} HMClassification;

typedef enum {
    HM_DECISION_PASS_THROUGH = 0,
    HM_DECISION_DENY = 1,
    HM_DECISION_RESERVED = 2
} HMDecision;

typedef enum {
    HM_SEEN_INVALID = 0,
    HM_SEEN_IDLE,
    HM_SEEN_BUSY,
    HM_SEEN_PREPARED,
    HM_SEEN_MUTATING,
    HM_SEEN_COMMITTED,
    HM_SEEN_MOUNTED,
    HM_SEEN_EXTERNAL_OWNED,
    HM_SEEN_DETACHED,
    HM_SEEN_STALE,
    HM_SEEN_CANCELLED,
    HM_SEEN_UNTICKETED_MOUNT
} HMSeen;

typedef enum {
    HM_PUBLISH_REFUSED = 0,
    HM_PUBLISH_CLEARED = 1,
    HM_PUBLISH_REBOUND = 2
} HMPublishResult;

/* Coherent generation and exact allocation identities. Deliberately excludes
 * view-active and withdrawn flags so P1 tickets survive P2 withdrawal and
 * pre-ACTIVE publication remains current once P2 activates. Withdrawn/solo
 * snapshots must retain the published P2 identity until replacement publish. */
typedef struct {
    uint32_t generation;
    uint32_t context_generation;
    uint32_t current_generation;
    uint32_t canonical_generation;
    NLObject p1;
    NLObject p2;
    NLObject horse;
} HMIdentity;

/* Caller-supplied serialized snapshot from verified lifecycle and native
 * relationship authority. Addresses must use one consistent canonical form.
 * Independent riding flags (p1_riding, p2_riding) live here once so arming,
 * reservation, authorization, observation, release, publication and invariant
 * all evaluate one coherent world snapshot. */
typedef struct {
    HMIdentity id;
    NLLifetime p1_lifetime;
    NLLifetime p2_lifetime;
    NLLifetime horse_lifetime;
    /* Actor address currently controlled by the horse; equals id.horse.object
     * when idle/self-controlled. */
    NLAddress horse_controlled_actor;
    uint8_t canonical_verified;
    uint8_t active;
    uint8_t withdrawn;
    uint8_t fault;
    uint8_t p1_mounted;
    uint8_t p2_mounted;
    uint8_t p1_self_controlled;
    uint8_t p2_self_controlled;
    uint8_t p1_riding;
    uint8_t p2_riding;
    /* Nonzero if caller observed any rider outside P1/P2 on the horse. */
    uint8_t foreign_rider_observed;
} HMWorld;

/* Mirror of the five-word horse registry. committed is a nonzero flag, not a
 * pointer. This library never dereferences or writes game memory directly. */
typedef struct {
    NLAddress p1;
    NLAddress p2;
    NLAddress horse;
    NLAddress pending_owner;
    uint32_t committed;
} HMRegistry;

typedef struct {
    HMIdentity identity;
    NLObject actor;
    NLObject horse;
    uint32_t serial;
} HMTicket;

/* Caller-decoded mount transition candidate at a reviewed pre-mutation site. */
typedef struct {
    HMAttemptKind kind;
    NLObject actor;
    NLAddress target_horse;
    uint8_t call_contract_ok;
    uint8_t target_kind_is_mount;
    uint8_t route_valid;
    uint8_t profile_verified;
} HMAttempt;

/* Drain and external-ownership evidence at a serialized pump boundary.
 * Riding state comes solely from HMWorld. No timeout fields: uncommitted
 * MUTATING release requires explicit uncommitted_abort_proven alongside clear
 * links and drained queues. */
typedef struct {
    uint8_t p1_edges_clear;
    uint8_t p2_edges_clear;
    uint8_t queues_drained;
    uint8_t uncommitted_abort_proven;
    /* Nonzero matching ticket serial when an external detach owner (such as a
     * mounted-retirement controller) currently owns detach acknowledgement. */
    uint32_t external_detach_serial;
} HMEvidence;

typedef struct {
    uint8_t old_lifecycle_drained;
    uint8_t p1_edges_clear;
} HMPublishEvidence;

/* Zero-initialize once before hm_init. Single serialized game-thread owner. */
typedef struct {
    HMRegistry registry;
    HMIdentity published_id;
    HMTicket ticket;
    NLAddress published_horse;
    uint32_t serial;
    HMPhase phase;
    uint8_t initialized;
    uint8_t published;
    uint8_t has_ticket;
    uint8_t in_apply;
    uint8_t block_p1_reserve;
    uint8_t block_p2_reserve;
} HMCoordinator;

/* One-time initialization of a zero-initialized coordinator. Refuses reinit. */
int hm_init(HMCoordinator *c);

/* Initial publication for a valid, idle two-player generation. */
int hm_arm(HMCoordinator *c, const HMWorld *world, HMReason *reason);

/* Optional external reservation fence (e.g. block P2 during P2 retirement). */
int hm_set_reservation_fence(HMCoordinator *c, uint8_t block_p1, uint8_t block_p2);

int hm_world_valid(const HMWorld *world);
int hm_world_solo_valid(const HMWorld *world);
int hm_world_spawn_valid(const HMWorld *world);
int hm_is_known_horse_address(const HMCoordinator *c, const HMWorld *world,
                              NLAddress address);

/* Read-only classification of a decoded transition attempt. Out-of-contract
 * calls pass through before kind inspection; in-contract forced mounts deny. */
HMClassification hm_classify_attempt(const HMCoordinator *c,
                                     const HMWorld *world,
                                     const HMAttempt *attempt,
                                     HMReason *reason);

/* Classify, verify profile/route, and exclusively reserve before mutation.
 * out_ticket is populated only on HM_DECISION_RESERVED. */
HMDecision hm_prepare_attempt(HMCoordinator *c, const HMWorld *world,
                              const HMAttempt *attempt, HMTicket *out_ticket,
                              HMReason *reason);

/* Low-level explicit reservation, cancellation and pre-mutation authorization.
 * hm_authorize enters HM_PHASE_AUTHORIZED (unstarted) and grants one
 * single-use apply permission. Serialized caller precondition: call
 * hm_begin_apply immediately after hm_authorize with no intervening pump,
 * yield, lifecycle transition or external state change. Unstarted tickets
 * never validate, commit or rebind as active rides. */
int hm_reserve(HMCoordinator *c, const HMWorld *world, NLObject actor,
               NLObject candidate_horse, HMTicket *out_ticket, HMReason *reason);
int hm_cancel(HMCoordinator *c, const HMWorld *world, const HMTicket *ticket,
              HMReason *reason);
int hm_authorize(HMCoordinator *c, const HMWorld *fresh_world,
                 const HMTicket *ticket, NLObject candidate_horse,
                 HMReason *reason);

/* Explicit caller-serialized reentry fence around an authorized native apply.
 * hm_begin_apply transitions HM_PHASE_AUTHORIZED -> HM_PHASE_MUTATING,
 * consuming the single-use apply permission; rebind grants none.
 * Ending apply preserves the MUTATING reservation. */
int hm_begin_apply(HMCoordinator *c, const HMTicket *ticket, HMReason *reason);
int hm_end_apply(HMCoordinator *c, const HMTicket *ticket, HMReason *reason);

/* Commit MUTATING -> COMMITTED on full reciprocal + riding evidence in world. */
int hm_commit(HMCoordinator *c, const HMWorld *world, const HMTicket *ticket,
              HMReason *reason);

/* Acknowledge detachment after idle world, clear links and drained queues. For
 * MUTATING, requires explicit evidence->uncommitted_abort_proven (no timeout). */
int hm_acknowledge_detached(HMCoordinator *c, const HMWorld *world,
                            const HMTicket *ticket, const HMEvidence *evidence,
                            HMReason *reason);

/* Explicit lifecycle retirement acknowledgement after old authority revocation
 * and drain. Preserves registry words until replacement publication or proven
 * dead-owner reclamation. */
int hm_acknowledge_retired(HMCoordinator *c, const HMTicket *old_ticket,
                           const HMIdentity *retired_identity,
                           uint8_t drained, HMReason *reason);

/* Serialized pump observer: flags unticketed/foreign/unstarted riders first
 * (revoking any unstarted HM_PHASE_AUTHORIZED permission), cancels stranded
 * PREPARED/AUTHORIZED tickets once current and idle, commits delayed MUTATING
 * riders, and acknowledges natural detachment when not externally owned. */
HMSeen hm_observe(HMCoordinator *c, const HMWorld *world,
                  const HMEvidence *evidence);

/* Lifecycle publication for a new generation (spawn-valid before ACTIVE, or
 * late ACTIVE). Rebinds only a started (MUTATING/COMMITTED) surviving
 * canonical P1 ticket on the same horse without granting apply permission;
 * revokes an unused PREPARED/AUTHORIZED ticket when drained and idle; retires
 * a committed P1 ticket that dismounted during the unpublished window once
 * idle, clear and drained; never rebinds P2, changed P1, changed horse or an
 * unstarted authorization. Refusal leaves published identity, registry and
 * ticket fencing unchanged (revoking unstarted AUTHORIZED on rider conflict). */
HMPublishResult hm_publish_generation(HMCoordinator *c,
                                      const HMWorld *old_world,
                                      const HMWorld *new_world,
                                      const HMPublishEvidence *evidence,
                                      HMReason *reason);

/* Safety invariant: any native rider of the horse holds a current, live
 * MUTATING or COMMITTED ticket with matching actor/horse lifetimes, canonical
 * generation and registry owner/committed words. Preserves legitimate P1
 * withdrawal and unpublished P2 replacement continuity. */
int hm_invariant(const HMCoordinator *c, const HMWorld *world);

/* Read-only fail-closed reservation indicator (e.g. for horse_call HCRiding).
 * Returns 1 unless initialized, armed, idle and free of any reservation/apply. */
int hm_is_reserved(const HMCoordinator *c);

#endif
