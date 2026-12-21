"""Prepare a private Linux PCSX2 profile, without launching anything.

Use ``prepare_profile(source_root, destination_parent)`` or
``python -m runtime.profile SOURCE DESTINATION --dry-run``. Pass DESTINATION
to PCSX2's ``-datapath``: PCSX2 itself appends ``PCSX2``. Never point this at
your normal profile. A new destination must be absent or completely empty;
an existing generated destination is validated, never refreshed or overwritten.
Changed private cards/settings deliberately fail validation and remain intact.

Sources must be stable while preparing. Symlinks are rejected, including parent
components. Configured source folders outside source_root need explicit
``allowed_source_dirs`` approval; approval permits reads, never source writes.
Only a selected serial's game settings and their named controller profiles are
copied, even when copying shared settings is disabled. Select a CRC as well to
prepare one exact revision, with the PCSX2 CRC-only filename as fallback. The
private pause key is added to the effective map without replacing alternatives.
Main and selected game INIs accept ordered alternatives for supported
Pad1/Pad2 digital and signed-axis bindings and recognized hotkeys.
This is a profile preparer, not a mod installer or launcher.
"""

import argparse
import configparser
import hashlib
import io
import json
import os
import re
import shutil
import tempfile
from codecs import BOM_UTF8
from pathlib import Path


class ProfileError(ValueError):
    """Unsafe, ambiguous, or non-idempotent profile request."""


def _path(value):
    path = Path(os.path.abspath(value))
    for part in (path, *path.parents):
        if part.is_symlink():
            raise ProfileError(f"Symlink is not an approved source/destination: {part}")
    return path


def _inside(path, roots):
    return any(path.is_relative_to(root) for root in roots)


def _resolve(value, root, allowed):
    value = value.strip().strip('"')
    if ".." in Path(value).parts or "\\" in value:
        raise ProfileError(f"Unsafe source path: {value}")
    result = _path(Path(value) if Path(value).is_absolute() else root / value)
    if not _inside(result, allowed):
        raise ProfileError(
            f"Source outside approved roots; explicitly approve its directory: {result}"
        )
    return result


def _ini_text(data):
    try:
        return data.decode("utf-8-sig")
    except UnicodeError as exc:
        raise ProfileError(f"Invalid source INI: {exc}") from exc


def _ini(text):
    config = configparser.ConfigParser(interpolation=None, strict=True)
    config.optionxform = str
    try:
        config.read_string(text)
    except configparser.Error as exc:
        raise ProfileError(f"Invalid source INI: {exc}") from exc
    if config.defaults():
        raise ProfileError("INI DEFAULT entries are unsupported")
    return config


def _set(config, section, key, value):
    if not config.has_section(section):
        config.add_section(section)
    for existing in list(config[section]):
        if existing.casefold() == key.casefold():
            config.remove_option(section, existing)
    config.set(section, key, value)


def _dump(config, alternatives=None):
    stream = io.StringIO()
    config.write(stream, space_around_delimiters=True)
    text = stream.getvalue()
    if not alternatives:
        return text.encode("utf-8")
    lines = list(io.StringIO(text))
    section = ""
    for index, line in enumerate(lines):
        if line.startswith("["):
            section = line[1:-2]
        else:
            key, _, _ = line.partition(" = ")
            if values := alternatives.get((section, key)):
                lines[index] += "".join(f"{key} = {value}\n" for value in values)
    return "".join(lines).encode("utf-8")


def _hash(data):
    return hashlib.sha256(data).hexdigest()


def _ini_name(name):
    # PCSX2's Linux SimpleIni comparator folds ASCII, not Unicode ligatures.
    return name.lower() if name.isascii() else name


# PCSX2 v2.8.2 stores emulated DualShock2 keys separately from SDL input names.
_PAD_BINDING = re.compile(
    r"up|right|down|left|triangle|circle|cross|square|select|start|analog|pressure"
    r"|[lr](?:[1-3]|up|right|down|left)"
)
_SDL_BUTTONS = (
    r"Face(?:South|East|West|North)|Back|Guide|Start|(?:Left|Right)(?:Stick|Shoulder)"
    r"|DPad(?:Up|Down|Left|Right)|Misc[1-6]|Paddle[1-4]|Touchpad"
)
_SDL_AXIS = r"(?:Left|Right)(?:X|Y|Trigger)"
_INLINE_SDL = re.compile(rf"SDL-[0-9]+/(?:{_SDL_BUTTONS}|[+-]{_SDL_AXIS})")
_INLINE_SDL_MOTOR = re.compile(r"SDL-[0-9]+/(?:LargeMotor|SmallMotor|Haptic)")
_KEYBOARD = r"Keyboard/[A-Za-z0-9_]+"
_INLINE_HOTKEY_INPUT = re.compile(rf"{_KEYBOARD}|{_INLINE_SDL.pattern}")
_PROFILE_BINDING = re.compile(
    rf"{_KEYBOARD}|Pointer-[0-9]+/(?:(?:Left|Right|Middle)Button|Button[0-9]+"
    rf"|(?:X|Y|WheelX|WheelY)[+-])|SDL-[0-9]+/(?:{_SDL_BUTTONS}|[ABXY]"
    rf"|(?:[+-]|Full){_SDL_AXIS}|(?:[+-]|Full)(?:Joy)?Axis[0-9]+~?"
    r"|(?:Joy)?Button[0-9]+|Hat[0-9]+(?:North|East|South|West)|LargeMotor|SmallMotor|Haptic)"
)
_COOP_KEYBOARD = re.compile(
    r"Keyboard/(?:[A-Z0-9]|F(?:[1-9]|1[0-2])|Left|Right|Up|Down|Home|End|PageUp"
    r"|PageDown|Space|Tab|Backspace|Return|Enter|Escape|Shift|Control|Alt|Insert|Delete|Pause)"
)
_COOP_STICK_AXIS = r"[+-](?:Left|Right)[XY]"
_COOP_STICK_OPPOSITES = {
    f"{stick}{direction}": f"{stick}{opposite}"
    for stick in ("l", "r")
    for direction, opposite in (
        ("up", "down"), ("down", "up"), ("left", "right"), ("right", "left")
    )
}
_COOP_BUTTONS = (
    "cross", "circle", "square", "triangle", "up", "down", "left", "right",
    "l1", "l2", "l3", "r1", "r2", "r3", "start", "select",
)
_COOP_SDL = re.compile(
    rf"SDL-([0-9]+)/({_SDL_BUTTONS}|{_COOP_STICK_AXIS}|\+(?:Left|Right)Trigger)"
)
_COOP_ZERO = r"0(?:\.0+)?"
_COOP_HALF = r"0\.50*"
_COOP_ONE = r"1(?:\.0+)?"
_COOP_MAX_CHORD_KEYS = 4  # PCSX2 v2.8.2 InputManager.cpp
# PCSX2 v2.8.2 Hotkeys.cpp: state, VM/card, pause, frame, and speed actions.
_COOP_SHORTCUTS = (
    "LoadStateFromSlot",
    "LoadBackupStateFromSlot",
    "SaveStateToSlot",
    "SaveStateAndSelectNextSlot",
    "SelectNextSlotAndSaveState",
    "ResetVM",
    "SwapMemCards",
    "ShutdownVM",
    "TogglePause",
    "OpenPauseMenu",
    "FrameAdvance",
    "ToggleFrameLimit",
    "ToggleTurbo",
    "HoldTurbo",
    "ToggleSlowMotion",
    "IncreaseSpeed",
    "DecreaseSpeed",
) + tuple(
    f"{action}{slot}"
    for action in ("LoadStateFromSlot", "SaveStateToSlot")
    for slot in range(1, 11)
)
# PCSX2 v2.8.2 common and GS hotkey tables. Qt has no extra host hotkeys.
_INLINE_HOTKEYS = frozenset(key.lower() for key in _COOP_SHORTCUTS) | {
    "togglefullscreen",
    "openachievementslist",
    "openleaderboardslist",
    "reloadpatches",
    "inputrectogglemode",
    "previoussavestateslot",
    "nextsavestateslot",
    "mute",
    "increasevolume",
    "decreasevolume",
    "togglemouselock",
    "screenshot",
    "togglevideocapture",
    "gsdumpsingleframe",
    "gsdumpmultiframe",
    "togglesoftwarerendering",
    "increaseupscalemultiplier",
    "decreaseupscalemultiplier",
    "toggleosd",
    "cycleaspectratio",
    "togglemipmapmode",
    "cycleinterlacemode",
    "cycletvshader",
    "cycleblendingaccuracy",
    "toggletexturedumping",
    "toggletexturereplacements",
    "reloadtexturereplacements",
}
_PAUSE_KEY = "Keyboard/Pause"
_TOGGLE_PAUSE = ("hotkeys", "togglepause")
_ACCOUNT_INI = "secrets.ini"


