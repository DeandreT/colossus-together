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
frame/identity/publication comparisons bracket the copy. The current
identity must be at least the latest scene identity and, before an early
copy, at least the pending submission's identity (including fade-only).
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
