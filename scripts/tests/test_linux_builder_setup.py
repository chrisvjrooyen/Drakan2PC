import subprocess
import sys
import tempfile
import unittest
from contextlib import ExitStack
from pathlib import Path
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "buildtool"))
import bootstrap_linux as builder


class LinuxBuilderSetupTests(unittest.TestCase):
    def setUp(self):
        stack = ExitStack()
        self.addCleanup(stack.close)
        self.root = Path(stack.enter_context(tempfile.TemporaryDirectory())).resolve()
        self.iso = self.root / "My PAL disc.iso"
        self.iso.touch()
        self.source = self.root / "Order of the Flame"
        self.source.mkdir()
        self.work = self.root / "build/final-game"
        self.play = self.root / "dist/DrakanPC-linux"
        self.tty = stack.enter_context(patch.object(sys.stdin, "isatty", return_value=True))
        self.answer = stack.enter_context(patch("builtins.input"))
        stack.enter_context(patch.object(sys, "platform", "linux"))
        stack.enter_context(patch.object(builder, "ROOT", self.root))
        stack.enter_context(patch.object(builder.platform, "machine", return_value="x86_64"))
        stack.enter_context(patch.object(builder, "dependencies"))
        stack.enter_context(patch.object(builder, "tools", return_value=("pwsh", "python", "node")))
        self.disc_region = stack.enter_context(patch.object(builder, "disc_region", return_value="pal"))
        stack.enter_context(patch.object(builder, "update_checks_enabled", return_value=False))
        self.verify = stack.enter_context(patch.object(builder, "verify_source"))
        self.run = stack.enter_context(patch.object(builder, "run"))
        self.run.side_effect = self.fake_build

    @staticmethod
    def fake_build(command, **kwargs):
        if command[2] == "ootf":
            pack = command[command.index("--work") + 1] / "mods/ootf-levels.zip"
            pack.parent.mkdir(parents=True)
            pack.touch()

    def commands(self):
        return [call.args[0] for call in self.run.call_args_list]

    def test_prompts_for_missing_choices_then_builds_and_installs_both_extras(self):
        self.answer.side_effect = [str(self.root / "missing.iso"), f'"{self.iso}"', str(self.source), "yes"]
        builder.main([])

        game, convert, install, hd = self.commands()
        self.assertIn(self.iso, game)
        self.assertEqual(convert[2], "ootf")
        self.assertIn(self.source, convert)
        self.assertIn("--hd", convert)
        self.assertIn(self.play, convert)
        self.assertIn(self.play / "mods", install)
        self.assertIn("ootf-levels", install)
        self.assertIn(self.play, hd)
        self.assertIn("--ootf-pack", hd)
        self.verify.assert_called_once_with(self.source)
        self.assertIn("hd_textures = 1", (self.play / "drakan.ini").read_text(encoding="utf-8"))

    def test_explicit_answers_bypass_only_their_questions(self):
        self.answer.return_value = "no"
        builder.main([str(self.iso), "--ootf-source", "none"])

        self.answer.assert_called_once()
        self.assertIn("HD textures", self.answer.call_args.args[0])
        self.assertEqual(len(self.commands()), 1)

    def test_unattended_builds_skip_questions_and_require_the_iso(self):
        builder.main([str(self.iso), "--non-interactive"])
        self.tty.return_value = False
        builder.main([str(self.iso)])
        with self.assertRaises(SystemExit) as missing:
            builder.main([])

        self.assertEqual(missing.exception.code, 2)
        self.answer.assert_not_called()
        self.assertEqual(len(self.commands()), 2)

    def test_appimage_extras_install_into_its_data_directory(self):
        cache = self.root / "tools"
        cache.mkdir()
        state = self.root / "drakanpc/appimage"
        motion = self.work / "bin-linux/mods/drakan-character-motion.zip"
        motion.parent.mkdir(parents=True)
        motion.touch()
        with (
            patch.object(builder.os, "environ", {**builder.os.environ, "XDG_DATA_HOME": str(self.root)}),
            patch.object(builder, "download", side_effect=lambda url, path, digest: path.touch()),
            patch.object(builder, "package_appimage") as package,
        ):
            builder.main(
                [
                    str(self.iso),
                    "--appimage",
                    "--tool-cache",
                    str(cache),
                    "--ootf-source",
                    str(self.source),
                    "--hd-textures",
                    "on",
                ]
            )

        game, convert, default_mod, install, hd = self.commands()
        self.assertIn("-NoDist", game)
        package.assert_called_once()
        self.assertIn(state, convert)
        self.assertIn(motion, default_mod)
        self.assertIn(state / "mods", install)
        self.assertIn(state, hd)
        self.assertIn(f"texture_dir = {state / 'textures'}", (state / "drakan.ini").read_text(encoding="utf-8"))
        self.answer.assert_not_called()

    def test_failed_optional_conversion_leaves_build_usable_and_runs_hd(self):
        self.run.side_effect = [None, subprocess.CalledProcessError(1, "ootf"), None]
        builder.main([str(self.iso), "--ootf-source", str(self.source), "--hd-textures", "on"])

        _, convert, hd = self.commands()
        self.assertEqual(convert[2], "ootf")
        self.assertEqual(hd[2], "hd")
        self.assertNotIn("--ootf-pack", hd)

    def test_usa_native_build_converts_campaign_for_the_selected_disc(self):
        self.disc_region.return_value = "usa"
        self.answer.side_effect = [str(self.source), "yes"]
        builder.main([str(self.iso)])

        game, convert, install, hd = self.commands()
        work = self.root / "build/final-game-usa"
        play = self.root / "dist/DrakanPC-usa-linux"
        self.assertIn(work, game)
        self.assertIn(work / "ootf-linux", convert)
        self.assertIn(self.iso, convert)
        self.assertIn(self.source, convert)
        self.assertIn(play / "mods", install)
        self.assertIn(play, hd)
        self.assertIn("--ootf-pack", hd)

    def test_usa_appimage_uses_a_separate_filename_and_settings_folder(self):
        self.disc_region.return_value = "usa"
        cache = self.root / "tools"
        cache.mkdir()
        state = self.root / "drakanpc/appimage-usa"
        with (
            patch.object(builder.os, "environ", {**builder.os.environ, "XDG_DATA_HOME": str(self.root)}),
            patch.object(builder, "download", side_effect=lambda url, path, digest: path.touch()),
            patch.object(builder, "package_appimage") as package,
        ):
            builder.main(
                [
                    str(self.iso),
                    "--appimage",
                    "--tool-cache",
                    str(cache),
                    "--hd-textures",
                    "on",
                    "--ootf-source",
                    str(self.source),
                ]
            )

        _, convert, install, hd = self.commands()
        self.assertIn(self.iso, convert)
        self.assertIn(state / "mods", install)
        image = package.call_args.args[1]
        self.assertEqual(image, self.root / "build/final-game-usa/DrakanPC-usa-x86_64.AppImage")
        self.assertEqual(package.call_args.kwargs["region"], "usa")
        self.assertIn(state, hd)
        self.assertFalse((self.root / "drakanpc/appimage").exists())
        self.answer.assert_not_called()

    def test_usa_browser_build_uses_its_own_work_directory(self):
        self.disc_region.return_value = "usa"
        builder.main([str(self.iso), "--web"])

        (game,) = self.commands()
        self.assertIn(self.iso, game)
        self.assertEqual(game[game.index("-WorkDir") + 1], self.root / "build/final-game-usa")
        self.assertEqual(game[game.index("-TargetPlatform") + 1], "web")
        self.answer.assert_not_called()