def _keyboard_binding(value):
    return all(re.fullmatch(_KEYBOARD, part.strip()) for part in value.split("&"))


def _inline_ini(data, *, game_settings=False):
    """Keep strict scalar parsing; mark only extra pad and hotkey assignments."""
    text = _ini_text(data)
    if "\x00" in text:
        raise ProfileError("Invalid source INI: NUL character")
    lines = list(io.StringIO(text))
    section = ""
    seen, markers = set(), {}
    for index, line in enumerate(lines):
        header = configparser.ConfigParser.SECTCRE.match(line.strip())
        if header:
            section = _ini_name(header["header"].strip(" \t"))
            continue
        left, separator, right = line.partition("=")
        key = _ini_name(left.strip(" \t"))
        is_pad = section in ("pad1", "pad2") and _PAD_BINDING.fullmatch(key)
        is_hotkey = section == "hotkeys" and key in _INLINE_HOTKEYS
        if not separator or not (is_pad or is_hotkey):
            continue
        slot = (section, key)
        if slot in seen:
            # An input key cannot contain the marker. ConfigParser still
            # decides whether this physical line is an option or continuation.
            marker = f"{key}\x00{index}"
            markers[marker] = slot
            indent = left[: len(left) - len(left.lstrip(" \t"))]
            lines[index] = f"{indent}{marker}={right}"
        seen.add(slot)

    config = _ini("".join(lines))
    originals, alternatives = {}, {}
    for header in config.sections():
        section = _ini_name(header.strip(" \t"))
        for key, value in config.items(header):
            slot = (section, _ini_name(key))
            if key in markers:
                target = markers.pop(key)
                if target[0] != section or target not in originals:
                    raise ProfileError("Ambiguous inline binding list")
                location, first = originals[target]
                for binding in (first, value):
                    if section == "hotkeys" and not game_settings:
                        supported = all(
                            _INLINE_HOTKEY_INPUT.fullmatch(part.strip())
                            for part in binding.split("&")
                        )
                    else:
                        supported = _keyboard_binding(binding) or (
                            section != "hotkeys" and _INLINE_SDL.fullmatch(binding)
                        )
                    if binding and (not binding.isprintable() or not supported):
                        kind = "hotkey" if section == "hotkeys" else "pad"
                        raise ProfileError(
                            f"Unsupported inline {kind} binding: {section}/{target[1]}"
                        )
                alternatives.setdefault(location, []).append(value)
                config.remove_option(header, key)
            elif slot in originals:
                raise ProfileError(
                    f"Ambiguous INI setting (Repeated key): {section}/{key}"
                )
            else:
                originals[slot] = ((header, key), value)
    if markers:
        raise ProfileError("Ambiguous inline binding list")
    return config, alternatives


