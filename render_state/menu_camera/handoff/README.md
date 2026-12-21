# Frame-copy handoff

This freestanding C11 component reads `McdState` for the current
build and holds one separate submitted-frame record for display copy. In the
ordinary scheduler order, the CPU builds and finishes N+1, the display-copy
call handles N, and only then is N+1 submitted. Frame IDs must count consecutive
scheduler passes, including a pass that skips the scene. They must not wrap.

## Caller contract

- Start with a zero-initialized `MchState` only when no prior submission or
  copy is unaccounted for. Use one serialized owner. The handoff never changes
  `McdState`, starts graphics work, or retains or releases resources.
- `mch_build_mode` describes the current CPU build. Before scene consumption
  it returns `MCH_BUILD_UNKNOWN`; the initial HUD overlay cannot infer a layout
  from the previous frame. Keep the priority-2 control helper, including
  selection updates, separate from the later health and grip draw. The early
  control helper does not depend on the scene decision. Once the scene is
  consumed, per-view drawing and later effects can use the current result.
  `MCH_BUILD_SKIPPED` is separate from a fullscreen scene.
- After all packet-building work is final, reserve the ordinary submission
  with its verified build outcome and actual copy binding. A finished scene
  may reserve its exact mode; a skip may reserve only independently attested
  fullscreen, fade-only output that will actually be submitted. The skip
  alone records no image. Sample `candidate.identity_gen` and
  `lifecycle_published` freshly together at reservation for that exact current
  frame; never reuse cached build identity. Protect the frame and its evidence
  through submission. Reserve a new strictly increasing submission ID before
  dispatch; do not dispatch if reservation fails.
- Acknowledge that exact reservation as `MCH_SUBMITTED` only on affirmative
  acceptance of the final submission with that binding. A confirmed
  non-submission can clear the reservation, with a new ID required for any
  retry. A failure without proof that nothing was submitted is
  `MCH_SUBMIT_UNKNOWN` and blocks progress. Only a successful submission
  becomes pending.
- At the following ordinary copy call, supply independent evidence that the
  exact submission completed on the GPU and that the exact submitted contents
  and binding are retained under a live lease through the copy's last read.
  Completion is not a path-idle observation, CPU render return, packet bank,
  vblank, or uncorrelated interrupt counter. The source ID names the whole
  ordered source set, the source generation changes on backing reuse, and the
  layout ID names the immutable copy shape and format. That binding and the
  submission ID identify the old contents, including when an address is
  reused or overwritten. The caller must independently enforce all these
  properties; the component compares the supplied evidence without using the
  renderer's current lifecycle to reclassify the old submission.
- `mch_begin_copy` authorizes at most one copy and returns its recorded mode
  and binding. Dispatch only on success, using that record. A withdrawal
  does not alter the old pixels or grant access to retired sources. An
  unavailable or changed lease, a missing or bypassed copy call, or an
  unknown copy outcome keeps the slot blocked. Acknowledge only a confirmed
  completed copy, including its last source read, with the same handoff frame
  and lease. Do not retry an issued copy on an unknown result. No failed
  proof or acknowledgement selects a fullscreen copy.

This component has no runtime wiring and supports only the ordinary order.
It does not provide recovery for bypasses, certify scan-out, attest a native
completion ticket, or establish that a retention lease survives retirement.
It cannot advance to another tracked submission without the preceding copy
acknowledgement. The caller
must prove that acknowledgement before submitting the next frame. Resource
release remains governed separately by GPU and CPU ownership.

## Retained copy geometry

When intentionally reusing the preceding source pages, call
`mch_split_draw_copy_clear` inside **both** actual split scene draws before any
writes. It checks the consumed, published split decision for the current frame
and the cleared sequence for the immediately preceding submission. Supply a
separate record frozen from that exact successful submission; passing the
mutable handoff record is not evidence. `NULL` is only for initial quiescence
with no prior attempt or submission. Issuance, uncertain completion, and proved
non-submission do not clear the gate. A completed fullscreen or fade-only
prior is allowed, as is a new current identity that has not regressed.

