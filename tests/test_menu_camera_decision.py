"""Synthetic camera decision tests and a freestanding EE object check."""

import os
from pathlib import Path
import shutil
import subprocess
import sys

import pytest

from local_config import ee_tool

SOURCE = Path(__file__).resolve().parents[1] / "render_state" / "menu_camera"


@pytest.mark.parametrize("sanitize", [False, True], ids=["optimized", "sanitized"])
def test_menu_camera_host(tmp_path, sanitize):
    compiler = shutil.which("cc")
    if not compiler:
        pytest.skip("host C compiler unavailable")

    flags = ["-O2"]
    env = os.environ.copy()
    if sanitize:
        flags = ["-O1", "-g", "-fsanitize=address,undefined", "-fno-omit-frame-pointer"]
        if sys.platform == "linux":
            flags += ["-fno-pie", "-no-pie"]
        env["ASAN_OPTIONS"] = "halt_on_error=1"
        env["UBSAN_OPTIONS"] = "halt_on_error=1:print_stacktrace=1"

    executable = tmp_path / "test-menu-camera"
    subprocess.run(
        [compiler, "-std=c11", "-Wall", "-Wextra", "-Werror", "-pedantic", *flags,
         str(SOURCE / "menu_camera_decision.c"),
         str(SOURCE / "test_menu_camera_decision.c"), "-o", str(executable)],
        check=True,
    )
    subprocess.run([str(executable)], check=True, env=env)


def test_menu_camera_freestanding_ee(tmp_path):
    compiler = shutil.which(str(ee_tool("gcc")))
    if not compiler:
        pytest.skip("optional EE compiler unavailable")

    obj = tmp_path / "menu_camera_decision.o"
    subprocess.run(
        [compiler, "-std=c11", "-Wall", "-Wextra", "-Werror", "-O2",
         "-mabi=eabi", "-mlong32", "-mgp64", "-march=r5900", "-G0",
         "-mno-abicalls", "-fno-pic", "-ffreestanding", "-fno-builtin",
         "-c", str(SOURCE / "menu_camera_decision.c"), "-o", str(obj)],
        check=True,
    )
    nm = subprocess.check_output([compiler, "-print-prog-name=nm"], text=True).strip()
    undefined = subprocess.check_output([nm, "-u", str(obj)], text=True)
    assert not undefined.strip(), undefined