def _game_input_profile(game):
    """Validate selected game settings and return the exact profile filename."""
    profile_name = None
    bindings = set()
    path_error = "Selected game settings contain paths; explicit migration required"
    for source_section in game.sections():
        if "]" in source_section or not source_section.isprintable():
            raise ProfileError("Malformed selected game settings section")
        section = _ini_name(source_section.strip(" \t"))
        if section == "folders":
            raise ProfileError(path_error)
        for key, value in game.items(source_section):
            if (
                key.startswith("[")
                or not key.isprintable()
                or (value and not value.isprintable())
            ):
                raise ProfileError(f"Malformed selected game setting: {section}/{key}")
            key = _ini_name(key)
            if (section, key) == ("emucore", "inputprofilename"):
                if profile_name is not None:
                    raise ProfileError("Ambiguous selected game InputProfileName")
                profile_name = value
                continue
            pad_binding = re.fullmatch(r"pad[1-8]", section) and _PAD_BINDING.fullmatch(
                key
            )
            pad_motor = section in ("pad1", "pad2") and key in (
                "largemotor",
                "smallmotor",
            )
            if pad_binding or pad_motor or section == "hotkeys":
                if (section, key) in bindings:
                    raise ProfileError(
                        f"Repeated selected game binding: {section}/{key}"
                    )
                bindings.add((section, key))
                if not value:
                    continue
                if pad_motor:
                    if _INLINE_SDL_MOTOR.fullmatch(value):
                        continue
                elif _keyboard_binding(value):
                    continue
                if (
                    pad_binding
                    and section in ("pad1", "pad2")
                    and _INLINE_SDL.fullmatch(value)
                ):
                    continue
                raise ProfileError(
                    f"Unsupported selected game binding: {section}/{key}"
                )
            if "/" in value or "\\" in value:
                raise ProfileError(path_error)

    if not profile_name:
        return None
    if profile_name in (".", "..") or any(
        char in '/\\:*?"<>|' or not char.isprintable() for char in profile_name
    ):
        raise ProfileError(f"Unsafe selected game InputProfileName: {profile_name!r}")
    return f"{profile_name}.ini"


def _validate_input_profile(data, filename):
    # Inspect every assignment, including repeated ones. A dictionary parser
    # would hide earlier values; the validated original bytes are copied.
    try:
        text = data.decode("utf-8-sig")
    except UnicodeError as exc:
        raise ProfileError(f"Invalid input profile encoding: {filename}") from exc
    if any(not char.isprintable() and char not in "\t\r\n" for char in text):
        raise ProfileError(f"Invalid input profile characters: {filename}")

    section = ""
    entries = {}
    for number, raw in enumerate(text.splitlines(), 1):
        location = f"{filename}:{number}"
        line = raw.strip()
        if not line or line.startswith(("#", ";")):
            continue
        header = re.fullmatch(r"\[[ \t]*([A-Za-z0-9]+)[ \t]*\]", line)
        if header:
            section = header[1].casefold()
            if re.fullmatch(
                r"pad[1-8]?|inputsources|sdlextra|hotkeys|usb[12]", section
            ):
                continue
            raise ProfileError(f"Unsupported input profile section: {location}")
        key, separator, value = line.partition("=")
        key, value = _ini_name(key.strip()), value.strip()
        if (
            not section
            or not separator
            or not re.fullmatch(r"[a-z0-9_]+", key)
            or value.startswith("<<<")
        ):
            raise ProfileError(f"Malformed input profile: {location}")
        entries.setdefault((section, key), []).append(value)
        # PCSX2's profile editor also copies the default disconnected USB ports.
        if section in ("usb1", "usb2"):
            if (key, value) != ("type", "None"):
                raise ProfileError(f"Unsupported USB input profile setting: {location}")
            continue
        binding = section == "hotkeys" or (
            re.fullmatch(r"pad[1-8]", section)
            and (
                _PAD_BINDING.fullmatch(key)
                or re.fullmatch(r"macro[0-9]+|(?:large|small)motor", key)
            )
        )
        if binding and (
            not value
            or all(
                _PROFILE_BINDING.fullmatch(part.strip()) for part in value.split("&")
            )
        ):
            continue
        if (
            binding
            or "/" in value
            or "\\" in value
            or key.endswith(("path", "folder", "directory", "file", "filename"))
        ):
            raise ProfileError(f"Unsafe or invalid input profile value: {location}")
    return entries


def _pause_entries(config, filename, alternatives):
    """Index bindings in a normalized main or game INI before adding alternatives."""
    entries = {}
    for header in config.sections():
        section = _ini_name(header.strip(" \t"))
        if "]" in header or "\x00" in header:
            raise ProfileError(
                f"Ambiguous INI section for pause-key lookup: {filename}"
            )
        for key, value in config.items(header):
            # ConfigParser continuation lines can be separate entries to SimpleIni.
            if (
                key.startswith("[")
                or "\x00" in key
                or any(char in value for char in "\n\r\x00")
            ):
                raise ProfileError(
                    f"Ambiguous INI setting for pause-key lookup: {filename}: {header}/{key}"
                )
            entries.setdefault((section, _ini_name(key)), []).extend(
                (value, *alternatives.get((header, key), ()))
            )
    return entries


def _disable_pine(config, filename):
    # A continuation can be a separate setting to SimpleIni. Do not rely on
    # ConfigParser's interpretation of a copied file with such ambiguity.
    try:
        entries = _pause_entries(config, filename, {})
    except ProfileError as exc:
        raise ProfileError(f"Cannot disable PINE safely in {filename}: {exc}") from exc
    if any(value.startswith("<<<") for values in entries.values() for value in values):
        raise ProfileError(f"Cannot disable PINE safely in {filename}: multiline INI value")
    for section in config.sections():
        for key in config[section]:
            if key.casefold() == "enablepine":
                config.set(section, key, "false")


def _pcsx2_bool(value):
    # INISettingsInterface calls StringUtil::FromChars<bool>, which compares
    # using the input length and tests true first, even for an empty value.
    value = _ini_name(value)
    if any(word.startswith(value) for word in ("true", "yes", "on", "1", "enabled")):
        return True
    if any(word.startswith(value) for word in ("false", "no", "off", "0", "disabled")):
        return False
    return None


def _uses_profile_hotkeys(entries, filename):
    values = entries.get(("pad", "useprofilehotkeybindings"), [])
    if len(values) > 1:
        raise ProfileError(f"Ambiguous Pad/UseProfileHotkeyBindings in {filename}")
    return bool(values) and _pcsx2_bool(values[0]) is True


def _pad_registers_bindings(section, layers):
    type_key = (section, "type")
    pad = int(section[-1])
    pad_type = next(
        (layer[type_key][0] for layer in layers if type_key in layer),
        "DualShock2" if pad == 1 else "None",
    )
    # Only skip known disconnections; don't infer capabilities of other types.
    if pad_type in ("None", ""):
        return False
    if pad <= 2:
        return True
    tap_key = ("pad", "multitapport1" if pad <= 5 else "multitapport2")
    for layer in layers:
        if tap_key in layer:
            enabled = _pcsx2_bool(layer[tap_key][0])
            if enabled is not None:
                return enabled
    return False


