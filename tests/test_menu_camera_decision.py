"""Synthetic menu camera, handoff, HUD, and finish tests with EE linkage."""

import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys

import pytest

from game.render_packets import split_display_copy
from local_config import ee_tool

SOURCE = Path(__file__).resolve().parents[1] / "render_state" / "menu_camera"
DECISION = SOURCE / "menu_camera_decision.c"
HANDOFF = SOURCE / "handoff" / "frame_handoff.c"
COPY_LAYOUT = HANDOFF.with_name("copy_layout.c")
LATE_HUD = SOURCE / "late_hud" / "late_hud.c"
HUD_HELPER = LATE_HUD.with_name("hud.c")
HUD_TEST = LATE_HUD.with_name("test_late_hud.c")
FINISH = SOURCE / "finish" / "menu_finish.c"
FINISH_TEST = FINISH.with_name("test_menu_finish.c")
INCLUDES = ["-I", str(SOURCE), "-I", str(HANDOFF.parent), "-I", str(LATE_HUD.parent)]


@pytest.mark.parametrize(
    "sources",
    [
        (DECISION, SOURCE / "test_menu_camera_decision.c"),
        (DECISION, HANDOFF, HANDOFF.with_name("test_handoff.c")),
        (DECISION, LATE_HUD, HUD_HELPER, HUD_TEST),
        (DECISION, HANDOFF, COPY_LAYOUT, LATE_HUD, HUD_HELPER, FINISH, FINISH_TEST),
    ],
    ids=["decision", "handoff", "late-hud", "finish"],
)
@pytest.mark.parametrize("sanitize", [False, True], ids=["optimized", "sanitized"])
def test_menu_camera_host(tmp_path, sanitize, sources):
    compiler = shutil.which("cc")
    if not compiler:
        pytest.skip("host C compiler unavailable")

    flags = ["-O2"]
    env = os.environ.copy()
    if sanitize:
        flags = ["-O1", "-g", "-fsanitize=address,undefined", "-fno-omit-frame-pointer"]
        if sys.platform == "linux" and FINISH_TEST not in sources:
            flags += ["-fno-pie", "-no-pie"]
        env["ASAN_OPTIONS"] = "halt_on_error=1"
        env["UBSAN_OPTIONS"] = "halt_on_error=1:print_stacktrace=1"
    if sys.platform == "linux" and (FINISH_TEST in sources or (HUD_TEST in sources and not sanitize)):
        flags += ["-fPIE", "-pie"]

    executable = tmp_path / "test-menu-camera"
    subprocess.run(
        [compiler, "-std=c11", "-Wall", "-Wextra", "-Werror", "-pedantic", *flags,
         *INCLUDES, *map(str, sources), "-o", str(executable)],
        check=True,
    )
    result = subprocess.run([str(executable)], env=env)
    if result.returncode == 77 and sources[-1] in (HUD_TEST, FINISH_TEST):
        pytest.skip("fixture requires a supported low-address DC mapping")
    result.check_returncode()
    if FINISH_TEST in sources:
        check_copy_oracle(executable, env)


def expected_copy(width, height, source, destination):
    try:
        payload = split_display_copy(
            width=width, height=height, source_fbp=source, destination_fbp=destination,
        )
    except ValueError:
        return "reject"

    result = ["split"]
    for offset in (32, 96):
        transfer, position, size, direction = (
            struct.unpack_from("<Q", payload, offset + 16 * index)[0]
            for index in range(4)
        )
        assert direction == 2 and position & ((1 << 48) - 1) == 0
        result.extend(map(str, (
            (transfer & 0x3FFF) // 32,
            ((transfer >> 32) & 0x3FFF) // 32,
            (position >> 48) & 0x7FF,
            size & 0xFFF,
            (size >> 32) & 0xFFF,
        )))
    return " ".join(result)


def check_copy_oracle(executable, env):
    cases = [
        (512, 448, 224, 0),
        (640, 448, 320, 0),
        (64, 64, 510, 508),
        (512, 448, 400, 288),
        (512, 448, 288, 400),
        (2048, 256, 0, 256),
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
        assert actual == expected_copy(*case), (case, actual)


def test_menu_camera_freestanding_ee(tmp_path):
    compiler = shutil.which(str(ee_tool("gcc")))
    if not compiler:
        pytest.skip("optional EE compiler unavailable")

    objects = []
    for source in (DECISION, HANDOFF, COPY_LAYOUT, LATE_HUD, HUD_HELPER, FINISH):
        obj = tmp_path / (source.stem + ".o")
        subprocess.run(
            [compiler, "-std=c11", "-Wall", "-Wextra", "-Werror", "-O2",
             "-mabi=eabi", "-mlong32", "-mgp64", "-march=r5900", "-G0",
             "-mno-abicalls", "-fno-pic", "-ffreestanding", "-fno-builtin",
             *INCLUDES, "-c", str(source), "-o", str(obj)],
            check=True,
        )
        objects.append(str(obj))

    combined = tmp_path / "menu_camera_finish.o"
    linker = subprocess.check_output([compiler, "-print-prog-name=ld"], text=True).strip()
    subprocess.run(
        [linker, "-m", "elf32lr5900", "-r", *objects, "-o", str(combined)],
        check=True,
    )
    nm = subprocess.check_output([compiler, "-print-prog-name=nm"], text=True).strip()
    for obj in (objects[0], str(combined)):
        undefined = subprocess.check_output([nm, "-u", obj], text=True)
        assert not undefined.strip(), undefined
