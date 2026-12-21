"""Private-profile tests use synthetic files, never a real emulator profile."""

import configparser
import hashlib
import json
import sys
from pathlib import Path

import pytest

from runtime.profile import ProfileError, main, prepare_profile


@pytest.fixture
def source(tmp_path):
    root = tmp_path / "source"
    for name in ("inis", "bios", "memcards", "gamesettings"):
        (root / name).mkdir(parents=True)
    (root / "bios" / "test.bin").write_bytes(b"synthetic bios")
    (root / "memcards" / "card.ps2").write_bytes(b"personal progress")
    (root / "inis" / "PCSX2.ini").write_text(
        "[Folders]\nBios = bios\nMemoryCards = memcards\n"
        "GameSettings = gamesettings\nSnapshots = snaps\n"
        "[Filenames]\nBIOS = test.bin\n[MemoryCards]\nSlot1_Filename = card.ps2\n"
        "[Hotkeys]\nTogglePause = Keyboard/Space\nSaveState = Keyboard/F1\n"
        "[Pad1]\nCross = Keyboard/K\n[UI]\nSettingsVersion = 1\nPauseOnFocusLoss = true\n"
        "InhibitScreensaver = false\n[EmuCore]\nEnablePINE = false\nPINESlot = 28011\n"
        "[EmuCore/GS]\nRenderer = 12\n"
    )
    return root


def snapshot(root):
    return {
        str(p.relative_to(root)): p.read_bytes() for p in root.rglob("*") if p.is_file()
    }


def load(path):
    parser = configparser.ConfigParser()
    parser.read(path)
    return parser


def test_copies_preserves_original_and_rewrites_all_folders(source, tmp_path):
    before = snapshot(source)
    destination = tmp_path / "private"
    manifest = prepare_profile(source, destination)
    private = destination / "PCSX2"
    config = load(private / "inis" / "PCSX2.ini")
    assert snapshot(source) == before
    assert (private / "memcards/card.ps2").read_bytes() == b"personal progress"
    assert (private / "memcards/card.ps2").stat().st_ino != (
        source / "memcards/card.ps2"
    ).stat().st_ino
    assert config["Folders"]["Bios"] == str(private / "bios")
    assert config["Folders"]["MemoryCards"] == str(private / "memcards")
    assert all(
        Path(value).is_relative_to(private) for value in config["Folders"].values()
    )
    assert config["Filenames"]["BIOS"] == "test.bin"
    assert config["MemoryCards"]["Slot1_Filename"] == "card.ps2"
    assert config["Hotkeys"]["TogglePause"] == "Keyboard/Pause"
    assert config["Hotkeys"]["SaveState"] == "Keyboard/F1"
    assert config["Pad1"]["Cross"] == "Keyboard/K"
    assert config["EmuCore"]["EnablePINE"] == "true"
    assert config["EmuCore"]["PINESlot"] == "28124"
    assert config["EmuCore/GS"]["Renderer"] == "14"
    assert config["UI"]["PauseOnFocusLoss"] == "false"
    assert config["UI"]["InhibitScreensaver"] == "false"
    assert (
        manifest["source_config_sha256"]
        == hashlib.sha256(before["inis/PCSX2.ini"]).hexdigest()
    )
    assert json.loads((destination / "profile-manifest.json").read_text()) == manifest


def test_no_pine_crc_only_keyboard_diagnostic(source, tmp_path, monkeypatch, capsys):
    (source / "bios/test.bin").unlink()
    (source / "memcards/card.ps2").unlink()
    (source / "inis/PCSX2.ini").write_text(
        "[UI]\nSettingsVersion = 1\n"
        "[EmuCore]\nEnablePINE = true\nHostFs = false\n"
        "[InputSources]\nSDL = false\n"
        "[Logging]\nEnableFileLogging = true\nEnableIOPConsole = true\n"
    )
    game = source / "gamesettings/F951389A.ini"
    game.write_text("[EmuCore]\nInputProfileName = KeyboardOnly\nEnablePINE = true\n")
    profile = source / "inputprofiles/KeyboardOnly.ini"
    profile.parent.mkdir()
    directions = ("LUp", "LDown", "LLeft", "LRight", "RUp", "RDown", "RLeft", "RRight")
    text = (
        "[Pad]\nUseProfileHotkeyBindings = true\n"
        "[Hotkeys]\nTogglePause = Keyboard/Pause\n"
    )
    for port, keys in enumerate(("ABCDEFGH", "IJKLMNOP"), 1):
        text += f"[Pad{port}]\nType = DualShock2\n" + "".join(
            f"{direction} = Keyboard/{key}\n"
            for direction, key in zip(directions, keys, strict=True)
        )
    profile.write_bytes(text.replace("\n", "\r\n").encode())
    before = snapshot(source)
    dest = tmp_path / "new" / "private"
    args = [
        "runtime.profile", str(source), str(dest), "--selected-serial", "DIAG-22",
        "--selected-crc", "F951389A", "--check-coop-sticks", "--no-pine",
    ]
    monkeypatch.setattr(sys, "argv", args + ["--dry-run"])
    main()
    expected = json.loads(capsys.readouterr().out)
    assert not dest.parent.exists()
    monkeypatch.setattr(sys, "argv", args)
    main()
    assert json.loads(capsys.readouterr().out) == expected
    private = dest / "PCSX2"
    ini = load(private / "inis/PCSX2.ini")
    assert ini["UI"]["SettingsVersion"] == "1"
    assert ini["EmuCore"]["EnablePINE"] == ini["EmuCore"]["HostFs"] == "false"
    assert ini["InputSources"]["SDL"] == "false"
    assert dict(ini["Logging"]) == {"enablefilelogging": "true", "enableiopconsole": "true"}
    assert load(private / "gamesettings/F951389A.ini")["EmuCore"]["EnablePINE"] == "false"
    assert (private / "inputprofiles/KeyboardOnly.ini").read_bytes() == profile.read_bytes()
    assert not list((private / "bios").iterdir()) and not list((private / "memcards").iterdir())
    assert snapshot(source) == before
    written = snapshot(dest)
    assert prepare_profile(
        source, dest, selected_serial="DIAG-22", selected_crc="f951389a",
        check_coop_sticks=True, enable_pine=False,
    ) == expected
    assert snapshot(dest) == written


def test_no_pine_rewrites_aliases_extras_and_every_copied_serial_revision(source, tmp_path):
    ini = source / "inis/PCSX2.ini"
    ini.write_text(ini.read_text().replace(
        "[EmuCore]\nEnablePINE = false", "[ eMUcORE ]\neNaBlEpInE = true"
    ).replace("Cross = Keyboard/K\n", "Cross = Keyboard/K\nCross = Keyboard/J\n"))
    (source / "inis/Extra.ini").write_text(
        "[EmuCore]\nEnablePINE = true\neNaBlEpInE = false\nKeep = original\n"
    )
    serial = "DIAG-22"
    games = [f"{serial}{suffix}.ini" for suffix in ("", "_F951389A", "_11223344", "_aabbccdd")]
    for name in games:
        (source / "gamesettings" / name).write_text(
            "[EMuCore]\neNaBlEpInE = true\n[Pad1]\nCross = Keyboard/M\nCross = Keyboard/N\n"
        )
    before = snapshot(source)
    destination = tmp_path / "private"
    manifest = prepare_profile(source, destination, selected_serial=serial, enable_pine=False)
    private = destination / "PCSX2"
    main_ini = (private / "inis/PCSX2.ini").read_text()
    assert "[ eMUcORE ]\neNaBlEpInE = false" in main_ini
    assert "[EmuCore]\nEnablePINE = false" in main_ini
    extra = (private / "inis/Extra.ini").read_text()
    assert "EnablePINE = false\neNaBlEpInE = false\nKeep = original" in extra
    for name in games:
        written = (private / "gamesettings" / name).read_text()
        assert "eNaBlEpInE = false" in written
        assert "Cross = Keyboard/M\nCross = Keyboard/N" in written
    assert "Cross = Keyboard/K\nCross = Keyboard/J" in main_ini
    assert "selected_serial" not in manifest and "selected_crc" not in manifest
    assert snapshot(source) == before


def test_no_pine_canonical_selected_game_with_minimal_main(source, tmp_path):
    folder = source / "gamesettings"
    (folder / "DIAG-22_F951389A.ini").write_text("[EmuCore]\nEnablePINE = true\n")
    (folder / "F951389A.ini").write_text("[EmuCore]\nEnablePINE = true\n")
    dest = tmp_path / "private"
    prepare_profile(source, dest, selected_serial="DIAG-22", selected_crc="F951389A",
                    enable_pine=False, copy_source_settings=False)
    private = dest / "PCSX2"
    assert load(private / "inis/PCSX2.ini")["EmuCore"]["enablepine"] == "false"
    assert "EnablePINE = false" in (private / "gamesettings/DIAG-22_F951389A.ini").read_text()
    assert not (private / "gamesettings/F951389A.ini").exists()


@pytest.mark.parametrize(
    ("filename", "data", "error"),
    [
        ("Extra.ini", "[EmuCore]\nOther = value\n    EnablePINE = true\n", "Cannot disable PINE safely"),
        ("Extra.ini", "[EmuCore]\nOther = <<<END\n", "multiline INI value"),
        ("PCSX2.ini", "[ emuCORE ]\nenablepine = true\n", "Ambiguous INI setting"),
    ],
)
def test_no_pine_refuses_ambiguous_settings_before_writing(source, tmp_path, filename, data, error):
    ini = source / "inis" / filename
    ini.write_text((ini.read_text() if ini.exists() else "") + data)
    dest = tmp_path / "absent" / "private"
    with pytest.raises(ProfileError, match=error):
        prepare_profile(source, dest, enable_pine=False)
    assert not dest.parent.exists()


@pytest.mark.parametrize("value", [0, 1, None, "false"])
def test_enable_pine_requires_a_bool(source, tmp_path, value):
    dest = tmp_path / "absent" / "private"
    with pytest.raises(ProfileError, match="enable_pine must be a bool"):
        prepare_profile(source, dest, enable_pine=value)
    assert not dest.parent.exists()


@pytest.mark.parametrize("enabled", [True, False])
def test_toggling_pine_preserves_prior_profile_and_private_data(source, tmp_path, enabled):
    dest = tmp_path / "private"
    manifest = prepare_profile(source, dest, pine_slot=28125, enable_pine=enabled)
    ini = load(dest / "PCSX2/inis/PCSX2.ini")
    assert ini["EmuCore"]["enablepine"] == str(enabled).lower()
    assert ini["EmuCore"]["pineslot"] == "28125"
    if enabled:
        assert prepare_profile(source, dest, pine_slot=28125) == manifest
    card = dest / "PCSX2/memcards/card.ps2"
    card.write_bytes(b"private synthetic progress")
    before = snapshot(dest)
    with pytest.raises(ProfileError, match="Existing profile differs"):
        prepare_profile(source, dest, pine_slot=28125, enable_pine=not enabled)
    assert snapshot(dest) == before
    with pytest.raises(ProfileError, match="PINE slot must be an integer"):
        prepare_profile(source, tmp_path / "absent", pine_slot=True, enable_pine=False)
    assert not (tmp_path / "absent").exists()


def test_idempotent_without_writes_then_preserves_modified_progress(source, tmp_path):
    destination = tmp_path / "private"
    manifest = prepare_profile(source, destination)
    before = {p: p.stat().st_mtime_ns for p in destination.rglob("*")}
    assert prepare_profile(source, destination) == manifest
    assert before == {p: p.stat().st_mtime_ns for p in destination.rglob("*")}
    card = destination / "PCSX2/memcards/card.ps2"
    card.write_bytes(b"new private progress")
    with pytest.raises(ProfileError, match="changed"):
        prepare_profile(source, destination)
    assert card.read_bytes() == b"new private progress"
    assert (source / "memcards/card.ps2").read_bytes() == b"personal progress"


@pytest.mark.parametrize("enabled", ["false", "true"])
def test_missing_card_is_permitted_only_when_explicitly_disabled(
    source, tmp_path, enabled
):
    path = source / "inis/PCSX2.ini"
    path.write_text(
        path.read_text().replace(
            "Slot1_Filename = card.ps2",
            "Slot1_Filename = card.ps2\n"
            f"Multitap1_Slot2_Enable = {enabled}\n"
            "Multitap1_Slot2_Filename = missing.ps2",
        )
    )
    destination = tmp_path / "private"
    if enabled == "true":
        with pytest.raises(ProfileError, match="Missing"):
            prepare_profile(source, destination)
        assert not destination.exists()
    else:
        prepare_profile(source, destination)
        config = load(destination / "PCSX2/inis/PCSX2.ini")
        assert config["MemoryCards"]["Multitap1_Slot2_Filename"] == "missing.ps2"
        assert not (destination / "PCSX2/memcards/missing.ps2").exists()


@pytest.mark.parametrize("value", [0, -1, 65536, True, "28124"])
def test_invalid_slots_fail_without_writes(source, tmp_path, value):
    with pytest.raises(ProfileError, match="slot"):
        prepare_profile(source, tmp_path / "private", pine_slot=value)
    assert not (tmp_path / "private").exists()


def test_nonempty_destination_never_overwritten(source, tmp_path):
    destination = tmp_path / "private"
    destination.mkdir()
    (destination / "card.ps2").write_bytes(b"important")
    with pytest.raises(ProfileError, match="nonempty"):
        prepare_profile(source, destination)
    assert snapshot(destination) == {"card.ps2": b"important"}


def test_dry_run_and_empty_destination(source, tmp_path):
    destination = tmp_path / "private"
    result = prepare_profile(source, destination, dry_run=True)
    assert not destination.exists()
    destination.mkdir()
    assert prepare_profile(source, destination) == result


@pytest.mark.parametrize(
    "replacement", ["../escape", "/unapproved/bios", "bios/../../escape"]
)
def test_unapproved_folder_paths_fail(source, tmp_path, replacement):
    path = source / "inis/PCSX2.ini"
    path.write_text(path.read_text().replace("Bios = bios", f"Bios = {replacement}"))
    with pytest.raises(ProfileError):
        prepare_profile(source, tmp_path / "private")
    assert not (tmp_path / "private").exists()


@pytest.mark.parametrize(
    "location", ["bios/test.bin", "memcards/card.ps2", "inis/PCSX2.ini"]
)
def test_symlink_files_rejected(source, tmp_path, location):
    path = source / location
    data = path.read_bytes()
    path.unlink()
    outside = tmp_path / "outside"
    outside.write_bytes(data)
    path.symlink_to(outside)
    with pytest.raises(ProfileError, match="Symlink"):
        prepare_profile(source, tmp_path / "private")


def test_directory_symlink_rejected_even_inside_root(source, tmp_path):
    (source / "bios" / "alias").symlink_to(
        source / "memcards", target_is_directory=True
    )
    with pytest.raises(ProfileError, match="Symlink"):
        prepare_profile(source, tmp_path / "private")


def test_explicit_external_source_and_absolute_card_name(source, tmp_path):
    approved = tmp_path / "approved"
    approved.mkdir()
    card = approved / "external.ps2"
    card.write_bytes(b"approved personal card")
    path = source / "inis/PCSX2.ini"
    path.write_text(path.read_text().replace("card.ps2", str(card)))
    with pytest.raises(ProfileError, match="approved"):
        prepare_profile(source, tmp_path / "private")
    prepare_profile(source, tmp_path / "private", allowed_source_dirs=[approved])
    private = tmp_path / "private/PCSX2"
    assert (private / "memcards/external.ps2").read_bytes() == card.read_bytes()
    assert (
        load(private / "inis/PCSX2.ini")["MemoryCards"]["Slot1_Filename"]
        == "external.ps2"
    )


def test_selected_game_only_and_no_external_path_leaks(source, tmp_path):
    (source / "gamesettings/SCUS-97472_AAAAAAAA.ini").write_text(
        "[EmuCore]\nFastBoot = true\n"
    )
    (source / "gamesettings/OTHER-12345.ini").write_text(
        "[Folders]\nBios = /private/user\n"
    )
    prepare_profile(source, tmp_path / "private", selected_serial="SCUS-97472")
    assert [p.name for p in (tmp_path / "private/PCSX2/gamesettings").iterdir()] == [
        "SCUS-97472_AAAAAAAA.ini"
    ]
    (source / "gamesettings/SCUS-97472_AAAAAAAA.ini").write_text(
        "[Other]\nPath = /private/user\n"
    )
    with pytest.raises(ProfileError, match="paths"):
        prepare_profile(source, tmp_path / "other", selected_serial="SCUS-97472")


def test_extra_ini_folders_rewritten_and_settings_optional(source, tmp_path):
    (source / "inis/Extra.ini").write_text(
        "[Folders]\nSnapshots = snaps\n[UI]\nPauseOnFocusLoss = true\n"
    )
    prepare_profile(source, tmp_path / "private")
    config = load(tmp_path / "private/PCSX2/inis/Extra.ini")
    assert config["Folders"]["Snapshots"] == str(tmp_path / "private/PCSX2/snaps")
    assert config["UI"]["PauseOnFocusLoss"] == "false"
    prepare_profile(source, tmp_path / "minimal", copy_source_settings=False)
    assert not (tmp_path / "minimal/PCSX2/inis/Extra.ini").exists()
    assert not load(tmp_path / "minimal/PCSX2/inis/PCSX2.ini").has_section("Pad1")


def test_changed_request_and_overlapping_roots_rejected(source, tmp_path):
    prepare_profile(source, tmp_path / "private")
    with pytest.raises(ProfileError, match="differs"):
        prepare_profile(source, tmp_path / "private", pine_slot=28125)
    with pytest.raises(ProfileError, match="overlap"):
        prepare_profile(source, source / "private")


def test_traversal_card_and_serial_rejected(source, tmp_path):
    path = source / "inis/PCSX2.ini"
    path.write_text(path.read_text().replace("card.ps2", "../card.ps2"))
    with pytest.raises(ProfileError, match="Unsafe"):
        prepare_profile(source, tmp_path / "private")
    with pytest.raises(ProfileError, match="serial"):
        prepare_profile(source, tmp_path / "private", selected_serial="../OTHER")


def test_private_config_and_symlink_destination_preserved(source, tmp_path):
    destination = tmp_path / "private"
    prepare_profile(source, destination)
    path = destination / "PCSX2/inis/PCSX2.ini"
    path.write_text("private user edit")
    with pytest.raises(ProfileError, match="changed"):
        prepare_profile(source, destination)
    assert path.read_text() == "private user edit"
    alias = tmp_path / "alias"
    alias.symlink_to(destination, target_is_directory=True)
    with pytest.raises(ProfileError, match="Symlink"):
        prepare_profile(source, alias)


def test_symlink_parent_and_missing_card_fail_before_writing(source, tmp_path):
    alias = tmp_path / "alias"
    alias.symlink_to(source, target_is_directory=True)
    with pytest.raises(ProfileError, match="Symlink"):
        prepare_profile(alias, tmp_path / "private")
    (source / "memcards/card.ps2").unlink()
    with pytest.raises(ProfileError, match="Missing"):
        prepare_profile(source, tmp_path / "private")
    assert not (tmp_path / "private").exists()


def select_input_profile(source, name, game="TEST-00001_AAAAAAAA.ini"):
    (source / "gamesettings" / game).write_text(
        f"[emucore]\ninputprofilename = {name}\n"
    )


