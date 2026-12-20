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
  draw. For the same frame and current incarnation, use that single effective
  mode for presentation, both HUDs, and effects. Record skips and faults so a
  later caller cannot reuse an obsolete approval.
