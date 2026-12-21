# Pure streaming-union planner

`planner.c` plans interests only. It does not read EE memory, allocate, enqueue,
change native slot states, move players, or provide a live hook. Storage belongs
to the caller. This is not a claim of full-world streaming or resource capacity.

## Inputs and transaction

Supply verified row-major map metadata, with positive dimensions and at most
4096 cells (the researched map is 60 by 60). Supply both actors' rounded chip
coordinates and containing-cell coordinates separately: native `G+1EA58` and
`G+221B4–2223C` calculate different inputs. The containing coordinates must be
in bounds, and their descriptor identity, mode and extra-field presence must
match the supplied map metadata. `extra` is a Boolean presence, not a pointer.

Radii are nonnegative integer chip counts; their sum must fit `int32_t`.
Snapshot them **after P1's force-path updates**. There are no floating-point
inputs or instructions: an adapter accepting world/normalized floats must reject
NaN/infinity before reproducing the native coordinate conversion. Do not cast
unchecked floats into this API. Extreme rounded integer inputs use 64-bit
arithmetic rather than overflowing.

Views contain decoded signed coordinates, not raw native bytes. Ordinary
descriptor rectangles come from `descriptor+14/+18`, 12-byte native records
with signed halfwords X/Z/width/height at 0/2/4/6. Special type-5 records have
8-byte stride and X/Z/width at 0/2/4; decode each with height 1. All supplied
rectangles must be positive and wholly inside the map. Zero records mean an
empty list. Descriptor modes outside 0–5 are rejected rather than guessed.

The callback must implement the pure native semantic policy at `G+1F028`, with
the `G+1EF58` load-state admission prefix removed. It receives the candidate's
metadata and the actor context. Return exactly 0 or 1. The callback must not
mutate inputs, outputs, workspace or game state, retain pointers, or allocate.
It remains external: the C test oracle is not a native-policy implementation.

`max_candidates` bounds unique enumerated cells across both actors.
`max_requests` conservatively bounds all desired cells, **including loaded
cells**, since the planner deliberately has no native load-state input. Both
are explicit, may be zero, and must not exceed 4096. These counts do not prove
an NMO/texture byte budget. Views must remain stable throughout the call.

Use distinct input/views, workspace and output storage. The planner rejects
overlap involving its writable storage. All bounds and view metadata are
validated before workspace construction; a candidate/request/callback failure
may change workspace but leaves output byte-for-byte unchanged. Pointer
readability, descriptor provenance and callback purity are caller obligations.
Workspace is approximately 12 KiB: allocate it outside the native stream
thread's 0x2000-byte stack.

## Enumeration and merge

For each active actor:

- Mode 5: enumerate its row spans.
- Modes 1–3 with no center extra field: enumerate its descriptor rectangles.
- Otherwise: enumerate the ordinary square using near + outer-band radius.
- P1 may instead supply an explicit native batcher coordinate list. Duplicates
  are deduplicated; this replaces only P1 enumeration, not the callback policy.

After validation, the planner computes each ordinary square's bounds once
and marks its cells in the existing candidate workspace. It marks mode-5
spans directly, so repeated or overlapping spans do not add policy calls.
Policy still runs in row-major order.

The original square clamps upper bounds to `dimension-1` and then uses exclusive
`<` comparisons (`G+20CD4–20D8C`, also `20A68–20B34`). This omits the last map
row/column in that path. The planner deliberately preserves that behavior;
descriptor rectangles, mode-5 spans, and explicit lists can include those cells.

Evaluate both layers for both actors. Layer 0 wins if **either** actor desires
it; otherwise layer 1 wins if either desires it; otherwise `SU_NONE`. This
selection is independent of loaded/queued states, so actor order cannot replace
a near representation with the other actor's far representation.

## Retention and native states

`keep_p2[cell]` has bits 0 and 1 set together for ordinary native retention:

- P2 modes 1–3: same descriptor or **P2 center** extra present, and inside the
  outer square.
- P2 modes 0/4: inside the outer square, except candidate mode 3 without
  **candidate** extra.
- P2 mode 5: membership in P2's row spans, independent of radius.