@pytest.mark.parametrize("custom_folder", [False, True])
def test_selected_game_copies_only_exact_named_input_profiles(
    source, tmp_path, custom_folder
):
    profiles = tmp_path / "approved" if custom_folder else source / "inputprofiles"
    profiles.mkdir()
    allowed = [profiles] if custom_folder else []
    if custom_folder:
        ini = source / "inis/PCSX2.ini"
        ini.write_text(
            ini.read_text().replace(
                "[Folders]", f"[folders]\ninputprofiles = {profiles}"
            )
        )
        with pytest.raises(ProfileError, match="approve"):
            prepare_profile(source, tmp_path / "private", selected_serial="TEST-00001")

    select_input_profile(source, "Two Pads")
    select_input_profile(source, "Backup.Pads", "TEST-00001_BBBBBBBB.ini")
    select_input_profile(source, "Blank", "TEST-00001.ini")
    select_input_profile(source, "Not Present", "OTHER-00002_CCCCCCCC.ini")
    data = (
        b"\xef\xbb\xbf; preserve comments, CRLF and repeated alternatives\r\n"
        b"[Pad1]\r\nType = DualShock2\r\nCross = SDL-0/FaceSouth\r\n"
        b"Cross = Keyboard/Shift & Keyboard/K\r\nLargeMotor = SDL-0/LargeMotor\r\n"
        b"[Pad2]\r\nType = DualShock2\r\nCross = SDL-1/FaceSouth\r\n"
        b"LLeft = SDL-1/-LeftX\r\n[USB1]\r\nType = None\r\n[USB2]\r\nType = None\r\n"
    )
    (profiles / "Two Pads.ini").write_bytes(data)
    (profiles / "Backup.Pads.ini").write_text("[Pad2]\nCross = SDL-1/FaceEast\n")
    (profiles / "Blank.ini").write_bytes(b"")
    (profiles / "Unselected.ini").write_text("deliberately invalid")

    destination = tmp_path / "private"
    options = {
        "selected_serial": "TEST-00001",
        "allowed_source_dirs": allowed,
        "copy_source_settings": not custom_folder,
    }
    manifest = prepare_profile(source, destination, dry_run=True, **options)
    assert not destination.exists()
    assert prepare_profile(source, destination, **options) == manifest
    assert prepare_profile(source, destination, **options) == manifest
    assert load(destination / "PCSX2/inis/PCSX2.ini")["UI"]["SettingsVersion"] == "1"
    digest = hashlib.sha256(data).hexdigest()
    assert manifest["sources"][str(profiles / "Two Pads.ini")] == digest
    assert manifest["files"]["PCSX2/inputprofiles/Two Pads.ini"] == digest
    private = destination / "PCSX2"
    assert (private / "inputprofiles/Two Pads.ini").read_bytes() == data
    assert (private / "inputprofiles/Blank.ini").read_bytes() == b""
    assert sorted(p.name for p in (private / "inputprofiles").iterdir()) == [
        "Backup.Pads.ini",
        "Blank.ini",
        "Two Pads.ini",
    ]
    game = load(private / "gamesettings/TEST-00001_AAAAAAAA.ini")
    assert game["emucore"]["inputprofilename"] == "Two Pads"
    main = load(private / "inis/PCSX2.ini")
    assert main["Folders"]["InputProfiles"] == str(private / "inputprofiles")
    assert main.has_section("Pad1") is not custom_folder

    (profiles / "Two Pads.ini").write_bytes(data + b"; source changed\r\n")
    with pytest.raises(ProfileError, match="differs"):
        prepare_profile(source, destination, **options)
    assert (private / "inputprofiles/Two Pads.ini").read_bytes() == data
    (profiles / "Two Pads.ini").write_bytes(data)
    changed = data + b"; destination changed\r\n"
    (private / "inputprofiles/Two Pads.ini").write_bytes(changed)
    with pytest.raises(ProfileError, match="changed"):
        prepare_profile(source, destination, **options)
    assert (private / "inputprofiles/Two Pads.ini").read_bytes() == changed


@pytest.mark.parametrize(
    ("name", "error"),
    [("two pads", "Missing"), ("../Two Pads", "Unsafe"), (r"..\Two Pads", "Unsafe")],
)
def test_referenced_input_profile_requires_safe_exact_filename(
    source, tmp_path, name, error
):
    profiles = source / "inputprofiles"
    profiles.mkdir()
    (profiles / "Two Pads.ini").write_text("[Pad1]\nCross = SDL-0/FaceSouth\n")
    select_input_profile(source, name)
    destination = tmp_path / "private"
    with pytest.raises(ProfileError, match=error):
        prepare_profile(source, destination, selected_serial="TEST-00001")
    assert not destination.exists()


def test_referenced_input_profile_symlink_rejected(source, tmp_path):
    profiles = source / "inputprofiles"
    profiles.mkdir()
    target = profiles / "Real.ini"
    target.write_text("[Pad1]\nCross = SDL-0/FaceSouth\n")
    (profiles / "Alias.ini").symlink_to(target)
    select_input_profile(source, "Alias")
    destination = tmp_path / "private"
    with pytest.raises(ProfileError, match="Symlink"):
        prepare_profile(source, destination, selected_serial="TEST-00001")
    assert not destination.exists()


def test_input_profile_selector_folds_only_ascii(source, tmp_path):
    (source / "gamesettings/TEST-00001_AAAAAAAA.ini").write_text(
        "[EmuCore]\nInputPro\ufb01leName = Not Present\n", encoding="utf-8"
    )
    destination = tmp_path / "private"
    manifest = prepare_profile(source, destination, selected_serial="TEST-00001")
    assert not any("/inputprofiles/" in name for name in manifest["files"])


@pytest.mark.parametrize(
    "contents",
    [
        "[Pad1]\nCross SDL-0/FaceSouth\n",
        "[Pad1]\nCross = SDL-0/../../unrelated\nCross = SDL-0/FaceSouth\n",
        "[Pad1]\nOther = /unapproved/file\n",
        "[Pad1]\nMappingFile = relative.ini\n",
        "[USB1]\nType = mass_storage\n",
        "[Folders]\nBios = local\n",
    ],
)
def test_referenced_input_profile_rejects_malformed_or_unrelated_settings(
    source, tmp_path, contents
):
    profiles = source / "inputprofiles"
    profiles.mkdir()
    (profiles / "Two Pads.ini").write_text(contents)
    select_input_profile(source, "Two Pads")
    destination = tmp_path / "private"
    with pytest.raises(ProfileError, match="input profile"):
        prepare_profile(source, destination, selected_serial="TEST-00001")
    assert not destination.exists()


def test_selected_game_preserves_distinct_inline_sdl_bindings(source, tmp_path):
    game = "TEST-00001_AAAAAAAA.ini"
    (source / "gamesettings" / game).write_text(
        "[Pad1]\nType = DualShock2\nCross = SDL-0/FaceSouth\nLLeft = SDL-0/-LeftX\n"
        "[Pad2]\nType = DualShock2\nCross = SDL-1/FaceSouth\nLRight = SDL-1/+LeftX\n"
    )
    destination = tmp_path / "private"
    prepare_profile(source, destination, selected_serial="TEST-00001")
    settings = load(destination / "PCSX2/gamesettings" / game)
    assert (settings["Pad1"]["Cross"], settings["Pad2"]["Cross"]) == (
        "SDL-0/FaceSouth",
        "SDL-1/FaceSouth",
    )
    assert settings["Pad1"]["LLeft"] == "SDL-0/-LeftX"
    assert settings["Pad2"]["LRight"] == "SDL-1/+LeftX"


@pytest.mark.parametrize(
    ("large", "small", "named"),
    [
        ("LargeMotor", "SmallMotor", False),
        ("Haptic", "Haptic", False),
        ("LargeMotor", "SmallMotor", True),
        ("", "", False),
    ],
    ids=["auto-mapped", "haptic-fallback", "named-profile", "unbound"],
)
def test_selected_game_preserves_inline_sdl_motors(
    source, tmp_path, large, small, named
):
    game = "TEST-00001_AAAAAAAA.ini"
    settings = ""
    if named:
        settings = "[EmuCore]\nInputProfileName = Two Pads\n"
        profiles = source / "inputprofiles"
        profiles.mkdir()
        (profiles / "Two Pads.ini").write_bytes(b"[Pad1]\nCross = SDL-0/FaceSouth\n")

    expected = []
    for device in range(2):
        motors = tuple(
            f"SDL-{device}/{name}" if name else "" for name in (large, small)
        )
        expected.append(motors)
        settings += (
            f"[Pad{device + 1}]\nLargeMotor = {motors[0]}\nSmallMotor = {motors[1]}\n"
        )
    (source / "gamesettings" / game).write_text(settings)
    destination = tmp_path / "private"
    prepare_profile(source, destination, selected_serial="TEST-00001")
    private = destination / "PCSX2"
    copied = load(private / "gamesettings" / game)
    for port, motors in enumerate(expected, 1):
        pad = copied[f"Pad{port}"]
        assert (pad["LargeMotor"], pad["SmallMotor"]) == motors
    if named:
        assert (private / "inputprofiles/Two Pads.ini").read_bytes() == (
            b"[Pad1]\nCross = SDL-0/FaceSouth\n"
        )


@pytest.mark.parametrize(
    ("settings", "error"),
    [
        ("[Pad1]\nCross = SDL-0/NotAButton\n", "binding"),
        ("[Pad1]\nCross = SDL-0/FaceSouth & SDL-1/FaceSouth\n", "binding"),
        ("[Pad3]\nCross = Keyboard/J\nCross = Keyboard/K\n", "Invalid source INI"),
        ("[Pad1]\nType = SDL-0/FaceSouth\n", "paths"),
        ("[Pad1]\nCross = SDL-1/LargeMotor\n", "binding"),
        ("[Pad3]\nLargeMotor = SDL-1/LargeMotor\n", "paths"),
        ("[Pad2]\nSmallMotor = SDL-1/Haptic & SDL-0/Haptic\n", "binding"),
        ("[Pad2]\nSmallMotor = SDL-1/FaceSouth\n", "binding"),
        ("[Pad2]\nLargeMotor = SDL-1/LargeMotor\nlargemotor =\n", "Repeated"),
        ("[Pad1]\nLargeMotor = ../rumble\n", "binding"),
        ("[Other]\nOutputPath = SDL-1/Haptic\n", "paths"),
        ("[Other]\nPath = Keyboard/somewhere\n", "paths"),
        ("[folders]\nInputProfiles = somewhere\n", "paths"),
        ("[EmuCore]\nFastBoot = true\n  extra content\n", "Malformed"),
        (
            "[EmuCore]\nInputProfileName = First\ninputprofilename = Second\n",
            "Ambiguous",
        ),
    ],
)
def test_selected_game_sdl_allowance_is_narrow(source, tmp_path, settings, error):
    (source / "gamesettings/TEST-00001_AAAAAAAA.ini").write_text(settings)
    destination = tmp_path / "private"
    with pytest.raises(ProfileError, match=error):
        prepare_profile(source, destination, selected_serial="TEST-00001")
    assert not destination.exists()


@pytest.mark.parametrize("layer", ["main", "game"])
@pytest.mark.parametrize("pad", [1, 2])
def test_inline_pad_alternatives_keep_order_and_manifest(source, tmp_path, layer, pad):
    serial, crc = "TEST-00001", "AAAAAAAA"
    game_name = f"{serial}_{crc}.ini"
    main = source / "inis/PCSX2.ini"
    game = source / "gamesettings" / game_name
    (game.parent / f"{crc}.ini").write_text("[Folders]\nBios = unapproved\n")
    (game.parent / f"{serial}_BBBBBBBB.ini").write_text(
        "[Folders]\nBios = unapproved\n"
    )
    settings = (
        f"[pAd{pad}]\nType = DualShock2\n"
        "Cross = SDL-0/FaceSouth\nLLeft = SDL-0/-LeftX\n"
        "cross = SDL-1/FaceEast\nlLEFT = SDL-1/+LeftX\n"
        "Cross = Keyboard/K\n"
    )
    if layer == "main":
        main.write_text(
            main.read_text().replace("[Pad1]\nCross = Keyboard/K\n", "") + settings
        )
        game.write_text("[Hotkeys]\nTogglePause = Keyboard/F8\n")
    else:
        game.write_text(settings + "[Hotkeys]\nTogglePause = Keyboard/F8\n")
    before = snapshot(source)
    destination = tmp_path / "private"
    options = {"selected_serial": serial, "selected_crc": crc.lower()}
    predicted = prepare_profile(source, destination, dry_run=True, **options)
    assert not destination.exists()
    assert prepare_profile(source, destination, **options) == predicted
    assert prepare_profile(source, destination, **options) == predicted
    assert snapshot(source) == before
    assert predicted["selected_crc"] == crc
    assert str(game) in predicted["sources"]
    assert str(game.parent / f"{crc}.ini") not in predicted["sources"]
    relative = (
        f"PCSX2/{'inis/PCSX2.ini' if layer == 'main' else f'gamesettings/{game_name}'}"
    )
    data = (destination / relative).read_bytes()
    assert hashlib.sha256(data).hexdigest() == predicted["files"][relative]
    assert [
        line.split("=", 1)[1].strip()
        for line in data.decode().splitlines()
        if line.startswith("Cross = ")
    ][-3:] == ["SDL-0/FaceSouth", "SDL-1/FaceEast", "Keyboard/K"]
    assert [
        line.split("=", 1)[1].strip()
        for line in data.decode().splitlines()
        if line.startswith("LLeft = ")
    ] == ["SDL-0/-LeftX", "SDL-1/+LeftX"]
    assert pause_bindings(
        (destination / "PCSX2/gamesettings" / game_name).read_bytes()
    ) == [
        "Keyboard/F8",
        "Keyboard/Pause",
    ]


@pytest.mark.parametrize(
    ("layer", "game_override", "named_bindings", "conflict"),
    [
        ("main", None, None, True),
        ("main", "", None, False),
        ("main", "SDL-1/FaceEast", None, False),
        ("game", None, None, True),
        ("game", None, "Cross = SDL-0/FaceSouth\nCross = Keyboard/F9\n", False),
        ("main", None, "Cross = SDL-0/FaceSouth\nCross = Keyboard/Pause\n", True),
    ],
)
@pytest.mark.parametrize("enabled", [True, False])
def test_pause_uses_effective_pad_alternatives(
    source, tmp_path, layer, game_override, named_bindings, conflict, enabled
):
    main = source / "inis/PCSX2.ini"
    game = source / "gamesettings/TEST-00001_AAAAAAAA.ini"
    alternatives = "Cross = SDL-0/FaceSouth\nCross = Keyboard/Pause\n"
    pad = "[Pad2]\n"
    game_text = pad + f"Type = {'DualShock2' if enabled else 'None'}\n"
    if layer == "main":
        main.write_text(main.read_text() + pad + alternatives)
    else:
        game_text += alternatives
    if game_override is not None:
        game_text += f"Cross = {game_override}\n"
    if named_bindings is not None:
        game_text += "[EmuCore]\nInputProfileName = Selected\n"
        profile = source / "inputprofiles/Selected.ini"
        profile.parent.mkdir()
        profile.write_text(pad + named_bindings)
    game.write_text(game_text)
    destination = tmp_path / "private"
    options = {"selected_serial": "TEST-00001", "selected_crc": "AAAAAAAA"}
    if conflict and enabled:
        with pytest.raises(
            ProfileError, match="Keyboard/Pause conflicts with pad2/cross"
        ):
            prepare_profile(source, destination, **options)
        assert not destination.exists()
    else:
        prepare_profile(source, destination, **options)
        copied = (
            destination / "PCSX2/inis/PCSX2.ini"
            if layer == "main"
            else destination / "PCSX2/gamesettings" / game.name
        )
        assert alternatives in copied.read_text()
        if game_override == "":
            assert (
                "\nCross = \n"
                in (destination / "PCSX2/gamesettings" / game.name).read_text()
            )


@pytest.mark.parametrize("layer", ["main", "game"])
@pytest.mark.parametrize(
    "settings",
    [
        "[Pad2]\nType = None\ntype = DualShock2\n",
        "[Pad2]\nLargeMotor = SDL-1/LargeMotor\nLargeMotor = SDL-1/Haptic\n",
        "[Pad2]\nSmallMotor = SDL-1/SmallMotor\nsmallmotor =\n",
        "[Pad2]\nPath = first\npath = second\n",
        "[PaD2]\nUnrelated = first\n[pad2]\nunrelated = second\n",
        "[Pad3]\nCross = Keyboard/J\nCross = Keyboard/K\n",
        "[Other]\nCross = SDL-0/FaceSouth\nCross = SDL-1/FaceEast\n",
        "[Pad2]\nCross = SDL-0/FaceSouth\nCross = SDL-1/FullLeftX\n",
        "[Pad2]\nCross = SDL-0/FaceSouth & SDL-1/FaceEast\nCross = Keyboard/K\n",
        "[Pad2]\nCross = ../../path\nCross = SDL-1/FaceEast\n",
        "[Pad2]\nCross = SDL-0/FaceSouth\n  Cross = SDL-1/FaceEast\n",
        "[Pad2]\nCross = SDL-0/FaceSouth\nCross = Keyboard/J &\n  Keyboard/K\n",
    ],
)
def test_inline_alternatives_reject_out_of_policy_before_writing(
    source, tmp_path, layer, settings
):
    main = source / "inis/PCSX2.ini"
    game = source / "gamesettings/TEST-00001_AAAAAAAA.ini"
    if layer == "main":
        main.write_text(main.read_text() + settings)
    else:
        game.write_text(settings)
    before = snapshot(source)
    destination = tmp_path / "not-created/private"
    with pytest.raises(ProfileError):
        prepare_profile(
            source, destination, selected_serial="TEST-00001", selected_crc="AAAAAAAA"
        )
    assert not destination.parent.exists()
    assert snapshot(source) == before


def test_inline_alternatives_do_not_allow_repeated_main_folder(source, tmp_path):
    ini = source / "inis/PCSX2.ini"
    ini.write_text(ini.read_text().replace("Bios = bios", "Bios = bios\nbios = bios"))
    destination = tmp_path / "private"
    with pytest.raises(ProfileError, match="Repeated key"):
        prepare_profile(source, destination)
    assert not destination.exists()


def pause_bindings(data, key="TogglePause"):
    """Read all generated SimpleIni alternatives, including an explicit blank."""
    entries = []
    hotkeys = False
    for line in data.decode("utf-8-sig").splitlines():
        line = line.strip()
        if line.startswith("["):
            hotkeys = line[1:-1].strip().lower() == "hotkeys"
        elif hotkeys:
            setting, _, value = line.partition("=")
            if setting.strip().lower() == key.lower():
                entries.append(value.strip())
    return entries


