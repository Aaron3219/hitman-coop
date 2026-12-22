"""python -m unittest tools/test_session.py (from the repository root): the hands-on session tool, on a made-up game folder."""
import argparse
import os
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "gametest"))
import gametest  # noqa: E402
import session  # noqa: E402


def write(path, text):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w", encoding="utf-8") as f:
        f.write(text)


def read(path):
    with open(path, encoding="utf-8") as f:
        return f.read()


class SessionStart(unittest.TestCase):
    """A start that fails must leave the player's own files, and no session, behind."""

    def setUp(self):
        self.root = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, self.root, True)
        self.game = os.path.join(self.root, "HITMAN 3")
        self.dll = os.path.join(self.game, "Retail", "mods", "HitmanCoop.dll")
        write(os.path.join(self.game, "Retail", "HITMAN3.exe"), "game")
        write(os.path.join(self.game, "Retail", "mods.ini"), "[HitmanCoop]\n")
        write(self.dll, "own mod")
        write(os.path.join(self.root, "_dist", "HitmanCoop-test", "files", "mods", "HitmanCoop.dll"), "test build")
        for patch in (mock.patch.object(gametest, "ROOT", self.root), mock.patch.object(session, "HERE", self.root),
                      mock.patch.object(session, "STATE", os.path.join(self.root, "session.json")),
                      mock.patch.object(gametest, "exe_version", return_value="3.300.1.0"),
                      mock.patch.object(gametest.Game, "running", return_value=False)):
            patch.start()
            self.addCleanup(patch.stop)

    def start(self, *settings):
        session.start(argparse.Namespace(game=self.game, version="test", set=list(settings)))

    def assert_untouched(self):
        self.assertEqual(read(self.dll), "own mod")
        self.assertFalse(os.path.exists(session.STATE))

    def test_a_mistyped_setting_changes_nothing(self):
        with self.assertRaises(SystemExit):
            self.start("sync.full")
        self.assert_untouched()

    def test_a_game_that_does_not_start_gets_its_files_back(self):
        with mock.patch.object(gametest.Game, "launch", side_effect=OSError("no such program")), self.assertRaises(OSError):
            self.start("sync.full=1")
        self.assert_untouched()


class HostBot(unittest.TestCase):
    def test_a_host_bot_without_a_join_code_is_ended(self):
        results = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, results, True)
        partner = gametest.Partner(results, "unused")
        real = subprocess.Popen
        with mock.patch.object(gametest.subprocess, "Popen", lambda args, **more: real([sys.executable, "-c", "import time; time.sleep(60)"], **more)):
            with self.assertRaises(gametest.Failed):
                partner.host("127.0.0.1:1", timeout=0.5)
        self.assertIsNotNone(partner.bot.poll())
        partner.bot_out.close()


if __name__ == "__main__":
    unittest.main()
