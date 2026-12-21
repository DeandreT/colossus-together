# Runtime foundation — not a complete co-op mod

This package contains standard-library-only infrastructure, not co-op gameplay,
hooks, an injector, or a runtime lifecycle. It never opens an emulator on import,
discovers processes, changes emulator configuration, starts/stops a game, loads a
save state, uses SSH, or reads/copies game ROM assets. No gameplay or emulator
integration has been validated by these offline tests.

## PINE

`PineClient('/explicit/absolute/socket/path')` connects lazily and keeps one Unix
connection until closed. Use it as a context manager. `read8`, `read32`, `read64`,
and `read_bulk(address, size)` accept only physical EE RAM `[0, 0x02000000)`;
word reads/writes require natural alignment. Bulk reads use bounded Read8 batches
(default maximum total 1 MiB). Frame lengths and complete replies are validated.
The timeout is a whole-frame deadline, including fragmented reads; each bulk
batch gets its own deadline. There is no automatic reconnect/retry within an
operation, especially for uncertain writes. A later explicit call can reconnect.

The PCSX2 server may service one connected client at a time. A continuously
connected monitor can therefore block a separate controller even while the
monitor is idle between requests. Share one serialized client within a runner;
if diagnostic processes must share the endpoint, release their connections
between transactions. That does not remove the single-writer requirement for
patches, commands or telemetry acknowledgements.

`uuid()`, `title()`, and `status()` query PINE metadata. UUID is the game's CRC,
not a secret. `write32` only checks address/value/protocol bounds; use the patch
runner for identity, pause, whitelist and expected-word guards. Protocol source:
https://github.com/PCSX2/pcsx2/blob/master/pcsx2/PINE.cpp

## Offline object linking

`link_object(object_bytes, {'.text': address, '.data': address, '.bss': address},
externals={'helper': address})` returns immutable payload bytes (including zeroed
BSS) and named global/weak exports. Supply every allocated PROGBITS/NOBITS
section, including `.rodata` or section suffixes if present. There is no automatic
layout, cross-object symbol resolution, executable loading, GOT, or ABI adaptation.
Allocated MIPS `.reginfo`/`.MIPS.abiflags` metadata is not emitted.

Only ELF32 little-endian MIPS ET_REL and REL relocations NONE, 32, 26, HI16,
LO16 are supported; unknown runtime relocations, COMMON/unresolved symbols,
unpaired HI16, overlap, bad bounds/alignment and cross-region jumps fail closed.
HI16 pairs with the next LO16 for that symbol in the same relocation section,
including multiple pending highs and signed-low carry. Non-allocated debug
relocations are ignored. Sony EE EABI and hand-written LLVM O32 containers can
be parsed, but **the caller must ensure calling convention, instruction-set,
register, stack and ABI compatibility**. This is not a general MIPS linker.
Input is limited to 16 MiB, sections to 4096, and output to 32 MiB.

## Reviewed patch plans

`runtime.runner.apply_reviewed_plan(client, patches, code_ranges=[(start,end)])`
requires paused status and exact UUID `C19A374E`. Ranges are explicit half-open
physical EE **code** ranges chosen by the caller; this package does not determine
whether a range is safe or reserved. Use `WordPatch(address, expected, replacement)`.
All guards are read before any writes. Every write rechecks identity, pause and
its old word, then reads back its new word. Successful and partial-error receipts
record confirmed and uncertain attempts (`PatchError.receipt`). There is no
automatic rollback. Call `rollback_reviewed_plan` explicitly with the receipt;
it only restores words still equal to this plan's replacement, skipping foreign
values. No-op or duplicate patches are rejected.

