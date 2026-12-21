"""Source publication checks; synthetic data only, no game required."""

import contextlib
import importlib.util
import io
import subprocess
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

spec = importlib.util.spec_from_file_location(
    "repository_guard", Path(__file__).resolve().parents[1] / "repository_guard.py"
)
guard = importlib.util.module_from_spec(spec)
spec.loader.exec_module(guard)


class SourceGuardTests(unittest.TestCase):
    def test_only_pinned_caption_files_can_ship(self):
        for path in guard.CAPTION_HASHES:
            with self.subTest(path=path):
                self.assertIsNone(guard.reason(path, (guard.ROOT / path).read_bytes()))
                self.assertIsNotNone(guard.reason(path, b"other text"))
        self.assertIsNotNone(guard.reason("scripts/buildtool/kit/subtitles/draft.json", b"other text"))

    def test_authored_source(self):
        for path in [
            "README.md",
            ".githooks/pre-push",
            ".github/workflows/build.yml",
            "runtime/gs/src/renderer.cpp",
            "configs/drakan.toml",
            "ps2recomp/ps2xRecomp/src/lib/ps2_recompiler.cpp",
            "analysis/functions.csv",
            ".claude/skills/ootf-model-dump/SKILL.md",
            ".claude/settings.json",
            ".codex/hooks.json",
        ]:
            with self.subTest(path=path):
                self.assertIsNone(guard.reason(path, b"authored source\n"))

    def test_private_paths(self):
        for path in [
            "game.iso",
            "iso/SCES_500.06",
            "runtime/renamed.dll",
            "analysis/sound/function.c",
            "analysis/vu/microcode.inc",
            "patches/old.patch",
            "ps2recomp/ps2xRuntime/src/lib/vu/aot/ps2_vu1_image.inc",
            "analysis/sdk_strings.csv",
            "analysis/strings_vaddr.csv",
            "docs/proposals/subtitles/cue_text.json",
            "runtime/mc0/save.dat",
            "../README.md",
            "dist/DrakanPC/drakan.exe",
            "analysis/textures/texture.dds",
            "docs/capture.png",
            "runtime/movie.pss",
            ".claude/settings.local.json",
            ".claude/worktrees/agent-a/README.md",
            ".claude/skills/x/tool.py",
            ".codex/config.toml",
        ]:
            with self.subTest(path=path):
                self.assertIsNotNone(guard.reason(path, b"synthetic\n"))

    def test_allowed_binaries_are_pinned(self):
        for path in guard.ALLOWED_BINARIES:
            with self.subTest(path=path):
                self.assertIsNone(guard.reason(path))
                self.assertIsNotNone(guard.reason(path, b"MZswapped"))

    def test_disguised_content(self):
        for data in [
            b"MZsynthetic",
            b"\x7fELFsynthetic",
            b"x" * (2 * 1024 * 1024 + 1),
            b"-----BEGIN " + b"PRIVATE KEY-----",
            b"ghp_" + b"a" * 36,
        ]:
            self.assertIsNotNone(guard.reason("runtime/disguised.txt", data))

    def test_no_game_array_patch(self):
        for data in [
            b"header\nGIT binary patch\nliteral 1\n",
            b"diff --git a/ps2xRuntime/src/lib/vu/aot/ps2_vu1_image.inc b/ps2xRuntime/src/lib/vu/aot/ps2_vu1_image.inc\n",
        ]:
            self.assertIsNotNone(guard.reason("docs/proposals/test.patch", data))
        self.assertIsNone(guard.reason("docs/proposals/test.patch", b'+#include "ps2_vu1_image.inc"\n'))

    def test_history_including_deleted_private_file(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)

            def git(*args):
                return subprocess.check_output(["git", *args], cwd=root, stderr=subprocess.DEVNULL).decode().strip()

            git("init")
            git("config", "user.name", "Source audit test")
            git("config", "user.email", "audit@example.invalid")
            (root / "README.md").write_text("Synthetic source test\n")
            git("add", ".")
            git("commit", "-m", "clean")
            clean = git("rev-parse", "HEAD")
            (root / "private.iso").write_bytes(b"synthetic disc, not a game")
            git("add", ".")
            git("commit", "-m", "private")
            git("rm", "private.iso")
            git("commit", "-m", "removed")
            dirty = git("rev-parse", "HEAD")
            for revision, expected in [(clean, 0), (dirty, 1)]:
                updates = f"refs/heads/main {revision} refs/heads/main {'0' * 40}\n"
                with (
                    patch.object(guard, "ROOT", root),
                    patch("sys.stdin", io.StringIO(updates)),
                    contextlib.redirect_stdout(io.StringIO()),
                    contextlib.redirect_stderr(io.StringIO()),
                ):
                    self.assertEqual(guard.pre_push(), expected)
            # History another remote already has is still new to the destination remote.
            git("update-ref", "refs/remotes/other/main", dirty)
            for remote, expected in [("other", 0), ("public", 1)]:
                updates = f"refs/heads/main {dirty} refs/heads/main {'0' * 40}\n"
                with (
                    patch.object(guard, "ROOT", root),
                    patch("sys.stdin", io.StringIO(updates)),
                    contextlib.redirect_stdout(io.StringIO()),
                    contextlib.redirect_stderr(io.StringIO()),
                ):
                    self.assertEqual(guard.pre_push(remote), expected)

    def test_push_refused_while_build_inputs_have_uncommitted_edits(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)

            def git(*args):
                return subprocess.check_output(["git", *args], cwd=root, stderr=subprocess.DEVNULL).decode().strip()

            git("init")
            git("config", "user.name", "Source audit test")
            git("config", "user.email", "audit@example.invalid")
            (root / "ps2recomp").mkdir()
            (root / "ps2recomp" / "a.cpp").write_text("int a;\n")
            (root / "README.md").write_text("n\n")
            git("add", ".")
            git("commit", "-m", "clean")
            head = git("rev-parse", "HEAD")
            updates = f"refs/heads/main {head} refs/heads/main {'0' * 40}\n"

            def push(env=None):
                with (
                    patch.object(guard, "ROOT", root),
                    patch.object(guard.os, "environ", {**guard.os.environ, **(env or {})}),
                    patch("sys.stdin", io.StringIO(updates)),
                    contextlib.redirect_stdout(io.StringIO()),
                    contextlib.redirect_stderr(io.StringIO()) as errors,
                ):
                    return guard.pre_push(), errors.getvalue()

            self.assertEqual(push(), (0, ""))
            (root / "README.md").write_text("edited docs do not matter\n")
            self.assertEqual(push()[0], 0)
            (root / "ps2recomp" / "a.cpp").write_text("int a = 1;\n")
            code, errors = push()
            self.assertEqual(code, 1)
            self.assertIn("ps2recomp/a.cpp", errors)
            self.assertEqual(push({"DRAKAN_ALLOW_DIRTY_PUSH": "1"})[0], 0)

    def test_submodule_pointer_must_be_published_first(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder) / "parent"
            sub = root / "lib"
            bare = Path(folder) / "lib.git"
            sub.mkdir(parents=True)

            def git(cwd, *args):
                identity = ["-c", "user.name=Source audit test", "-c", "user.email=audit@example.invalid"]
                command = ["git", *identity, *args]
                return subprocess.check_output(command, cwd=cwd, stderr=subprocess.DEVNULL).decode().strip()

            git(folder, "init", "--bare", str(bare))
            git(sub, "init")
            (sub / "a.txt").write_text("a\n")
            git(sub, "add", ".")
            git(sub, "commit", "-m", "a")
            git(sub, "remote", "add", "origin", str(bare))
            git(sub, "push", "origin", "HEAD:refs/heads/main")
            (sub / "b.txt").write_text("b\n")
            git(sub, "add", ".")
            git(sub, "commit", "-m", "b, not pushed yet")
            git(root, "init")
            (root / "README.md").write_text("Synthetic source test\n")
            git(root, "add", "README.md", "lib")
            git(root, "commit", "-m", "point at b")
            head = git(root, "rev-parse", "HEAD")

            def push_result():
                updates = f"refs/heads/main {head} refs/heads/main {'0' * 40}\n"
                with (
                    patch.object(guard, "ROOT", root),
                    patch("sys.stdin", io.StringIO(updates)),
                    contextlib.redirect_stdout(io.StringIO()),
                    contextlib.redirect_stderr(io.StringIO()) as errors,
                ):
                    return guard.pre_push(), errors.getvalue()

            code, errors = push_result()
            self.assertEqual(code, 1)
            self.assertIn("lib @", errors)
            git(sub, "push", "origin", "HEAD:refs/heads/main")
            self.assertEqual(push_result()[0], 0)


if __name__ == "__main__":
    unittest.main()
