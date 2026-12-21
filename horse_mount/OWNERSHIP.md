# Mount-ownership admission and lifecycle state

`ownership.h` and `ownership.c` implement original, game-independent, bounded
freestanding C for exclusive mount reservation, pre-mutation authorization,
reciprocal commit, drained detachment acknowledgement and generation-bound
lifecycle transitions. No game addresses, memory writes, hooks, wrappers,
dismount actions, dynamic allocations, mutable statics, floating-point
operations or timeout proofs exist here.

See issues [14](https://github.com/DeandreT/colossus-together/issues/14) and
[2](https://github.com/DeandreT/colossus-together/issues/2).

## Model and invariants

`HMCoordinator` holds caller-owned state for one serialized game-thread owner:

- **Exact identities (`HMIdentity`):** combines P2/context/current generations,
  independent canonical P1 generation and exact `(address, allocation)` pairs
  (`NLObject` from `native_lifecycle/lifecycle.h`) for P1, P2 and the shared
  horse. View `active` and `withdrawn` flags are excluded so P1 tickets survive
  P2 withdrawal and pre-ACTIVE spawn publication remains current once P2
  activates. Callers must pass consistently normalized addresses, and
  withdrawn/solo snapshots must retain the published `id.p2` identity until
  `hm_publish_generation` publishes a replacement P2.
- **Coherent world snapshot (`HMWorld`):** carries actor/horse lifetimes,
  native control links, and independent per-actor riding flags (`p1_riding`,
  `p2_riding`) in one place. Arming, reservation, authorization, cancellation,
  commit, detachment, observation, generation publication and `hm_invariant`
  all read riding state from this single snapshot.
- **Registry mirror (`HMRegistry`):** tracks the five-word registry view
  (`p1`, `p2`, `horse`, `pending_owner`, `committed`, where `committed` is a
  nonzero flag, never a pointer). This library never accesses game memory.
- **Safety invariant (`hm_invariant`):** any native rider of the horse (via
  control link, mounted flag or riding flag) must hold a current, live
  `HM_PHASE_MUTATING` or `HM_PHASE_COMMITTED` ticket matching live actor and
  horse lifetimes (`NL_LIVE`), canonical generation and registry owner/commit
  words. Legitimate P1 withdrawal and unpublished P2 replacement continuity are
  preserved while stale, freed, regressed or mismatched riders fail.
- **Initialization and single-use apply:** zero-initialize `HMCoordinator` once
  before `hm_init`, which refuses reinitialization. `hm_arm` performs initial
  publication on a valid, idle two-player snapshot. `hm_authorize` transitions
  `HM_PHASE_PREPARED -> HM_PHASE_AUTHORIZED` (unstarted) and grants one
  single-use apply permission. **Serialized caller precondition:** invoke
  `hm_begin_apply` immediately after `hm_authorize` with no intervening pump
  observation, yield, lifecycle transition or external state change; if that
  uninterrupted authorize-to-begin condition breaks, the caller must authorize
  afresh before applying.
  `hm_begin_apply` consumes that permission by transitioning
  `HM_PHASE_AUTHORIZED -> HM_PHASE_MUTATING`. Unstarted `HM_PHASE_AUTHORIZED`
  tickets never validate riders, commit or rebind; any conflicting rider
  evidence, stale observation or lifecycle advance revokes them back to
  `HM_PHASE_PREPARED` (or clears them on drained idle publish) so an old
  authorization cannot start without fresh checks. `hm_end_apply` clears the
  reentry guard while keeping `HM_PHASE_MUTATING` fenced and never restores
  apply permission; generation rebind also grants no apply permission.

## Admission, observation and lifecycle transitions

1. **Classification precedence (`hm_classify_attempt`, `hm_prepare_attempt`):**
   - Invalid arguments or an uninitialized coordinator deny.
   - Out-of-contract calls (`call_contract_ok == 0`) pass through first
     (`HM_REASON_CONTRACT_MISMATCH`), taking precedence over `attempt->kind`
     (including `HM_ATTEMPT_FORCED_MOUNT`) because decoded fields cannot be
     trusted outside the reviewed call-site contract. Any external forced ride
     that sets native rider state still fails closed in observation, reserve,
     authorization, publication and `hm_invariant`.
   - In-contract `HM_ATTEMPT_NON_MOUNT`, non-mount target kinds and non-horse
     targets pass through untouched.
   - In-contract `HM_ATTEMPT_FORCED_MOUNT` denies (`HM_REASON_FORCED_MOUNT`).
   - Any natural mount targeting a known horse address (current snapshot,
     registry, last publication or active ticket) by an unknown actor, stale
     allocation (including recycled addresses) or mismatched horse address
     denies (`HM_REASON_FOREIGN_HORSE_TARGET`).
   - Eligible natural mounts reserve an exclusive `HM_PHASE_PREPARED` ticket
     with a monotonic non-wrapping `serial`; invalid route or unverified
     profile cancels before returning `HM_DECISION_DENY`.
2. **Recheck, cancellation and authorization (`hm_authorize`, `hm_cancel`):**
   - `hm_authorize` validates a fresh coherent idle snapshot immediately before
     mutation (`HM_PHASE_PREPARED -> HM_PHASE_AUTHORIZED`), enabling one
     immediate `hm_begin_apply` (`HM_PHASE_AUTHORIZED -> HM_PHASE_MUTATING`).
   - Failed authorization or an unstarted `HM_PHASE_AUTHORIZED` ticket cancels
     cleanly via `hm_cancel` only on a current idle snapshot. Torn, stale or
     conflicting snapshots revoke any unstarted `HM_PHASE_AUTHORIZED`
     permission and stay fenced in `HM_PHASE_PREPARED` until `hm_observe`
     cancels them on a current idle snapshot (`HM_SEEN_CANCELLED`) or
     `hm_publish_generation` drops them once drained and idle.
3. **Reciprocal commit and drained detachment (`hm_observe`, `hm_commit`,
   `hm_acknowledge_detached`):**
   - `hm_observe` checks unticketed, foreign, mismatched-allocation,
     mismatched-horse and unstarted (`PREPARED`/`AUTHORIZED`) riders before
     stale-lifecycle checks, revoking any unstarted authorization and returning
     `HM_SEEN_UNTICKETED_MOUNT` without releasing ticket fencing.
   - Delayed started holders (`HM_PHASE_MUTATING` lag or riding-only frames)
     stay `HM_PHASE_MUTATING` until full reciprocal control plus riding flag
     commit (`HM_SEEN_COMMITTED`).
   - Normal detachment (`HM_PHASE_COMMITTED -> HM_PHASE_NONE`) requires an idle
     world (including cleared riding flags), self-controlled holder, cleared
     mount links and drained queues. A matching `external_detach_serial` defers
     acknowledgement to the external detach owner (`HM_SEEN_EXTERNAL_OWNED`).
   - Elapsed pumps or timeouts never prove safety. Releasing an uncommitted
     `HM_PHASE_MUTATING` ticket requires explicit `uncommitted_abort_proven`
     plus an idle world, clear links and drained queues.
4. **Solo P1 continuity and generation publication (`hm_acknowledge_retired`,
   `hm_publish_generation`):**
   - While P2 is withdrawn, not ACTIVE or freed (retaining published `id.p2`),
     `hm_world_solo_valid` permits P1 continuity and solo reservations while
     blocking P2. Reclaiming a dead committed P2 owner word requires positive
     `NL_FREED` evidence (`NL_LIVE` and `NL_MISMATCH` fail); uncommitted owner
     words are never reclaimed.
   - `hm_publish_generation` accepts pre-ACTIVE spawn validity
     (`hm_world_spawn_valid`) or late ACTIVE validity once old-lifecycle drain
     is proven and epochs do not regress. Same-address reallocations remain
     fenced until published.
   - Unused `HM_PHASE_PREPARED` or `HM_PHASE_AUTHORIZED` tickets are revoked on
     drained idle publication (`HM_PUBLISH_CLEARED`) and never converted into a
     rebound active ride. Only started (`HM_PHASE_MUTATING` or
     `HM_PHASE_COMMITTED`) surviving canonical P1 tickets on the same horse
     rebind, with a fresh serial and no apply permission. If committed P1
     dismounted during the unpublished window, publication retires the ticket
     only when the horse is idle, P1 is self-controlled with clear links and
     not riding, and the old lifecycle drained. P2, changed P1 and changed
     horse tickets never rebind. Refusals preserve published identity, registry
     and ticket fencing: a valid new generation revokes an unused
     `HM_PHASE_AUTHORIZED` permission back to `HM_PHASE_PREPARED` even on a
     later refusal (such as rider conflict, undrained old lifecycle or registry
     mismatch), whereas invalid inputs, same or regressing generations and
     early rejected preconditions (uninitialized, inside apply, unpublished old
     world or invalid new world) do not revoke it.

## Public interface boundaries and native gaps

- **`native_lifecycle/lifecycle.h`:** reuses `NLAddress`, `NLObject` and
  `NLLifetime` with no dependency on `NLContext` or `NLBridge`.
- **`native_lifecycle/bridge.c`:** `nl_bridge_publish_actor` and
  `nl_bridge_unpublish_actor` currently write zero to `horse+12` and
  `horse+16`, which clobbers active P1 claims across P2 retirement, respawn,
  failure/retry and canonical replacement. Native integration must split or
  serialize all five-word horse-registry writers through one owner.
- **`horse_call/call.h`:** `hm_is_reserved` supplies a fail-closed
  `HCRiding.reserved` indicator; adapters still deliver `HCmount_accepted`.
- **`horse_mount/gate.py`:** preserved untouched as a read-only occupied gate
  that publishes no reservations; do not stack with a mutating seam without
  independent proof of equivalence.

Remaining native qualification outside this component: a reviewed serialized
pre-mutation call-site wrapper and ABI proof; pre-callback route stability and
non-reentry inside native mount application; authoritative native readers for
horse identity, links/edges, queue drain and delayed-rider behavior; single-
writer reconciliation of the five-word horse registry; serialized pre-ACTIVE
lifecycle publication hooks; and emulator/live two-player qualification.

## Validation

Run `python -m pytest -q tests/test_horse_mount_ownership.py` from the
repository root for synthetic host (`-O2` and ASan/UBSan) and optional
freestanding R5900 EE object checks (`SOTC_EE_CC` or PATH). Synthetic tests do
not establish emulator or gameplay qualification.