**PINE offers no transaction, memory ownership lease, or atomic compare/exchange.**
Another writer can race between checks and writes, even while emulation is paused.
Use exclusive external control. Receipts are in-memory records, not proof of
exclusive ownership or durable recovery; callers must retain them if needed.
A transport error can leave a write or rollback uncertain; rollback error receipts
include uncertain addresses separately from confirmed restorations. Do not blindly retry.
Instruction-cache visibility, safe hook selection, allocated code storage, ABI
correctness, reversible gameplay state, synchronization, and any future injection
lifecycle remain the integrating runner's responsibilities.

A paused CPU is not necessarily at a safe function boundary. Never overwrite an
active function body with a different instruction layout while its program
counter or a saved return address can still refer to that body. Place replacement
code in a new owned region and redirect a same-layout entry/call seam; retain the
old body until all in-flight calls have returned. Activate new shared layouts at
the replacement's entry, not halfway through the old call.

Handwritten helpers also need R5900 instruction validation independently of ELF
metadata. For example, the game's floating-point comparisons use quiet EQ/OLT/OLE
encodings (`0x32`, `0x34`, `0x36` in the COP1 function field). Generic MIPS
assemblers can encode `c.lt.s` as signaling LT (`0x3c`), which is not interchangeable
with the EE instruction used here. Explicitly assemble the intended quiet form
and inspect its bytes. Tests that emulate generic MIPS comparisons can otherwise
hide an incompatibility even when the arithmetic formula is correct.

An emulator IPC acknowledgement does not necessarily mean an asynchronous
operation has completed. In particular, do not copy a savestate immediately
after requesting its creation: wait for the output file to be closed or
atomically replaced, validate the archive, and check expected captured state
before using it as a recovery point.

When passing an address to GNU `ld -Ttext`, format it with an explicit `0x`
prefix. A decimal-looking string can be interpreted as hexadecimal. Validate the
linked section address and decode every published J/JAL target back into an
approved executable extent; fitting the payload in reserved storage does not
prove that its branch relocations point there.

`runtime.ee_calls` emits fixed-target C-to-native call veneers that align the
stack to 16 bytes and preserve full-width SP, GP and RA. Do not assume an EE C
caller is already 16-byte aligned: its frame can leave SP at an 8-byte boundary.
The veneer supports the eight register arguments, not additional stack-passed
arguments. Native target identity and executable ownership remain caller checks.

EE hooks must not use the kernel-reserved `k0`/`k1` registers as working values:
an interrupt can overwrite them between instructions. Capture an ordinary
register before using it as scratch, then restore it on every return path.
Using `at` requires `.set noat` and full-width preservation. Merely saving `k0`
once does not protect a later temporary value held in it from an interrupt.

## Linux test isolation

PCSX2 appends `PCSX2` to `-datapath`; pass the private profile's parent directory.
Use a separate PINE slot and socket location rather than sharing a running
emulator's socket or memory cards. `profile.prepare_profile` copies inputs and
rewrites paths; it never refreshes an existing modified profile over its saves.
It skips `inis/secrets.ini` (ASCII case-insensitive) and refuses direct source
references to that basename before reading it. Other extra INIs still follow
the normal copy rules.

Never copy account settings into a test profile. PCSX2 v2.8.2 can save
window settings to `PCSX2.ini` even with `-nogui`, and can create
`inis/playtime.dat` on exit. It replaces the INI via a sibling temporary
file. To keep a generated seed pristine during disposable testing, use an
initially byte-identical, writable private `inis` copy at the same private
runtime path. Use replaceable files, not an individual read-only mount for
`PCSX2.ini`, and keep all prepared absolute paths on private storage.
Preserve all real or used saves. The helper preserves modified or extra
files and refuses to overwrite the destination; regenerate into a fresh,
empty destination.

For this project's supported revision, select
`--selected-serial SCUS-97472 --selected-crc C19A374E`. With both flags the
helper uses `SCUS-97472_C19A374E.ini` if present, otherwise `C19A374E.ini`,
and copies only that game's settings and referenced controller profile.
If neither exists, it checks the main settings for the selected target.
The manifest records the pair. `--selected-serial` alone is a multi-revision
copy and does not validate a specific target CRC.

