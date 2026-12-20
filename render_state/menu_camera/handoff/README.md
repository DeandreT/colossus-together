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

## Tests

The host tests drive the menu-camera decision with synthetic proof objects.
They cover pause transitions, source reuse and reservation after an identity
change, but do not establish native GPU completion or source retention.