Ordinary retention is evaluated separately from selection and can keep both
layers in the last row or column even when the square selects neither. Retention
ignores native states. The integer outer
test `-R <= cell-rounded < R` exactly represents the researched native
`abs(cell-rounded+0.5) <= R`. It supports a mask before the type-3 unload-first
path, without executing load/fog code.

The provider must refresh before the next keep decision after a possibly
suspended batch returns, even in solo P1. The provider samples active P2
after each verified batch return, including the last, without changing the
admitted selection or calling policy or admission again. Every successful
explicit refresh and tileless submission contributes to the keep mask until
the next successful `sp_begin`. A tileless submission can expose keep bits
without a prior refresh. The mask also retains pre-batch and verified
batch-return interests. Retention history does not change the current plan
passed to checked admission. Only sampled positions are covered. A failed
boundary check stops dispatch and holds all records. A keep decision
without the required refresh holds all records and sets sticky
`SP_NO_ITERATION`. Size caller-owned provider storage with `sp_storage_size()`
or `sizeof(sp_provider)` for the current build and align it to 16 bytes.
An absent keep does not authorize release. The two-player streaming path
remains disabled; the keep mask does not establish destructive-unload safety.

`su_choose_layer` admits only the planned layer and native state **0 or 5**.
This preserves `G+1EF58–1F028`: state 3 remains interested but produces no new
request. State 5 remains eligible for selection. The native batcher trims leading
and trailing state-5 entries at `G+20554–20664` and emits a strip only if it found
at least one state-0 slot (`G+2049C–204AC`, `20668`). Interior state-5 entries
can remain inside that emitted range. An all-state-5 selection therefore creates
no standalone load. State 5 does **not** cause this planner to choose the other
layer or manufacture a fallback load. The tile coordinates are selection input,
not individual load commands: the adapter must retain this native batching
behavior. Native state-6 failure cleanup is outside the keep-mask decision and
must remain intact.

## Bounded submission and missing integration

`su_tiles_next` visits disjoint, row-major tiles no larger than 16 by 16. It emits
only desired coordinates, each exactly once, and skips empty tiles. A native
batcher grid is at most 256 words / 1024 bytes. This avoids a world-spanning
sparse union bounding box on the stream thread stack. Coordinates here have
8-byte C stride; the adapter must encode the native batcher's **16-byte stride**.

### Checked provider submission

Callers that require admission must use `sp_submit_checked` and
`sp_fallback_checked` on every route before the first submission; an unchecked
dispatch cannot be checked retroactively. For a valid nonempty selection, the
provider calls the decision callback once with the complete plan it will tile.
The plan is borrowed for that call only. Decide synchronously without yielding,
retaining the plan address, mutating the plan or provider, or reentering it.

Only `1` permits dispatch. A missing callback or any other result submits no
batches and holds every record, even after a keep-only refresh. Checked and
unchecked dispatch stay blocked until the next successful `sp_begin`. An empty
plan needs no decision. Existing provider faults stay sticky.

Approval does not reserve capacity or authorize resource release. The caller
must maintain any external authority across suspension and reconcile it after
a fault; the provider cannot roll back earlier batches.

### Optional checked tile admission

Use `sp_submit_checked_tiles` and `sp_fallback_checked_tiles` on every dispatch
route that needs this guard. Whole-plan admission still runs once for a
nonempty plan. Each exact prepared tile then gets a separate synchronous,
read-only decision before any scope or batch nonce is published. Borrow the
tile only for that call; do not yield, mutate provider inputs, or reenter.
Only `1` confirms fresh authority. `0` (or no tile callback) defers before
any work on that tile; any other result faults. The caller must protect
actual work, including across suspension. The existing batch callback's
result and boundary verification rules are unchanged, including on the
last return.

With no dispatched tiles, a deferral is ordinary admission denial. With a
verified prefix, `admission_denied` is `SP_ADMISSION_PARTIAL`. All records
are held, verified keep history remains available to accumulate further
explicit samples, and begin and all dispatch routes are blocked. The old
plan has no continuation. On the serialized owner, after independently
accounting for the whole issued prefix, call `sp_reconcile_partial` with
the exact iteration, last returned batch sequence, and `accounted = 1`.
The veto sees these IDs; they also remain in `iteration` and `batch_sequence`
after dispatch returns. They identify the stop only within the initialized
provider lifetime. Never retain them across reset or storage reuse.