Use `--no-pine` (Python: `enable_pine=False`) to write `EnablePINE = false`
in the main INI and disable existing PINE enable entries in copied extra
and game settings. This includes every copied revision of a selected serial.
Named input profiles have no supported PINE setting; the option does not
change their bytes beyond normal pause processing. Ambiguous INI syntax
that could hide an override is refused before writing. PINE remains enabled
in the main INI by default, and the slot is still validated. This changes
the generated PINE setting only, not HostFs, SDL, or process isolation.
Use a separate destination to change this option on an existing profile.

For PCSX2 v2.8.2, it reserves standalone `Keyboard/Pause` for `TogglePause`
for matching selected game configurations, or for the main INI if none applies.
An enabled named profile owns the hotkey map; otherwise game bindings take
precedence per key over the main INI. A loaded named profile owns pad bindings
even when it does not supply the hotkeys. Without one, a game binding replaces
the main list for that key; an explicit blank also replaces it.

Main and selected-game INIs can repeat supported Pad1/Pad2 control assignments.
Each value is validated on its own and emitted in list order, including standard
SDL button and signed-axis values. Recognized `[Hotkeys]` keys also support
ordered alternatives. Repeated main hotkeys accept keyboard and supported SDL
inputs; selected-game hotkeys still accept keyboard inputs only. A blank entry
does not register a binding, and a higher-priority list, even if blank, replaces
the lower list. Motors, paths, and other scalar keys must remain unique.
Existing `TogglePause` lists are preserved, with standalone `Keyboard/Pause`
appended only when needed. A single main binding is overridden as before.
The reserved `Keyboard/Pause` check conservatively scans effective alternatives
of other hotkeys and configured controls for that key, even in a chord PCSX2
cannot register. Disabled pads and inactive multitap slots are ignored. This
check is separate from the opt-in state and control shortcut checks and does not
cover a later launch with a different CRC.

Use `--check-coop-bindings` (Python: `check_coop_bindings=True`) with an explicit
serial and CRC to check the private configuration before writing. Both emulated
main slots, Pad1 (port 1A) and Pad2 (port 2A), must be DualShock2 and have a
supported direct input. Pad type resolves game → named profile → main; the
binding map follows the rules above. The check reports a shared input and the
two pad actions using it, including overlaps on secondary alternatives and
individual members of `&` combinations. PCSX2 handles direct pad bindings as
axes, so a combination member can activate the action on its own.

The check covers common exact Qt keyboard names (letters, digits, F1–F12,
arrows, and common navigation/modifier keys), standard SDL buttons, signed
stick axes, and the auto-mapper's `+LeftTrigger` and `+RightTrigger`. It treats
leading zeroes in SDL device numbers as aliases and normally treats opposite
stick signs as distinct. It rejects a cross-pad opposite-sign pair if the
inactive sign can clear a direct action held by another enabled physical
input mapped to that same action. Aliases, repeats and the two signs of one
axis are one physical input for this check. Negative trigger directions are
unsupported. Blank, motor and disabled bindings do not count, except
`Pressure` with an effective `PressureModifier` of `0.50`: even with
`PressureScale = 0`, its events can
rescale held button pressure. The modifier resolves game → named profile →
main, with a default of `1`. The check counts either sign of the same SDL
stick axis for that `Pressure` binding. `Pressure` and `Analog` (mode toggle)
never qualify as the pad's direct action.
Nonblank macro triggers, unsupported source spellings or aliases, SDL hints
with active SDL bindings, malformed combinations, and unmodeled scaling,
deadzone or inversion settings are inconclusive. A pass means disjoint
supported configured inputs, not connected hardware, independent devices, or
a playable layout. The check does not change the generated files or manifest.