def _check_pause_binding(
    hotkeys, controls, hotkey_file, control_file, context, *, pad_layers
):
    for port in ("usb1", "usb2"):
        if controls.get((port, "type"), ["None"])[0] == "hidkbd":
            raise ProfileError(
                f"{_PAUSE_KEY} conflicts with {port}/type = hidkbd "
                f"in {control_file} for {context}"
            )

    for entries, sections, filename in (
        (hotkeys, r"hotkeys", hotkey_file),
        (controls, r"pad[1-8]|usb[12]", control_file),
    ):
        for (section, key), values in entries.items():
            if (section, key) == _TOGGLE_PAUSE or not re.fullmatch(sections, section):
                continue
            if any(
                _PAUSE_KEY in (part.strip() for part in value.split("&"))
                for value in values
            ):
                if section.startswith("pad") and not _pad_registers_bindings(
                    section, pad_layers
                ):
                    continue
                raise ProfileError(
                    f"{_PAUSE_KEY} conflicts with {section}/{key} "
                    f"in {filename} for {context}"
                )

    count = hotkeys.get(_TOGGLE_PAUSE, []).count(_PAUSE_KEY)
    if count > 1:
        raise ProfileError(f"Repeated standalone TogglePause in {hotkey_file}")
    return count == 0


def _coop_setting(layers, section, key, default, supported=None):
    values = next(
        (layer[section, key] for layer in layers if (section, key) in layer), []
    )
    if len(values) > 1:
        raise ProfileError(f"Co-op bindings inconclusive: ambiguous {section}/{key}")
    value = values[0] if values else default
    if supported is not None and not re.fullmatch(supported, value):
        raise ProfileError(
            f"Co-op bindings inconclusive: unsupported {section}/{key} = {value!r}"
        )
    return value


def _coop_sdl_enabled(layers):
    enabled = _pcsx2_bool(_coop_setting(layers, "inputsources", "sdl", "true"))
    if enabled is None:
        raise ProfileError("Co-op bindings inconclusive: unsupported InputSources/SDL")
    if enabled and any(
        section == "sdlhints" for layer in layers for section, _ in layer
    ):
        raise ProfileError("Co-op bindings inconclusive: custom SDLHints")
    return enabled


def _coop_input_key(part):
    if _COOP_KEYBOARD.fullmatch(part):
        return part
    if match := _COOP_SDL.fullmatch(part):
        device, control = match.groups()
        index = device.lstrip("0") or "0"
        # PCSX2 stores the parsed SDL source index in eight bits.
        if len(index) <= 3 and int(index) <= 255:
            return f"SDL-{index}/{control}"
    return None


def _coop_event_key(key):
    return key.replace("/+", "/").replace("/-", "/")


def _coop_opposite_stick_key(key):
    device, control = key.split("/", 1)
    if re.fullmatch(_COOP_STICK_AXIS, control):
        sign = "-" if control[0] == "+" else "+"
        return f"{device}/{sign}{control[1:]}"
    return None


def _check_coop_shortcuts(pad1, pad2, hotkey_layers, *, check_pads):
    inputs = pad1 | pad2
    for shortcut in _COOP_SHORTCUTS:
        setting = ("hotkeys", shortcut.lower())
        for source, entries in hotkey_layers:
            values = entries.get(setting)
            if not values:
                continue
            for value in values:
                key = _coop_input_key(value)
                if location := inputs.get(key):
                    raise ProfileError(
                        f"Co-op shortcut overlap: {key} is mapped to {location} "
                        f"and Hotkeys/{shortcut} in the {source}"
                    )

                parts = value.split("&")
                if not 2 <= len(parts) <= _COOP_MAX_CHORD_KEYS:
                    continue
                keys = [_coop_input_key(part.strip(" \t")) for part in parts]
                if not all(key in inputs for key in keys):
                    continue
                # Opposite signs share one physical axis and cannot arm both members.
                if len({_coop_event_key(key) for key in keys}) != len(keys):
                    continue
                first = [f"{key} ({pad1[key]})" for key in keys if key in pad1]
                second = [f"{key} ({pad2[key]})" for key in keys if key in pad2]
                if check_pads or (first and second):
                    members = " and ".join(first + second)
                    raise ProfileError(
                        f"Co-op shortcut chord overlap: {members} complete "
                        f"Hotkeys/{shortcut} in the {source}"
                    )
            break  # An explicit blank also shadows the lower hotkey layer.


def _check_coop_actions(actions, *, full_pads, half_pressure_pads):
    required = tuple(_COOP_STICK_OPPOSITES)
    label = "sticks"
    if full_pads:
        required += _COOP_BUTTONS
        label = "pads"
    for pad in ("pad1", "pad2"):
        for action in required:
            if (pad, action) not in actions:
                raise ProfileError(
                    f"Co-op {label} require a supported direct input on {pad}/{action}"
                )

    by_control = {}
    for (pad, action), keys in actions.items():
        for key in keys:
            by_control.setdefault(_coop_event_key(key), []).append((pad, action, key))

    overlap = "pad" if full_pads else "stick"
    for routes in by_control.values():
        for pad, direction, key in routes:
            if direction not in required:
                continue
            for other_pad, action, other_key in routes:
                if action not in required:
                    if pad == other_pad:
                        # Analog only toggles on its active sign. Half-Pressure
                        # can rescale on a zero event from either sign.
                        if not full_pads or not (
                            (action == "analog" and key == other_key)
                            or (action == "pressure" and pad in half_pressure_pads)
                        ):
                            continue
                    elif direction not in _COOP_STICK_OPPOSITES:
                        continue
                if pad == other_pad:
                    if direction == action:
                        continue
                    if (
                        action == _COOP_STICK_OPPOSITES.get(direction)
                        and other_key == _coop_opposite_stick_key(key)
                    ):
                        continue
                raise ProfileError(
                    f"Co-op {overlap} overlap: {key} ({pad}/{direction}) and "
                    f"{other_key} ({other_pad}/{action}) use the same physical control"
                )


