"""python -m unittest tools/test_paired_kit.py (from the repository root). Windows only: runs tools/paired/paired.ps1 on made-up game folders."""
import json
import os
import shutil
import subprocess
import sys
import tempfile
import time
import unittest
import zipfile

SCRIPT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "paired", "paired.ps1")


def write(path, text):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "wb") as f:
        f.write(text.encode("utf-8"))


def tree(folder):
    """Every file under a folder with its content."""
    out = {}
    for at, _, names in os.walk(folder):
        for name in names:
            with open(os.path.join(at, name), "rb") as f:
                out[os.path.relpath(os.path.join(at, name), folder)] = f.read()
    return out


@unittest.skipUnless(sys.platform == "win32", "PowerShell and the game are on Windows")
class PairedKit(unittest.TestCase):
    def setUp(self):
        self.root = tempfile.mkdtemp(prefix="paired [kit] ")  # spaces and brackets, as players' paths have
        self.addCleanup(shutil.rmtree, self.root, True)
        self.game = os.path.join(self.root, "HITMAN 3")
        self.retail = os.path.join(self.game, "Retail")
        write(os.path.join(self.retail, "HITMAN3.exe"), "game")
        write(os.path.join(self.retail, "dinput8.dll"), "own loader")
        write(os.path.join(self.retail, "mods.ini"), "[sdk]\r\ncrash_reporting = true\r\n[HitmanCoop]\r\n")
        write(self.mod("dll"), "own mod")
        write(self.mod("ini"), "[general]\r\nname = Müller\r\nauto_update = true\r\n")
        self.own = tree(self.retail)

    def mod(self, kind):
        return os.path.join(self.retail, "mods", "HitmanCoop." + kind)

    def kit(self, name, build):
        folder = os.path.join(self.root, name)
        write(os.path.join(folder, "files", "dinput8.dll"), "kit loader")
        write(os.path.join(folder, "files", "extra.dll"), "kit extra")
        write(os.path.join(folder, "files", "mods", "HitmanCoop.dll"), build)
        shutil.copy(SCRIPT, folder)
        return folder

    def run_kit(self, kit, what, fails=False):
        r = subprocess.run(["powershell", "-NoProfile", "-ExecutionPolicy", "Bypass", "-File", os.path.join(kit, "paired.ps1"), what, "-GameDir", self.game],
                           capture_output=True, text=True, stdin=subprocess.DEVNULL, timeout=60)
        self.assertEqual(r.returncode != 0, fails, r.stdout + r.stderr)
        return r.stdout + r.stderr

    def pick(self, kit, answer):
        """What a player types at the menu of Paired.cmd."""
        r = subprocess.run(["powershell", "-NoProfile", "-ExecutionPolicy", "Bypass", "-File", os.path.join(kit, "paired.ps1"), "-GameDir", self.game],
                           capture_output=True, text=True, input=answer + "\n", timeout=60)
        return r.stdout + r.stderr

    def runs(self, kit):
        folder = os.path.join(kit, "runs")
        return sorted(n for n in os.listdir(folder) if n.endswith(".zip")) if os.path.isdir(folder) else []

    def test_every_mode_and_back(self):
        kit = self.kit("A", "test build")
        for mode, keys in (("old", (0, 0, 0)), ("compare", (1, 0, 0)), ("new", (0, 1, 1))):
            self.run_kit(kit, mode)
            ini = tree(self.retail)[os.path.join("mods", "HitmanCoop.ini")].decode("utf-8")
            for key, value in zip(("shadow", "full", "acts"), keys):
                self.assertIn(f"{key} = {value}", ini)
            self.assertIn("Müller", ini)
        self.run_kit(kit, "restore")
        self.assertEqual(tree(self.retail), self.own)
        self.assertIn("Nothing to put back", self.run_kit(kit, "restore"))

    def test_the_menu_takes_the_number_and_the_word(self):
        kit = self.kit("A", "test build")
        self.assertIn("mode 'compare'", self.pick(kit, "2"))
        self.assertIn("mode 'new'", self.pick(kit, " New "))
        self.assertIn("Nothing new to save", self.pick(kit, "save"))
        self.assertIn("Your own files are back", self.pick(kit, "restore"))

    def test_the_mod_loader_asks_nothing_and_keeps_the_players_own_answers(self):
        kit = self.kit("A", "test build")
        self.run_kit(kit, "old")
        ini = tree(self.retail)["mods.ini"].decode()
        self.assertIn("crash_reporting = true", ini)
        self.assertNotIn("crash_reporting = false", ini)
        self.assertRegex(ini, r"(?s)\[sdk\][^\[]*disable_update_check = true")
        self.run_kit(kit, "restore")
        os.remove(os.path.join(self.retail, "mods.ini"))
        self.run_kit(kit, "old")
        self.assertRegex(tree(self.retail)["mods.ini"].decode(), r"(?s)\[sdk\][^\[]*crash_reporting = false[^\[]*disable_update_check = true")

    def test_a_second_kit_does_not_take_the_test_build_for_the_players_own(self):
        a, b = self.kit("A", "test build 1"), self.kit("B", "test build 2")
        self.run_kit(a, "old")
        self.run_kit(b, "new")
        shutil.rmtree(a)
        self.run_kit(b, "restore")
        self.assertEqual(tree(self.retail), self.own)

    def test_an_update_in_between_is_neither_overwritten_nor_lost(self):
        kit = self.kit("A", "test build")
        self.run_kit(kit, "old")
        write(self.mod("dll"), "newer release")
        self.assertIn("Run restore first", " ".join(self.run_kit(kit, "new", fails=True).split()))
        self.assertIn("newer version", self.run_kit(kit, "restore"))
        self.assertEqual(tree(self.retail), self.own)
        self.assertIn(b"newer release", tree(kit).values())

    def test_a_log_is_saved_under_the_mode_it_was_played_in(self):
        kit = self.kit("A", "test build")
        write(self.mod("log"), "before the kit")
        self.run_kit(kit, "compare")
        self.assertEqual(self.runs(kit), [])
        time.sleep(0.05)
        write(self.mod("log"), "the run")
        self.run_kit(kit, "new")  # save was forgotten
        self.assertEqual([n.split("-")[2] for n in self.runs(kit)], ["compare"])
        self.run_kit(kit, "old")  # nothing played since
        self.assertEqual(len(self.runs(kit)), 1)
        time.sleep(0.05)
        write(self.mod("log"), "another run")
        self.run_kit(kit, "save")
        self.run_kit(kit, "restore")
        self.assertEqual(sorted(n.split("-")[2] for n in self.runs(kit)), ["compare", "old"])

    def test_a_saved_log_is_not_new_again(self):
        kit = self.kit("A", "test build")
        self.run_kit(kit, "compare")
        write(self.mod("log"), "the run")
        ticks = (time.time_ns() // 100_000 + 1) * 1000 + 300  # a floating-point number rounds these last digits down
        os.utime(self.mod("log"), ns=(ticks * 100, ticks * 100))
        self.assertIn("Saved", self.run_kit(kit, "save"))
        self.assertIn("Nothing new", self.run_kit(kit, "save"))

    def test_save_never_stores_an_old_log_under_the_current_mode(self):
        kit = self.kit("A", "test build")
        write(self.mod("log"), "before the kit")
        self.run_kit(kit, "old")
        self.assertIn("Nothing new", self.run_kit(kit, "save"))   # nothing played yet
        time.sleep(0.05)
        write(self.mod("log"), "part 1")
        self.run_kit(kit, "compare")                              # saves part 1 as old
        self.assertIn("Nothing new", self.run_kit(kit, "save"))   # not again as compare
        self.assertEqual([n.split("-")[2] for n in self.runs(kit)], ["old"])

    def test_a_crash_and_the_log_before_a_restart_are_saved_too(self):
        kit = self.kit("A", "test build")
        mods = os.path.join(self.retail, "mods")
        write(os.path.join(mods, "HitmanCoop-crash-previous.txt"), "an old crash")
        write(os.path.join(mods, "HitmanCoop-previous.log"), "an old log")
        self.run_kit(kit, "compare")
        time.sleep(0.05)
        write(os.path.join(mods, "HitmanCoop-crash.txt"), "the crash")
        write(os.path.join(mods, "HitmanCoop-blackbox-crash.txt"), "the black box")
        write(self.mod("log"), "the run")
        self.run_kit(kit, "save")
        with zipfile.ZipFile(os.path.join(kit, "runs", self.runs(kit)[0])) as z:
            self.assertEqual(sorted(z.namelist()), ["HitmanCoop-blackbox-crash.txt", "HitmanCoop-crash.txt", "HitmanCoop.log", "run.txt"])

    def test_a_player_without_the_mod_gets_a_clean_folder_back(self):
        shutil.rmtree(os.path.join(self.retail, "mods"))
        os.remove(os.path.join(self.retail, "mods.ini"))
        own = tree(self.retail)
        kit = self.kit("A", "test build")
        self.run_kit(kit, "new")
        time.sleep(0.05)
        for name in ("HitmanCoop.log", "HitmanCoop-crash.txt", "HitmanCoop-crash.dmp"):
            write(os.path.join(self.retail, "mods", name), "of the test build")
        self.run_kit(kit, "save")
        self.run_kit(kit, "restore")
        self.assertEqual(tree(self.retail), own)
        self.assertFalse(os.path.exists(os.path.join(self.retail, "mods")))
        self.assertEqual(sum(v == b"of the test build" for v in tree(kit).values()), 5)  # two saved with the run, three put aside

    def test_a_players_own_older_logs_stay(self):
        write(os.path.join(self.retail, "mods", "HitmanCoop-previous.log"), "an old log")
        kit = self.kit("A", "test build")
        self.run_kit(kit, "old")
        self.run_kit(kit, "restore")
        self.assertEqual(tree(self.retail)[os.path.join("mods", "HitmanCoop-previous.log")], b"an old log")

    def test_a_folder_windows_protects_is_said_in_plain_words(self):
        everyone = "*S-1-1-0"
        subprocess.run(["icacls", self.retail, "/deny", everyone + ":(WD,AD)"], check=True, capture_output=True)
        try:
            text = " ".join(self.run_kit(self.kit("A", "test build"), "old", fails=True).split())
        finally:
            subprocess.run(["icacls", self.retail, "/remove:d", everyone], check=True, capture_output=True)
        self.assertIn("Run as administrator", text)
        self.assertNotIn("CategoryInfo", text)
        self.assertEqual(tree(self.retail), self.own)


if __name__ == "__main__":
    unittest.main()
