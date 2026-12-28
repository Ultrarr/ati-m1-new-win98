"""Exercise scenario selection and result handling without 86Box or disk images."""
import io
import unittest
from contextlib import ExitStack, redirect_stderr, redirect_stdout
from pathlib import Path
from tempfile import TemporaryDirectory
from unittest.mock import Mock, patch

import emutest as emu


class Selection(unittest.TestCase):
    paths = ["--box", "box", "--image", "disk", "--runner", "runner", "--out", "logs"]

    def setUp(self):
        stack = ExitStack()
        self.addCleanup(stack.close)
        self.stdout = stack.enter_context(redirect_stdout(io.StringIO()))
        self.install = stack.enter_context(patch.object(emu, "install"))
        self.run = stack.enter_context(patch.object(emu, "test"))
        self.run.side_effect = lambda a, base, name, *_: (name, True, Mock(seconds=1, text=lambda: ""))

    def test_list_needs_no_images(self):
        self.assertEqual(emu.main(["--list"]), 0)
        for name, *_ in emu.TESTS:
            self.assertIn(name, self.stdout.getvalue())
        self.install.assert_not_called()

    def test_invalid_before_install(self):
        for flags in (["--only", "d3dtest"], ["--driver", "d", "--only", "typo"], ["--jobs", "0"]):
            with self.subTest(flags=flags), redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
                emu.main(self.paths + flags)
        self.install.assert_not_called()

    def test_overlay_only_once(self):
        args = self.paths + ["--driver", "d", "--jobs", "1", "--only", "overlay16", "overlay16"]
        self.assertFalse(emu.main(args))
        self.assertEqual([c.args[1] for c in self.install.call_args_list], [emu.XL])
        self.run.assert_called_once()
        self.assertEqual(self.run.call_args.args[2], "overlay16")

    def test_direct3d_uses_only_pro(self):
        args = self.paths + ["--driver", "d", "--jobs", "1", "--only", "d3dtest", "d3bench"]
        self.assertFalse(emu.main(args))
        self.assertEqual([c.args[1] for c in self.install.call_args_list], [emu.PRO])
        self.assertEqual([c.args[2] for c in self.run.call_args_list], ["d3dtest", "d3bench"])

    def test_full_suite(self):
        self.assertFalse(emu.main(self.paths + ["--driver", "d", "--jobs", "1"]))
        self.assertEqual([c.args[1] for c in self.install.call_args_list], [emu.PRO, emu.XL])
        self.assertEqual([c.args[2] for c in self.run.call_args_list], [t[0] for t in emu.TESTS])

    def test_desktop_and_failure(self):
        self.run.side_effect = None
        self.run.return_value = ("desktop", False, Mock(seconds=1, text=lambda: "PANIC"))
        self.assertTrue(emu.main(self.paths))
        self.assertEqual(self.run.call_args.args[2], "desktop")
        self.assertIn("PANIC", self.stdout.getvalue())

    def test_only_guest_programs_used_by_the_scenario(self):
        files = {name: emu.bench_files(lines) for name, lines, *_ in emu.TESTS}
        self.assertEqual(files["dosvga"], ["DDTEST.EXE", "DOSVGA.COM"])
        self.assertEqual(files["haltest"], [])
        self.assertEqual(files["d3dtest"], ["D3DTEST.EXE"])

    def test_existing_unrelated_directory_is_preserved(self):
        with TemporaryDirectory() as root:
            out = Path(root)
            (out / "install").mkdir()
            (out / "install" / "86box.cfg").touch()
            note = out / "install" / "notes.txt"
            note.write_text("keep")
            with self.assertRaises(FileExistsError):
                emu.Machine(Mock(out=out), "install", out / "image")
            self.assertEqual(note.read_text(), "keep")