The opt-in check also rejects a mapped pad input shared with an effective
standalone save-state, load-state (including backup and fixed slots), VM reset,
`SwapMemCards`, or `ShutdownVM` request shortcut. It also checks `TogglePause`,
`OpenPauseMenu`, `FrameAdvance`, `ToggleFrameLimit`, `ToggleTurbo`, `HoldTurbo`,
`ToggleSlowMotion`, `IncreaseSpeed`, and `DecreaseSpeed`. It sees only retained
bindings: a single main `TogglePause` replaced by `Keyboard/Pause` is not
scanned, and the separate `Keyboard/Pause` reservation still applies.
For these shortcuts, it also rejects chords of two to four distinct controls
when every member is mapped and both pads contribute. The full-pad check also
rejects these chords when all members are mapped to one pad. This includes
keyboard keys, named SDL buttons, signed SDL stick axes, and positive named SDL
triggers.
Opposite signs of the same SDL device axis cannot complete the chord together.
When an inactive sign clears an ordinary direct action, that zero write
does not add a shortcut member. The half-modifier `Pressure` check still
counts both signs for shortcut conflicts.
The diagnostic identifies one mapped pad action per chord input, the
registered shortcut, and its effective settings layer.
Partial overlaps, repeated controls, chords longer than four inputs, other
shortcuts, and unsupported spellings are outside this additional check. The
existing INI syntax is unchanged.

Use `--check-coop-sticks` (Python: `check_coop_sticks=True`) to also require all
eight left- and right-stick directions on both pads. It implies
`--check-coop-bindings` and requires an explicit serial and CRC. Each direction
needs a supported enabled direct binding. Alternatives and individual
combination members count. One control cannot drive different stick directions
on a pad, except that opposite signs of one SDL stick axis may drive opposing
directions of one logical axis. Across pads, the two signs are always one
control when either mapping drives a stick direction, including when the other
mapping is a button. Same-pad non-stick sharing follows the existing policy.
Partial layouts remain valid under the older check. This checks configuration
only and leaves the output and manifest unchanged.

Use `--check-coop-pads` (Python: `check_coop_pads=True`) for a conservative
full-pad check. It implies both checks above and requires an explicit serial
and CRC. Each DualShock2 needs enabled direct mappings for all eight stick
directions and all 16 ordinary buttons: face, D-pad, L1–L3, R1–R3, Start,
and Select. The same physical control cannot drive different required actions,
even on the same pad or through opposite signs of an axis. The exception is
opposite signs for opposing directions of one logical stick axis on the same
pad. Alternatives and aliases for the same action are allowed, and individual
chord members are checked.

Analog and Pressure remain optional. The full-pad check also rejects a
required action sharing its pad's enabled Analog toggle on the same key or
axis sign, or sharing Pressure with an effective `PressureModifier` of `0.50`.
For half-Pressure, both signs count because even a zero-valued event can
rescale pressure. `AnalogScale = 0` and an effective `PressureModifier` of `1`
do not add a same-pad restriction. The lighter checks are unchanged. This
checks configurations, not hardware, guest, or gameplay behavior.

For hardware-rendering tests without taking over the desktop, use an explicitly
headless compositor and its own Xwayland display. An Xvfb display alone may not
provide a Vulkan presentation queue, and software-rendered OpenGL results are
not GPU performance evidence. Force the emulator's Qt XCB backend and do not
inherit the user's live Wayland display. Flatpak still needs its authorized
audio socket; an audio-error dialog invalidates presentation testing even if
game counters continue to advance.

The pause binding is `Hotkeys/TogglePause`, not `Hotkeys/Pause`. Check that the
chosen keysym exists on the assigned X server; F13 is not universally mapped.
For a sandboxed X11 client, translate the verified host process through its
`NSpid` metadata before comparing `_NET_WM_PID`. A namespace PID by itself is not
an ownership check.

Run offline checks from the project root: `python -m pytest tests/test_runtime*.py`.
