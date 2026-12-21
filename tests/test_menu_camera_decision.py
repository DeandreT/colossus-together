"""Synthetic menu camera, handoff, HUD, and finish tests with EE linkage."""

import os
from pathlib import Path
import shutil
import subprocess
import sys

import pytest

from local_config import ee_tool

SOURCE = Path(__file__).resolve().parents[1] / "render_state" / "menu_camera"
DECISION = SOURCE / "menu_camera_decision.c"
HANDOFF = SOURCE / "handoff" / "frame_handoff.c"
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
        (DECISION, HANDOFF, LATE_HUD, HUD_HELPER, FINISH, FINISH_TEST),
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


def test_menu_camera_freestanding_ee(tmp_path):
    compiler = shutil.which(str(ee_tool("gcc")))
    if not compiler:
        pytest.skip("optional EE compiler unavailable")

    objects = []
    for source in (DECISION, HANDOFF, LATE_HUD, HUD_HELPER, FINISH):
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
