# Accepted-contact ownership

This freestanding C component carries a player's charge and grip snapshot from
attack send or projectile launch to an accepted direct contact. It tracks one
winner per damage class using opaque keys; it does not dereference them.

## Caller contract

- Initialize `AcState` with `ac_init`. Serialize all calls and callbacks for
  that state. Callbacks must not reenter the component.
- Capture a positive owner key, owner generation and charge epoch together
  with charge and maximum grip at send or projectile launch. A projectile's
  later send uses the launch snapshot. Use the non-player path only for a
  positively identified non-player action; unknown ownership is an error.
- Deliver the accepted winner, with its live recipient and damage class, after
  arbitration. Deliver letter and projectile releases, damage clears and
  recipient retirement before recycling the corresponding identities. Enforce
  recipient incarnation at both delivery and consumption: pass the same
  incarnation ID for that lifetime, or use zero only when the caller guarantees
  that clear and retirement prevent reuse across incarnations.
- Bind each ratio or reset to its current accepted event. No other winner for
  that class may intervene between accepting the event and consuming it. There
  is no per-hit token, so matching recipient and damage class alone cannot
  distinguish successive winners.
- `reset_if_current` must atomically compare the snapshot's owner, generation
  and charge epoch with that owner's current bank. On a match, clear only that
  owner's charge and advance its epoch in the same operation. Return positive
  for a reset, zero for a stale snapshot, or negative for an error. A stale
  snapshot leaves the charge unchanged.

`AC_SNAPSHOT` uses the accepted player's snapshot. `AC_NO_CONTACT` covers
previews, cleared state and self-contact. Previews leave the current winner
untouched. `AC_ERROR` covers missing or stale provenance and sticky errors.
Only `AC_NONE` permits the normal non-player or non-direct path; previews,
cleared state and provenance failures must not substitute player one.

The synthetic tests exercise ownership and invalidation. The freestanding
R5900 `-O2` build has no undefined symbols; `-Os` emits a `memcpy` reference and
is outside the verified build. This component has no live integration and
does not establish boss damage.
