"""Synthetic menu camera, handoff, HUD, and finish tests with EE linkage."""

import os
import shutil
import subprocess
import sys
from pathlib import Path

import pytest

from game.render_packets import split_display_copy
from local_config import ee_tool

SOURCE = Path(__file__).resolve().parents[1] / "render_state" / "menu_camera"
STAGED_INTERVALS = SOURCE / "finish" / "staged_intervals.c"
HUD_PACKET = SOURCE / "late_hud" / "hud_packet.c"
HUD_EXTRA_RESTORE = SOURCE / "late_hud" / "hud_extra_restore.c"
HUD_CT32 = SOURCE / "late_hud" / "hud_ct32.c"
HUD_TARGET_GROUP = SOURCE / "late_hud" / "hud_target_group.c"
SPLIT_SETUP = SOURCE / "finish" / "split_setup_packet.c"
SPLIT_COLOR = SOURCE / "finish" / "split_color.c"
SPLIT_SETUP_TEST = SPLIT_SETUP.with_name("test_split_setup_packet.c")
CAMERA_OBSTRUCTION = SOURCE / "obstruction" / "camera_obstruction.c"
CAMERA_OBSTRUCTION_TEST = CAMERA_OBSTRUCTION.with_name("test_camera_obstruction.c")
SPLIT_BANK = SOURCE / "finish" / "menu_split_bank.c"
BANK_SOURCES = (SOURCE.parent / "bank.c", SPLIT_BANK)
DECISION = SOURCE / "menu_camera_decision.c"
SHADOW_GEOMETRY = SOURCE / "shadow_geometry.c"
HANDOFF = SOURCE / "handoff" / "frame_handoff.c"
COPY_LAYOUT = HANDOFF.with_name("copy_layout.c")
COPY_PACKET = HANDOFF.with_name("copy_packet.c")
LATE_HUD = SOURCE / "late_hud" / "late_hud.c"
HUD_HELPER = LATE_HUD.with_name("hud.c")
HUD_TEST = LATE_HUD.with_name("test_late_hud.c")
FINISH = SOURCE / "finish" / "menu_finish.c"
FINISH_INTERVALS = FINISH.with_name("finish_intervals.c")
FINISH_TEST = FINISH.with_name("test_menu_finish.c")
INCLUDES = ["-I", str(SOURCE), "-I", str(HANDOFF.parent), "-I", str(LATE_HUD.parent)]
HISTORY_SOURCES = (
    FINISH.with_name("view_history.c"),
    FINISH.with_name("fullscreen_pair.c"),
    FINISH.with_name("paused_history.c"),
    FINISH.with_name("fixed_shot.c"),
    FINISH.with_name("copied_split.c"),
    FINISH.with_name("split_blend_packet.c"),
    FINISH.with_name("blend_extra_restore.c"),
    FINISH.with_name("split_blend_group.c"),
)


@pytest.mark.parametrize(
    "sources",
    [
        (DECISION, SOURCE / "test_menu_camera_decision.c"),
        (DECISION, SHADOW_GEOMETRY, SOURCE / "test_shadow_geometry.c"),
        (DECISION, HANDOFF, HANDOFF.with_name("test_handoff.c")),
        (DECISION, LATE_HUD, HUD_HELPER, HUD_TEST),
        (DECISION, HANDOFF, COPY_LAYOUT, COPY_PACKET, LATE_HUD, HUD_HELPER,
         FINISH, FINISH_INTERVALS, FINISH_TEST),
    ],
    ids=["decision", "shadow-geometry", "handoff", "late-hud", "finish"],
)
@pytest.mark.parametrize("sanitize", [False, True], ids=["optimized", "sanitized"])
def test_menu_camera_host(tmp_path, sanitize, sources):
    run_menu_camera_host(tmp_path, sanitize, sources)