Reconciliation changes the state to `SP_ADMISSION_RECONCILED` without
releasing the hold. Only a successful `sp_begin` clears it and expires
that iteration's history. Use a newly sampled plan, current native
state and fresh plan and tile decisions for subsequent opted-in dispatch;
do not replay the prefix or infer rollback. An unknown or failed batch or
failed return verification remains a sticky fault and cannot use this
reconciliation path. None of these outcomes authorizes resource release.

### Optional frozen queue veto

Link `queue_check.c` to use `su_queue_admit_plan` as the synchronous whole-plan
callback on every checked submission route. Check only the actual complete,
nonempty selection. Borrow the plan and proof for that call only. The caller
attests true category and record/link provenance for exactly 320 disjoint slot
IDs across free, pending and zero or one worker slot. Use a nonreused frozen
epoch for this exact provider lifetime, iteration, plan and reserve window;
revoke it if that evidence expires.

The bound assumes one disjoint pass: each map strip consumes distinct selected
cells, with at most one map slot and one texture request per desired cell.
Supply additional upper bounds for evictions, other producers, churn and
deferred work, with no credit for recycling. Zero reserves must be proved.
Unknown evidence never admits, and a bound above free slots does not prove a
shortage. A keep refresh cannot replace the selected plan or clear a veto.
Keep external authority and separate fresh tile checks. This helper does not
reserve or issue slots, reconcile work, budget memory, protect in-flight work
or authorize release. No native path enables it.

For either checked tile route, keep that whole-plan veto and also call
`su_queue_check_tile` from `sp_admit_tile`. Pass the actual borrowed tile and
iteration and `last_returned` supplied by the provider. The latter is zero
on the first tile of each dispatch, then the global verified return sequence
in that provider lifetime, not a tile count. Independently attest a fresh
320-slot partition and nonreused epoch for each prepared tile, distinct from
whole-plan and earlier tile epochs. Pass the independently current epoch (zero
on revocation), the caller's nonzero lifetime identifier, and disjoint stable
evidence with a copy of the exact tile and matching lifetime, iteration and
last returned sequence. Discard all evidence on reset or storage reuse.

Charge twice the tile's coordinate count plus explicit upper bounds for
deferred prior work, churn, evictions, unmaterialized demand and other
producers through the end of the batch. Unknown bounds veto; a zero bound
must be proved. Do not credit recycling. Return 0 unless the result fits
and the caller independently has current authority. A fit only removes
the numeric veto; it says nothing about reservation, in-flight protection,
whole-plan sufficiency, issue, reconciliation, memory rights or reuse.

Still required for live integration:

1. Verified map/descriptor adapters, actor generation and position snapshots,
   and the native pure-policy thunk, with register/FCSR preservation.
2. Interception of P1 batching calls at `G+20CB8`, `20DB8`, `20FE4`; merge before
   submission while retaining P1's original force/fog handling.
3. A scoped request-predicate adapter at `G+200F0`, not a replacement for every
   `G+1EF58` call; supply tile ABI and encode coordinate stride.
4. Keep-mask checks before both unlink and request at ordinary eviction blocks
   `G+2136C`, `214CC`, `216EC`; do not suppress the separate state-6 paths.
5. Refresh interests at `G+21020` entry for type-3's first unload and a once-per-
   iteration fallback at `G+22764` when stationary P1 skipped native selection.
6. Generation-safe asynchronous owner revalidation, graphics fencing, native
   request/texture accounting, byte-budget admission and a defined capacity-
   failure policy. This module neither retires nor teleports P2 on failure.

Run `python -m unittest discover -s tests -p test_streaming_planner.py`. Tests
compile/run the C harness, run host sanitizers, and, when the local cross compiler
exists, check the EE object for undefined symbols and floating-point operations.
They do not execute the native callback or qualify live hooks.
