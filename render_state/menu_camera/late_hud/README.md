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
