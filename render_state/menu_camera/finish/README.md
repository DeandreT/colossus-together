# Ordinary menu-camera finish caller

`menu_finish_frame` runs one serialized scheduler pass using the
menu-camera decision, late HUD and frame handoff C APIs. Initialize one
caller-owned `MenuFinishState` at an independently verified quiescent
boundary with no unaccounted-for packets, finish, submission or copy. Pass
consecutive scheduler frame IDs and fresh authoritative evidence. This entry
starts after early control/selection work; it neither owns nor changes that work.

The draw callbacks receive the exact `uint32_t base_camera` consumed for this
frame: `draw_fullscreen(user, frame, base_camera)` and
`draw_view(user, frame, base_camera, view, out)`. Update the callback definitions
and rebuild the finish caller and all adapters together. Use the supplied camera
for the original fullscreen draw or as the split builder's base input.
Both split views receive that same base; their private cameras and P2 pose are
separate inputs. Each callback must independently establish ownership and
lifetime for its use of the base camera. The argument does not confer either.

For split, each actual view must draw and synchronously confirm its own
finish before the HUD window opens. The real HUD gate checks origin and
bindings. Even when it vetoes the helper, close a positively finished view
once if ownership is still verified. The drain adapter must independently
verify current ownership and live bindings before touching the view; matching
addresses alone are insufficient. Never drain an unresolved finish or
an unverified or changed owner. Both a confirmed drain and an accepted HUD
binding are required to continue. A bank rejection can still hide the bars
without blocking submission. The ordinary
late callback must confirm both the final packet context and, for split,
that no extra original finish is needed. A verified fullscreen build runs
the outer finish once even if lifecycle publication remains set. A full-fade
skip requires a separate positive fade-only packet/context attestation before
the outer finish; it does not run the scene. There are no temporal effect
callbacks.

After current late work, copy the previous submission only with independently
verified graphics completion and retention of that exact image and binding
through its last source read. Then sample the current binding and verify its
fresh identity and publication before reserving and submitting it. Copy and
submission acknowledgments must describe the exact operation performed.

An entry refusal before any work does not latch a hold. A failed pass that
issued or may have staged graphics work, including at the late packet slot,
holds the caller permanently. This also applies if an issued outer finish is
unconfirmed and the handoff slot is empty. No later callback, retry, discard,
reset or fallback finish is issued. An exact proof of non-submission resolves
only that reservation through the handoff API; it does not dispose of the
built packets or clear the hold. Uncertain submission or copy leaves its
handoff unresolved. Starting a new owner requires external resolution of
all outstanding work and independent proof of quiescence, including packet
and view ownership, copy reads and any GPU use of retained sources.

In dirty fullscreen, the caller must supply drain and restore callbacks
qualified for the current publication state. A missing or failed adapter
refuses the operation; fresh identity and clean banks are rechecked before
drawing. The caller never changes lifecycle publication to enable restoration.
Top-level callbacks confirm success with `1`, except `submit`, which returns
an outcome enum. `current()` returns `0` for failure, including known
ineligibility. It may return `MENU_CURRENT_UNAVAILABLE` when it obtained no
evidence and left the zero-initialized output untouched. Only on the first
read of the exact next pass with a pending copy does that return
`MENU_FINISH_NOT_READY` without entering the frame. The caller may retry with
fresh evidence within that same scheduler pass; no state inspection or
automatic retry is needed. If the pass lapses, resolve the pending copy
independently. Empty handoffs, partial evidence and later read failures keep
the normal frame fence and holds. Nested decision and HUD callbacks keep
their own contracts, including zero for a successful decision drain or restore.

The synthetic tests link the decision, handoff and late HUD. This caller has
no runtime wiring and does not establish a native finish, dirty restore,
graphics completion, or retention guarantee.

## Optional per-view CPU history

Link `view_history.c` and use `vh_finish_frame` or the `vh_slots_*` wrappers
for every managed pass. Keep one zero-initialized `ViewHistory` per finish
owner and two separate sample slots per view, of the caller's own type.
In the actual split draw, use `vh_begin_view` before the first history read
with freshly verified actor and private-camera incarnations and continuity.
`VH_NO_SAMPLE` means reseed. Neither a view index nor a reused address is
identity evidence. After the last CPU writer and while the same view is
still verified, write the result into the returned slot and call
`vh_stage_view`. Readers must finish before their slot can be reused.