@pytest.mark.parametrize("layer", ["main", "game"])
@pytest.mark.parametrize("already_has_pause", [False, True])
def test_inline_hotkey_alternatives_keep_order_and_pause(
    source, tmp_path, layer, already_has_pause
):
    name = "TEST-00001_AAAAAAAA.ini"
    shortcut = ["Keyboard/F10", "Keyboard/F11"]
    if layer == "main":
        shortcut[1] = "SDL-1/+RightTrigger & Keyboard/F11"
    pause = [
        "Keyboard/F7",
        "Keyboard/Pause" if already_has_pause else "",
        "Keyboard/F8",
    ]
    alternates = "".join(f"TogglePause = {value}\n" for value in pause) + (
        f"LoadStateFromSlot7 = {shortcut[0]}\nloadstatefromslot7 = {shortcut[1]}\n"
    )
    if layer == "main":
        ini = source / "inis/PCSX2.ini"
        ini.write_text(
            ini.read_text().replace("TogglePause = Keyboard/Space\n", alternates)
        )
        relative = "inis/PCSX2.ini"
    else:
        relative = f"gamesettings/{name}"
        (source / relative).write_text("[Hotkeys]\n" + alternates)
    before = snapshot(source)
    destination = tmp_path / "private"
    options = {"selected_serial": "TEST-00001", "selected_crc": "AAAAAAAA"}
    expected = prepare_profile(source, destination, dry_run=True, **options)
    assert not destination.exists()
    assert prepare_profile(source, destination, **options) == expected
    written = snapshot(destination)
    assert prepare_profile(source, destination, **options) == expected
    assert snapshot(destination) == written
    assert snapshot(source) == before
    data = written[f"PCSX2/{relative}"]
    if not already_has_pause:
        pause.append("Keyboard/Pause")
    assert pause_bindings(data) == pause
    assert pause_bindings(data, "LoadStateFromSlot7") == shortcut

    # The generated list can itself be read and prepared without adding Pause again.
    reread = tmp_path / "reread"
    prepare_profile(destination / "PCSX2", reread, **options)
    data = (reread / "PCSX2" / relative).read_bytes()
    assert pause_bindings(data) == pause
    assert pause_bindings(data, "LoadStateFromSlot7") == shortcut


@pytest.mark.parametrize(
    ("check_coop", "key", "collision", "error"),
    [
        (
            False,
            "Mute",
            "Keyboard/Shift & Keyboard/Pause",
            "Keyboard/Pause conflicts with hotkeys/mute",
        ),
        (
            True,
            "LoadStateFromSlot7",
            "Keyboard/J & Keyboard/K",
            "Co-op shortcut chord overlap: Keyboard/K \\(pad1/cross\\) and "
            "Keyboard/J \\(pad2/cross\\) complete Hotkeys/LoadStateFromSlot7",
        ),
    ],
)
@pytest.mark.parametrize(
    ("collision_layer", "override", "effective_collision"),
    [
        ("main", None, True),
        ("game", None, True),
        ("named", None, True),
        ("main", "game_blank", False),
        ("main", "game_list", False),
        ("game", "named", False),
        ("named", "inactive_named", False),
    ],
)
def test_inline_hotkey_checks_use_every_effective_alternative(
    source,
    tmp_path,
    check_coop,
    key,
    collision,
    error,
    collision_layer,
    override,
    effective_collision,
):
    def bindings(layer):
        second = collision if layer == collision_layer else "Keyboard/F12"
        return f"{key} = Keyboard/F11\n{key} = {second}\n"

    main = source / "inis/PCSX2.ini"
    main.write_text(
        main.read_text().replace("[Hotkeys]\n", "[Hotkeys]\n" + bindings("main"))
    )
    pads = "[Pad2]\nType = DualShock2\nCross = Keyboard/J\n"
    game = pads
    if collision_layer == "game" or override == "game_list":
        game += "[Hotkeys]\n" + bindings("game")
    elif override == "game_blank":
        game += f"[Hotkeys]\n{key} =\n"
    if collision_layer == "named" or override == "named":
        game += "[EmuCore]\nInputProfileName = Synthetic\n"
        named = source / "inputprofiles/Synthetic.ini"
        named.parent.mkdir()
        owns = "false" if override == "inactive_named" else "true"
        named.write_text(
            f"[Pad]\nUseProfileHotkeyBindings = {owns}\n[Pad1]\nCross = Keyboard/K\n"
            f"{pads}[Hotkeys]\n" + bindings("named")
        )
    (source / "gamesettings/SCUS-97472_C19A374E.ini").write_text(game)
    before = snapshot(source)
    destination = tmp_path / "absent" / "private"
    options = _REVISION | {"check_coop_bindings": check_coop}
    if effective_collision:
        with pytest.raises(ProfileError, match=error):
            prepare_profile(source, destination, **options)
        assert not destination.parent.exists()
    else:
        default = prepare_profile(source, destination, dry_run=True, **_REVISION)
        assert prepare_profile(source, destination, **options) == default
    assert snapshot(source) == before


@pytest.mark.parametrize("layer", ["main", "game"])
@pytest.mark.parametrize(
    "settings",
    [
        "UnknownAction = Keyboard/F7\nUnknownAction = Keyboard/F8\n",
        "ResetVM = Keyboard/F7\nResetVM = ../../unapproved\n",
        "ResetVM = Keyboard/F7\nResetVM = SDL-1/LargeMotor\n",
        "ResetVM = Keyboard/F7\n[Hotkeys]\nResetVM = Keyboard/F8\n",
        "ResetVM = Keyboard/F7\n  ResetVM = Keyboard/F8\n",
        "TogglePause = Keyboard/Pause\nTogglePause = Keyboard/Pause\n",
    ],
)
def test_inline_hotkey_alternatives_keep_validation_strict(
    source, tmp_path, layer, settings
):
    if layer == "main":
        ini = source / "inis/PCSX2.ini"
        ini.write_text(ini.read_text().replace("[Hotkeys]\n", "[Hotkeys]\n" + settings))
    else:
        game = source / "gamesettings/SCUS-97472_C19A374E.ini"
        game.write_text("[Hotkeys]\n" + settings)
    destination = tmp_path / "absent" / "private"
    with pytest.raises(ProfileError):
        prepare_profile(source, destination, **_REVISION)
    assert not destination.parent.exists()


def test_inline_game_later_hotkey_alternative_keeps_keyboard_only_syntax(
    source, tmp_path
):
    game = source / "gamesettings/SCUS-97472_C19A374E.ini"
    game.write_text("[Hotkeys]\nResetVM = Keyboard/F7\nResetVM = SDL-1/FaceSouth\n")
    destination = tmp_path / "absent" / "private"
    with pytest.raises(ProfileError, match="Unsupported inline hotkey binding"):
        prepare_profile(source, destination, **_REVISION)
    assert not destination.parent.exists()


@pytest.mark.parametrize(
    ("old", "expected"),
    [
        (None, []),
        ("", ["", "Keyboard/Pause"]),
        ("Keyboard/Pause", ["Keyboard/Pause"]),
        ("Keyboard/F8", ["Keyboard/F8", "Keyboard/Pause"]),
        (
            "Keyboard/Shift & Keyboard/Pause",
            [
                "Keyboard/Shift & Keyboard/Pause",
                "Keyboard/Pause",
            ],
        ),
    ],
)
def test_private_game_pause_preserves_inline_binding(source, tmp_path, old, expected):
    name = "TEST-00001_AAAAAAAA.ini"
    game = source / "gamesettings" / name
    prefix = "[Pad]\nUseProfileHotkeyBindings = true\n[Pad1]\nCross = Keyboard/J\n"
    original = prefix if old is None else prefix + f"[ hotkeys ]\ntogglePAUSE = {old}\n"
    game.write_text(original)
    destination = tmp_path / "private"
    prepare_profile(source, destination, selected_serial="TEST-00001")
    private = destination / "PCSX2"
    data = (private / "gamesettings" / name).read_bytes()
    assert pause_bindings(data) == expected
    assert b"[Pad]\nUseProfileHotkeyBindings = true\n" in data
    assert b"[Pad1]\nCross = Keyboard/J\n" in data
    assert pause_bindings((private / "inis/PCSX2.ini").read_bytes()) == [
        "Keyboard/Pause"
    ]
    assert game.read_text() == original


@pytest.mark.parametrize(
    ("flag", "active"),
    [
        (None, False),
        ("false", False),
        ("Off", False),
        ("0", False),
        ("disabled", False),
        ('"true"', False),
        ("true ; comment", False),
        ("true", True),
        ("YeS", True),
        ("ON", True),
        ("1", True),
        ("Enabled", True),
        ("en", True),
        ("", True),
    ],
)
def test_named_pause_selector_matches_pcsx2(source, tmp_path, flag, active):
    select_input_profile(source, "Profile")
    profiles = source / "inputprofiles"
    profiles.mkdir()
    selector = "" if flag is None else f"UseProfileHotkeyBindings = {flag}\r\n"
    original = (
        "\ufeff; preserved\r\n[ Pad ]\r\n"
        + selector
        + "[Hotkeys]\r\nTogglePause = Keyboard/F6\r\n"
        + "TogglePause = Keyboard/F7\r\n[Pad1]\r\nCross = Keyboard/J"
    ).encode()
    path = profiles / "Profile.ini"
    path.write_bytes(original)
    destination = tmp_path / "private"
    prepare_profile(source, destination, selected_serial="TEST-00001")
    actual = (destination / "PCSX2/inputprofiles/Profile.ini").read_bytes()
    expected = (
        original.replace(
            b"Keyboard/F7\r\n", b"Keyboard/F7\r\nTogglePause = Keyboard/Pause\r\n"
        )
        if active
        else original
    )
    assert actual == expected
    assert path.read_bytes() == original


@pytest.mark.parametrize(
    ("original", "expected"),
    [
        (
            b"[Pad]\r\nUseProfileHotkeyBindings = true",
            b"\r\n[Hotkeys]\r\nTogglePause = Keyboard/Pause\r\n",
        ),
        (
            b"[Pad]\nUseProfileHotkeyBindings = yes\n[Hotkeys]\nTogglePause =\n",
            b"TogglePause = Keyboard/Pause\n",
        ),
        (
            b"[Pad]\nUseProfileHotkeyBindings = true\n[Hotkeys]\nTogglePause = Keyboard/Pause",
            b"",
        ),
    ],
)
def test_named_pause_missing_empty_or_already_bound(
    source, tmp_path, original, expected
):
    select_input_profile(source, "Profile")
    profiles = source / "inputprofiles"
    profiles.mkdir()
    (profiles / "Profile.ini").write_bytes(original)
    destination = tmp_path / "private"
    prepare_profile(source, destination, selected_serial="TEST-00001")
    assert (
        destination / "PCSX2/inputprofiles/Profile.ini"
    ).read_bytes() == original + expected


@pytest.mark.parametrize(
    ("game_hotkeys", "profile_hotkeys", "pad", "conflict"),
    [
        ("Mute = Keyboard/Pause\n", None, "", "hotkeys/mute"),
        ("Mute = Keyboard/Shift & Keyboard/Pause\n", None, "", "hotkeys/mute"),
        ("Mute = Keyboard/Pause\n", "", "", None),
        ("Mute = Keyboard/F9\n", "Mute = Keyboard/Pause\n", "", "hotkeys/mute"),
        ("Mute = Keyboard/F9\n", None, "", None),
        ("Mute = \n", None, "[Pad1]\nCross = Keyboard/Pause\n", "pad1/cross"),
        ("Mute = \n", "Mute = \n", "[Pad1]\nCross = Keyboard/Pause\n", None),
        ("Mute = \n", None, "[USB1]\nType = hidkbd\n", "usb1/type"),
        ("Mute = \n", None, "", None),
    ],
)
def test_effective_pause_conflicts(
    source, tmp_path, game_hotkeys, profile_hotkeys, pad, conflict
):
    ini = source / "inis/PCSX2.ini"
    ini.write_text(
        ini.read_text().replace("[Hotkeys]\n", "[Hotkeys]\nMute = Keyboard/Pause\n")
    )
    game = "[Hotkeys]\n" + game_hotkeys + pad
    if profile_hotkeys is not None:
        game += "[EmuCore]\nInputProfileName = Profile\n"
        profiles = source / "inputprofiles"
        profiles.mkdir()
        (profiles / "Profile.ini").write_text(
            "[Pad]\nUseProfileHotkeyBindings = true\n[Hotkeys]\n" + profile_hotkeys
        )
    (source / "gamesettings/TEST-00001_AAAAAAAA.ini").write_text(game)
    before = snapshot(source)
    destination = tmp_path / "private"
    if conflict:
        with pytest.raises(ProfileError, match=conflict):
            prepare_profile(source, destination, selected_serial="TEST-00001")
        assert not destination.exists()
    else:
        prepare_profile(source, destination, selected_serial="TEST-00001")
    assert snapshot(source) == before


def test_inactive_profile_hotkeys_do_not_hide_effective_profile_pad(source, tmp_path):
    select_input_profile(source, "Profile")
    profiles = source / "inputprofiles"
    profiles.mkdir()
    profile = profiles / "Profile.ini"
    profile.write_text("[Hotkeys]\nMute = Keyboard/Pause\n[Pad1]\nCross = Keyboard/J\n")
    destination = tmp_path / "private"
    prepare_profile(source, destination, selected_serial="TEST-00001")
    assert (
        destination / "PCSX2/inputprofiles/Profile.ini"
    ).read_bytes() == profile.read_bytes()
    profile.write_text(profile.read_text().replace("Keyboard/J", "Keyboard/Pause"))
    blocked = tmp_path / "blocked"
    with pytest.raises(ProfileError, match="pad1/cross.*Profile.ini"):
        prepare_profile(source, blocked, selected_serial="TEST-00001")
    assert not blocked.exists()


@pytest.mark.parametrize("named", [False, True])
def test_game_pad_type_controls_registration_without_changing_pause_binding(
    source, tmp_path, named
):
    assignment = "Cross = Keyboard/Pause\n"
    ini = source / "inis/PCSX2.ini"
    ini.write_text(
        ini.read_text() + "[Pad2]\nType = DualShock2\n" + ("" if named else assignment)
    )
    header = ""
    relative = "inis/PCSX2.ini"
    if named:
        relative = "inputprofiles/Selected.ini"
        profile = source / relative
        profile.parent.mkdir()
        profile.write_text("[Pad2]\nType = DualShock2\n" + assignment)
        header = "[EmuCore]\nInputProfileName = Selected\n"
    game = source / "gamesettings/TEST-00001_AAAAAAAA.ini"
    options = {"selected_serial": "TEST-00001"}

    game.write_text(header + "[Pad2]\nType = None\n")
    inactive = tmp_path / "inactive"
    prepare_profile(source, inactive, **options)
    assert assignment in (inactive / "PCSX2" / relative).read_text()
    assert load(inactive / "PCSX2/gamesettings" / game.name)["Pad2"]["Type"] == "None"

    if named:
        profile.write_text("[Pad2]\nType = None\n" + assignment)
    else:
        ini.write_text(
            ini.read_text().replace("[Pad2]\nType = DualShock2\n", "[Pad2]\n")
        )
    game.write_text(header)
    # Named None shadows the active main type; absent Type otherwise defaults off.
    prepare_profile(source, tmp_path / "lower-layer-inactive", **options)

    game.write_text(header + "[Pad2]\nType = DualShock2\n")
    active = tmp_path / "active"
    with pytest.raises(ProfileError, match="pad2/cross"):
        prepare_profile(source, active, **options)
    assert not active.exists()


@pytest.mark.parametrize("named", [False, True])
@pytest.mark.parametrize("pad", [3, 5, 6, 8])
def test_multitap_registration_uses_corresponding_port_and_bool_fallback(
    source, tmp_path, named, pad
):
    port = 1 if pad <= 5 else 2
    disabled = f"[Pad]\nMultitapPort{port} = Of\n"
    assignment = f"[Pad{pad}]\nType = DualShock2\nCross = Keyboard/Pause\n"
    ini = source / "inis/PCSX2.ini"
    ini.write_text(ini.read_text() + f"[Pad]\nMultitapPort{3 - port} = true\n")
    header = ""
    relative = "inis/PCSX2.ini"
    if named:
        ini.write_text(ini.read_text() + f"MultitapPort{port} = true\n")
        relative = "inputprofiles/Selected.ini"
        profile = source / relative
        profile.parent.mkdir()
        profile.write_text(disabled + assignment)
        header = "[EmuCore]\nInputProfileName = Selected\n"
    else:
        ini.write_text(ini.read_text() + f"MultitapPort{port} = Of\n" + assignment)
    game = source / "gamesettings/TEST-00001_AAAAAAAA.ini"
    options = {"selected_serial": "TEST-00001"}

    # An invalid game Boolean falls through to the disabled port below it.
    game.write_text(header + f"[Pad]\nMultitapPort{port} = invalid\n")
    inactive = tmp_path / "inactive"
    prepare_profile(source, inactive, **options)
    assert assignment in (inactive / "PCSX2" / relative).read_text()

    # An explicit empty game value is true in the pinned Boolean parser.
    game.write_text(header + f"[Pad]\nMultitapPort{port} =\n")
    active = tmp_path / "active"
    with pytest.raises(ProfileError, match=rf"pad{pad}/cross"):
        prepare_profile(source, active, **options)
    assert not active.exists()

    # A second invalid layer must not hide the valid enabled setting beneath it.
    if named:
        profile.write_text(disabled.replace("Of", "invalid") + assignment)
        game.write_text(header + f"[Pad]\nMultitapPort{port} = invalid\n")
        with pytest.raises(ProfileError, match=rf"pad{pad}/cross"):
            prepare_profile(source, tmp_path / "active-via-main", **options)


def test_named_map_leaves_shadowed_inline_pause_alternative_alone(source, tmp_path):
    select_input_profile(source, "Profile")
    game = source / "gamesettings/TEST-00001_AAAAAAAA.ini"
    game.write_text(game.read_text() + "[Hotkeys]\nTogglePause = Keyboard/F8\n")
    profiles = source / "inputprofiles"
    profiles.mkdir()
    (profiles / "Profile.ini").write_text("[Pad]\nUseProfileHotkeyBindings = true\n")
    destination = tmp_path / "private"
    prepare_profile(source, destination, selected_serial="TEST-00001")
    private = destination / "PCSX2"
    assert pause_bindings((private / "gamesettings" / game.name).read_bytes()) == [
        "Keyboard/F8"
    ]
    assert pause_bindings((private / "inputprofiles/Profile.ini").read_bytes()) == [
        "Keyboard/Pause"
    ]


@pytest.mark.parametrize(
    ("settings", "error"),
    [
        (
            "useprofilehotkeybindings = false\n",
            "Ambiguous Pad/UseProfileHotkeyBindings",
        ),
        (
            "[Hotkeys]\nTogglePause = Keyboard/Pause\ntogglepause = Keyboard/Pause\n",
            "Repeated standalone TogglePause",
        ),
    ],
)
def test_ambiguous_named_pause_is_rejected(source, tmp_path, settings, error):
    select_input_profile(source, "Profile")
    profiles = source / "inputprofiles"
    profiles.mkdir()
    (profiles / "Profile.ini").write_text(
        "[Pad]\nUseProfileHotkeyBindings = true\n" + settings
    )
    destination = tmp_path / "private"
    with pytest.raises(ProfileError, match=error):
        prepare_profile(source, destination, selected_serial="TEST-00001")
    assert not destination.exists()