This is a repeatable numeric check. The caller must use the same live serialized
handoff/decision pair, verify current bindings and no intervening work, and
independently establish the actual lease, last source read, allocation, and
fresh scanout exclusion. It does not replace checked packets or grant rights.

Freeze a `CopySurface` with the finalized submission. Its layout ID must
identify immutable geometry and format from reservation through the copy;
assign a different ID if the geometry changes. Use `copy_layout_plan` after
`mch_begin_copy` issues the exact lease, or from the ordinary finish caller's
copy callback. It reads the retained submission and lease, independent of
the new build or current lifecycle publication.

For split CT32, each rectangle starts at its own source's local origin.
The sources occupy consecutive page ranges in upper/lower order. Both
rectangles target a disjoint destination surface, with the lower rectangle
placed at half the frame height. The plan only calculates rectangles and
does not start a copy. Fullscreen and attested fade-only are separate
outcomes; neither produces split geometry or authorizes a fallback.

The caller must establish independent GPU completion, retain the submitted
contents and source backing through the last read, and verify ownership and
availability of the destination. The helper cannot detect changes to backing
or geometry hidden behind unchanged identities, or establish rendering, copy
completion or ownership. Rejection leaves output untouched.

Callers that need the ordinary split-display packet can use `copy_packet_build`
from `copy_packet.h` with the same issued handoff, lease, and frozen surface.
It calls the layout helper and writes the 160-byte CT32 packet into a caller-owned
`CopyPacket` (16-byte alignment) only for the split route. The other routes
retain their meaning and leave the packet untouched. The caller must keep the
output separate from the inputs and manage its storage and any subsequent use.

The split-only `copy_split_packet_build_checked` also requires fresh,
independent destination proof for the issued submission, retained lease and
display window. Verify the ordinary window separately; for early copy use the
window supplied to the callback and ensure the later copy is suppressed. The
proof must match the frozen whole CT32 image, including both halves and pitch
equal to width. On refusal, do not submit the copy or fall back.

The caller owns safe scanout, exclusive access, and retention of the source,
destination and packet through their last use. Encoding grants no rights and
does not submit, confirm completion or authorize reads.

### Single full surface

`copy_full_layout_plan` and `copy_full_packet_build` are separate from the
split path. At exact submission acknowledgment, retain the immutable
`CopyFullSurface` only if the caller has independently identified one
complete CT32 surface for the actual fullscreen scene or fade-only
submission. Freeze its geometry and intended destination with the layout
ID. Copy mode alone, contiguous split pages and the current frame cannot
supply that proof. A skipped scene remains a fade-only submission.

After the real handoff issues the prior lease, pass the verified display
window and independently author a `CopyFullDestination` for that exact
submission, lease and window. For early copy use the `MchDisplayWindow`
supplied to its copy callback; separately verify the ordinary window in
that route. The live destination must match the frozen destination, and
both complete rectangles must be disjoint, in bounds, and use CT32 page
alignment and pitch equal to width. The encoder emits one zero-origin,
unscaled rectangle into a separate 96-byte packet aligned to 16 bytes. It preserves
`COPY_ROUTE_FULLSCREEN` versus `COPY_ROUTE_FADE_ONLY`.

The caller owns destination authorization, exclusive access, a safe display
window, and retention of the exact prior contents through the confirmed
last read. The helpers compare attestations; they neither acquire rights
nor dispatch, acknowledge, or prove completion. On refusal, do not use
the output or try another format as a fallback. The legacy 160-byte builder
still leaves its output untouched for either full-surface outcome.

## Tests

The host tests drive the menu-camera decision with synthetic proof objects.
They cover pause transitions, source reuse and reservation after an identity
change. The finish fixture compares full packet bytes and bounds against the
repository's Python split display copy packet builder. These checks do not
establish native GPU completion or source retention.