def run_menu_camera_host(tmp_path, sanitize, sources):
    compiler = shutil.which("cc")
    if not compiler:
        pytest.skip("host C compiler unavailable")

    flags = ["-O2"]
    env = os.environ.copy()
    pie_fixture = FINISH_TEST in sources or CAMERA_OBSTRUCTION_TEST in sources
    if sanitize:
        flags = ["-O1", "-g", "-fsanitize=address,undefined", "-fno-omit-frame-pointer"]
        if sys.platform == "linux" and not pie_fixture:
            flags += ["-fno-pie", "-no-pie"]
        env["ASAN_OPTIONS"] = "halt_on_error=1"
        env["UBSAN_OPTIONS"] = "halt_on_error=1:print_stacktrace=1"
    if sys.platform == "linux" and (
        pie_fixture or (not sanitize and sources[-1] in (HUD_TEST, SPLIT_SETUP_TEST))
    ):
        flags += ["-fPIE", "-pie"]

    finish_helpers = (
        (
            SHADOW_GEOMETRY,
            STAGED_INTERVALS,
            HUD_PACKET,
            HUD_EXTRA_RESTORE,
            HUD_CT32,
            HUD_TARGET_GROUP,
            SPLIT_SETUP,
            SPLIT_COLOR,
        )
        if FINISH_TEST in sources
        else ()
    )
    executable = tmp_path / "test-menu-camera"
    linked_sources = (*sources, *BANK_SOURCES, *HISTORY_SOURCES) if FINISH_TEST in sources else sources
    subprocess.run(
        [compiler, "-std=c11", "-Wall", "-Wextra", "-Werror", "-pedantic", *flags,
         *INCLUDES, *map(str, (*linked_sources, *finish_helpers)), "-o", str(executable)],
        check=True,
    )
    result = subprocess.run([str(executable)], check=False, env=env)
    if result.returncode == 77 and sources[-1] in (HUD_TEST, FINISH_TEST):
        pytest.skip("fixture requires a supported low-address DC mapping")
    result.check_returncode()
    if FINISH_TEST in sources:
        check_copy_packet_oracle(executable, env)


@pytest.mark.parametrize("sanitize", [False, True], ids=["optimized", "sanitized"])
def test_split_setup_packet_host(tmp_path, sanitize):
    run_menu_camera_host(
        tmp_path, sanitize,
        (DECISION, SHADOW_GEOMETRY, HANDOFF, COPY_LAYOUT, COPY_PACKET,
         LATE_HUD, HUD_HELPER, FINISH, *BANK_SOURCES, SPLIT_SETUP, SPLIT_SETUP_TEST),
    )


@pytest.mark.parametrize("sanitize", [False, True], ids=["optimized", "sanitized"])
def test_camera_obstruction_host(tmp_path, sanitize):
    run_menu_camera_host(tmp_path, sanitize, (CAMERA_OBSTRUCTION, CAMERA_OBSTRUCTION_TEST))


def expected_copy_packet(width, height, source, destination):
    try:
        payload = split_display_copy(
            width=width, height=height, source_fbp=source, destination_fbp=destination,
        )
    except ValueError:
        return "reject"

    return payload.hex()