def test_shared_named_pause_dry_run_hashes_and_preserves_edited_destination(
    source, tmp_path
):
    profiles = source / "inputprofiles"
    profiles.mkdir()
    path = profiles / "Shared.ini"
    path.write_bytes(b"\xef\xbb\xbf[Pad]\r\nUseProfileHotkeyBindings = true\r\n")
    for crc in ("AAAAAAAA", "BBBBBBBB"):
        select_input_profile(source, "Shared", f"TEST-00001_{crc}.ini")
    inline = "TEST-00001_CCCCCCCC.ini"
    (source / "gamesettings" / inline).write_text(
        "[Hotkeys]\nTogglePause = Keyboard/F8\n"
    )
    before = snapshot(source)
    destination = tmp_path / "private"
    options = {"selected_serial": "TEST-00001", "copy_source_settings": False}
    manifest = prepare_profile(source, destination, dry_run=True, **options)
    assert not destination.exists()
    assert prepare_profile(source, destination, **options) == manifest
    assert prepare_profile(source, destination, **options) == manifest
    assert (
        manifest["sources"][str(path)] == hashlib.sha256(path.read_bytes()).hexdigest()
    )
    for relative, digest in manifest["files"].items():
        assert (
            hashlib.sha256((destination / relative).read_bytes()).hexdigest() == digest
        )
    copied = destination / "PCSX2/inputprofiles/Shared.ini"
    assert pause_bindings(copied.read_bytes()) == ["Keyboard/Pause"]
    game = destination / "PCSX2/gamesettings" / inline
    assert pause_bindings(game.read_bytes()) == ["Keyboard/F8", "Keyboard/Pause"]
    edited = copied.read_bytes() + b"; edited in private\r\n"
    copied.write_bytes(edited)
    with pytest.raises(ProfileError, match="Private files changed"):
        prepare_profile(source, destination, **options)
    assert copied.read_bytes() == edited
    assert snapshot(source) == before


def test_main_pause_override_handles_case_variant_section(source, tmp_path):
    ini = source / "inis/PCSX2.ini"
    ini.write_text(ini.read_text().replace("[Hotkeys]", "[ hotkeys ]"))
    destination = tmp_path / "private"
    prepare_profile(source, destination)
    data = (destination / "PCSX2/inis/PCSX2.ini").read_bytes()
    assert pause_bindings(data) == ["Keyboard/Pause"]
    assert b"SaveState = Keyboard/F1" in data


def test_base_pause_conflict_is_not_hidden_by_unused_serial_only_file(source, tmp_path):
    ini = source / "inis/PCSX2.ini"
    ini.write_text(
        ini.read_text().replace("[Hotkeys]\n", "[Hotkeys]\nMute = Keyboard/Pause\n")
    )
    (source / "gamesettings/TEST-00001.ini").write_text(
        "[Hotkeys]\nMute = Keyboard/F9\n"
    )
    destination = tmp_path / "private"
    with pytest.raises(ProfileError, match="hotkeys/mute"):
        prepare_profile(source, destination, selected_serial="TEST-00001")
    assert not destination.exists()


@pytest.mark.parametrize("filename", ["secrets.ini", "SeCrEtS.InI"])
def test_secrets_marker_is_never_read_or_copied(
    source, tmp_path, monkeypatch, filename
):
    marker = source / "inis" / filename
    marker.write_bytes(b"Synthetic marker; not INI data.\n")
    (source / "inis/Extra.ini").write_text("[Test]\nKeep = yes\n")

    original_open = Path.open

    def forbid_marker_open(path, *args, **kwargs):
        assert path != marker, "Preparation must never open the excluded marker"
        return original_open(path, *args, **kwargs)

    monkeypatch.setattr(Path, "open", forbid_marker_open)
    destination = tmp_path / "private"
    preview = prepare_profile(source, destination, dry_run=True)
    assert not destination.exists()
    actual = prepare_profile(source, destination)
    assert actual == preview
    for manifest in (preview, actual):
        assert str(marker) not in manifest["sources"]
        assert all(
            Path(name).name.lower() != "secrets.ini" for name in manifest["files"]
        )
    private_inis = destination / "PCSX2/inis"
    assert sorted(path.name for path in private_inis.iterdir()) == [
        "Extra.ini",
        "PCSX2.ini",
    ]
    assert load(private_inis / "Extra.ini")["Test"]["Keep"] == "yes"


@pytest.mark.parametrize("dry_run", [True, False])
def test_direct_account_ini_reference_is_never_opened(
    source, tmp_path, monkeypatch, dry_run
):
    folder = source / "profile-fixtures"
    folder.mkdir()
    marker = folder / "SeCrEtS.ini"
    marker.write_bytes(b"Synthetic marker; not INI data.\n")
    ini = source / "inis/PCSX2.ini"
    ini.write_text(
        ini.read_text().replace(
            "[Folders]\n", "[Folders]\nInputProfiles = profile-fixtures\n"
        )
    )
    select_input_profile(source, marker.stem)
    original_open = Path.open

    def forbid_marker_open(path, *args, **kwargs):
        assert path != marker, "Preparation must never open the excluded marker"
        return original_open(path, *args, **kwargs)

    monkeypatch.setattr(Path, "open", forbid_marker_open)
    destination = tmp_path / "private"
    with pytest.raises(ProfileError, match=r"Excluded account INI \(secrets\.ini\)"):
        prepare_profile(
            source, destination, selected_serial="TEST-00001", dry_run=dry_run
        )
    assert not destination.exists()


_REVISION = {"selected_serial": "SCUS-97472", "selected_crc": "C19A374E"}


@pytest.mark.parametrize("copy_shared", [True, False])
def test_explicit_revision_copies_legacy_game_and_named_profile(
    source, tmp_path, copy_shared
):
    game = source / "gamesettings/C19A374E.ini"
    select_input_profile(source, "Legacy Pads", game.name)
    profiles = source / "inputprofiles"
    profiles.mkdir()
    named = profiles / "Legacy Pads.ini"
    named.write_bytes(
        b"[Pad]\nUseProfileHotkeyBindings = true\n[Hotkeys]\nTogglePause = Keyboard/F6\n"
        b"[Pad2]\nType = DualShock2\nCross = Keyboard/L\n"
    )
    before = snapshot(source)
    serial_only = prepare_profile(
        source,
        tmp_path / "serial-only",
        selected_serial="SCUS-97472",
        copy_source_settings=copy_shared,
    )
    for path in (game, named):
        assert str(path) not in serial_only["sources"]
    assert "selected_serial" not in serial_only and "selected_crc" not in serial_only

    destination = tmp_path / "private"
    options = _REVISION | {
        "selected_crc": "c19a374e",
        "copy_source_settings": copy_shared,
    }
    preview = prepare_profile(source, destination, dry_run=True, **options)
    assert not destination.exists()
    actual = prepare_profile(source, destination, **options)
    assert actual == preview
    assert {key: actual[key] for key in _REVISION} == _REVISION
    for path in (game, named):
        raw = before[str(path.relative_to(source))]
        assert actual["sources"][str(path)] == hashlib.sha256(raw).hexdigest()
    for path, digest in actual["files"].items():
        assert hashlib.sha256((destination / path).read_bytes()).hexdigest() == digest
    assert actual == prepare_profile(
        source, destination, **_REVISION, copy_source_settings=copy_shared
    )
    assert json.loads((destination / "profile-manifest.json").read_text()) == actual
    private = destination / "PCSX2"
    assert (
        load(private / "gamesettings" / game.name)["emucore"]["inputprofilename"]
        == "Legacy Pads"
    )
    assert not (private / "gamesettings/SCUS-97472_C19A374E.ini").exists()
    named_copy = private / "inputprofiles" / named.name
    assert pause_bindings(named_copy.read_bytes()) == ["Keyboard/F6", "Keyboard/Pause"]
    assert b"[Pad2]\nType = DualShock2\nCross = Keyboard/L\n" in named_copy.read_bytes()
    assert load(private / "inis/PCSX2.ini")["UI"]["SettingsVersion"] == "1"
    assert snapshot(source) == before

    edited = named_copy.read_bytes() + b"; private edit\n"
    named_copy.write_bytes(edited)
    with pytest.raises(ProfileError, match="Private files changed"):
        prepare_profile(source, destination, **options)
    assert named_copy.read_bytes() == edited


def test_other_revision_cannot_hide_target_base_pause_conflict(source, tmp_path):
    ini = source / "inis/PCSX2.ini"
    ini.write_text(
        ini.read_text().replace("[Hotkeys]\n", "[Hotkeys]\nMute = Keyboard/Pause\n")
    )
    other = source / "gamesettings/SCUS-97472_DEADBEEF.ini"
    other.write_text("[Hotkeys]\nMute = Keyboard/F10\n")
    serial_only = tmp_path / "serial-only"
    prepare_profile(source, serial_only, selected_serial="SCUS-97472")
    base = load(serial_only / "PCSX2/inis/PCSX2.ini")
    assert base["Hotkeys"]["TogglePause"] == base["Hotkeys"]["Mute"] == "Keyboard/Pause"
    assert not (serial_only / "PCSX2/gamesettings/SCUS-97472_C19A374E.ini").exists()
    assert not (serial_only / "PCSX2/gamesettings/C19A374E.ini").exists()

    destination = tmp_path / "private"
    with pytest.raises(ProfileError, match="hotkeys/mute.*base settings"):
        prepare_profile(source, destination, **_REVISION)
    assert not destination.exists()


def test_explicit_revision_reads_only_canonical_game_and_its_profile(
    source, tmp_path, monkeypatch
):
    profiles = source / "inputprofiles"
    profiles.mkdir()
    canonical = "SCUS-97472_C19A374E.ini"
    select_input_profile(source, "Exact Pads", canonical)
    (profiles / "Exact Pads.ini").write_text(
        "[Pad2]\nType = DualShock2\nCross = Keyboard/O\n"
    )
    excluded = set()
    for game, name in (
        ("C19A374E.ini", "Legacy Pads"),
        ("SCUS-97472_DEADBEEF.ini", "Other Pads"),
    ):
        select_input_profile(source, name, game)
        path = profiles / f"{name}.ini"
        path.write_bytes(b"synthetic marker, not INI data\n")
        excluded.update((path, source / "gamesettings" / game))
    original_open = Path.open

    def forbid_unselected_open(path, *args, **kwargs):
        assert path not in excluded
        return original_open(path, *args, **kwargs)

    monkeypatch.setattr(Path, "open", forbid_unselected_open)
    destination = tmp_path / "private"
    manifest = prepare_profile(source, destination, **_REVISION)
    private = destination / "PCSX2"
    assert [path.name for path in (private / "gamesettings").iterdir()] == [canonical]
    assert [path.name for path in (private / "inputprofiles").iterdir()] == [
        "Exact Pads.ini"
    ]
    assert manifest["sources"].keys().isdisjoint(map(str, excluded))


@pytest.mark.parametrize(
    ("kind", "error", "message"),
    [
        ("invalid", ProfileError, "Invalid source INI"),
        ("directory", ProfileError, "Missing or unapproved source file"),
        ("dangling", ProfileError, "Symlink"),
        ("unreadable", PermissionError, "synthetic unreadable"),
    ],
)
def test_bad_canonical_entry_is_not_healed_by_valid_legacy(
    source, tmp_path, monkeypatch, kind, error, message
):
    canonical = source / "gamesettings/SCUS-97472_C19A374E.ini"
    legacy = source / "gamesettings/C19A374E.ini"
    legacy.write_text("[Pad2]\nType = DualShock2\nCross = Keyboard/L\n")
    if kind == "directory":
        canonical.mkdir()
    elif kind == "dangling":
        canonical.symlink_to(tmp_path / "missing")
    else:
        canonical.write_bytes(b"synthetic marker, not INI data\n")
    original_open = Path.open

    def check_open(path, *args, **kwargs):
        assert path != legacy
        if kind == "unreadable" and path == canonical:
            raise PermissionError("synthetic unreadable")
        return original_open(path, *args, **kwargs)

    monkeypatch.setattr(Path, "open", check_open)
    destination = tmp_path / "private"
    with pytest.raises(error, match=message):
        prepare_profile(source, destination, **_REVISION)
    assert not destination.exists()


def test_explicit_revision_checks_pause_conflict_in_legacy_game(source, tmp_path):
    (source / "gamesettings/C19A374E.ini").write_text(
        "[Hotkeys]\nMute = Keyboard/Pause\n"
    )
    destination = tmp_path / "private"
    with pytest.raises(ProfileError, match=r"hotkeys/mute.*C19A374E\.ini"):
        prepare_profile(source, destination, **_REVISION)
    assert not destination.exists()


def test_missing_exact_and_legacy_records_target_even_for_identical_output(
    source, tmp_path
):
    # A different target would generate the same settings bytes.
    (source / "gamesettings").rmdir()
    destination = tmp_path / "private"
    result = prepare_profile(source, destination, **_REVISION)
    assert {key: result[key] for key in _REVISION} == _REVISION
    assert result == prepare_profile(source, destination, **_REVISION)
    for options in (
        _REVISION | {"selected_crc": "DEADBEEF"},
        {"selected_serial": "SCUS-97472"},
    ):
        with pytest.raises(ProfileError, match="Existing profile differs"):
            prepare_profile(source, destination, **options)


@pytest.mark.parametrize(
    "crc",
    [
        "",
        "00000000",
        "0000001",
        "100000001",
        "C19A374G",
        "C19A374E\n",
        "Ｃ19A374E",
        1,
        b"C19A374E",
    ],
)
def test_invalid_selected_crc_is_rejected_before_touching_destination(
    source, tmp_path, crc
):
    destination = tmp_path / "private"
    with pytest.raises(ProfileError, match="Invalid selected game CRC"):
        prepare_profile(source, destination, **(_REVISION | {"selected_crc": crc}))
    assert not destination.exists()


def test_selected_crc_requires_serial(source, tmp_path):
    with pytest.raises(ProfileError, match="selected_crc requires selected_serial"):
        prepare_profile(source, tmp_path / "private", selected_crc="C19A374E")


def test_revision_cli_accepts_pair_and_rejects_crc_alone(
    source, tmp_path, monkeypatch, capsys
):
    destination = tmp_path / "private"
    args = [
        "runtime.profile",
        str(source),
        str(destination),
        "--selected-crc",
        "c19a374e",
    ]
    monkeypatch.setattr(
        sys, "argv", args + ["--selected-serial", "SCUS-97472", "--dry-run"]
    )
    main()
    manifest = json.loads(capsys.readouterr().out)
    assert {key: manifest[key] for key in _REVISION} == _REVISION
    assert not destination.exists()
    monkeypatch.setattr(sys, "argv", args)
    with pytest.raises(SystemExit) as error:
        main()
    assert error.value.code == 2
    assert "selected_crc requires selected_serial" in capsys.readouterr().err
    assert not destination.exists()


_COOP_OPTIONS = _REVISION | {"check_coop_bindings": True}


@pytest.mark.parametrize(
    "options", [{}, {"selected_serial": "SCUS-97472"}, {"selected_crc": "C19A374E"}]
)
def test_coop_requires_exact_revision(source, tmp_path, options):
    destination = tmp_path / "absent" / "private"
    with pytest.raises(ProfileError, match="requires selected_serial and selected_crc"):
        prepare_profile(source, destination, check_coop_bindings=True, **options)
    assert not destination.parent.exists()


@pytest.mark.parametrize(
    ("pad2", "error"),
    [
        ("Cross = Keyboard/J\n", "require DualShock2 on pad2.*None"),
        ("Type = None\nCross = Keyboard/J\n", "require DualShock2 on pad2.*None"),
        ("Type =\nCross = Keyboard/J\n", "require DualShock2 on pad2"),
        ("Type = dualshock2\nCross = Keyboard/J\n", "require DualShock2 on pad2"),
        (
            "Type = DualShock2\nCross =\nLargeMotor = SDL-0/LargeMotor\n",
            "direct input on pad2",
        ),
        (
            "Type = DualShock2\nCross = Keyboard/J\nCross = Keyboard/K\n",
            "overlap: Keyboard/K.*pad1/cross.*pad2/cross",
        ),
        (
            "Type = DualShock2\nSquare = Keyboard/F8 & Keyboard/K\n",
            "overlap: Keyboard/K.*pad1/cross.*pad2/square",
        ),
        (
            "Type = DualShock2\nCross = Keyboard/UnknownKey\n",
            "unsupported input 'Keyboard/UnknownKey'.*pad2/cross",
        ),
        (
            "Type = DualShock2\nCross = Keyboard/J & Keyboard/J\n",
            "repeated chord input at pad2/cross",
        ),
        (
            "Type = DualShock2\nCross = Keyboard/J & Keyboard/L & Keyboard/F1 & Keyboard/F2 & Keyboard/F3\n",
            "invalid chord at pad2/cross",
        ),
        (
            "Type = DualShock2\nCross = Keyboard/J\nCrossScale = 0.0\n",
            "direct input on pad2",
        ),
        (
            "Type = DualShock2\nCross = Keyboard/J\nCrossDeadzone = 0.5\n",
            "unsupported pad2/crossdeadzone",
        ),
        (
            "Type = DualShock2\nCross = Keyboard/J\nInvertL = 1\n",
            "unsupported pad2/invertl",
        ),
        (
            "Type = DualShock2\nCross = SDL-0/FaceSouth\n[InputSources]\nSDL = false\n",
            "direct input on pad2",
        ),
        (
            "Type = DualShock2\nCross = SDL-0/FaceSouth\n[InputSources]\nSDL = unknown\n",
            "unsupported InputSources/SDL",
        ),
        (
            "Type = DualShock2\nCross = SDL-256/FaceSouth\n",
            "unsupported input 'SDL-256/FaceSouth'",
        ),
        (
            "Type = DualShock2\nL2 = SDL-0/-LeftTrigger\n",
            "unsupported input 'SDL-0/-LeftTrigger'",
        ),
        (
            "Type = DualShock2\nR2 = SDL-00/-RightTrigger\n",
            "unsupported input 'SDL-00/-RightTrigger'",
        ),
        (
            "Type = DualShock2\nCross = SDL-0/FaceSouth\n[SDLHints]\nSDL_GAMECONTROLLERCONFIG = custom\n",
            "custom SDLHints",
        ),
    ],
)
def test_coop_rejects_effective_selected_game_without_writes(
    source, tmp_path, pad2, error
):
    game = source / "gamesettings/SCUS-97472_C19A374E.ini"
    game.write_text("[Pad2]\n" + pad2)
    before = snapshot(source)
    destination = tmp_path / "absent" / "private"
    prepare_profile(source, destination, dry_run=True, **_REVISION)
    with pytest.raises(ProfileError, match=error):
        prepare_profile(source, destination, **_COOP_OPTIONS)
    assert snapshot(source) == before
    assert not destination.parent.exists()


