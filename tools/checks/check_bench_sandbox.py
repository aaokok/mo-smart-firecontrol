"""Exercise sandbox registration and rejection with temporary game fixtures."""
from pathlib import Path
import os
import shutil
import subprocess
import sys
import tempfile
import unittest

TOOLS_DIR = Path(__file__).resolve().parents[1]
if str(TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(TOOLS_DIR))

from bench.bench_sandbox_guard import EXECUTABLES, MARKER, register_copy, require_sandbox


class SandboxTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.install = Path(temp.name) / "custom-install"
        self.copy = Path(temp.name) / "copy"
        self.install.mkdir()
        for name in EXECUTABLES:
            (self.install / name).write_bytes(b"fixture")
        (self.install / "spawn.ini").write_bytes(b"do not touch")
        shutil.copytree(self.install, self.copy)

    def test_distinct_copy_and_re_registration(self):
        self.assertRaises(ValueError, require_sandbox, self.copy)
        for _ in range(2):
            register_copy(self.copy, self.install)
            self.assertEqual(require_sandbox(self.copy), self.copy.resolve())
        self.assertFalse((self.install / MARKER).exists())

    def test_same_or_nested_install(self):
        self.assertRaises(ValueError, register_copy, self.install, self.install)
        nested = self.install / "child"
        shutil.copytree(self.copy, nested)
        self.assertRaises(ValueError, register_copy, nested, self.install)
        self.assertRaises(ValueError, register_copy, self.install, nested)
        self.assertFalse((self.install / MARKER).exists())

    def test_copied_or_corrupt_marker(self):
        register_copy(self.copy, self.install)
        shutil.copy2(self.copy / MARKER, self.install / MARKER)
        self.assertRaises(ValueError, require_sandbox, self.install)
        (self.copy / MARKER).write_text("{", encoding="ascii")
        self.assertRaises(ValueError, require_sandbox, self.copy)

    def test_hard_link_added_after_registration(self):
        register_copy(self.copy, self.install)
        os.link(self.install / "spawn.ini", self.copy / "SmartFireControl.ini")
        self.assertRaises(ValueError, require_sandbox, self.copy)

    def test_redirected_output(self):
        register_copy(self.copy, self.install)
        link = self.copy / "bench_out"
        if os.name == "nt":
            subprocess.run(["powershell.exe", "-NoProfile", "-NonInteractive", "-Command",
                            "New-Item -ItemType Junction -Path $env:GUARD_TEST_LINK "
                            "-Target $env:GUARD_TEST_TARGET -ErrorAction Stop | Out-Null"],
                           env=dict(os.environ, GUARD_TEST_LINK=str(link),
                                    GUARD_TEST_TARGET=str(self.install)), check=True)
        else:
            link.symlink_to(self.install, target_is_directory=True)
        self.assertRaises(ValueError, require_sandbox, self.copy)

    @unittest.skipUnless(os.name == "nt", "Win32 runner")
    def test_runner_rejects_install_before_any_write(self):
        runner = TOOLS_DIR / "bench" / "run_bench_sandbox.py"
        before = {f.name: f.read_bytes() for f in self.install.iterdir()}
        result = subprocess.run([sys.executable, "-B", runner, "--sandbox", self.install],
                                capture_output=True, timeout=10)
        self.assertEqual(result.returncode, 2)
        self.assertIn(b"Unregistered sandbox", result.stdout)
        self.assertEqual(before, {f.name: f.read_bytes() for f in self.install.iterdir()})


if __name__ == "__main__":
    unittest.main()
