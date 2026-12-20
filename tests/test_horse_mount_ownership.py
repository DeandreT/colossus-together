"""Synthetic host and freestanding EE checks for horse-mount ownership."""

import os
import shutil
import struct
import subprocess
import tempfile
import unittest
from pathlib import Path

from local_config import ee_tool

ROOT = Path(__file__).resolve().parents[1]
SOURCE = ROOT / "horse_mount"
EE = ee_tool("gcc")


class HorseMountOwnershipTests(unittest.TestCase):
    def _run_host(self, extra_flags):
        cc = shutil.which("cc")
        if not cc:
            self.skipTest("host C compiler unavailable")
        with tempfile.TemporaryDirectory(prefix="horse-mount-ownership-") as tmp:
            binary = Path(tmp) / "test-ownership"
            subprocess.run(
                [
                    cc,
                    "-std=c11",
                    "-Wall",
                    "-Wextra",
                    "-Werror",
                    "-pedantic",
                    "-Wconversion",
                    *extra_flags,
                    str(SOURCE / "ownership.c"),
                    str(SOURCE / "test_ownership.c"),
                    "-o",
                    str(binary),
                ],
                check=True,
            )
            env = dict(
                os.environ,
                ASAN_OPTIONS="detect_leaks=1:halt_on_error=1",
                UBSAN_OPTIONS="halt_on_error=1:print_stacktrace=1",
            )
            result = subprocess.run(
                [str(binary)], check=True, env=env, capture_output=True, text=True
            )
            self.assertEqual(result.stdout.strip(), "horse_mount_ownership: ok")

    def test_host_optimized(self):
        self._run_host(["-O2"])

    def test_host_sanitizers(self):
        self._run_host(
            [
                "-O1",
                "-g",
                "-fno-omit-frame-pointer",
                "-fno-pie",
                "-no-pie",
                "-fsanitize=address,undefined",
            ]
        )

    def test_freestanding_ee(self):
        cc = Path(os.environ.get("SOTC_EE_CC", str(EE)))
        if not cc.is_file():
            self.skipTest("PS2 EE compiler unavailable")
        with tempfile.TemporaryDirectory(prefix="horse-mount-ownership-ee-") as tmp:
            obj = Path(tmp) / "ownership.o"
            subprocess.run(
                [
                    str(cc),
                    "-std=c11",
                    "-Wall",
                    "-Wextra",
                    "-Werror",
                    "-O2",
                    "-mabi=eabi",
                    "-mlong32",
                    "-mgp64",
                    "-march=r5900",
                    "-G0",
                    "-mno-abicalls",
                    "-fno-pic",
                    "-ffreestanding",
                    "-fno-builtin",
                    "-fstack-usage",
                    "-c",
                    str(SOURCE / "ownership.c"),
                    "-o",
                    str(obj),
                ],
                check=True,
            )
            data = obj.read_bytes()
            self.assertEqual(data[:7], b"\x7fELF\x01\x01\x01")
            self.assertEqual(struct.unpack_from("<H", data, 18)[0], 8)
            flags = struct.unpack_from("<I", data, 36)[0]
            self.assertEqual(flags & 0x00FF0000, 0x00920000)
            self.assertEqual(flags & 0x0000F000, 0x00004000)

            prefix = str(cc).removesuffix("gcc")
            undefined = subprocess.run(
                [prefix + "nm", "-u", str(obj)],
                check=True,
                capture_output=True,
                text=True,
            ).stdout
            self.assertEqual(undefined.strip(), "")

            sections = subprocess.run(
                [prefix + "size", "-A", str(obj)],
                check=True,
                capture_output=True,
                text=True,
            ).stdout
            for line in sections.splitlines():
                fields = line.split()
                if fields and fields[0] in (".bss", ".data"):
                    self.assertEqual(int(fields[1]), 0, line)

            disassembly = subprocess.run(
                [prefix + "objdump", "-dr", str(obj)],
                check=True,
                capture_output=True,
                text=True,
            ).stdout
            for symbol in (
                "hm_init",
                "hm_arm",
                "hm_prepare_attempt",
                "hm_reserve",
                "hm_authorize",
                "hm_cancel",
                "hm_begin_apply",
                "hm_end_apply",
                "hm_commit",
                "hm_acknowledge_detached",
                "hm_acknowledge_retired",
                "hm_observe",
                "hm_publish_generation",
                "hm_invariant",
                "hm_is_reserved",
            ):
                self.assertIn(f"<{symbol}>:", disassembly)
            for line in disassembly.splitlines():
                fields = line.split("\t")
                if len(fields) >= 3 and fields[2].split():
                    mnemonic = fields[2].split()[0]
                    self.assertFalse(mnemonic.endswith((".s", ".d")), line)
                    self.assertNotIn(
                        mnemonic, ("lwc1", "swc1", "ldc1", "sdc1", "mtc1", "mfc1")
                    )

            for line in obj.with_suffix(".su").read_text().splitlines():
                self.assertLessEqual(int(line.split("\t")[1]), 512, line)


if __name__ == "__main__":
    unittest.main()