@pytest.mark.parametrize("game_name", [None, "SCUS-97472_C19A374E.ini", "C19A374E.ini"])
def test_coop_game_or_base_fallback_preserves_hashes_and_reopen(
    source, tmp_path, game_name
):
    settings = (
        "[Pad2]\nType = DualShock2\nCross = Keyboard/J & Keyboard/F8\n"
        "Square = Keyboard/K\nSquareScale = 0\n"
    )
    if game_name is None:
        path = source / "inis/PCSX2.ini"
        settings = path.read_text() + settings
    else:
        path = source / "gamesettings" / game_name
    path.write_text(settings)
    destination = tmp_path / "private"
    before = snapshot(source)
    expected = prepare_profile(source, destination, dry_run=True, **_REVISION)
    assert (
        prepare_profile(source, destination, dry_run=True, **_COOP_OPTIONS) == expected
    )
    assert not destination.exists()
    assert prepare_profile(source, destination, **_COOP_OPTIONS) == expected
    data = snapshot(destination)
    assert {
        name: hashlib.sha256(data[name]).hexdigest() for name in expected["files"]
    } == expected["files"]
    mtimes = {path: path.stat().st_mtime_ns for path in destination.rglob("*")}
    assert prepare_profile(source, destination, **_REVISION) == expected
    assert prepare_profile(source, destination, **_COOP_OPTIONS) == expected
    assert {path: path.stat().st_mtime_ns for path in mtimes} == mtimes
    assert snapshot(destination) == data
    assert snapshot(source) == before
    card = destination / "PCSX2/memcards/card.ps2"
    card.write_bytes(b"edited synthetic card")
    with pytest.raises(ProfileError, match="changed"):
        prepare_profile(source, destination, **_COOP_OPTIONS)
    assert card.read_bytes() == b"edited synthetic card"


@pytest.mark.parametrize(
    ("second", "overlap"),
    [
        ("SDL-01/FaceSouth", None),
        ("SDL-00/FaceSouth", "SDL-0/FaceSouth"),
        ("SDL-00/+LeftX", "SDL-0/+LeftX"),
        ("SDL-000/-LeftX", "SDL-0/-LeftX"),
    ],
)
def test_coop_no_copy_uses_selected_game_and_compares_signed_sdl_inputs(
    source, tmp_path, second, overlap
):
    game = source / "gamesettings/SCUS-97472_C19A374E.ini"
    (game.parent / "C19A374E.ini").write_text("[Folders]\nBios = unapproved\n")
    game.write_text(
        "[Pad1]\nCross = SDL-0/FaceSouth\nLLeft = SDL-0/-LeftX\n"
        f"[Pad2]\nType = DualShock2\nSquare = Keyboard/K\nSquare = {second}\n"
    )
    destination = tmp_path / "private"
    options = _COOP_OPTIONS | {"copy_source_settings": False, "dry_run": True}
    if overlap is None:
        manifest = prepare_profile(source, destination, **options)
        assert str(game) in manifest["sources"]
    else:
        with pytest.raises(
            ProfileError, match=r"overlap: SDL-0/.*pad1/.*pad2/square"
        ) as exc:
            prepare_profile(source, destination, **options)
        assert overlap in str(exc.value)
    with pytest.raises(ProfileError, match="require DualShock2 on pad2"):
        prepare_profile(source, destination, **(options | {"selected_crc": "DEADBEEF"}))
    assert not destination.exists()


@pytest.mark.parametrize(
    ("victim", "source_axis", "bindings", "sdl", "driver"),
    [
        (2, "SDL-0/-LeftX", "Square = Keyboard/K\n", True, "Keyboard/K"),
        (1, "SDL-0/+LeftX", "Square = Keyboard/K\n", True, "Keyboard/K"),
        (2, "SDL-0/-LeftX", "Square = SDL-1/+LeftX\n", True, "SDL-1/+LeftX"),
        (2, "SDL-0/-LeftX", "Square = Keyboard/K & Keyboard/U\n", True, "Keyboard/K"),
        (
            2,
            "SDL-0/-LeftX",
            "Triangle = SDL-0/+LeftX\nSquare = Keyboard/K\n",
            True,
            "Keyboard/K",
        ),
        (2, "SDL-0/-LeftX", "", True, None),
        (2, "SDL-0/-LeftX", "Triangle = Keyboard/K\n", True, None),
        (2, "SDL-0/-LeftX", "Square = SDL-00/+LeftX\nSquare = SDL-0/+LeftX\n", True, None),
        (2, "SDL-0/-LeftX", "Square = Keyboard/K\nSquareScale = 0\n", True, None),
        (2, "SDL-0/-LeftX", "Square = Keyboard/K\n", False, None),
        (2, "SDL-0/-RightX", "Square = Keyboard/K\n", True, None),
        (2, "SDL-1/-LeftX", "Square = Keyboard/K\n", True, None),
    ],
)
def test_coop_opposite_sign_cancellation_is_per_action(
    source, tmp_path, victim, source_axis, bindings, sdl, driver
):
    sender = 3 - victim
    sign = "+" if victim == 2 else "-"
    ini = source / "inis/PCSX2.ini"
    maps = {
        sender: f"Cross = Keyboard/L\nLLeft = {source_axis}\n",
        victim: f"Cross = Keyboard/J\n{bindings}Square = SDL-0/{sign}LeftX\n",
    }
    ini.write_text(
        ini.read_text().replace("Cross = Keyboard/K\n", maps[1])
        + "[Pad2]\nType = DualShock2\n"
        + maps[2]
        + f"[InputSources]\nSDL = {str(sdl).lower()}\n"
    )
    destination = tmp_path / "absent" / "private"
    before = snapshot(source)
    if driver is None:
        prepare_profile(source, destination, dry_run=True, **_COOP_OPTIONS)
    else:
        with pytest.raises(ProfileError) as exc:
            prepare_profile(source, destination, **_COOP_OPTIONS)
        assert str(exc.value) == (
            f"Co-op binding overlap: {source_axis} (pad{sender}/lleft) sends zero via "
            f"SDL-0/{sign}LeftX (pad{victim}/square), clearing that action while {driver} is held"
        )
    assert not destination.parent.exists()
    assert snapshot(source) == before


@pytest.mark.parametrize(
    "shortcut",
    ["SDL-0/-LeftX", "SDL-0/-LeftX & Keyboard/Control", "SDL-0/+LeftX & SDL-0/-LeftX"],
)
def test_coop_inactive_stick_sign_does_not_count_for_shortcuts(source, tmp_path, shortcut):
    ini = source / "inis/PCSX2.ini"
    ini.write_text(
        ini.read_text()
        .replace("[Hotkeys]\n", f"[Hotkeys]\nResetVM = {shortcut}\n")
        .replace("Cross = Keyboard/K", "Cross = Keyboard/Control")
        + "[Pad2]\nType = DualShock2\nSquare = Keyboard/K\nSquare = SDL-0/+LeftX\n"
    )
    destination = tmp_path / "private"
    prepare_profile(source, destination, dry_run=True, **_COOP_OPTIONS)
    assert not destination.exists()


@pytest.mark.parametrize(
    ("main_type", "game_extra", "named_pad2", "error"),
    [
        ("DualShock2", "", "Cross = Keyboard/J\n", None),
        ("None", "", "Type = DualShock2\nCross = Keyboard/J\n", None),
        ("None", "Type = DualShock2\n", "Type = None\nCross = Keyboard/J\n", None),
        (
            "DualShock2",
            "Type = None\n",
            "Type = DualShock2\nCross = Keyboard/J\n",
            "effective Type = 'None'",
        ),
        ("DualShock2", "", "Cross =\n", "direct input on pad2"),
        (
            "DualShock2",
            "",
            "Type = None\nType = DualShock2\nCross = Keyboard/J\n",
            "ambiguous pad2/type",
        ),
        (
            "DualShock2",
            "",
            "Cross = Keyboard/J\nMacro1 = Keyboard/K\n",
            "macro trigger at pad2/macro1",
        ),
        (
            "DualShock2",
            "",
            "Cross = Pointer-0/LeftButton\n",
            "unsupported input 'Pointer-0/LeftButton'",
        ),
        ("DualShock2", "", "Cross = SDL-0/A\n", "unsupported input 'SDL-0/A'"),
        (
            "DualShock2",
            "",
            "Cross = SDL-01/-LeftX & SDL-1/+LeftX\n",
            "repeated chord input",
        ),
        (
            "DualShock2",
            "[InputSources]\nSDL = false\n",
            "Cross = SDL-0/FaceSouth & Keyboard/K\nCross = Keyboard/J\n",
            None,
        ),
    ],
)
def test_coop_named_map_is_exclusive_but_uses_layered_type_and_source(
    source, tmp_path, main_type, game_extra, named_pad2, error
):
    main_ini = source / "inis/PCSX2.ini"
    main_ini.write_text(
        main_ini.read_text()
        + f"[Pad2]\nType = {main_type}\nCross = Keyboard/K\nMacro1 = Keyboard/K\nCrossScale = 0\n"
    )
    game = source / "gamesettings/SCUS-97472_C19A374E.ini"
    game.write_text(
        "[EmuCore]\nInputProfileName = Tiny\n[Pad2]\nCross = Keyboard/K\n" + game_extra
    )
    named = source / "inputprofiles/Tiny.ini"
    named.parent.mkdir()
    named.write_text(
        "[InputSources]\nSDL = true\n[Pad1]\nCross = Keyboard/K\n[Pad2]\n" + named_pad2
    )
    destination = tmp_path / "private"
    options = _COOP_OPTIONS | {"dry_run": True}
    assert (
        "PCSX2/inputprofiles/Tiny.ini"
        in prepare_profile(source, destination, dry_run=True, **_REVISION)["files"]
    )
    if error is None:
        prepare_profile(source, destination, **options)
    else:
        with pytest.raises(ProfileError, match=error):
            prepare_profile(source, destination, **options)
    assert not destination.exists()


def test_coop_game_blank_shadows_main_binding_and_cli_reports_failure(
    source, tmp_path, monkeypatch, capsys
):
    main_ini = source / "inis/PCSX2.ini"
    main_ini.write_text(
        main_ini.read_text() + "[Pad2]\nType = DualShock2\nCross = Keyboard/J\n"
    )
    game = source / "gamesettings/SCUS-97472_C19A374E.ini"
    game.write_text("[Pad2]\nCross =\n")
    destination = tmp_path / "private"
    monkeypatch.setattr(
        sys,
        "argv",
        [
            "runtime.profile",
            str(source),
            str(destination),
            "--selected-serial",
            "SCUS-97472",
            "--selected-crc",
            "C19A374E",
            "--check-coop-bindings",
            "--dry-run",
        ],
    )
    with pytest.raises(SystemExit) as error:
        main()
    assert error.value.code == 2
    assert "direct input on pad2" in capsys.readouterr().err
    assert not destination.exists()
    game.write_text("[Pad2]\nCross =\nSquare = Keyboard/F8\n")
    main()
    assert json.loads(capsys.readouterr().out)["selected_crc"] == "C19A374E"
    assert not destination.exists()


_STICK_OPTIONS = _REVISION | {"check_coop_sticks": True}
_PAD_OPTIONS = _REVISION | {"check_coop_pads": True}


@pytest.mark.parametrize("check", [_COOP_OPTIONS, _STICK_OPTIONS, _PAD_OPTIONS])
@pytest.mark.parametrize("named", [False, True])
def test_coop_accepts_two_standard_sdl_auto_mappings(source, tmp_path, named, check):
    def standard_pad(pad, device):
        return (
            f"[Pad{pad}]\nType = DualShock2\n"
            f"Cross = {device}/FaceSouth\nCircle = {device}/FaceEast\n"
            f"Square = {device}/FaceWest\nTriangle = {device}/FaceNorth\n"
            f"Up = {device}/DPadUp\nDown = {device}/DPadDown\n"
            f"Left = {device}/DPadLeft\nRight = {device}/DPadRight\n"
            f"Select = {device}/Back\nStart = {device}/Start\nAnalog = {device}/Guide\n"
            f"L1 = {device}/LeftShoulder\nR1 = {device}/RightShoulder\n"
            f"L2 = {device}/+LeftTrigger\nR2 = {device}/+RightTrigger\n"
            f"L3 = {device}/LeftStick\nR3 = {device}/RightStick\n"
            f"LLeft = {device}/-LeftX\nLRight = {device}/+LeftX\n"
            f"LUp = {device}/-LeftY\nLDown = {device}/+LeftY\n"
            f"RLeft = {device}/-RightX\nRRight = {device}/+RightX\n"
            f"RUp = {device}/-RightY\nRDown = {device}/+RightY\n"
            f"LargeMotor = {device}/LargeMotor\nSmallMotor = {device}/SmallMotor\n"
        )

    game = source / "gamesettings/SCUS-97472_C19A374E.ini"
    bindings = standard_pad(1, "SDL-0") + standard_pad(2, "SDL-1")
    if named:
        profile = source / "inputprofiles/Auto.ini"
        profile.parent.mkdir()
        profile.write_text(bindings)
        game.write_text("[EmuCore]\nInputProfileName = Auto\n")
    else:
        game.write_text(bindings)
    destination = tmp_path / "private"
    copy_options = {"copy_source_settings": False}
    expected = prepare_profile(
        source, destination, dry_run=True, **copy_options, **_REVISION
    )
    assert (
        prepare_profile(
            source, destination, dry_run=True, **copy_options, **check
        )
        == expected
    )
    assert not destination.exists()
    assert (
        prepare_profile(source, destination, **copy_options, **check)
        == expected
    )
    assert prepare_profile(source, destination, **copy_options, **_REVISION) == expected


@pytest.fixture
def keyboard_sticks(source):
    def pad(number, keys):
        directions = ("LUp", "LDown", "LLeft", "LRight", "RUp", "RDown", "RLeft", "RRight")
        return f"[Pad{number}]\nType = DualShock2\n" + "".join(
            f"{direction} = Keyboard/{key}\n" for direction, key in zip(directions, keys)
        )

    bindings = pad(1, "ABCDEFGH") + pad(2, "IJKLMNOP")
    ini = source / "inis/PCSX2.ini"
    ini.write_text(ini.read_text().replace("[Pad1]\nCross = Keyboard/K\n", bindings))
    return bindings


def test_coop_pads_sticks_only_remain_opt_in(source, tmp_path, keyboard_sticks):
    destination = tmp_path / "absent" / "private"
    prepare_profile(source, destination, dry_run=True, **_STICK_OPTIONS)
    with pytest.raises(ProfileError, match=r"supported direct input on pad1/cross"):
        prepare_profile(source, destination, **_PAD_OPTIONS)
    assert not destination.parent.exists()


@pytest.fixture
def keyboard_pads(source, keyboard_sticks):
    buttons = (
        "Cross", "Circle", "Square", "Triangle", "Up", "Down", "Left", "Right",
        "L1", "L2", "L3", "R1", "R2", "R3", "Start", "Select",
    )
    layout = keyboard_sticks
    for pad, keys in (
        (1, tuple("QRSTUVWXYZ012345")),
        (2, (*"6789", *(f"F{i}" for i in range(2, 13)), "Home")),
    ):
        heading = f"[Pad{pad}]\n"
        layout = layout.replace(
            heading,
            heading + "".join(
                f"{action} = Keyboard/{key}\n"
                for action, key in zip(buttons, keys, strict=True)
            ),
        )
    ini = source / "inis/PCSX2.ini"
    ini.write_text(ini.read_text().replace(keyboard_sticks, layout))
    return layout


def test_coop_pads_keyboard_output_unchanged(source, tmp_path, keyboard_pads):
    destination = tmp_path / "private"
    manifest = prepare_profile(source, destination, dry_run=True, **_REVISION)
    assert prepare_profile(source, destination, **_PAD_OPTIONS) == manifest
    output = snapshot(destination)
    assert prepare_profile(source, destination, **_REVISION) == manifest
    assert snapshot(destination) == output


@pytest.mark.parametrize(
    ("shortcut", "chord", "members"),
    [
        (
            "ResetVM",
            "Keyboard/1 & Keyboard/S",
            "Keyboard/1 (pad1/r1) and Keyboard/S (pad1/square)",
        ),
        (
            "SwapMemCards",
            "SDL-001/RightShoulder & SDL-1/FaceWest",
            "SDL-1/RightShoulder (pad2/r1) and SDL-1/FaceWest (pad2/square)",
        ),
        (
            "ShutdownVM",
            "Keyboard/1 & Keyboard/S & Keyboard/T & Keyboard/Q",
            (
                "Keyboard/1 (pad1/r1) and Keyboard/S (pad1/square) and "
                "Keyboard/T (pad1/triangle) and Keyboard/Q (pad1/cross)"
            ),
        ),
    ],
)
def test_coop_pads_same_player_chord_refuses_before_writing(
    source, tmp_path, keyboard_pads, shortcut, chord, members
):
    ini = source / "inis/PCSX2.ini"
    ini.write_text(
        ini.read_text().replace(
            "[Hotkeys]\n", f"[Hotkeys]\n{shortcut} = Keyboard/Insert\n{shortcut} = {chord}\n"
        )
    )
    if "SDL-" in chord:
        game = source / "gamesettings/SCUS-97472_C19A374E.ini"
        game.write_text("[Pad2]\nR1 = SDL-01/RightShoulder\nSquare = SDL-1/FaceWest\n")
    before = snapshot(source)
    destination = tmp_path / "absent" / "private"
    with pytest.raises(ProfileError, match="Co-op shortcut chord overlap") as error:
        prepare_profile(source, destination, **_PAD_OPTIONS)
    assert str(error.value) == (
        f"Co-op shortcut chord overlap: {members} complete Hotkeys/{shortcut} in the main INI"
    )
    assert not destination.parent.exists()

    relaxed = tmp_path / "relaxed"
    expected = prepare_profile(source, relaxed, **_REVISION)
    baseline = snapshot(relaxed)
    for check in (_COOP_OPTIONS, _STICK_OPTIONS):
        assert prepare_profile(source, relaxed, **check) == expected
        assert snapshot(relaxed) == baseline
    output = (relaxed / "PCSX2/inis/PCSX2.ini").read_text()
    assert f"{shortcut} = {chord}\n" in output
    assert "TogglePause = Keyboard/Pause\n" in output
    assert snapshot(source) == before


@pytest.mark.parametrize(
    ("game_value", "named_value", "expected_layer"),
    [
        ("Keyboard/1 & Keyboard/S", None, "selected-game INI"),
        ("", None, None),
        ("", "Keyboard/1 & Keyboard/S", "named input profile"),
        ("Keyboard/1 & Keyboard/S", "", None),
    ],
)
def test_coop_pads_same_player_chords_respect_effective_layers(
    source, tmp_path, keyboard_pads, game_value, named_value, expected_layer
):
    ini = source / "inis/PCSX2.ini"
    ini.write_text(
        ini.read_text().replace("[Hotkeys]\n", "[Hotkeys]\nResetVM = Keyboard/1 & Keyboard/S\n")
    )
    game = source / "gamesettings/SCUS-97472_C19A374E.ini"
    selection = ""
    if named_value is not None:
        named = source / "inputprofiles/Complete.ini"
        named.parent.mkdir()
        named.write_text(
            "[Pad]\nUseProfileHotkeyBindings = true\n"
            + keyboard_pads
            + f"[Hotkeys]\nResetVM = {named_value}\n"
        )
        selection = "[EmuCore]\nInputProfileName = Complete\n"
    game.write_text(selection + f"[Hotkeys]\nResetVM = {game_value}\n")

    destination = tmp_path / "absent" / "private"
    if expected_layer:
        with pytest.raises(ProfileError, match="Co-op shortcut chord overlap") as error:
            prepare_profile(source, destination, **_PAD_OPTIONS)
        assert str(error.value).endswith(f"Hotkeys/ResetVM in the {expected_layer}")
        assert not destination.parent.exists()
    else:
        expected = prepare_profile(source, destination, dry_run=True, **_REVISION)
        assert prepare_profile(source, destination, **_PAD_OPTIONS) == expected
        assert prepare_profile(source, destination, **_REVISION) == expected


