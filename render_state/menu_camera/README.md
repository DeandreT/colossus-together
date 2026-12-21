# Menu camera frame decision

This freestanding C component classifies caller-supplied evidence for an exact
incoming camera and issues at most one render approval per frame. An attested
gameplay camera can draw in split mode. Pause, a fixed camera, or a withdrawn
lifecycle can select fullscreen when the camera is still valid. If fullscreen
state needs restoration, preparation verifies fresh evidence after draining
and again after restoring. The component has no runtime wiring.

## Caller contract

- Serialize calls to each `McdState` and do not reenter from callbacks. The
  caller owns evidence reads, camera and owner lifetimes, drain/restore
  callbacks, frame numbering, and lifecycle publication. Selecting a render
  mode does not publish or withdraw that lifecycle.
- Supply the current nonzero, non-reused incarnation identity from evidence
  read through preparation, consumption, completion, and presentation queries.
  Advance it on camera or owner replacement or retirement, slot changes, and
  lifecycle withdrawal or republication, even when numeric addresses and the
  eventual published flag match. A per-read sequence proves freshness only;
  it and the addresses cannot prove continuity through a wait. Pass unknown
  identity when continuity cannot be established.
- For a clean fullscreen approval, attest each actual cached shadow bank
  independently in the same coherent read. Verify its binding and both drawing
  contexts against independently known full dimensions, viewports, and color
  and depth targets. Only then set the corresponding `fullscreen_bank_seq`
  to that read's nonzero `evidence_seq`. A clear dirty flag, successful restore
  callback, previously verified bank, or the other bank's confirmation cannot
  supply this evidence.
  Leave the field zero when the bank cannot be verified. Missing or stale
  confirmations withhold approval. Classification, split, fade-only, and
  entering dirty fullscreen drain/restore do not require a confirmation.
  The API checks the sequence values. The optional `shadow_geometry.c` helper
  compares typed observations to independent expectations for the full-origin
  viewport and writes both confirmations only after all four contexts match.
  Call it from each evidence read, including after drain or restore; pass a
  null observation to clear the confirmations when unavailable. Keep the
  ordinary evidence and callback result semantics: missing geometry alone
  should not prevent split, fade, or entering the dirty fullscreen path.
  The caller must still establish binding, packet/context identity, ownership,
  exclusion, targets, and synchronization. A numeric match attests none of
  those and does not authorize drawing.
- In a qualified dirty fullscreen restore, `mcd_rebuild_fullscreen_geometry`
  can compute numeric replacements from the exact post-drain read and
  independently complete bank expectations. Mark a bank complete only when
  its metadata and both target-word pairs are known, including valid zeros.
  The helper preserves each context's SCISSOR bits outside the four fields.
  Its output has no observations or confirmations. Apply it only with the
  actual completion, lifetime, coverage and exclusive destination guarantees
  intact; then read back both banks afresh for the fullscreen verifier.
- Use the action from a successful `mcd_consume_render` as permission to draw.
  The fullscreen fallback from `mcd_query_effective_mode` is not permission to
  draw. Use the effective mode for presentation, HUDs, and effects of the
  current build only once that frame's decision is available. Keep the earlier
  selection helper at its existing cadence, independent of the scene decision.
  Record skips and faults so a later caller cannot reuse an obsolete approval.
  The ordinary display copy presents submitted frame N after the CPU builds
  frame N+1 but before N+1 is submitted. Copy requires frame N's own verified
  layout and binding, and proof that its source remains valid. The new
  decision, current player visibility, and fullscreen fallback cannot
  establish that, and this API grants no permission to copy. The
  [submitted-frame handoff](handoff/README.md) and
  [late per-view health and grip draw](late_hud/README.md) are separate
  components. The [ordinary finish caller](finish/README.md) sequences them
  after early selection work without changing selection cadence.

`McdEvidence` appends two `uint64_t` fields as `fullscreen_bank_seq[2]`. Prior
member offsets are unchanged; `sizeof(McdEvidence)` grows from 184 to 200 bytes
on the tested host and R5900 EABI. Recompile all callers and update any mirrored
evidence layout before using this interface.

## Optional local split setup

Inside `draw_view`, after binding the current local DC and before the first
scene draw, use `split_setup_packet_build` to prepare the canonical 112-byte
packed A+D setup. Immediately before issuing it, refresh the independent
expectation and use `split_setup_packet_check` on the exact immutable bytes
and length. If either check refuses, fail the view without issuing setup or
scene work.

The builder describes disjoint 512×224 CT32/Z32 halves at pitch 512. The
verified binding selects the context independently of the player. The caller
supplies the exact mask and primitive policy, and still owns resource
lifetime, ordering, cache visibility, and base-camera proof. This is a
CPU-only builder and checker with no active caller. HUD and blend paths do
not inherit the setup; each has its own context, origin and restoration
obligations.

## Optional camera obstruction eye

Inside the actual split `draw_view`, supply the requested orbit and fresh
first-hit or clear evidence for its exact target-to-eye segment and view.
Independently verify the current frame, identity, actor and camera
incarnations, and hold those bindings and the orbit through the draw.
`camera_obstruction_eye` returns only a private candidate eye. It preserves
the requested eye for a clear segment and conservatively checks the
minimum distance against the final stored coordinates on either path.

Revalidate the live binding and orbit immediately before using the eye.
Keep the supplied base camera, orbit, up and direction unchanged. If
evidence is unavailable or the check refuses, fail the view without
updating the camera or drawing. The helper does not query the scene,
certify swept-volume clearance, or supply runtime or native authority.
