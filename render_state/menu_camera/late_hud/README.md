# Late per-view HUD

This component pairs a per-view gate with the health and grip drawing helper.
Call after a successful finish of the active view and before
its drain, with no packet builder open and the consumed split decision still
in `MCD_PHASE_RENDERING`. Use one zero-initialized `LateHudState` shared by both
views for the decision owner's lifetime. The priority-2 selection helper stays
at its existing cadence and is not gated by the late draw.

- Supply the fresh current frame, identity and lifecycle publication
  independently of the per-view finish evidence. Rebind, replacement and
  retirement of a HUD actor or DC must advance identity, including same-address
  reuse. Invalidate the decision on a veto or fallback; close the finish window
  before drain or loss of view ownership.
- Attest the active DC and viewport's actual coordinate convention: `LOCAL`
  for view-local coordinates or `LEGACY` when the lower view adds half the frame
  height. Supply `UNKNOWN` when it cannot be proved. The gate checks it against
  the helper's origin flag (nonzero is local), without changing state. Neither
  that flag nor an address proves the convention. A matching origin is not
  evidence that split is published; attest publication and identity separately.
- Keep the frame, finish window, viewport, DC, convention, state, bindings,
  lifetimes and callbacks stable throughout the serialized call. State must be
  readable through `0x14f`; the aligned DC must be resident and readable through
  `0x67`. Callbacks cannot yield or reenter. `snapshot` validates the exact
  actor's current READY, generation-bound bank and returns complete vitals.
  `chain_dc` must queue the full context both times.

Missing or mismatched origin evidence invokes no callbacks and leaves the
view eligible for a corrected call in the same frame. Once an eligible call
reaches the helper, that view's attempt counts even if its bank is invalid.

The synthetic fixture links the decision and HUD helper. It checks both paired
origins, mismatches before any callback, and the frame, view and bank guards.
It uses a fresh low-address mapping for the helper's 32-bit DC field. The
component has no runtime wiring; the tests do not attest live origin,
publication, current identity, graphics completion or surface lifetime.

## Optional local HUD packet writer

Prepare a separate writer and aligned storage for each view attempt with
the current LOCAL 512×224 DC offsets. Keep one stable binding that forwards
the actual complete `begin`/`reg`/`end` stream in order. The writer cannot
detect an omitted whole optional fill. It encodes the helper's variable
health and grip bars and per-player indicators, including exhausted grip.

Defer `chain_dc` into one private group in this order: full DC setup,
reserved HUD, full DC restoration. Never issue from either chain callback
or move HUD past restoration. At the verified drain, take the packet
exactly once and set its actual length in place before exposing the group.
A positive length includes the GIF tag: P1 uses 15/18/21 quadwords and
P2 uses 18/21/24. No snapshot is a normal skip. A transport failure
withholds the whole group and fails the pass through drain.

At that drain use `hud_packet_take_for_context` with the independently
verified LOCAL HUD target, including its context, DC, offsets and masks.
Do not infer the target from the scene or player pad. Keep the full setup,
reserved packet and full restoration private and ordered through take.
Forward the original callbacks unchanged; the writer selects the
context-specific entries at take. `hud_packet_take` remains context 1.
Use context 0 if proof is missing: begun work fails without a valid tag
or retry, while a missing snapshot still skips normally.

Reuse storage only after the last reader. The writer issues nothing and
does not draw or establish authority, lifetime or completion.

### Optional extra numerical restore

For PCSX2 2.8.2 semantics, `hud_extra_restore` can encode the six
additional A+D words for a positive, once-taken HUD packet. It needs
independently verified target setup and restoration, and a current shadow
of the full legal effective words, including finite nonzero latch Q.
Keep HUD AC=1 through the effective PRIM write and restore saved AC last.
The helper does not gather state, restore targets or hidden state, add a
tag, or issue work.

Keep the whole group private if extra restoration cannot be encoded.
A zero-packet snapshot skip needs no extra restore. At a serialized
boundary with no primitive in progress, preserve the group's setup, HUD
and restoration order and start subsequent work with a fresh nonempty
GIFtag.

### Optional active-split CT32 take

At the verified drain, `hud_ct32_take` replaces the legacy take for an
independently attested LOCAL 512×224 CT32 target with `FBMSK=0xff000000`
and masked depth writes. Verify the target, DC, context and offsets
independently of the scene or player, and supply a current effective
shadow. It encodes one tag, clears PABE and SCANMSK for the HUD, then
restores their saved values and the six extra words with saved AC last.

The caller owns separate full target setup and restoration. Keep the
whole group private at a serialized empty primitive boundary until the
drain accepts it, then use the exact taken length once. No snapshot
needs no proof. A failed take withholds the group; do not expose it,
fall back, or retry uncertain begun work. Keep storage through the
last reader and start subsequent draws with a fresh nonempty GIFtag
and fresh vertex attributes. This only encodes bytes; it does not
activate rendering or establish live or hidden state.

### Optional active-split target group

`hud_target_group_take` packages target setup, the CT32 HUD payload, and
saved target restoration in one tag. Prepare in the actual active LOCAL
split draw and forward both `chain_dc` calls and every `begin`/`reg`/`end`
event in order. At the verified drain, independently attest the current
frame, identity, view, actor, DC, context, and offsets. The 512-pitch
layout needs two adjacent 56-page CT32 color halves and two separate
56-page Z32 halves, all disjoint and owned through use.

Supply current execution-position HUD state and exact, legal full
`FRAME`, `ZBUF`, `XYOFFSET`, and `SCISSOR` words for restoring the selected
context. Use canonical CT32/Z32 wire words: Z32 uses wire PSM 0, not
PCSX2's internal `0x30`. A matching tuple cannot establish actual live
allocation or freshness. With the legacy take, a wholly omitted optional
fill looks absent; the caller must guarantee complete forwarding.

Reserve up to 42 quadwords at a serialized empty primitive boundary
without competing access. Keep the whole pass private until validated,
then use the exact positive length once and retain storage through the
last read. A missing snapshot skips; failed begun work holds the pass
without exposure, fallback or retry. Later draws need a fresh nonempty
tag and fresh vertex attributes. This only encodes bytes.

For exact HP and grip fills, use `menu_finish_frame_checked_hud` for an
ordinary pass or `menu_finish_slots_begin_checked_hud` for a staged pass,
and `hud_target_group_take_checked` in each verified drain. Supply two
disjoint caller-owned records. Each verified LOCAL finish records its
one snapshot in its own record.
Keep the records read-only in callbacks: they bind the
snapshot result, raw vitals and the draw's own integer widths to that finish.
Take with the corresponding record before closing the window. A recorded
snapshot rejection or invalid vitals skips only with no forwarded stream;
a valid snapshot requires a complete group with exactly those two fills,
including absence for zero widths. Missing or mismatched evidence fails.
Keep both groups private until both drains succeed; on refusal withhold both
and fail the pass without retry or permissive take.

For a staged pass, the records are used only during begin, including the
drains. Initial `NOT_READY` leaves them untouched for the same-pass retry.
The original early-copy and slot ownership rules apply. Keep the packet
groups private through UI, LATE, and COPY, and expose them only from the
owned SUBMIT slot. A failed drain grants no continuation.