@pytest.mark.parametrize(
    ("shortcut", "chord"),
    [
        ("ResetVM", "Keyboard/1 & Keyboard/1"),
        ("ResetVM", "Keyboard/1 & Keyboard/Insert"),
        ("ResetVM", "Keyboard/1 & Keyboard/s"),
        ("ResetVM", "Keyboard/1 & Keyboard/S & Keyboard/T & Keyboard/Q & Keyboard/R"),
        ("ResetVM", "SDL-0/-LeftX & SDL-00/+LeftX & Keyboard/1"),
        ("NextSaveStateSlot", "Keyboard/1 & Keyboard/S"),
    ],
)
def test_coop_pads_same_player_chord_exclusions(
    source, tmp_path, keyboard_pads, shortcut, chord
):
    ini = source / "inis/PCSX2.ini"
    ini.write_text(
        ini.read_text().replace("[Hotkeys]\n", f"[Hotkeys]\n{shortcut} = {chord}\n")
    )
    game = source / "gamesettings/SCUS-97472_C19A374E.ini"
    game.write_text("[Pad1]\nLLeft = SDL-0/-LeftX\nLRight = SDL-0/+LeftX\n")
    destination = tmp_path / "private"
    expected = prepare_profile(source, destination, dry_run=True, **_REVISION)
    assert prepare_profile(source, destination, **_PAD_OPTIONS) == expected
    assert f"{shortcut} = {chord}\n" in (destination / "PCSX2/inis/PCSX2.ini").read_text()


def test_coop_pads_same_player_chord_counts_half_pressure(source, tmp_path, keyboard_pads):
    ini = source / "inis/PCSX2.ini"
    ini.write_text(
        ini.read_text().replace(
            "[Hotkeys]\n", "[Hotkeys]\nResetVM = SDL-00/+LeftX & Keyboard/1\n"
        )
    )
    game = source / "gamesettings/SCUS-97472_C19A374E.ini"
    game.write_text(
        "[Pad1]\nPressure = SDL-0/-LeftX\nPressureScale = 0\nPressureModifier = 0.50\n"
    )
    destination = tmp_path / "absent" / "private"
    with pytest.raises(
        ProfileError, match=r"SDL-0/\+LeftX \(pad1/pressure\).*Keyboard/1 \(pad1/r1\)"
    ):
        prepare_profile(source, destination, **_PAD_OPTIONS)
    assert not destination.parent.exists()


@pytest.mark.parametrize(("pad", "key"), [(1, "Q"), (2, "6")])
@pytest.mark.parametrize("kind", ["missing", "blank", "zero-scale", "disabled-sdl"])
def test_coop_pads_requires_effective_buttons(
    source, tmp_path, keyboard_pads, pad, key, kind
):
    ini = source / "inis/PCSX2.ini"
    game = source / "gamesettings/SCUS-97472_C19A374E.ini"
    if kind == "missing":
        ini.write_text(ini.read_text().replace(f"Cross = Keyboard/{key}\n", ""))
    else:
        override = {
            "blank": "Cross =\n",
            "zero-scale": "CrossScale = 0\n",
            "disabled-sdl": (
                "Cross = SDL-0/FaceSouth\n[InputSources]\nSDL = false\n"
            ),
        }[kind]
        game.write_text(f"[Pad{pad}]\n{override}")
    before = snapshot(source)
    destination = tmp_path / "absent" / "private"
    prepare_profile(source, destination, dry_run=True, **_STICK_OPTIONS)
    with pytest.raises(ProfileError, match=rf"supported direct input on pad{pad}/cross"):
        prepare_profile(source, destination, **_PAD_OPTIONS)
    assert not destination.parent.exists()
    assert snapshot(source) == before


@pytest.mark.parametrize(
    ("settings", "error"),
    [
        ("[Pad1]\nCircle = Keyboard/Q\n", r"Keyboard/Q.*pad1/cross.*pad1/circle"),
        ("[Pad1]\nCross = Keyboard/A\n", r"Keyboard/A.*pad1/cross.*pad1/lup"),
        (
            "[Pad1]\nCross = SDL-03/-LeftX\nCircle = SDL-3/+LeftX\n",
            r"SDL-3/-LeftX.*pad1/cross.*SDL-3/\+LeftX.*pad1/circle",
        ),
        (
            "[Pad1]\nCross = SDL-03/-LeftX\n[Pad2]\nCircle = SDL-3/+LeftX\n",
            r"SDL-3/-LeftX.*pad1/cross.*SDL-3/\+LeftX.*pad2/circle",
        ),
        (
            "[Pad1]\nCross = Keyboard/Q & Keyboard/R\n",
            r"Keyboard/R.*pad1/cross.*pad1/circle",
        ),
    ],
)
def test_coop_pads_rejects_shared_controls_before_writing(
    source, tmp_path, keyboard_pads, settings, error
):
    (source / "gamesettings/SCUS-97472_C19A374E.ini").write_text(settings)
    destination = tmp_path / "absent" / "private"
    before = snapshot(source)
    expected = prepare_profile(source, destination, dry_run=True, **_REVISION)
    assert prepare_profile(source, destination, dry_run=True, **_STICK_OPTIONS) == expected
    with pytest.raises(ProfileError, match=error):
        prepare_profile(source, destination, **_PAD_OPTIONS)
    assert not destination.parent.exists()
    assert snapshot(source) == before


def assert_same_pad_modifier_verdict(source, tmp_path, error):
    before = snapshot(source)
    destination = tmp_path / "absent" / "private"
    expected = prepare_profile(source, destination, dry_run=True, **_REVISION)
    if error:
        with pytest.raises(ProfileError, match=error):
            prepare_profile(source, destination, **_PAD_OPTIONS)
        assert not destination.parent.exists()
        assert snapshot(source) == before
    else:
        assert prepare_profile(source, destination, **_PAD_OPTIONS) == expected

    assert prepare_profile(source, destination, **_REVISION) == expected
    output = snapshot(destination)
    for options in (_COOP_OPTIONS, _STICK_OPTIONS):
        assert prepare_profile(source, destination, **options) == expected
        assert snapshot(destination) == output
    assert snapshot(source) == before


@pytest.mark.parametrize(
    ("settings", "error"),
    [
        (
            "[Pad1]\nPressure = Keyboard/1\nPressureModifier = 0.50\n",
            r"Co-op pad overlap: Keyboard/1 .*pad1/r1.*pad1/pressure",
        ),
        (
            "[Pad2]\nAnalog = Keyboard/Tab\nAnalog = Keyboard/F11\n",
            r"Co-op pad overlap: Keyboard/F11 .*pad2/r3.*pad2/analog",
        ),
        (
            "[Pad1]\nLLeft = SDL-03/-LeftX\nAnalog = SDL-3/-LeftX\n",
            r"Co-op pad overlap: SDL-3/-LeftX .*pad1/lleft.*pad1/analog",
        ),
        (
            "[Pad1]\nLLeft = SDL-03/-LeftX\nPressure = SDL-3/+LeftX\n"
            "PressureScale = 0\nPressureModifier = 0.50\n",
            r"Co-op pad overlap: SDL-3/-LeftX .*pad1/lleft.*SDL-3/\+LeftX .*pad1/pressure",
        ),
        ("[Pad1]\nLLeft = SDL-03/-LeftX\nAnalog = SDL-3/+LeftX\n", None),
        ("[Pad1]\nPressure = Keyboard/1\n", None),
        ("[Pad1]\nPressure = Keyboard/1\nPressureModifier = 1.0\n", None),
        (
            "[Pad1]\nLLeft = SDL-03/-LeftX\nLRight = SDL-3/+LeftX\nLRight = Keyboard/D\n",
            None,
        ),
        (
            "[Pad1]\nCross = Keyboard/Q\nCross = SDL-0/FaceSouth\n"
            "Analog = SDL-0/FaceSouth\n[InputSources]\nSDL = false\n",
            None,
        ),
    ],
)
def test_coop_pads_same_pad_modifier_routes(
    source, tmp_path, keyboard_pads, settings, error
):
    (source / "gamesettings/SCUS-97472_C19A374E.ini").write_text(settings)
    assert_same_pad_modifier_verdict(source, tmp_path, error)


@pytest.mark.parametrize(
    ("game_settings", "named_settings", "error"),
    [
        (
            "AnalogScale = 0\n",
            "Analog = Keyboard/F11\n",
            r"Co-op pad overlap: Keyboard/F11 .*pad2/r3.*pad2/analog",
        ),
        ("AnalogScale = 1\n", "Analog = Keyboard/F11\nAnalogScale = 0\n", None),
        ("Analog = Keyboard/F11\n", "Analog =\n", None),
        (
            "PressureModifier = 0.500\nPressureScale = 1\n",
            "Pressure = Keyboard/Tab\nPressure = Keyboard/F9\n"
            "PressureModifier = 1\nPressureScale = 0\n",
            r"Co-op pad overlap: Keyboard/F9 .*pad2/r1.*pad2/pressure",
        ),
        (
            "PressureModifier = 1\n",
            "Pressure = Keyboard/F9\nPressureModifier = 0.50\n",
            None,
        ),
    ],
)
def test_coop_pads_same_pad_modifiers_use_effective_named_map(
    source, tmp_path, keyboard_pads, game_settings, named_settings, error
):
    (source / "gamesettings/SCUS-97472_C19A374E.ini").write_text(
        "[EmuCore]\nInputProfileName = Full\n[Pad2]\n" + game_settings
    )
    profile = source / "inputprofiles/Full.ini"
    profile.parent.mkdir()
    profile.write_text(keyboard_pads + named_settings)
    assert_same_pad_modifier_verdict(source, tmp_path, error)


def test_coop_pads_blank_game_modifier_shadows_main(source, tmp_path, keyboard_pads):
    ini = source / "inis/PCSX2.ini"
    ini.write_text(
        ini.read_text().replace(
            "[Pad1]\n", "[Pad1]\nPressure = Keyboard/1\nPressureModifier = 0.50\n"
        )
    )
    (source / "gamesettings/SCUS-97472_C19A374E.ini").write_text("[Pad1]\nPressure =\n")
    assert_same_pad_modifier_verdict(source, tmp_path, None)


def test_coop_pads_named_map_and_layered_sdl(source, tmp_path, keyboard_pads):
    profile = source / "inputprofiles/Full.ini"
    profile.parent.mkdir()
    profile.write_text(keyboard_pads.replace(
        "Cross = Keyboard/Q",
        "Cross = SDL-03/FaceSouth\nCross = SDL-3/FaceSouth\nCross = Keyboard/Q",
    ))
    game = source / "gamesettings/SCUS-97472_C19A374E.ini"
    named = "[EmuCore]\nInputProfileName = Full\n"
    game.write_text(named + "[Pad1]\nCross = Keyboard/A\n")
    destination = tmp_path / "absent" / "private"
    expected = prepare_profile(source, destination, dry_run=True, **_REVISION)
    assert prepare_profile(source, destination, dry_run=True, **_PAD_OPTIONS) == expected

    profile.write_text(profile.read_text().replace("Cross = Keyboard/Q\n", ""))
    game.write_text(named + "[Pad1]\nCross = Keyboard/Q\n[InputSources]\nSDL = false\n")
    before = snapshot(source)
    with pytest.raises(ProfileError, match=r"supported direct input on pad1/cross"):
        prepare_profile(source, destination, **_PAD_OPTIONS)
    assert not destination.parent.exists()
    assert snapshot(source) == before


def test_coop_pads_cli_requires_revision_and_keeps_shortcuts(
    source, tmp_path, monkeypatch, capsys, keyboard_pads
):
    destination = tmp_path / "absent" / "private"
    argv = ["runtime.profile", str(source), str(destination), "--check-coop-pads"]
    monkeypatch.setattr(sys, "argv", argv)
    with pytest.raises(SystemExit, match="2"):
        main()
    assert "check_coop_pads requires selected_serial and selected_crc" in capsys.readouterr().err

    argv += ["--selected-serial", "SCUS-97472", "--selected-crc", "C19A374E"]
    game = source / "gamesettings/SCUS-97472_C19A374E.ini"
    game.write_text("[Hotkeys]\nResetVM = Keyboard/Q\n")
    with pytest.raises(SystemExit, match="2"):
        main()
    assert "shortcut overlap: Keyboard/Q is mapped to pad1/cross" in capsys.readouterr().err
    assert not destination.parent.exists()

    game.write_text("")
    argv += ["--dry-run"]
    main()
    assert json.loads(capsys.readouterr().out) == prepare_profile(
        source, destination, dry_run=True, **_REVISION
    )
    assert not destination.parent.exists()


@pytest.mark.parametrize(
    ("settings", "error"),
    [
        ("[Pad1]\nLDown = Keyboard/A\n", r"pad1/lup.*pad1/ldown"),
        ("[Pad1]\nLUp = SDL-03/-RightX\nLDown = SDL-3/-RightX\n", r"pad1/lup.*pad1/ldown"),
        ("[Pad1]\nLUp = SDL-03/-RightX\nRUp = SDL-3/+RightX\n", r"pad1/lup.*pad1/rup"),
        ("[Pad1]\nLUp = SDL-03/-RightX\nLLeft = SDL-3/+RightX\n", r"pad1/lup.*pad1/lleft"),
        ("[Pad1]\nLUp = SDL-03/-RightX\n[Pad2]\nRDown = SDL-3/+RightX\n", r"pad1/lup.*pad2/rdown"),
        ("[Pad1]\nLUp = SDL-03/-RightX\n[Pad2]\nCross = SDL-3/+RightX\n", r"pad1/lup.*pad2/cross"),
        ("[Pad1]\nCross = SDL-03/-RightX\n[Pad2]\nRDown = SDL-3/+RightX\n", r"pad2/rdown.*pad1/cross"),
        ("[Pad1]\nLRight = Keyboard/D\nLRight = Keyboard/A\n", r"pad1/lup.*pad1/lright"),
        ("[Pad2]\nRDown =\n", r"supported direct input on pad2/rdown"),
        ("[Pad2]\nRDownScale = 0\n", r"supported direct input on pad2/rdown"),
    ],
)
def test_coop_sticks_coupling_and_game_overrides(
    source, tmp_path, keyboard_sticks, settings, error
):
    game = source / "gamesettings/SCUS-97472_C19A374E.ini"
    game.write_text(settings)
    before = snapshot(source)
    destination = tmp_path / "absent" / "private"
    prepare_profile(source, destination, dry_run=True, **_COOP_OPTIONS)
    with pytest.raises(ProfileError, match=error):
        prepare_profile(source, destination, **_STICK_OPTIONS)
    assert not destination.parent.exists()
    assert snapshot(source) == before


def test_coop_sticks_remapped_axis_and_alternatives_preserve_output(
    source, tmp_path, keyboard_sticks
):
    game = source / "gamesettings/SCUS-97472_C19A374E.ini"
    game.write_text(
        "[Pad1]\nLUp = SDL-04/+RightX\nLUp = Keyboard/A\nLUp = SDL-4/+RightX\n"
        "LDown = SDL-4/-RightX\nCross = Keyboard/A\n"
        "[Pad2]\nCross = SDL-4/+RightY\n"
    )
    before = snapshot(source)
    destination = tmp_path / "private"
    manifest = prepare_profile(source, destination, dry_run=True, **_REVISION)
    assert prepare_profile(source, destination, **_STICK_OPTIONS) == manifest
    written = snapshot(destination)
    for options in (_REVISION, _COOP_OPTIONS, _STICK_OPTIONS | _COOP_OPTIONS):
        assert prepare_profile(source, destination, **options) == manifest
        assert snapshot(destination) == written
    assert snapshot(source) == before
    selected = written["PCSX2/gamesettings/SCUS-97472_C19A374E.ini"].decode()
    assert [line.split("=", 1)[1].strip() for line in selected.splitlines()
            if line.startswith("LUp ")] == [
        "SDL-04/+RightX", "Keyboard/A", "SDL-4/+RightX",
    ]


def test_coop_sticks_face_buttons_alone_still_pass_older_check(source, tmp_path):
    game = source / "gamesettings/SCUS-97472_C19A374E.ini"
    game.write_text("[Pad2]\nType = DualShock2\nCross = Keyboard/J\n")
    destination = tmp_path / "absent" / "private"
    prepare_profile(source, destination, dry_run=True, **_COOP_OPTIONS)
    with pytest.raises(ProfileError, match="supported direct input on pad1/lup"):
        prepare_profile(source, destination, **_STICK_OPTIONS)
    assert not destination.parent.exists()


@pytest.mark.parametrize(
    ("binding", "enabled", "error"),
    [
        ("Keyboard/A & Keyboard/V", True, None),
        ("Keyboard/A & Keyboard/E", True, r"pad1/lup.*pad1/rup"),
        ("Keyboard/A & SDL-0/FaceSouth", False, r"supported direct input on pad1/lup"),
        ("", True, r"supported direct input on pad1/lup"),
    ],
)
def test_coop_sticks_named_exclusivity_and_members(
    source, tmp_path, keyboard_sticks, binding, enabled, error
):
    game = source / "gamesettings/SCUS-97472_C19A374E.ini"
    game.write_text(
        "[EmuCore]\nInputProfileName = Sticks\n[Pad1]\nLUp =\n"
        f"[InputSources]\nSDL = {str(enabled).lower()}\n"
    )
    profile = source / "inputprofiles/Sticks.ini"
    profile.parent.mkdir()
    profile.write_text(keyboard_sticks.replace("LUp = Keyboard/A", f"LUp = {binding}"))
    destination = tmp_path / "absent" / "private"
    before = snapshot(source)
    prepare_profile(source, destination, dry_run=True, **_COOP_OPTIONS)
    if error:
        with pytest.raises(ProfileError, match=error):
            prepare_profile(source, destination, **_STICK_OPTIONS)
    else:
        assert prepare_profile(source, destination, dry_run=True, **_STICK_OPTIONS) == (
            prepare_profile(source, destination, dry_run=True, **_REVISION)
        )
    assert not destination.parent.exists()
    assert snapshot(source) == before


def test_coop_sticks_cli_opt_in_and_inherited_checks(
    source, tmp_path, monkeypatch, capsys, keyboard_sticks
):
    destination = tmp_path / "absent" / "private"
    argv = ["runtime.profile", str(source), str(destination), "--check-coop-sticks"]
    with pytest.raises(ProfileError, match="check_coop_sticks requires selected_serial and selected_crc"):
        prepare_profile(source, destination, check_coop_sticks=True, selected_serial="SCUS-97472")
    monkeypatch.setattr(sys, "argv", argv)
    with pytest.raises(SystemExit) as error:
        main()
    assert error.value.code == 2
    assert "check_coop_sticks requires selected_serial and selected_crc" in capsys.readouterr().err
    argv += ["--selected-serial", "SCUS-97472", "--selected-crc", "C19A374E"]
    game = source / "gamesettings/SCUS-97472_C19A374E.ini"
    game.write_text("[Hotkeys]\nResetVM = Keyboard/A\n")
    with pytest.raises(SystemExit) as error:
        main()
    assert error.value.code == 2
    assert "shortcut overlap: Keyboard/A is mapped to pad1/lup" in capsys.readouterr().err
    assert not destination.parent.exists()
    game.write_text("[Pad1]\nLUp =\n")
    with pytest.raises(SystemExit) as error:
        main()
    assert error.value.code == 2
    assert "supported direct input on pad1/lup" in capsys.readouterr().err
    assert not destination.parent.exists()
    game.write_text("[Pad1]\nLUp = Keyboard/A\n")
    expected = prepare_profile(source, destination, dry_run=True, **_REVISION)
    argv += ["--dry-run"]
    for flags in ([], ["--check-coop-bindings"]):
        monkeypatch.setattr(sys, "argv", argv + flags)
        main()
        assert json.loads(capsys.readouterr().out) == expected
    assert not destination.parent.exists()


