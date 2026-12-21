"""Private-profile tests use synthetic files, never a real emulator profile."""

import configparser
import hashlib
import json
from pathlib import Path

import pytest

from runtime.profile import ProfileError, prepare_profile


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
        "[Pad1]\nCross = Keyboard/K\n[UI]\nPauseOnFocusLoss = true\n"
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
        ("[Pad1]\nCross = SDL-0/FaceSouth\nCross = Keyboard/K\n", "Invalid source INI"),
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


def test_shared_ini_still_rejects_repeated_binding_keys(source, tmp_path):
    ini = source / "inis/PCSX2.ini"
    ini.write_text(
        ini.read_text().replace(
            "Cross = Keyboard/K", "Cross = SDL-0/FaceSouth\nCross = Keyboard/K"
        )
    )
    destination = tmp_path / "private"
    with pytest.raises(ProfileError, match="Invalid source INI"):
        prepare_profile(source, destination)
    assert not destination.exists()
