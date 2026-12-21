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