@pytest.mark.parametrize(
    ("action", "trigger"), [("L2", "+LeftTrigger"), ("R2", "+RightTrigger")]
)
@pytest.mark.parametrize("secondary_pad", [1, 2])
def test_coop_reports_either_players_secondary_trigger_overlap(
    source, tmp_path, action, trigger, secondary_pad
):
    primary_pad = 3 - secondary_pad
    device = primary_pad - 1
    game = source / "gamesettings/SCUS-97472_C19A374E.ini"
    game.write_text(
        f"[Pad{primary_pad}]\nType = DualShock2\n{action} = SDL-{device}/{trigger}\n"
        f"[Pad{secondary_pad}]\nType = DualShock2\nSquare = Keyboard/J\n"
        f"Square = SDL-00{device}/{trigger}\n"
    )
    destination = tmp_path / "absent" / "private"
    prepare_profile(source, destination, dry_run=True, **_REVISION)
    with pytest.raises(ProfileError, match="Co-op binding overlap") as exc:
        prepare_profile(source, destination, **_COOP_OPTIONS)
    for fragment in (
        f"SDL-{device}/{trigger}",
        f"pad{primary_pad}/{action.lower()}",
        f"pad{secondary_pad}/square",
    ):
        assert fragment in str(exc.value)
    assert not destination.parent.exists()


def test_coop_distinguishes_left_and_right_triggers_on_one_sdl_index(source, tmp_path):
    game = source / "gamesettings/SCUS-97472_C19A374E.ini"
    game.write_text(
        "[Pad1]\nL2 = SDL-0/+LeftTrigger\n"
        "[Pad2]\nType = DualShock2\nR2 = SDL-00/+RightTrigger\n"
    )
    prepare_profile(
        source,
        tmp_path / "private",
        copy_source_settings=False,
        dry_run=True,
        **_COOP_OPTIONS,
    )


@pytest.mark.parametrize(
    ("action", "extra"),
    [
        ("Pressure", ""),
        ("Pressure", "PressureScale = 0\nPressureModifier = 0.50\n"),
        ("Analog", ""),
    ],
)
def test_coop_modifier_or_mode_toggle_alone_does_not_qualify(
    source, tmp_path, action, extra
):
    game = source / "gamesettings/SCUS-97472_C19A374E.ini"
    settings = f"[Pad2]\nType = DualShock2\n{action} = Keyboard/J\n{extra}"
    game.write_text(settings)
    destination = tmp_path / "absent" / "private"
    prepare_profile(source, destination, dry_run=True, **_REVISION)
    with pytest.raises(ProfileError, match="require a supported direct input on pad2"):
        prepare_profile(source, destination, **_COOP_OPTIONS)
    assert not destination.parent.exists()
    # A direct action on the same key still qualifies even when the modifier
    # or toggle was the first action indexed for that input.
    game.write_text(settings + "Cross = Keyboard/J\n")
    prepare_profile(source, destination, dry_run=True, **_COOP_OPTIONS)


@pytest.mark.parametrize("action", ["Pressure", "Analog"])
@pytest.mark.parametrize("modifier_pad", [1, 2])
def test_coop_counts_pressure_and_mode_toggle_for_overlap(
    source, tmp_path, action, modifier_pad
):
    direct_pad = 3 - modifier_pad
    game = source / "gamesettings/SCUS-97472_C19A374E.ini"
    game.write_text(
        f"[Pad{direct_pad}]\nType = DualShock2\nCross = SDL-0/+LeftTrigger\n"
        f"[Pad{modifier_pad}]\nType = DualShock2\nCross =\n"
        f"{action} = Keyboard/J\n{action} = SDL-00/+LeftTrigger\n"
    )
    destination = tmp_path / "absent" / "private"
    with pytest.raises(ProfileError, match="Co-op binding overlap") as exc:
        prepare_profile(source, destination, **_COOP_OPTIONS)
    for fragment in (
        "SDL-0/+LeftTrigger",
        f"pad{modifier_pad}/{action.lower()}",
        f"pad{direct_pad}/cross",
    ):
        assert fragment in str(exc.value)
    assert not destination.parent.exists()


@pytest.mark.parametrize(
    ("pad", "scale", "pressure", "r1", "overlap"),
    [
        (1, 0, "Keyboard/J", "Keyboard/J", "Keyboard/J"),
        (2, 0, "Keyboard/U\nPressure = Keyboard/J", "Keyboard/J", "Keyboard/J"),
        (1, 0, "SDL-00/-LeftX", "SDL-0/+LeftX", "SDL-0/+LeftX"),
        (2, 0, "SDL-0/+LeftX", "SDL-00/-LeftX", "SDL-0/-LeftX"),
        (1, 1, "SDL-0/-LeftX", "SDL-0/+LeftX", "SDL-0/+LeftX"),
        (1, 0, "SDL-0/-LeftX", "SDL-0/+RightX", None),
        (1, 0, "", "Keyboard/J", None),
    ],
)
def test_coop_zero_pressure_events_check_shared_inputs(
    source, tmp_path, pad, scale, pressure, r1, overlap
):
    game = source / "gamesettings/SCUS-97472_C19A374E.ini"
    game.write_text(
        f"[Pad{pad}]\nType = DualShock2\nSquare = SDL-0/+LeftTrigger\n"
        f"Pressure = {pressure}\nPressureScale = {scale}\nPressureModifier = 0.50\n"
        f"[Pad{3 - pad}]\nType = DualShock2\nCross = Keyboard/L\nR1 = {r1}\n"
    )
    destination = tmp_path / "absent" / "private"
    before = snapshot(source)
    if overlap is None:
        prepare_profile(source, destination, dry_run=True, **_COOP_OPTIONS)
    else:
        with pytest.raises(ProfileError, match="Co-op binding overlap") as exc:
            prepare_profile(source, destination, **_COOP_OPTIONS)
        for fragment in (overlap, f"pad{pad}/pressure", f"pad{3 - pad}/r1"):
            assert fragment in str(exc.value)
    assert not destination.parent.exists()
    assert snapshot(source) == before


@pytest.mark.parametrize(
    ("scale", "pressure", "error"),
    [
        (0, "Keyboard/U", None),
        (0, "Keyboard/J", r"overlap: Keyboard/J.*pad1/pressure.*pad2/r1"),
        (1, "Keyboard/U", r"unsupported pad1/pressuredeadzone"),
    ],
)
def test_coop_pressure_deadzone_only_matters_with_active_scale(
    source, tmp_path, scale, pressure, error
):
    game = source / "gamesettings/SCUS-97472_C19A374E.ini"
    game.write_text(
        f"[Pad1]\nPressure = {pressure}\nPressureScale = {scale}\n"
        "PressureModifier = 0.50\nPressureDeadzone = 0.25\n"
        "[Pad2]\nType = DualShock2\nR1 = Keyboard/J\n"
    )
    destination = tmp_path / "absent" / "private"
    before = snapshot(source)
    if error is None:
        prepare_profile(source, destination, dry_run=True, **_COOP_OPTIONS)
    else:
        with pytest.raises(ProfileError, match=error):
            prepare_profile(source, destination, **_COOP_OPTIONS)
    assert not destination.parent.exists()
    assert snapshot(source) == before


@pytest.mark.parametrize(
    ("game_modifier", "named_modifier", "main_modifier", "overlap"),
    [
        ("0.500", "1", "1", True),
        ("1.0", "0.50", "0.50", False),
        (None, "1", "0.50", False),
        (None, "0.50", "1", True),
        (None, None, "0.50", True),
        (None, None, None, False),
    ],
)
def test_coop_zero_scale_pressure_uses_effective_named_settings(
    source, tmp_path, game_modifier, named_modifier, main_modifier, overlap
):
    def modifier(value):
        return "" if value is None else f"PressureModifier = {value}\n"

    ini = source / "inis/PCSX2.ini"
    ini.write_text(
        ini.read_text().replace("[Pad1]\n", "[Pad1]\n" + modifier(main_modifier))
    )
    game = source / "gamesettings/SCUS-97472_C19A374E.ini"
    game.write_text(
        "[EmuCore]\nInputProfileName = Tiny\n[Pad1]\nPressureScale = 1\n"
        + modifier(game_modifier)
    )
    named = source / "inputprofiles/Tiny.ini"
    named.parent.mkdir()
    named.write_text(
        "[Pad1]\nSquare = SDL-0/+LeftTrigger\nPressure = Keyboard/J\nPressureScale = 0.0\n"
        + modifier(named_modifier)
        + "[Pad2]\nType = DualShock2\nR1 = Keyboard/J\n"
    )
    destination = tmp_path / "absent" / "private"
    before = snapshot(source)
    if overlap:
        with pytest.raises(
            ProfileError, match=r"overlap: Keyboard/J.*pad1/pressure.*pad2/r1"
        ):
            prepare_profile(source, destination, **_COOP_OPTIONS)
    else:
        prepare_profile(source, destination, dry_run=True, **_COOP_OPTIONS)
    assert not destination.parent.exists()
    assert snapshot(source) == before


@pytest.mark.parametrize(
    ("sdl", "action", "shortcut", "overlap"),
    [
        ("true", "Pressure", "SDL-0/+LeftX", "shortcut overlap"),
        ("true", "Pressure", "SDL-0/+LeftX & Keyboard/J", "shortcut chord overlap"),
        ("false", "Pressure", "SDL-0/+LeftX", None),
        ("true", "R1", "SDL-0/-LeftX", None),
    ],
)
def test_coop_zero_scale_pressure_keeps_shortcut_and_source_checks(
    source, tmp_path, sdl, action, shortcut, overlap
):
    ini = source / "inis/PCSX2.ini"
    ini.write_text(
        ini.read_text()
        .replace("[Hotkeys]\n", f"[Hotkeys]\nResetVM = {shortcut}\n")
        .replace(
            "[Pad1]\n",
            f"[Pad1]\n{action} = SDL-0/-LeftX\n{action}Scale = 0\nPressureModifier = 0.50\n",
        )
        + f"[Pad2]\nType = DualShock2\nR1 = Keyboard/J\n[InputSources]\nSDL = {sdl}\n"
    )
    destination = tmp_path / "absent" / "private"
    before = snapshot(source)
    if overlap is None:
        prepare_profile(source, destination, dry_run=True, **_COOP_OPTIONS)
    else:
        with pytest.raises(
            ProfileError, match=rf"{overlap}: .*pad1/pressure.*Hotkeys/ResetVM"
        ):
            prepare_profile(source, destination, **_COOP_OPTIONS)
    assert not destination.parent.exists()
    assert snapshot(source) == before


def test_coop_disjoint_stock_state_shortcuts_preserve_output(source, tmp_path):
    main_ini = source / "inis/PCSX2.ini"
    main_ini.write_text(
        main_ini.read_text().replace(
            "[Hotkeys]\n",
            "[Hotkeys]\nLoadStateFromSlot = Keyboard/F3\nSaveStateToSlot = Keyboard/F1\n",
        )
        + "[Pad2]\nType = DualShock2\nCross = Keyboard/J\n"
    )
    destination = tmp_path / "private"
    before = snapshot(source)
    expected = prepare_profile(source, destination, dry_run=True, **_REVISION)
    assert (
        prepare_profile(source, destination, dry_run=True, **_COOP_OPTIONS) == expected
    )
    assert not destination.exists()
    assert prepare_profile(source, destination, **_COOP_OPTIONS) == expected
    config = load(destination / "PCSX2/inis/PCSX2.ini")
    assert config["Hotkeys"]["LoadStateFromSlot"] == "Keyboard/F3"
    assert config["Hotkeys"]["SaveStateToSlot"] == "Keyboard/F1"
    assert config["Pad2"]["Cross"] == "Keyboard/J"
    assert snapshot(source) == before
    assert prepare_profile(source, destination, **_REVISION) == expected


@pytest.mark.parametrize(
    "shortcut",
    [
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
        *(
            f"{name}{slot}"
            for name in ("LoadStateFromSlot", "SaveStateToSlot")
            for slot in range(1, 11)
        ),
    ],
)
def test_coop_recognizes_registered_shortcuts_and_pad_chord_members(
    source, tmp_path, shortcut
):
    game = source / "gamesettings/SCUS-97472_C19A374E.ini"
    game.write_text(
        "[Pad2]\nType = DualShock2\nCross = Keyboard/J\nCross = Keyboard/F3 & Keyboard/F8\n"
        f"[Hotkeys]\n{shortcut.swapcase()} = Keyboard/F3\n"
    )
    destination = tmp_path / "absent" / "private"
    prepare_profile(source, destination, dry_run=True, **_REVISION)
    with pytest.raises(ProfileError, match="Co-op shortcut overlap") as error:
        prepare_profile(source, destination, **_COOP_OPTIONS)
    assert str(error.value) == (
        f"Co-op shortcut overlap: Keyboard/F3 is mapped to pad2/cross "
        f"and Hotkeys/{shortcut} in the selected-game INI"
    )
    assert not destination.parent.exists()


@pytest.mark.parametrize("check", [_COOP_OPTIONS, _STICK_OPTIONS])
@pytest.mark.parametrize(
    "retained", [False, True], ids=["single-replaced", "list-kept"]
)
def test_coop_toggle_pause_checks_only_retained_main_bindings(
    source, tmp_path, keyboard_sticks, check, retained
):
    ini = source / "inis/PCSX2.ini"
    pause = "TogglePause = Keyboard/A"
    if retained:
        pause = "TogglePause = Keyboard/F10\n" + pause
    ini.write_text(ini.read_text().replace("TogglePause = Keyboard/Space", pause))
    before = snapshot(source)
    destination = tmp_path / "absent" / "private"
    if retained:
        with pytest.raises(
            ProfileError,
            match=r"Keyboard/A is mapped to pad1/lup and Hotkeys/TogglePause in the main INI",
        ):
            prepare_profile(source, destination, **check)
        assert not destination.parent.exists()
    else:
        expected = prepare_profile(source, destination, **_REVISION)
        written = snapshot(destination)
        assert prepare_profile(source, destination, **check) == expected
        assert snapshot(destination) == written
        output = destination / "PCSX2/inis/PCSX2.ini"
        assert pause_bindings(output.read_bytes()) == ["Keyboard/Pause"]
    assert snapshot(source) == before


@pytest.mark.parametrize("shortcut", ["SwapMemCards", "ShutdownVM"])
@pytest.mark.parametrize(
    ("case", "layer", "binding", "affected"),
    [
        ("direct", "selected-game INI", "Keyboard/J", "pad2/cross"),
        (
            "named",
            "named input profile",
            "SDL-0/FaceSouth & SDL-1/FaceSouth",
            "pad1/cross",
        ),
        ("main", "main INI", "Keyboard/K & Keyboard/H & Keyboard/J", "pad1/square"),
        ("blank", None, "Keyboard/K", ""),
    ],
)
def test_coop_effective_memory_card_and_shutdown_shortcuts(
    source, tmp_path, shortcut, case, layer, binding, affected
):
    main_ini = source / "inis/PCSX2.ini"
    game = source / "gamesettings/SCUS-97472_C19A374E.ini"
    pad2 = "[Pad2]\nType = DualShock2\nCross = Keyboard/J\n"
    hotkeys = f"[Hotkeys]\n{shortcut} = Keyboard/F10\n{shortcut} = {binding}\n"
    if case == "named":
        select_input_profile(source, "SyntheticPair", game.name)
        target = source / "inputprofiles/SyntheticPair.ini"
        target.parent.mkdir()
        target.write_text(
            "[Pad]\nUseProfileHotkeyBindings = true\n[InputSources]\nSDL = true\n"
            "[Pad1]\nType = DualShock2\nCross = SDL-0/FaceSouth\n"
            "[Pad2]\nType = DualShock2\nCross = SDL-1/FaceSouth\n" + hotkeys
        )
    elif case == "direct":
        target = game
        game.write_text(pad2 + hotkeys)
    else:
        target = main_ini
        main_ini.write_text(
            main_ini.read_text()
            .replace("[Hotkeys]\n", hotkeys)
            .replace(
                "Cross = Keyboard/K\n", "Cross = Keyboard/K\nSquare = Keyboard/H\n"
            )
        )
        game.write_text(
            pad2 + (f"[Hotkeys]\n{shortcut} =\n" if case == "blank" else "")
        )

    before = snapshot(source)
    destination = tmp_path / "absent" / "private"
    expected = prepare_profile(source, destination, dry_run=True, **_REVISION)
    if layer:
        with pytest.raises(ProfileError, match="Co-op shortcut .*overlap") as error:
            prepare_profile(source, destination, **_COOP_OPTIONS)
        assert affected in str(error.value)
        assert str(error.value).endswith(f"Hotkeys/{shortcut} in the {layer}")
        assert not destination.parent.exists()
    else:
        assert prepare_profile(source, destination, **_COOP_OPTIONS) == expected
        written = snapshot(destination)
    assert prepare_profile(source, destination, **_REVISION) == expected
    if not layer:
        assert snapshot(destination) == written
    output = destination / "PCSX2" / target.relative_to(source)
    assert f"{shortcut} = {binding}\n" in output.read_text()
    assert snapshot(source) == before