With the staged API, keep those slots protected across scheduler returns.
The independent UI, late and copy slots do not read or promote them. If
using the split bank, close it before any UI access to its ranges under
the bank's own fence and ownership contract. The history samples and
metadata stay outside the bank's ranges. Call `vh_interrupt` for a cut,
reset, or unverified continuity (including during UI); abandon a missed
slot or failed pre-UI restore through `vh_slots_abandon`.

Only a fresh exact split acknowledgment with both results staged and
`still_bound` revalidating the actual bindings and continuity promotes
the pair. Initial same-pass `NOT_READY` preserves the previous pair.
Fullscreen, fade-only, incomplete staging and terminal failures discard
it. Frame adjacency and unchanged bindings are required on the next use.
This helper neither owns the sample payload nor establishes native
continuity or pixel history.

When the scheduler advertises `MENU_FINISH_HAS_CHECKED_HUD_SLOTS`, callers
can opt into `vh_slots_begin_checked_hud` with two disjoint caller-owned
attempt records. Use each record in its verified HUD drain; begin borrows
the records only through those drains, and an initial `NOT_READY` leaves
them untouched. Keep both packets private through the owned SUBMIT slot and
retain storage through the last reader. A refused drain grants no fallback,
continuation, or history promotion. Continue accepted passes with
`vh_slots_next` under the same ownership and acknowledgment rules.

### Optional copied split image

Only a verified earlier copy can supply N's displayed image before N+1's
split draws. In the real earlier-copy callback of `vh_slots_begin`, call
`copied_split_capture` with the issued submission and lease, the frozen
split surface, the verified window, and independent observations of the
exact completed output. Start each scheduled pass with a fresh zeroed
candidate and use it only if capture succeeds. On refusal, ignore the
unchanged output; the copy and its acknowledgment are unaffected. Keep the
owner, `ViewHistory`, and exact borrowed `MenuFinishSlots` alive through all
uses. Discard the candidate before any of that storage ends or is reset,
and never carry it into another pass. Do not reuse a content identity
after writes, even at the same destination binding.

In the actual `draw_view`, after `vh_begin_view` and before any read, pass
that view's previous-slot result and fresh independent read evidence to
`copied_split_view`. It checks the same owner's acknowledged earlier copy
and active split view, CPU continuity, and live content and geometry.
Supply the whole-image half-open bounds of **all** integer texels the
consumer might read, including filter taps. The result describes the half
at its whole-image pitch and gives the footprint in local coordinates.
If the footprint is unknown or crosses the seam, omit the sample.

The caller independently proves visibility, exact retained contents,
exclusion from current draw targets and conflicting users, and safe
lifetime through the actual last read, including queued work. It must
also verify compatibility with the final displayed image, including any
late overlays or HUD. Neither a display slot, source lease, copy
acknowledgment nor CPU history confers these rights. This helper only
returns numeric coordinates and never reads the image or acquires or
releases storage.

#### Optional fixed split-history blend packet

The optional blend packet requires a consumer that owns this operation.
Inside the actual `draw_view`, after `vh_begin_view` and before staging the
view, the builder needs the exact previous-slot result and fresh
`CsReadProof`. The clean builder checks the whole view's footprint through
`copied_split_view`; a cached region cannot stand in for that check.

Independently verify the LOCAL blend target for the same frame, view
and DC. The original builders accept context 1; the `_for_context`
builders accept verified context 1 or 2. Do not infer the blend target
from the scene, HUD context or player. Supply both 56-page color spans
(CT32 512×224, pitch 512) and both distinct 56-page masked Z32 spans. All four targets
must be mutually disjoint, fit within GS memory, and avoid the entire
112-page preceding image. Separately attest the exact 56-page backing
of the active preceding half. Texture visibility includes the ordered
cache operation after the exact copy; retain the backing through the
last queued read. The binding, scene continuity, actual contents and
overlay compatibility must remain verified.