def _check_coop_bindings(
    controls, layers, *, hotkey_layers, check_sticks=False, check_pads=False,
):
    """Check configured direct input identities on the two emulated main slots."""
    pads = {}
    actions = {}
    cancellations = {}
    pads_with_actions = set()
    half_pressure_pads = set()
    sdl_enabled = None
    for section, default in (("pad1", "DualShock2"), ("pad2", "None")):
        pad_type = _coop_setting(layers, section, "type", default)
        if pad_type != "DualShock2":
            raise ProfileError(
                f"Co-op bindings require DualShock2 on {section}; effective Type = {pad_type!r}"
            )

        # Pad-wide transforms use the layered settings, unlike per-action
        # Scale/Deadzone, which come from the binding map itself.
        for key in ("invertl", "invertr"):
            _coop_setting(layers, section, key, "0", "0")
        for key in ("deadzone", "buttondeadzone"):
            _coop_setting(layers, section, key, "0", _COOP_ZERO)
        _coop_setting(layers, section, "axisscale", "1.33", rf"{_COOP_ONE}|1\.330*")
        pressure_modifier = _coop_setting(
            layers, section, "pressuremodifier", "1", rf"{_COOP_ONE}|{_COOP_HALF}"
        )
        can_rescale_pressure = re.fullmatch(_COOP_HALF, pressure_modifier) is not None
        if check_pads and can_rescale_pressure:
            half_pressure_pads.add(section)

        inputs = {}
        cancellations[section] = {}
        for (pad, action), values in controls.items():
            if pad != section or not any(values):
                continue
            location = f"{section}/{action}"
            if re.fullmatch(r"macro(?:[1-9]|1[0-6])", action):
                raise ProfileError(
                    f"Co-op bindings inconclusive: macro trigger at {location}"
                )
            if not _PAD_BINDING.fullmatch(action):
                continue
            scale = _coop_setting(
                (controls,),
                section,
                f"{action}scale",
                "1",
                rf"{_COOP_ZERO}|{_COOP_ONE}",
            )
            # A zero-valued Pressure event still rescales held button bytes
            # when the pad's modifier is 0.50.
            rescales_pressure = action == "pressure" and can_rescale_pressure
            zero_scale = re.fullmatch(_COOP_ZERO, scale)
            if zero_scale and not rescales_pressure:
                continue
            # Zero scale already produces zero, regardless of binding deadzone.
            if not zero_scale:
                _coop_setting((controls,), section, f"{action}deadzone", "0", _COOP_ZERO)
            action_inputs = {}
            for value in filter(None, values):
                parts = [part.strip(" \t") for part in value.split("&")]
                if len(parts) > _COOP_MAX_CHORD_KEYS or not all(parts):
                    raise ProfileError(
                        f"Co-op bindings inconclusive: invalid chord at {location}"
                    )
                if any(part.startswith("SDL-") for part in parts):
                    if sdl_enabled is None:
                        sdl_enabled = _coop_sdl_enabled(layers)
                    if not sdl_enabled:
                        # An unavailable source prevents the whole chord from registering.
                        continue
                keys = []
                for part in parts:
                    key = _coop_input_key(part)
                    if key is None:
                        raise ProfileError(
                            f"Co-op bindings inconclusive: unsupported input {part!r} at {location}"
                        )
                    keys.append(key)
                event_keys = {_coop_event_key(key) for key in keys}
                if len(event_keys) != len(keys):
                    raise ProfileError(
                        f"Co-op bindings inconclusive: repeated chord input at {location}"
                    )
                # PCSX2 uses axis handlers for all direct pad actions. A
                # member can activate the pad without the rest of the chord.
                action_inputs.update(dict.fromkeys(keys))
            if not action_inputs:
                continue
            if check_sticks:
                actions[section, action] = action_inputs
            direct = action not in ("analog", "pressure")
            if direct:
                pads_with_actions.add(section)
            drivers = {_coop_event_key(key): key for key in action_inputs}
            for key in action_inputs:
                inputs.setdefault(key, location)
                if opposite := _coop_opposite_stick_key(key):
                    if rescales_pressure:
                        inputs.setdefault(opposite, location)
                    elif direct and len(drivers) > 1:
                        # The inactive sign writes zero, canceling a distinct
                        # driver of this action without arming any shortcut.
                        own_event = _coop_event_key(key)
                        driver = next(
                            value for event, value in drivers.items() if event != own_event
                        )
                        cancellations[section].setdefault(
                            opposite, (key, location, driver)
                        )
        pads[section] = inputs

    for key, first in pads["pad1"].items():
        if second := pads["pad2"].get(key):
            raise ProfileError(
                f"Co-op binding overlap: {key} is mapped to {first} and {second}"
            )
    for section, other in (("pad1", "pad2"), ("pad2", "pad1")):
        for key, (opposite, location, driver) in cancellations[section].items():
            if source := pads[other].get(key):
                raise ProfileError(
                    f"Co-op binding overlap: {key} ({source}) sends zero via "
                    f"{opposite} ({location}), clearing that action while {driver} is held"
                )
    for section in pads:
        if section not in pads_with_actions and not check_pads:
            raise ProfileError(
                f"Co-op bindings require a supported direct input on {section}"
            )
    _check_coop_shortcuts(pads["pad1"], pads["pad2"], hotkey_layers, check_pads=check_pads)
    if check_sticks:
        _check_coop_actions(
            actions, full_pads=check_pads, half_pressure_pads=half_pressure_pads
        )


def _set_main_pause(config, alternatives):
    for (section, key), extra in alternatives.items():
        if (_ini_name(section.strip(" \t")), _ini_name(key)) == _TOGGLE_PAUSE:
            if config[section][key] != _PAUSE_KEY and _PAUSE_KEY not in extra:
                extra.append(_PAUSE_KEY)
            return

    # Preserve the existing override for a single main binding.
    for section in config.sections():
        if _ini_name(section.strip(" \t")) == "hotkeys":
            for key in list(config[section]):
                if _ini_name(key) == "togglepause":
                    config.remove_option(section, key)
    _set(config, "Hotkeys", "TogglePause", _PAUSE_KEY)


