"""Synthetic host coverage and freestanding EE build for accepted contacts."""

import os
from pathlib import Path
import shutil
import subprocess
import sys

import pytest

from local_config import ee_tool

SOURCE = Path(__file__).resolve().parents[1] / "combat"


@pytest.mark.parametrize("sanitize", [False, True], ids=["optimized", "sanitized"])
def test_host_accepted_contact(tmp_path, sanitize):
    compiler = shutil.which(os.environ.get("CC", "cc"))
    if not compiler:
        pytest.skip("host C compiler unavailable")

    flags = ["-O2"]
    env = os.environ.copy()
    if sanitize:
        flags = ["-O1", "-g", "-fsanitize=address,undefined", "-fno-omit-frame-pointer"]
        if sys.platform == "linux":
            flags += ["-fno-pie", "-no-pie"]
            env["ASAN_OPTIONS"] = "detect_leaks=1:halt_on_error=1"
        else:
            env["ASAN_OPTIONS"] = "halt_on_error=1"
        env["UBSAN_OPTIONS"] = "halt_on_error=1:print_stacktrace=1"

    executable = tmp_path / "test-accepted-contact"
    subprocess.run(
        [compiler, "-std=c11", "-Wall", "-Wextra", "-Werror", "-pedantic", *flags,
         str(SOURCE / "accepted_contact.c"), str(SOURCE / "test_accepted_contact.c"),
         "-o", str(executable)],
        check=True,
    )
    subprocess.run([str(executable)], check=True, env=env)


def test_accepted_contact_freestanding_ee(tmp_path):
    compiler = shutil.which(str(ee_tool("gcc")))
    if not compiler:
        pytest.skip("optional EE compiler unavailable")

    obj = tmp_path / "accepted_contact.o"
    subprocess.run(
        [compiler, "-std=c11", "-Wall", "-Wextra", "-Werror", "-O2",
         "-mabi=eabi", "-mlong32", "-mgp64", "-march=r5900", "-G0",
         "-mno-abicalls", "-fno-pic", "-ffreestanding", "-fno-builtin",
         "-c", str(SOURCE / "accepted_contact.c"), "-o", str(obj)],
        check=True,
    )
    nm = subprocess.check_output([compiler, "-print-prog-name=nm"], text=True).strip()
    undefined = subprocess.check_output([nm, "-u", str(obj)], text=True)
    assert not undefined.strip(), undefined