On success, the clean builder writes 29 little-endian GIF quadwords to
`out` for normal submission, with no DMA tag. The current color target
already contains the current view's pixels. The packet blends the preceding
view 1:1 with fixed half RGB weight and preserves destination alpha. The common
copy still has a 512×448 origin and 512 pitch. From it, the packet
selects the active half once and binds two 512×128 windows at local
source rows 0 and 96. Their nominal backing overlaps within that half.
With local target XY, the two scissors split at row 128. Fixed UV with
quarter-texel phase and nearest region clamp selects the matching
source rows only. No texture padding is needed.

The clean builder requires fresh positive classification of the exact
final copied contents as overlay-free. The protected builder is only
for the known local HP/grip HUD, including player ticks, with no other
overlays. For either mode bind the classification to the live content
ID and the current read's frame, identity, publication and view.
Neither a HUD attempt, a previous CPU slot nor actor continuity
classifies the prior final contents. Unknown or incompatible contents,
or a classification for the other packet, skip blending.

The protected builder writes 43 quadwords. It validates only its four
sampled rectangles, each separately, and leaves local `[0,136) × [200,217)`
untouched, including the margin around the bars and ticks. Those pixels
remain exactly the current scene pixels; draw any new HUD afterward.
The caller must independently establish compatibility of every sampled
pixel in the final preceding image. Neither packet covers other HUD
conventions or filtering modes.

On refusal the packet is unchanged: skip the blend. The caller must
own and order full setup, the packet and complete restoration, including
texture state; HUD-only restoration does not cover the blend. Retain
the source through the last queued read, keep packet storage and target
rights through completion, and account for any issued work. If work or
restoration becomes uncertain, hold at the
caller and never resubmit. The encoder does not enable, submit, allocate,
flush, restore or certify live GPU work.

The optional `blend_extra_restore` encodes only the extra state for a
positive, verified blend in its actual context. Supply a current effective
CT32 TEX0 shadow with CLD=0. TEX0 is restored before TEX1 while blend
MTBA=0 is still in force; effective PRIM is restored under AC=1, with
the saved drawing-mode control (AC) last. The payload adds no tag or kicks.

One exclusive owner must keep full setup, blend and restoration private
until complete, at an empty primitive boundary with no intervening writes.
Restore FRAME, ZBUF, XYOFFSET and SCISSOR separately, and verify source
retention and visibility through the last read. Start later draws with a
fresh nonempty tag and fresh position, UV or STQ, and vertex attributes.
These numerical words do not establish hidden or live graphics state.

#### Optional complete blend group

`split_blend_group_build` is a separate option that packages the original
clean or HUD-protected blend, the extra state restore, and FRAME, ZBUF,
XYOFFSET, and SCISSOR restoration under one tag. Independently verify
the live blend target, context, and effective saved state, along with
copied-image visibility, compatibility, and rights through the last read.
Do not infer these from the scene or HUD; unknown prior overlays skip
the blend. Supply canonical legal CT32 wire words with FRAME FBW
1–32. The default group uses Z32 (wire nibble 0). Use
`split_blend_group_build_z24` only with fresh proof that both depth spans
are Z24. Temporary ZBUF uses the selected page and masked depth writes;
restore the exact current saved ZBUF for the touched context, with wire
nibble 1 for Z24 and 0 for Z32.

Use the full aligned group storage even with a smaller permitted
capacity. Allow one serialized attempt per view at an empty primitive
boundary, with no competing access. Keep it private until validated
and retain it through the last reader. Use the exact positive length
once, then supply a fresh nonempty tag and vertex fields for later draws.
A refusal before issue skips only the optional effect; uncertain work
holds the whole pass without retry. `vh_slots_next` retains the sole
submission. These encoders issue nothing and prove no live or hidden state.

When `MENU_FINISH_HAS_SPLIT_COLOR_BLEND_MATCH` is available,
`split_blend_group_build_for_color` adds a check for the direct LOCAL
split path. Call it after verified scene setup, before finish/HUD, with
the current draw binding, both ordered color pages and the pass depth
mode. Keep the blend's own target, context, saved-state and copied-image
proofs. A pre-issue mismatch consumes the group with a zero tag and
skips only the blend; a failed mandatory scene or HUD check still holds
the pass. The association grants no additional rights.