def _add_pause_alternative(data):
    """Insert one SimpleIni multikey without reserializing existing bindings."""
    body = data.removeprefix(BOM_UTF8)
    bom = data[: len(data) - len(body)]
    lines = body.splitlines(keepends=True)
    in_hotkeys = False
    header_at = binding_at = None
    for index, line in enumerate(lines):
        stripped = line.strip()
        if stripped.startswith(b"["):
            in_hotkeys = stripped[1:-1].strip().lower() == b"hotkeys"
            if in_hotkeys:
                header_at = index
        elif (
            in_hotkeys and stripped.partition(b"=")[0].strip().lower() == b"togglepause"
        ):
            binding_at = index
    after = binding_at if binding_at is not None else header_at
    index = len(lines) if after is None else after + 1
    previous = lines[index - 1] if index else b""
    ending = re.search(rb"(\r\n|\r|\n)$", previous) or re.search(rb"\r\n|\r|\n", body)
    newline = ending[0] if ending else b"\n"
    insertion = b"" if not previous or previous.endswith((b"\r", b"\n")) else newline
    if header_at is None:
        insertion += b"[Hotkeys]" + newline
    insertion += f"TogglePause = {_PAUSE_KEY}".encode("ascii") + newline
    lines.insert(index, insertion)
    return bom + b"".join(lines)


def _selected_game_files(game_dir, serial, crc):
    """Yield source paths and whether they are active game layers."""
    if crc is not None:
        for name in (f"{serial}_{crc}.ini", f"{crc}.ini"):
            entry = game_dir / name
            try:
                entry.lstat()
            except FileNotFoundError:
                continue
            # Even a dangling symlink counts as present. The source reader
            # will reject it rather than mistaking it for an absent entry.
            yield entry, True
            break
    elif game_dir.exists():
        pattern = re.compile(re.escape(serial) + r"(?:_([0-9A-Fa-f]{8}))?\.ini")
        for entry in sorted(game_dir.iterdir()):
            match = pattern.fullmatch(entry.name)
            if match:
                suffix = match[1]
                # PCSX2's Linux serial-and-CRC lookup uses nonzero uppercase CRCs.
                yield (
                    entry,
                    bool(suffix and suffix == suffix.upper() and int(suffix, 16)),
                )