def check_copy_packet_oracle(executable, env):
    cases = [
        (512, 448, 224, 0),
        (640, 448, 320, 0),
        (64, 64, 510, 508),
        (64, 64, 508, 510),
        (512, 448, 400, 288),
        (512, 448, 288, 400),
        (2048, 256, 0, 256),
        (2048, 256, 256, 0),
        (2048, 256, 0, 257),
        (64, 2048, 64, 0),
        (512, 448, 401, 0),
        (512, 448, 0, 401),
        (512, 448, 224, 224),
        (512, 448, 224, 113),
        (512, 448, 224, 335),
        (511, 448, 224, 0),
        (512, 450, 224, 0),
        (0, 64, 224, 0),
        (64, 0, 224, 0),
        (2112, 64, 0, 100),
        (64, 2112, 0, 100),
        (2048, 2048, 0, 0),
        (512, 448, -1, 0),
        (512, 448, 224, -1),
    ]
    lines = []
    for width, height, source, destination in cases:
        half_pages = width * (height // 2) * 4 // 8192
        lines.append(f"{width} {height} {source & 0xFFFFFFFF} "
                     f"{(source + half_pages) & 0xFFFFFFFF} {destination & 0xFFFFFFFF}\n")
    result = subprocess.run(
        [str(executable), "--oracle"], input="".join(lines), text=True,
        stdout=subprocess.PIPE, check=True, env=env,
    )
    for case, actual in zip(cases, result.stdout.splitlines(), strict=True):
        assert actual == expected_copy_packet(*case), (case, actual)


def compile_ee_object(compiler, source, tmp_path):
    obj = tmp_path / (source.stem + ".o")
    subprocess.run(
        [compiler, "-std=c11", "-Wall", "-Wextra", "-Werror", "-O2",
         "-mabi=eabi", "-mlong32", "-mgp64", "-march=r5900", "-G0",
         "-mno-abicalls", "-fno-pic", "-ffreestanding", "-fno-builtin",
         *INCLUDES, "-c", str(source), "-o", str(obj)],
        check=True,
    )
    return str(obj)


def test_menu_camera_freestanding_ee(tmp_path):
    compiler = shutil.which(str(ee_tool("gcc")))
    if not compiler:
        pytest.skip("optional EE compiler unavailable")

    objects = []
    for source in (
        DECISION, SHADOW_GEOMETRY, HANDOFF, COPY_LAYOUT, COPY_PACKET, LATE_HUD,
        HUD_HELPER, FINISH, FINISH_INTERVALS,
    ):
        objects.append(compile_ee_object(compiler, source, tmp_path))

    objects.insert(2, compile_ee_object(compiler, SPLIT_SETUP, tmp_path))
    recorder = compile_ee_object(compiler, STAGED_INTERVALS, tmp_path)
    objects.insert(3, recorder)
    hud_writer = compile_ee_object(compiler, HUD_PACKET, tmp_path)
    objects.insert(4, hud_writer)
    hud_restore = compile_ee_object(compiler, HUD_EXTRA_RESTORE, tmp_path)
    objects.insert(5, hud_restore)
    objects.insert(6, compile_ee_object(compiler, HUD_CT32, tmp_path))
    objects.insert(7, compile_ee_object(compiler, HUD_TARGET_GROUP, tmp_path))
    objects.insert(8, compile_ee_object(compiler, SPLIT_COLOR, tmp_path))
    obstruction = compile_ee_object(compiler, CAMERA_OBSTRUCTION, tmp_path)
    objects.insert(9, obstruction)
    bank_objects = {source: compile_ee_object(compiler, source, tmp_path) for source in BANK_SOURCES}
    history_objects = [compile_ee_object(compiler, source, tmp_path) for source in HISTORY_SOURCES]
    combined = tmp_path / "menu_camera_finish.o"
    linker = subprocess.check_output([compiler, "-print-prog-name=ld"], text=True).strip()
    subprocess.run(
        [linker, "-m", "elf32lr5900", "-r", *objects, *bank_objects.values(), *history_objects,
         "-o", str(combined)],
        check=True,
    )
    nm = subprocess.check_output([compiler, "-print-prog-name=nm"], text=True).strip()
    for helper in (recorder, hud_writer, hud_restore, obstruction):
        assert not subprocess.check_output([nm, "-u", helper], text=True).strip()
    exports = subprocess.check_output([nm, "-g", "--defined-only", str(combined)], text=True)
    assert any(line.split()[-1] == "camera_obstruction_eye" for line in exports.splitlines() if line)
    bank_imports = subprocess.check_output([nm, "-u", bank_objects[SPLIT_BANK]], text=True)
    assert sorted(line.split()[-1] for line in bank_imports.splitlines()) == [
        "rb_begin_frame", "rb_capture_p1", "rb_end_frame", "rb_restore_base", "rb_restore_p1",
    ], bank_imports
    defined = subprocess.check_output([nm, "-g", "--defined-only", str(combined)], text=True)
    symbols = {line.split()[-1] for line in defined.splitlines() if line.strip()}
    assert "mch_split_draw_copy_clear" in symbols
    assert ("menu_finish_slots_begin_checked_hud" in symbols) == (
        "vh_slots_begin_checked_hud" in symbols
    )
    assert ("split_color_matches_blend" in symbols) == (
        "split_blend_group_build_for_color" in symbols
    )
    for obj in (objects[0], objects[1], str(combined)):
        undefined = subprocess.check_output([nm, "-u", obj], text=True)
        assert not undefined.strip(), undefined

    undefined = subprocess.check_output([nm, "-u", objects[-1]], text=True)
    assert sorted(line.split()[-1] for line in undefined.splitlines()) == [
        "menu_finish_frame",
        "menu_finish_frame_early_copy",
    ], undefined