### Optional consecutive-pause pair

Link `fullscreen_pair.c` and `paused_history.c` for the optional paused
path. Keep one zeroed `PausedHistory` per serialized finish owner. On a
`ViewHistory`-managed pass, use that owner's original slots and make
`vh_slots_next` the **only** SUBMIT call:

```c
PausedSubmitCheck check;
if (!paused_history_before_submit(&paused, &slots, frame_id, &check))
    return MENU_FINISH_REFUSED;
MenuFinishStatus result = vh_slots_next(&views, frame_id, MENU_SLOT_SUBMIT);
paused_history_after_submit(&check, result);
return result;
```

Pass the exact result before entering the next frame. The receipt keeps
only a newly acknowledged published-pause scene; fixed views, fade-only,
split, and unsuccessful submissions cannot seed it. `MORE` and initial
`NOT_READY` do not advance either history. For a raw slots owner, wrap
its actual `menu_finish_slots_next` SUBMIT in the same checks.

Call `paused_history_late` once inside the actual `late_packets` callback.
The verifier independently checks current pause, compatible continuous
history (including camera identity and cuts), exact prior completion and
retention through last use, current bindings, ownership and guaranteed
closure. Display copy does not grant these rights. Without proof, continue
valid late processing. After confirmed begin, work is attempted once and
the scope closes once even on uncertain work. Return immediately on helper
failure so the pass holds without outer finish or submission. Neither
receipt nor local closure grants authority or attests completion.

### Optional fixed-camera shot pair

Link `fixed_shot.c` and keep one zeroed `FixedShotHistory` with the serialized
finish owner. Call `fixed_shot_late` once inside the actual `late_packets`
callback; return immediately on failure. Keep the original sole SUBMIT, and
keep any pause checks around it. After a confirmed begin, uncertain work
closes once and stops the pass before outer finish or submission.

`verify_fixed` independently identifies an unbroken rendered fixed shot and
attests separate rights to the current binding and the compatible, completed
preceding submission through last use. A cut starts a new, never-reused shot
ID even on the same camera. Missing continuity or read rights skips pairing;
pause, cutout, menu, and fallback frames do not seed it. Early copy leaves
the acknowledgment readable until the next reservation, but neither it nor
camera equality grants effect-read rights. The helper supplies no effect
backend or live authority.

## Optional scheduler slots

`menu_finish_slots_begin` admits one pass and runs the scene or records an
affirmative full-fade skip. Call it even when the scene slot is omitted,
before independent UI can stage work. `MENU_FINISH_MORE` reserves the pass
for the caller's UI and then `menu_finish_slots_next` at LATE, COPY and
SUBMIT, in that order. Only SUBMIT returns `MENU_FINISH_OK`. It samples the
final binding, reserves, dispatches and acknowledges within that slot.
The synchronous entries still run the same operations without these returns.

Carry one serialized continuation and stable callbacks through the pass.
UI is independently owned. Before each continuation the caller's `owns`
callback must attest the exact live packet set and context for the saved
frame and build; frame/identity/publication equality alone is insufficient.
The early route still copies before the scene and requires scheduler-owned
suppression of the later copy. An acknowledged copy stays acknowledged on
failure; an uncertain copy remains unresolved. Initial `NOT_READY` is the
only deferral. Failure of a required continuation holds the pass, including
a skipped scene that may have accrued UI packets. Abandon a missed slot
explicitly; without completion or abandonment the caller stays reserved.
Stale, duplicate and out-of-order calls cannot issue work or advance it.

### Optional direct split color association

For a checked active split that draws directly to two LOCAL 512×224 CT32
halves at pitch 512, start with a fresh zeroed `SplitColorPass` and a
separate provisional `CopySurface`. Keep the last acknowledged surface
separate through its copy. An initial `NOT_READY` allows the existing
same-pass retry with the records untouched.