def prepare_profile(
    source_root,
    destination_parent,
    pine_slot=28124,
    renderer=14,
    copy_source_settings=True,
    *,
    selected_serial=None,
    selected_crc=None,
    allowed_source_dirs=(),
    dry_run=False,
    check_coop_bindings=False,
    check_coop_sticks=False,
    check_coop_pads=False,
    enable_pine=True,
):
    """Return a JSON-safe manifest with source and copied-file SHA-256 hashes.

    ``source_root`` is the directory containing ``inis/PCSX2.ini`` (not its
    parent). ``allowed_source_dirs`` explicitly authorizes additional local
    source directories. Slot is 1..65535; renderer must be a nonnegative int.
    ``selected_crc`` requires ``selected_serial`` and selects one revision.
    ``check_coop_bindings`` checks configured Pad1/Pad2 inputs for that revision.
    ``check_coop_sticks`` also requires complete, independent stick directions.
    ``check_coop_pads`` also requires all ordinary buttons and no shared controls.
    ``enable_pine=False`` disables PINE in the generated settings.
    No source files, running processes, Steam settings, or remote assets change.
    """
    if type(pine_slot) is not int or not 1 <= pine_slot <= 65535:
        raise ProfileError("PINE slot must be an integer in 1..65535")
    if type(enable_pine) is not bool:
        raise ProfileError("enable_pine must be a bool")
    if type(renderer) is not int or renderer < 0:
        raise ProfileError("Renderer must be a nonnegative integer")
    check_coop_sticks = check_coop_sticks or check_coop_pads
    check_coop_bindings = check_coop_bindings or check_coop_sticks
    if check_coop_bindings and (selected_serial is None or selected_crc is None):
        check = "check_coop_sticks" if check_coop_sticks else "check_coop_bindings"
        if check_coop_pads:
            check = "check_coop_pads"
        raise ProfileError(
            f"{check} requires selected_serial and selected_crc"
        )
    if selected_serial is not None and (
        not isinstance(selected_serial, str)
        or not re.fullmatch(r"[A-Za-z0-9]+(?:-[A-Za-z0-9]+)*", selected_serial)
    ):
        raise ProfileError("Invalid selected game serial")
    if selected_crc is not None:
        if selected_serial is None:
            raise ProfileError("selected_crc requires selected_serial")
        if (
            not isinstance(selected_crc, str)
            or not re.fullmatch(r"[0-9A-Fa-f]{8}", selected_crc)
            or selected_crc == "00000000"
        ):
            raise ProfileError(
                "Invalid selected game CRC: expected eight ASCII hex digits encoding a nonzero value"
            )
        selected_crc = selected_crc.upper()
    root, destination = _path(source_root), _path(destination_parent)
    allowed = (root, *(_path(p) for p in allowed_source_dirs))
    if any(_inside(destination, (p,)) or _inside(p, (destination,)) for p in allowed):
        raise ProfileError("Destination and approved source roots must not overlap")
    if not root.is_dir() or any(not p.is_dir() for p in allowed):
        raise ProfileError("Every approved source root must be an existing directory")
    private = destination / "PCSX2"
    files, sources, folders, extra_directories = {}, {}, {}, set()

    def read(path):
        if _ini_name(path.name) == _ACCOUNT_INI:
            raise ProfileError(
                "Excluded account INI (secrets.ini) cannot be a source file"
            )
        path = _path(path)
        if not _inside(path, allowed) or not path.is_file():
            raise ProfileError(f"Missing or unapproved source file: {path}")
        data = path.read_bytes()
        sources[str(path)] = _hash(data)
        return data

    def add(relative, data):
        name = str(Path("PCSX2") / relative)
        if name in files and files[name] != data:
            raise ProfileError(f"Conflicting destination files: {name}")
        files[name] = data

    source_config = read(root / "inis" / "PCSX2.ini")
    original, _ = _inline_ini(source_config)
    config, base_alternatives = (
        _inline_ini(source_config) if copy_source_settings else (_ini(""), {})
    )
    canonical = {
        "bios": "bios",
        "memorycards": "memcards",
        "memcards": "memcards",
        "gamesettings": "gamesettings",
        "savestates": "sstates",
        "snapshots": "snaps",
        "cheatsws": "cheats_ws",
        "cheatsni": "cheats_ni",
    }
    folder_sections = [
        section
        for section in original.sections()
        if _ini_name(section.strip(" \t")) == "folders"
    ]
    if len(folder_sections) > 1:
        raise ProfileError("Ambiguous source Folders sections")
    folder_section = folder_sections[0] if folder_sections else None
    if folder_section and folder_section != "Folders":
        config.remove_section(folder_section)
    for key, value in original.items(folder_section) if folder_section else ():
        if not re.fullmatch(r"[A-Za-z0-9_-]+", key):
            raise ProfileError(f"Unsafe folder key: {key}")
        folded_key = key.casefold()
        if folded_key in folders:
            raise ProfileError(f"Ambiguous source folder key: {key}")
        folders[folded_key] = (
            _resolve(value, root, allowed)
            if value.strip() or folded_key == "inputprofiles"
            else root / canonical.get(folded_key, folded_key)
        )
        target = canonical.get(folded_key, folded_key)
        _set(config, "Folders", key, str(private / target))
    for key, target in {
        "Bios": "bios",
        "MemoryCards": "memcards",
        "GameSettings": "gamesettings",
        "Savestates": "sstates",
        "Snapshots": "snaps",
        "Logs": "logs",
        "Cheats": "cheats",
        "CheatsWS": "cheats_ws",
        "CheatsNI": "cheats_ni",
        "Cache": "cache",
        "Textures": "textures",
        "InputProfiles": "inputprofiles",
    }.items():
        _set(config, "Folders", key, str(private / target))

    bios_dir = folders.get("bios", root / "bios")
    card_dir = folders.get("memorycards", folders.get("memcards", root / "memcards"))
    for source_dir, target_dir in ((bios_dir, "bios"), (card_dir, "memcards")):
        source_dir = _path(source_dir)
        if not source_dir.is_dir():
            raise ProfileError(f"Missing source directory: {source_dir}")
        for entry in sorted(source_dir.rglob("*")):
            _path(entry)
            if entry.is_file():
                add(Path(target_dir) / entry.relative_to(source_dir), read(entry))
            elif not entry.is_dir():
                raise ProfileError(f"Unsupported source entry: {entry}")

    # Referenced absolute card paths are allowed only inside approved sources.
    # Normalize only after copying that exact file, not a same-named substitute.
    for section in original.sections():
        for key, value in original.items(section):
            lower = key.casefold()
            if (
                "filename" in lower
                and ("memorycard" in lower or section.casefold() == "memorycards")
                and value.strip()
            ):
                source = _resolve(value, card_dir, allowed)
                enable_key = lower.replace("_filename", "_enable")
                enabled = next(
                    (
                        v
                        for k, v in original.items(section)
                        if k.casefold() == enable_key
                    ),
                    None,
                )
                if (
                    not source.exists()
                    and enabled is not None
                    and enabled.strip().casefold() in ("false", "0", "no", "off")
                ):
                    _set(config, section, key, source.name)
                    continue
                add(Path("memcards") / source.name, read(source))
                _set(config, section, key, source.name)
            elif (
                lower == "bios" and section.casefold() == "filenames" and value.strip()
            ):
                source = _resolve(value, bios_dir, allowed)
                add(Path("bios") / source.name, read(source))
                _set(config, section, key, source.name)

    _set(config, "EmuCore", "EnablePINE", "true")
    _set(config, "EmuCore", "PINESlot", str(pine_slot))
    _set(config, "EmuCore/GS", "Renderer", str(renderer))
    _set_main_pause(config, base_alternatives)
    if not copy_source_settings:
        # A fresh private v2.8.2 INI must pass the startup version check.
        _set(config, "UI", "SettingsVersion", "1")
    _set(config, "UI", "PauseOnFocusLoss", "false")
    _set(config, "UI", "InhibitScreensaver", "false")
    # Remove duplicate old values wherever a version stored these controls.
    for section in config.sections():
        for key in list(config[section]):
            overrides = {
                "enablepine": "true",
                "pineslot": str(pine_slot),
                "pauseonfocusloss": "false",
                "inhibitscreensaver": "false",
            }
            if key.casefold() in overrides:
                config.set(section, key, overrides[key.casefold()])
    if not enable_pine:
        _disable_pine(config, "PCSX2.ini")
    add(Path("inis") / "PCSX2.ini", _dump(config, base_alternatives))
    if copy_source_settings:
        for entry in sorted((root / "inis").iterdir()):
            # PCSX2's account settings are unnecessary for the private profile.
            if _ini_name(entry.name) == _ACCOUNT_INI:
                continue
            _path(entry)
            if (
                entry.name != "PCSX2.ini"
                and entry.is_file()
                and entry.suffix.lower() == ".ini"
            ):
                extra = _ini(_ini_text(read(entry)))
                if extra.has_section("Folders"):
                    for key, value in list(extra.items("Folders")):
                        if not re.fullmatch(r"[A-Za-z0-9_-]+", key):
                            raise ProfileError(f"Unsafe folder key: {key}")
                        if value.strip():
                            _resolve(value, root, allowed)
                        target = private / canonical.get(key.casefold(), key.lower())
                        _set(extra, "Folders", key, str(target))
                        extra_directories.add(str(target.relative_to(destination)))
                for section in extra.sections():
                    for key in list(extra[section]):
                        controls = {
                            "pauseonfocusloss": "false",
                            "inhibitscreensaver": "false",
                            "enablepine": "true",
                            "pineslot": str(pine_slot),
                            "renderer": str(renderer),
                        }
                        if key.casefold() in controls:
                            extra.set(section, key, controls[key.casefold()])
                if not enable_pine:
                    _disable_pine(extra, entry.name)
                add(Path("inis") / entry.name, _dump(extra))
    base_entries = _pause_entries(config, "PCSX2.ini", base_alternatives)
    selected_games = []
    profiles = {}
    if selected_serial:
        game_dir = _path(folders.get("gamesettings", root / "gamesettings"))
        input_dir = folders.get("inputprofiles", root / "inputprofiles")
        for entry, active in _selected_game_files(
            game_dir, selected_serial, selected_crc
        ):
            game, alternatives = _inline_ini(read(entry), game_settings=True)
            filename = _game_input_profile(game)
            if not enable_pine:
                _disable_pine(game, entry.name)
            if filename is not None and filename not in profiles:
                data = read(input_dir / filename)
                profiles[filename] = data, _validate_input_profile(data, filename)

            path = Path("gamesettings") / entry.name
            if active:
                selected_games.append((path, game, alternatives, filename))
            else:
                add(path, _dump(game, alternatives))

    if not selected_games:
        _check_pause_binding(
            base_entries,
            base_entries,
            "PCSX2.ini",
            "PCSX2.ini",
            "the base settings",
            pad_layers=(base_entries,),
        )
        if check_coop_bindings:
            _check_coop_bindings(
                base_entries,
                (base_entries,),
                hotkey_layers=(("main INI", base_entries),),
                check_sticks=check_coop_sticks,
                check_pads=check_coop_pads,
            )
    extend_profiles = set()
    for path, game, alternatives, filename in selected_games:
        # GetStringList takes the first layer with entries, even a single "".
        game_entries = _pause_entries(game, path.name, alternatives)
        layered = base_entries | game_entries
        named = profiles[filename][1] if filename is not None else None
        use_profile_hotkeys = named is not None and _uses_profile_hotkeys(
            named, filename
        )
        layered_files = f"{path.name} or PCSX2.ini"
        controls = named if named is not None else layered
        pad_layers = (game_entries, named or {}, base_entries)
        add_pause = _check_pause_binding(
            named if use_profile_hotkeys else layered,
            controls,
            filename if use_profile_hotkeys else layered_files,
            filename if named is not None else layered_files,
            path.name,
            pad_layers=pad_layers,
        )
        if check_coop_bindings:
            hotkey_layers = (
                (("named input profile", named),)
                if use_profile_hotkeys
                else (("selected-game INI", game_entries), ("main INI", base_entries))
            )
            _check_coop_bindings(
                controls,
                pad_layers,
                hotkey_layers=hotkey_layers,
                check_sticks=check_coop_sticks,
                check_pads=check_coop_pads,
            )
        data = _dump(game, alternatives)
        if add_pause:
            if use_profile_hotkeys:
                extend_profiles.add(filename)
            else:
                data = _add_pause_alternative(data)
        add(path, data)
    for filename, (data, _) in sorted(profiles.items()):
        if filename in extend_profiles:
            data = _add_pause_alternative(data)
        add(Path("inputprofiles") / filename, data)

    directories = sorted(
        {
            "PCSX2/inis",
            *extra_directories,
            *(
                str(Path(v).relative_to(destination))
                for _, v in config.items("Folders")
            ),
        }
    )
    manifest = {
        "version": 1,
        "source_root": str(root),
        "datapath": str(destination),
        "profile_root": str(private),
        "source_config": str(root / "inis" / "PCSX2.ini"),
        "source_config_sha256": _hash(source_config),
        "sources": sources,
        "files": {name: _hash(data) for name, data in sorted(files.items())},
        "directories": directories,
    }
    if selected_crc is not None:
        manifest.update(selected_serial=selected_serial, selected_crc=selected_crc)
    marker = destination / "profile-manifest.json"
    if destination.exists() and (
        not destination.is_dir() or any(destination.iterdir())
    ):
        try:
            saved = json.loads(_path(marker).read_text())
        except (OSError, ValueError) as exc:
            raise ProfileError(
                "Destination is nonempty and not this exact generated profile"
            ) from exc
        if saved != manifest:
            raise ProfileError(
                "Existing profile differs from this request; use a new empty destination"
            )
        expected = set(files) | {marker.name}
        actual = set()
        for entry in destination.rglob("*"):
            _path(entry)
            if entry.is_file():
                actual.add(str(entry.relative_to(destination)))
            elif not entry.is_dir():
                raise ProfileError(f"Unsupported private entry: {entry}")
        if actual != expected or any(
            _hash(_path(destination / name).read_bytes()) != digest
            for name, digest in manifest["files"].items()
        ):
            raise ProfileError("Private files changed; preserved without overwriting")
        if any(not _path(destination / name).is_dir() for name in directories):
            raise ProfileError("Private directory missing")
        return manifest
    if dry_run:
        return manifest
    destination.parent.mkdir(parents=True, exist_ok=True)
    staging = Path(tempfile.mkdtemp(prefix=".pcsx2-profile-", dir=destination.parent))
    try:
        for name in directories:
            (staging / name).mkdir(parents=True, exist_ok=True)
        for name, data in files.items():
            target = staging / name
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_bytes(data)
        (staging / marker.name).write_text(json.dumps(manifest, indent=2) + "\n")
        staging.rename(destination)
    finally:
        if staging.exists():
            shutil.rmtree(staging)
    return manifest


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source_root")
    parser.add_argument("destination_parent")
    parser.add_argument("--pine-slot", type=int, default=28124)
    parser.add_argument(
        "--no-pine", dest="enable_pine", action="store_false",
        help="Disable PINE in the generated settings",
    )
    parser.add_argument("--renderer", type=int, default=14)
    parser.add_argument("--selected-serial")
    parser.add_argument(
        "--selected-crc", help="Eight hex digits; requires --selected-serial"
    )
    parser.add_argument("--allowed-source-dir", action="append", default=[])
    parser.add_argument("--no-copy-source-settings", action="store_true")
    parser.add_argument(
        "--check-coop-bindings",
        action="store_true",
        help="Check Pad1/Pad2 inputs; requires --selected-serial and --selected-crc",
    )
    parser.add_argument(
        "--check-coop-sticks",
        action="store_true",
        help="Require independent movement and camera bindings; implies --check-coop-bindings",
    )
    parser.add_argument(
        "--check-coop-pads",
        action="store_true",
        help="Require complete, independent DualShock2 mappings; implies --check-coop-sticks",
    )
    parser.add_argument("--dry-run", action="store_true")
    args = parser.parse_args()
    try:
        result = prepare_profile(
            args.source_root,
            args.destination_parent,
            args.pine_slot,
            args.renderer,
            not args.no_copy_source_settings,
            selected_serial=args.selected_serial,
            selected_crc=args.selected_crc,
            allowed_source_dirs=args.allowed_source_dir,
            dry_run=args.dry_run,
            check_coop_bindings=args.check_coop_bindings,
            check_coop_sticks=args.check_coop_sticks,
            check_coop_pads=args.check_coop_pads,
            enable_pine=args.enable_pine,
        )
    except (ProfileError, OSError) as exc:
        parser.exit(2, f"Profile not prepared: {exc}\n")
    print(json.dumps(result, indent=2))


if __name__ == "__main__":
    main()