@pytest.mark.parametrize("shortcut", ["LoadStateFromSlot", "OpenPauseMenu"])
@pytest.mark.parametrize(
    (
        "owns_hotkeys",
        "main_key",
        "game_key",
        "named_keys",
        "copy_main",
        "conflict_source",
    ),
    [
        (False, "Keyboard/F3", None, [], True, "main INI"),
        (False, "Keyboard/J", "Keyboard/F3", [], True, "selected-game INI"),
        (False, "Keyboard/F3", "", ["Keyboard/F3"], True, None),
        (False, "Keyboard/J", None, ["Keyboard/F3"], True, None),
        (False, "Keyboard/F3", None, [], False, None),
        (True, "Keyboard/F3", "Keyboard/F3", [], True, None),
        (True, "Keyboard/F3", "Keyboard/F3", [""], True, None),
        (True, "Keyboard/F3", None, ["Keyboard/Shift & Keyboard/F3"], True, None),
        (
            True,
            "Keyboard/J",
            "Keyboard/J",
            ["Keyboard/Shift & Keyboard/F3", "Keyboard/F3"],
            True,
            "named input profile",
        ),
    ],
)
def test_coop_shortcuts_follow_the_effective_hotkey_map(
    source,
    tmp_path,
    shortcut,
    owns_hotkeys,
    main_key,
    game_key,
    named_keys,
    copy_main,
    conflict_source,
):
    main_ini = source / "inis/PCSX2.ini"
    main_ini.write_text(
        main_ini.read_text().replace(
            "[Hotkeys]\n", f"[Hotkeys]\n{shortcut} = {main_key}\n"
        )
    )
    game = source / "gamesettings/SCUS-97472_C19A374E.ini"
    game.write_text(
        "[EmuCore]\nInputProfileName = SyntheticName\n[Pad]\nUseProfileHotkeyBindings = true\n"
        + (f"[Hotkeys]\n{shortcut} = {game_key}\n" if game_key is not None else "")
    )
    named = source / "inputprofiles/SyntheticName.ini"
    named.parent.mkdir()
    named.write_text(
        f"[Pad]\nUseProfileHotkeyBindings = {'true' if owns_hotkeys else 'false'}\n"
        "[Pad1]\nCross = Keyboard/K\n[Pad2]\nType = DualShock2\nCross = Keyboard/F3\n"
        "[Hotkeys]\n" + "".join(f"{shortcut} = {key}\n" for key in named_keys)
    )
    before = snapshot(source)
    destination = tmp_path / "absent" / "private"
    default = prepare_profile(
        source, destination, dry_run=True, copy_source_settings=copy_main, **_REVISION
    )
    if conflict_source is None:
        assert (
            prepare_profile(
                source,
                destination,
                dry_run=True,
                copy_source_settings=copy_main,
                **_COOP_OPTIONS,
            )
            == default
        )
    else:
        with pytest.raises(ProfileError, match="Co-op shortcut overlap") as error:
            prepare_profile(
                source, destination, copy_source_settings=copy_main, **_COOP_OPTIONS
            )
        assert str(error.value) == (
            f"Co-op shortcut overlap: Keyboard/F3 is mapped to pad2/cross "
            f"and Hotkeys/{shortcut} in the {conflict_source}"
        )
    assert snapshot(source) == before
    assert not destination.parent.exists()


@pytest.mark.parametrize(
    ("shortcut_input", "sdl", "conflict"),
    [
        ("SDL-000/-LeftX", "true", True),
        ("SDL-00/+LeftX", "true", False),
        ("SDL-000/-LeftX", "false", False),
    ],
)
def test_coop_state_shortcuts_compare_only_enabled_normalized_sdl_inputs(
    source, tmp_path, shortcut_input, sdl, conflict
):
    main_ini = source / "inis/PCSX2.ini"
    main_ini.write_text(
        main_ini.read_text()
        .replace("[Hotkeys]\n", f"[Hotkeys]\nResetVM = {shortcut_input}\n")
        .replace("Cross = Keyboard/K\n", "Cross = Keyboard/K\nLLeft = SDL-0/-LeftX\n")
        + f"[InputSources]\nSDL = {sdl}\n"
        "[Pad2]\nType = DualShock2\nCross = Keyboard/J\n"
    )
    destination = tmp_path / "absent" / "private"
    if conflict:
        with pytest.raises(ProfileError, match="Co-op shortcut overlap") as error:
            prepare_profile(source, destination, **_COOP_OPTIONS)
        assert str(error.value) == (
            "Co-op shortcut overlap: SDL-0/-LeftX is mapped to pad1/lleft "
            "and Hotkeys/ResetVM in the main INI"
        )
    else:
        assert prepare_profile(source, destination, dry_run=True, **_COOP_OPTIONS) == (
            prepare_profile(source, destination, dry_run=True, **_REVISION)
        )
    assert not destination.parent.exists()


def test_coop_keeps_save_chords_and_ignores_unlisted_or_unsupported_shortcuts(
    source, tmp_path
):
    main_ini = source / "inis/PCSX2.ini"
    main_ini.write_text(
        main_ini.read_text().replace(
            "[Hotkeys]\n",
            "[Hotkeys]\nSaveStateToSlot = Keyboard/Shift & Keyboard/F1\n"
            "LoadState = Keyboard/F1\nReset = Keyboard/F1\nNextSaveStateSlot = Keyboard/F1\n"
            "LoadStateFromSlot0 = Keyboard/F1\nSaveStateToSlot11 = Keyboard/F1\n"
            "LoadStateFromSlot = Keyboard/f1\nResetVM = SDL-0/A\n",
        )
        + "[Pad2]\nType = DualShock2\nCross = Keyboard/F1\nSquare = SDL-0/FaceSouth\n"
    )
    destination = tmp_path / "private"
    expected = prepare_profile(source, destination, dry_run=True, **_REVISION)
    assert prepare_profile(source, destination, **_COOP_OPTIONS) == expected
    config = load(destination / "PCSX2/inis/PCSX2.ini")
    assert config["Hotkeys"]["SaveStateToSlot"] == "Keyboard/Shift & Keyboard/F1"
    assert config["Pad2"]["Cross"] == "Keyboard/F1"


def test_coop_cli_rejects_joint_sdl_reset_before_writing(
    source, tmp_path, monkeypatch, capsys
):
    ini = source / "inis/PCSX2.ini"
    chord = "SDL-001/LeftShoulder\t& SDL-00/LeftShoulder"
    ini.write_text(
        ini.read_text()
        .replace("[Hotkeys]\n", f"[Hotkeys]\nResetVM = {chord}\n")
        .replace("Cross = Keyboard/K\n", "L1 = Keyboard/K\nL1 = SDL-0/LeftShoulder\n")
        + "[Pad2]\nType = DualShock2\nL1 = Keyboard/J\nL1 = SDL-1/LeftShoulder\n"
    )
    before = snapshot(source)
    destination = tmp_path / "absent" / "private"
    args = [
        "runtime.profile",
        str(source),
        str(destination),
        "--selected-serial",
        _REVISION["selected_serial"],
        "--selected-crc",
        _REVISION["selected_crc"],
    ]
    monkeypatch.setattr(sys, "argv", args + ["--check-coop-bindings"])
    with pytest.raises(SystemExit) as error:
        main()
    assert error.value.code == 2
    assert capsys.readouterr().err.strip() == (
        "Profile not prepared: Co-op shortcut chord overlap: "
        "SDL-0/LeftShoulder (pad1/l1) and SDL-1/LeftShoulder (pad2/l1) "
        "complete Hotkeys/ResetVM in the main INI"
    )
    assert not destination.parent.exists()

    monkeypatch.setattr(sys, "argv", args)
    main()
    manifest = json.loads(capsys.readouterr().out)
    assert manifest == prepare_profile(source, destination, **_REVISION)
    output = (destination / "PCSX2/inis/PCSX2.ini").read_text()
    assert f"ResetVM = {chord}\n" in output
    for key, number in (("K", 0), ("J", 1)):
        assert f"L1 = Keyboard/{key}\nL1 = SDL-{number}/LeftShoulder\n" in output
    assert snapshot(source) == before


@pytest.mark.parametrize(
    ("owns_hotkeys", "main_chord", "game_chord", "named_chord", "expected_layer"),
    [
        (False, True, None, False, "main INI"),
        (False, False, "Keyboard/F3 & Keyboard/K", False, "selected-game INI"),
        (False, True, "", True, None),
        (False, True, "Keyboard/F3 & Keyboard/J", False, None),
        (False, False, None, True, None),
        (True, True, "Keyboard/F3 & Keyboard/K", False, None),
        (True, False, None, True, "named input profile"),
    ],
)
def test_coop_joint_shortcuts_follow_effective_layers(
    source, tmp_path, owns_hotkeys, main_chord, game_chord, named_chord, expected_layer
):
    shortcut = "SaveStateToSlot" if owns_hotkeys else "LoadStateFromSlot1"
    main_ini = source / "inis/PCSX2.ini"
    main_ini.write_text(
        main_ini.read_text().replace(
            "[Hotkeys]\n",
            "[Hotkeys]\n"
            + (f"{shortcut} = Keyboard/K&Keyboard/F3\n" if main_chord else ""),
        )
    )
    select_input_profile(source, "SyntheticName", "SCUS-97472_C19A374E.ini")
    if game_chord is not None:
        game = source / "gamesettings/SCUS-97472_C19A374E.ini"
        with game.open("a") as stream:
            stream.write(f"[Hotkeys]\n{shortcut} = {game_chord}\n")
    named = source / "inputprofiles/SyntheticName.ini"
    named.parent.mkdir()
    named.write_text(
        f"[Pad]\nUseProfileHotkeyBindings = {'true' if owns_hotkeys else 'false'}\n"
        "[Pad1]\nCross = Keyboard/K\n"
        "[Pad2]\nType = DualShock2\nCross = Keyboard/F3\nCross = SDL-1/FaceSouth\n"
        f"[Hotkeys]\n{shortcut} = Keyboard/Z\n"
        + (f"{shortcut} = Keyboard/K & SDL-01/FaceSouth\n" if named_chord else "")
    )
    destination = tmp_path / "absent" / "private"
    before = snapshot(source)
    default = prepare_profile(source, destination, dry_run=True, **_REVISION)
    if expected_layer:
        with pytest.raises(ProfileError, match="Co-op shortcut chord overlap") as error:
            prepare_profile(source, destination, **_COOP_OPTIONS)
        second = "SDL-1/FaceSouth" if owns_hotkeys else "Keyboard/F3"
        assert str(error.value) == (
            f"Co-op shortcut chord overlap: Keyboard/K (pad1/cross) and "
            f"{second} (pad2/cross) complete Hotkeys/{shortcut} in the "
            f"{expected_layer}"
        )
        assert not destination.parent.exists()
    else:
        assert prepare_profile(source, destination, **_COOP_OPTIONS) == default
        assert prepare_profile(source, destination, **_REVISION) == default
    assert snapshot(source) == before


@pytest.mark.parametrize(
    ("shortcut", "chord"),
    [
        ("SaveStateToSlot", "Keyboard/K & Keyboard/Z"),
        ("SaveStateToSlot", "Keyboard/K & Keyboard/U"),
        ("SaveStateToSlot", "Keyboard/K & Keyboard/K"),
        ("SaveStateToSlot", "SDL-1/FaceSouth & SDL-001/FaceSouth"),
        ("SaveStateToSlot", "Keyboard/J & SDL-1/+RightTrigger"),
        ("SaveStateToSlot", "Keyboard/K & SDL-2/+RightTrigger"),
        ("SaveStateToSlot", "SDL-0/-LeftX & SDL-00/+LeftX"),
        ("SaveStateToSlot", "Keyboard/K & SDL-1/FullRightTrigger"),
        ("SaveStateToSlot", "Keyboard/K & SDL-1/A"),
        ("SaveStateToSlot", "Keyboard/K & Keyboard/j"),
        ("SaveStateToSlot", "Keyboard/K & Keyboard/U & SDL-0/-LeftX"),
        ("SaveStateToSlot", "Keyboard/K & Keyboard/J & Keyboard/P"),
        ("SaveStateToSlot", "Keyboard/K & Keyboard/J & SDL-1/FullRightTrigger"),
        ("SaveStateToSlot", "Keyboard/K & Keyboard/J & Keyboard/K"),
        ("SaveStateToSlot", "Keyboard/K & SDL-1/FaceSouth & SDL-001/FaceSouth"),
        ("SaveStateToSlot", "Keyboard/K & SDL-0/-LeftX & SDL-00/+LeftX"),
        (
            "SaveStateToSlot",
            "Keyboard/K & Keyboard/J & Keyboard/U & SDL-1/FaceSouth & SDL-1/+RightTrigger",
        ),
        ("NextSaveStateSlot", "Keyboard/K & SDL-1/+RightTrigger & Keyboard/U"),
    ],
)
def test_coop_joint_shortcut_exclusions_keep_output(source, tmp_path, shortcut, chord):
    ini = source / "inis/PCSX2.ini"
    ini.write_text(
        ini.read_text()
        .replace("[Hotkeys]\n", f"[Hotkeys]\n{shortcut} = {chord}\n")
        .replace(
            "Cross = Keyboard/K\n",
            "Cross = Keyboard/K\nSquare = Keyboard/U\nLLeft = SDL-0/-LeftX\n",
        )
        + "[Pad2]\nType = DualShock2\nCross = Keyboard/J\nCross = SDL-1/FaceSouth\n"
        "R2 = SDL-1/+RightTrigger\nLRight = SDL-0/+LeftX\n"
    )
    destination = tmp_path / "private"
    default = prepare_profile(source, destination, dry_run=True, **_REVISION)
    assert prepare_profile(source, destination, **_COOP_OPTIONS) == default
    assert prepare_profile(source, destination, **_REVISION) == default
    output_lines = (destination / "PCSX2/inis/PCSX2.ini").read_text().splitlines()
    assert f"{shortcut} = {chord}" in output_lines


@pytest.mark.parametrize(
    ("shortcut", "chord", "members"),
    [
        (
            "ResetVM",
            "SDL-1/FaceSouth & SDL-0/LeftShoulder & SDL-0/RightShoulder",
            "SDL-0/LeftShoulder (pad1/l1) and SDL-0/RightShoulder (pad1/r1) and "
            "SDL-1/FaceSouth (pad2/cross)",
        ),
        (
            "LoadBackupStateFromSlot",
            "SDL-1/LeftShoulder & Keyboard/K & SDL-0/LeftShoulder & SDL-1/FaceSouth",
            "Keyboard/K (pad1/cross) and SDL-0/LeftShoulder (pad1/l1) and "
            "SDL-1/LeftShoulder (pad2/l1) and SDL-1/FaceSouth (pad2/cross)",
        ),
        (
            "SaveStateToSlot",
            "Keyboard/K & Keyboard/J & Keyboard/U",
            "Keyboard/K (pad1/cross) and Keyboard/U (pad1/square) and "
            "Keyboard/J (pad2/cross)",
        ),
        (
            "SaveStateToSlot",
            "Keyboard/K & SDL-1/+RightTrigger & Keyboard/U",
            "Keyboard/K (pad1/cross) and Keyboard/U (pad1/square) and "
            "SDL-1/+RightTrigger (pad2/r2)",
        ),
    ],
)
def test_coop_joint_long_shortcuts_refuse_before_writing(
    source, tmp_path, shortcut, chord, members
):
    select_input_profile(source, "SyntheticSplit", "SCUS-97472_C19A374E.ini")
    named = source / "inputprofiles/SyntheticSplit.ini"
    named.parent.mkdir()
    named.write_text(
        "[Pad]\nUseProfileHotkeyBindings = true\n[Pad1]\nType = DualShock2\n"
        "Cross = Keyboard/K\nSquare = Keyboard/U\n"
        "L1 = SDL-0/LeftShoulder\nR1 = SDL-0/RightShoulder\n"
        "[Pad2]\nType = DualShock2\nCross = Keyboard/J\nCross = SDL-1/FaceSouth\n"
        "L1 = SDL-1/LeftShoulder\nR2 = SDL-1/+RightTrigger\n"
        f"[Hotkeys]\nTogglePause = Keyboard/Pause\n{shortcut} = {chord}\n"
    )
    before = snapshot(source)
    destination = tmp_path / "absent" / "private"
    default = prepare_profile(source, destination, dry_run=True, **_REVISION)
    with pytest.raises(ProfileError) as error:
        prepare_profile(source, destination, **_COOP_OPTIONS)
    assert str(error.value) == (
        f"Co-op shortcut chord overlap: {members} complete "
        f"Hotkeys/{shortcut} in the named input profile"
    )
    assert not destination.parent.exists()
    assert prepare_profile(source, destination, **_REVISION) == default
    copied = destination / "PCSX2/inputprofiles/SyntheticSplit.ini"
    assert copied.read_bytes() == named.read_bytes()
    assert snapshot(source) == before


@pytest.mark.parametrize(
    ("chord", "error"),
    [
        ("Keyboard/K &\tKeyboard/J", "Malformed selected game setting"),
        ("Keyboard/K & SDL-1/FaceSouth", "Unsupported selected game binding"),
    ],
)
def test_coop_joint_shortcuts_preserve_selected_game_syntax(
    source, tmp_path, chord, error
):
    game = source / "gamesettings/SCUS-97472_C19A374E.ini"
    game.write_text(f"[Hotkeys]\nResetVM = {chord}\n")
    destination = tmp_path / "private"
    with pytest.raises(ProfileError, match=error):
        prepare_profile(source, destination, **_COOP_OPTIONS)
    assert not destination.exists()


@pytest.mark.parametrize(
    ("chord", "pad1", "pad2", "locations"),
    [
        (
            "SDL-01/+RightTrigger & SDL-00/+RightTrigger",
            "R2 = SDL-0/+RightTrigger",
            "R2 = SDL-1/+RightTrigger",
            "SDL-0/+RightTrigger (pad1/r2) and SDL-1/+RightTrigger (pad2/r2)",
        ),
        (
            "Keyboard/K & SDL-1/+RightTrigger",
            "Cross = Keyboard/K",
            "R2 = SDL-1/+RightTrigger",
            "Keyboard/K (pad1/cross) and SDL-1/+RightTrigger (pad2/r2)",
        ),
        (
            "SDL-001/-LeftX & Keyboard/K",
            "Cross = Keyboard/K",
            "LLeft = SDL-1/-LeftX",
            "Keyboard/K (pad1/cross) and SDL-1/-LeftX (pad2/lleft)",
        ),
    ],
)
def test_coop_joint_axis_shortcuts_refuse_before_writing(
    source, tmp_path, chord, pad1, pad2, locations
):
    ini = source / "inis/PCSX2.ini"
    ini.write_text(
        ini.read_text()
        .replace("[Hotkeys]\n", f"[Hotkeys]\nResetVM = {chord}\n")
        .replace("Cross = Keyboard/K", pad1)
        + f"[Pad2]\nType = DualShock2\n{pad2}\n"
    )
    before = snapshot(source)
    destination = tmp_path / "absent" / "private"
    with pytest.raises(ProfileError) as error:
        prepare_profile(source, destination, **_COOP_OPTIONS)
    assert str(error.value) == (
        f"Co-op shortcut chord overlap: {locations} complete Hotkeys/ResetVM in the main INI"
    )
    assert not destination.parent.exists()
    assert snapshot(source) == before


@pytest.mark.parametrize("extra_member", ["", " & Keyboard/U"])
@pytest.mark.parametrize(
    ("main_extra", "game"),
    [
        ("[InputSources]\nSDL = false\n", ""),
        ("R2Scale = 0\n", ""),
        ("", "[Hotkeys]\nLoadStateFromSlot =\n"),
    ],
)
def test_coop_joint_axis_shortcut_disabled_or_shadowed(
    source, tmp_path, main_extra, game, extra_member
):
    ini = source / "inis/PCSX2.ini"
    ini.write_text(
        ini.read_text()
        .replace(
            "[Hotkeys]\n",
            f"[Hotkeys]\nLoadStateFromSlot = Keyboard/K & SDL-1/+RightTrigger{extra_member}\n",
        )
        .replace("Cross = Keyboard/K\n", "Cross = Keyboard/K\nSquare = Keyboard/U\n")
        + "[Pad2]\nType = DualShock2\nCross = Keyboard/J\nR2 = SDL-1/+RightTrigger\n"
        + main_extra
    )
    if game:
        (source / "gamesettings/SCUS-97472_C19A374E.ini").write_text(game)
    destination = tmp_path / "private"
    expected = prepare_profile(source, destination, dry_run=True, **_REVISION)
    assert prepare_profile(source, destination, **_COOP_OPTIONS) == expected
    assert prepare_profile(source, destination, **_REVISION) == expected