In each draw, use `split_color_check_scene` with independently verified
live bindings and the exact setup packet before issuing those bytes and
the scene. At the verified drain, use `split_color_take_hud` with the
view's checked attempt and current target and restore evidence. A
positive HUD group must use its scene's color page; a proven no-stream
skip needs no HUD target proof. Withhold both groups on refusal and
propagate the failure without retry or fallback.

Before reservation, use `split_color_freeze` to match the independently
verified final surface to the exact submission candidate and copy it by
value. Retain it only after exact acknowledgment. For the next copy,
use that retained surface with the issued lease, a checked destination
and display window, and independent completion and source rights through
the last read. This association adds no submission path, grants no
rights, and does not cover other split paths or optional effects.

The default setup and checked HUD entries use Z32. Use the explicit
Z24 entries only with fresh proof of both Z24 depth spans, the selected
context, and current ownership. For a direct Z24 pass, use Z24 throughout
scene setup, packet validation and checked HUD drains. A positive HUD
take masks temporary depth writes and restores the exact independently
observed ZBUF word for that context, including its page and mask. A proven
no-stream skip needs no target proof. A format mismatch or failed mandatory
take holds the current pass without exposing either HUD group.

The optional read-only blend association checks the current LOCAL draw
binding, both ordered color pages and the pass depth mode after checked
scene setup and before finish/HUD. It supplies no target or issue rights.

### Full fade before UI

An affirmative skip takes no camera and does not restore the ordinary
shadow banks. Before staging the first UI or fade packet, prove that its
actual context has full coverage. An independently owned full context may
bypass the ordinary banks entirely; verify its targets, viewport, scissor
and packet bindings without relying on the skipped scene.

If the builder uses the ordinary banks, qualify that slot, exact prior
completion, live bindings, and exclusive access before using them. Obtain
independent full dimensions and color/depth targets for both banks and
both contexts in each. If repair is needed, `mcd_rebuild_fade_geometry`
computes the numbers from an exact post-drain read marked
`MCD_EV_FADE_SKIPPED`; only the owning adapter can apply them. Read back the
actual banks with a newer sequence and check `mcd_check_fade_geometry`
before UI. Verify frame, incarnation, publication and the builder's
actual context against the reserved pass throughout. Neither helper
changes the dirty marker, scene approval or publication. If proof is
missing, abandon the pass before staging. Keep the independent LATE
packet/context check before the one outer finish. A later fullscreen
scene still needs its own decision and fresh bank confirmations.

### Optional staged intervals

Keep an `MstRecord` in stable, separate caller storage for each attempt.
If an initial `NOT_READY` legally retries the same pass, start a fresh
record. Bracket only real scheduler calls with their original results
and bracket real view, drain and copy work. Use the actual expected copy
route and the issued prior frame and submission IDs. Leave the original
callbacks, slot decisions and sole submission unchanged.

Supply a renderer-independent, read-only, nonyielding monotonic `uint64_t`
clock with one timebase across the attempt. Missing or malformed marks or
an absent, failed or regressing clock suppress totals. Gaps include caller
work such as UI, waits and refused calls. Nested view work (including HUD),
drains and prior copy count only inside their containing call. These
intervals measure elapsed time, not CPU busy time, game behavior or GPU
timing.

## Optional shared render-state bank

If independent UI can observe banked values, complete
`menu_split_bank_before_late` after the successful staged split scene and
before UI, rather than from `late_packets`. Both views have finished and
closed. Verify current ownership, exclusion and the bank fences first.
On failure abandon the pass; do not run UI on those values or retry the
bank. After success do not run the bank helper again at late.

An authored split caller can link `menu_split_bank.c` and `bank.c` and use
the two helpers in its own adapters. Keep the existing callback context;
in the `draw_view` and `late_packets` adapters, respectively:

```c
if (menu_split_bank_before_draw(bank, view) != RB_OK) return 0;
return original_draw(user, frame, base_camera, view, out);
```

```c
if (menu_split_bank_before_late(bank, build) != RB_OK) return 0;
return original_late(user, frame, build);
```

Use both helpers for the same serialized finish pass and the same bank.
Before opting in, require an actual successful `rb_init` result; an alias
refusal can leave the object untouched. The bank must be idle and fault-free
at the first draw. Capture the base after once-only global maintenance and
before either view mutates it. The view-1 adapter runs only after the first
view's finish, HUD binding, drain and current checks. It saves P1 and restores
the base. The before-late helper restores P1 and ends the bank before any
original late packets. Fullscreen and fade skip perform no bank operations.

Supply a complete, immutable range plan for the owned values in question and
hold actual exclusion and lifetimes through the pass. The bank copies whole
aligned 32-bit words, with at most 1,024 original range records. Do not use
it for masked fields or infer which values to include. Keep renderer/caller
state, control objects and bank storage outside the targets, including the
callback context, allocation and ownership records, and finish, HUD, copy and
submission state. See [bank storage and authority](../../README.md#storage-and-authority).
Every bank operation calls its own authoritative, synchronous, non-yielding
fence and lifetime checks. A draw return, finish or drain does not establish
bank completion. Neither adapter may yield or reenter.

On failure, return directly to the finish caller so its terminal hold applies.
Preserve the bank, snapshots and any partially written targets; do not issue
further work, cancel, roll back, retry or repair in an adapter. A HUD binding
refusal blocks continuation; an ordinary vitals snapshot refusal can omit
the bars and still allow the pass. Neither helper participates in copy
scheduling: an acknowledged early copy of the prior image remains complete
even if the current split fails.

The finish fixture exercises the bank adapters in
`python -m pytest -q tests/test_menu_camera_decision.py`, including the
optimized and sanitized host runs and optional R5900 link (`SOTC_EE_CC`).

## Optional earlier display slot

`menu_finish_frame_early_copy` is a separate entry, never selected by
`menu_finish_frame`. Use it only if one scheduler actually controls both
display slots. With N pending, supply a grant for that exact submission's
completion and retained lease and for current pass N+1's frame, incarnation
and publication. The grant names the exact destination, its incarnation and
the reserved display window. The independent `verify` callback must confirm
the same live binding and pre-established rights: unchanged N contents and
source lease through the last read, exclusive destination use and safe
scanout throughout the copy, and suppression of the other display slot for
this submission in this pass. No writers may reuse N's pages in the interim,
including work outside this caller. These checks describe external guarantees;
the C records neither establish them nor create a display slot.

The early callback receives the issued submission (including its split,
fullscreen or fade-only route), its lease, and the exact verified destination.
When using a split copy plan, the frozen destination must be that binding;
the callback cannot substitute a different destination or copy route.
An accepted copy is acknowledged before any current-frame build. Fresh
frame/identity/publication comparisons bracket the copy. Admission for
either route rejects identities older than the pending submission
(including fade-only). Early copy also requires at least the latest scene
identity before issuing anything.
Current-frame prepare, dirty restore, per-view finishes and drains, late
finish and submission retain their order. The early entry never calls the
ordinary copy callbacks. The scheduler must suppress the duplicate outside
this module as well, including when an attempted early pass fails.

With no pending image, pass a non-null `MenuEarlyCopy` with a null grant.
There is no copy or verification call; a supplied grant in this case is
refused. The existing initial `NOT_READY` rule is the only retry opportunity.
Once the frame begins, missing or failed proof does not defer or permit an
ordinary fallback. Any failure after possible copy work holds the caller;
unknown completion leaves the issued copy unresolved, and a completed copy
remains acknowledged even if the later frame check or build fails. No late
copy or new submission is issued to recover that pass.

## Optional finish intervals

`finish_intervals.h` exposes `mft_run` as an opt-in wrapper for either finish
entry. The caller owns the record and supplies a bounded, read-only,
non-yielding monotonic clock using one timebase per pass. Equal ticks are
valid. A null record bypasses timing. A missing, failed, or regressing clock
makes durations unusable without changing the finish result; a failed or
regressing read stops further sampling. Each call resets the record and does
not retry the pass.

Split-view work runs from draw entry to drain entry, and each drain span ends
when its callback returns. The copy span measures a call to the copy adapter
for the prior submission and records its raw result, which may leave completion
unknown. The remainder is pass elapsed time minus closed spans; it includes
any unfinished work. These are caller-side elapsed intervals, including
synchronous waits, not GPU timing. The wrapper grants no display or lifetime rights.
