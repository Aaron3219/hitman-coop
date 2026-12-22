"""python -m unittest tools/test_paired_report.py (from the repository root)"""
import importlib.util
import os
import shutil
import sys
import tempfile
import unittest
import unittest.mock
import zipfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from missiondata import Brick, entity_key, member_key  # noqa: E402

SPEC = importlib.util.spec_from_file_location("paired_report", os.path.join(os.path.dirname(os.path.abspath(__file__)), "paired-report.py"))
paired = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(paired)

CHECK = "sync check: 100 NPCs in both games: 97 in the same place, 2 1-5 m apart, 1 over 5 m; 3 only in the partner's game, 4 only in ours, 5 alive in one and down in the other"


def line(clock, text, level="INFO"):
    return f"2026-12-22 {clock} +1.00  {level:5} x       | {text}\n"


class PairedReport(unittest.TestCase):
    def test_npc_lines_add_up_over_the_run(self):
        r = paired.read([line("10:00:00.500", CHECK), line("10:00:10.500", CHECK),
                         line("10:01:00.500", "together | 6 changed hands, puppets +1 -0 | puppet drift avg 0.02 m, max 1.67 m | playback")])
        self.assertEqual(r["npcs"], [200, 194, 4, 2, 6, 8, 10])
        self.assertEqual((r["hands"], r["drift_max"], r["span"]), (6, 1.67, 60.0))

    def test_hand_over_average_is_weighted_by_count(self):
        r = paired.read([line("10:00:00", "first data after 1 hand-overs avg 0.400 s, max 0.400 s"), line("10:00:10", "first data after 0 hand-overs avg 0.000 s, max 0.000 s"),
                         line("10:00:20", "first data after 3 hand-overs avg 0.100 s, max 0.200 s")])
        self.assertEqual(r["first"][0], 4)
        self.assertAlmostEqual(r["first"][1] / 4, 0.175)
        self.assertEqual(r["first"][2], 0.4)

    def test_a_value_is_followed_until_equal_or_the_end(self):
        r = paired.read([line("10:00:00", "differs: 00000000000003ec here 1, host 0 (for 2.0 s)"), line("10:00:05", "equal again: 00000000000003ec, 0"),
                         line("10:00:10", "differs: 00000000000003ec here 2, host 3 (for 2.0 s)"), line("10:00:30", "values compared: 9 keys in 1 of 1 bricks (1 theirs): 8 equal")])
        v = r["values"]["00000000000003ec"]
        self.assertEqual((v["times"], v["for"], v["here"], v["host"], v["still"]), (2, 25.0, "2", "3", 1))
        self.assertIn("8 equal", r["totals"][0])

    def test_a_restart_ends_what_differed_and_keeps_both_counts(self):
        r = paired.read([line("10:00:00", "differs: 00000000000003ec here 1, host 0 (for 2.0 s)"), line("10:00:05", "mission sync: 9 keys in 1 of 1 bricks: 8 equal; acts 4 asked"),
                         line("10:00:10", "no longer together in a mission (epoch 1): 0 puppets released"), line("10:00:40", "together in the mission (epoch 2, x)"),
                         line("10:09:50", "mission sync: 9 keys in 1 of 1 bricks: 9 equal; acts 0 asked")])
        v = r["values"]["00000000000003ec"]
        self.assertEqual((v["for"], v["still"]), (10.0, 1))
        self.assertEqual([t.split("; ")[1] for t in r["totals"]], ["acts 4 asked", "acts 0 asked"])

    def test_being_equal_after_a_restart_does_not_hide_what_was_not_before_it(self):
        differs, equal = "differs: 00000000000003ec here 1, host 0 (for 2.0 s)", "equal again: 00000000000003ec, 0"
        log = [line("10:00:00", "together in the mission (epoch 1, x)"), line("10:01:00", differs), line("10:08:00", "no longer together in a mission (epoch 1): 0 puppets released"),
               line("10:08:30", "together in the mission (epoch 2, x)"), line("10:08:40", differs), line("10:08:42", equal), line("10:10:30", "x")]
        r = paired.read(log)
        self.assertEqual(r["values"]["00000000000003ec"]["still"], 1)
        self.assertIn("still different at the end of 1 start", paired.report(r, r))

    def test_runs_of_different_length_compare_by_rate(self):
        def run(checks):
            log = [line("10:00:00", "together in the mission (epoch 1, x)")]
            log += [line(f"10:{i // 6:02}:{i % 6}0", CHECK, "WARN") for i in range(checks)]
            return paired.read(log + [line(f"10:{checks // 6:02}:{checks % 6}0", "x")])
        short, long = run(30), run(60)
        for row in ("alive in one", "only in one game", "warnings and errors"):
            here, there = [next(l for l in paired.report(r, r).split("\n") if row in l) for r in (short, long)]
            self.assertEqual(here, there)

    def test_a_check_with_a_lost_part_says_nothing_about_missing_npcs(self):
        r = paired.read([line("10:00:00", CHECK), line("10:00:10", CHECK + " (part of the check was lost)")])
        self.assertEqual((r["npcs"][0], r["npcs"][4:6], r["partial"], r["checks"]), (200, [3, 4], 1, 2))
        self.assertIn("1 of 2 checks partly lost", paired.report(r, r))

    def saved(self, mode="compare", build="a" * 64, log=None, previous=False, zipped=False):
        """A run as the kit saves it: a folder, or its zip."""
        folder = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, folder, True)
        files = {"HitmanCoop.log": log or line("10:00:00", CHECK), "run.txt": f"\ufeffmode: {mode}\nwho: max\nbuild: {build}\n"}
        if previous:
            files["HitmanCoop-previous.log"] = line("09:50:00", CHECK)
        for name, text in files.items():
            with open(os.path.join(folder, name), "w", encoding="utf-8") as f:
                f.write(text)
        if not zipped:
            return folder
        with zipfile.ZipFile(folder + ".zip", "w") as z:
            for name in files:
                z.write(os.path.join(folder, name), name)
        self.addCleanup(os.remove, folder + ".zip")
        return folder + ".zip"

    def test_a_saved_zip_reads_like_its_folder(self):
        r = paired.load(self.saved(zipped=True))
        self.assertEqual((r["checks"], r["mode"]), (1, "compare"))

    def test_a_file_that_is_no_log_is_refused(self):
        with self.assertRaisesRegex(SystemExit, "no co-op log"):
            paired.load(os.path.abspath(__file__))

    def test_different_modes_or_builds_are_said_first(self):
        text = paired.report(paired.load(self.saved("compare")), paired.load(self.saved("new", "b" * 64)))
        self.assertIn("different modes: host compare, guest new", text.split("\n")[0])
        self.assertIn("different builds: host aaaaaaaaaaaa, guest bbbbbbbbbbbb", text.split("\n")[1])
        same = paired.report(paired.load(self.saved()), paired.load(self.saved()))
        self.assertNotIn("different", same.split("\n")[0])

    def test_parts_of_the_mission_that_differ_between_the_games_are_said_first(self):
        left = "3 of the mission's 18 parts left out (360 of this game's 691 values): they are not the same in both games"
        r = paired.load(self.saved(log=line("10:00:00", left, "WARN") + line("10:00:00", f"notify: Mission sync is partly on, {left}.") + line("10:00:10", "mission sync: 331 keys in 15 of 15 bricks: 331 equal")))
        self.assertIn(left + ". The values", paired.report(r, r).split("\n")[0])
        same = paired.load(self.saved(log=line("10:00:00", "mission sync: 900 keys in 15 of 15 bricks: 900 equal")))
        self.assertNotIn("parts", paired.report(same, same).split("\n")[0])

    def test_runs_given_the_wrong_way_round_are_noticed(self):
        counts = paired.load(self.saved("new", log=line("10:00:00", "mission sync: 900 keys in 15 of 15 bricks: 900 equal")))
        none = paired.load(self.saved("new"))
        self.assertIn("wrong way round", paired.report(counts, none))
        self.assertNotIn("wrong way round", paired.report(none, counts))
        self.assertNotIn("wrong way round", paired.report(paired.load(self.saved("old")), paired.load(self.saved("old"))))

    def test_a_value_inside_a_value_template_is_named_by_its_placement(self):
        class Game:
            def __init__(self, folder): pass
            def bricks_using(self, templates): return [(0x10, 0x11)]
            def load_brick(self, factory, blueprint): return Brick(["Investigation", "Butler met", "A chair"], ["statecontrol", "valuebool_basic", "zgeomentity"], ids=[0x100, 0x200, 0x300])
            def inner_ids(self, blueprint, wanted): return {n: i for n, i in (("statecontrol", [0x7, 0x8]), ("zgeomentity", [0x9])) if wanted(n)}
        inner, direct = member_key(entity_key(0x10, 0x100), 0x8), entity_key(0x10, 0x200)
        with unittest.mock.patch("missiondata.Game", Game):
            names = paired.value_names("folder", {inner, direct, 5})
        self.assertEqual(names, {inner: "Investigation (statecontrol)", direct: "Butler met (valuebool_basic)"})

    def test_an_earlier_log_of_the_same_part_is_pointed_out(self):
        text = paired.report(paired.load(self.saved(previous=True)), paired.load(self.saved()))
        self.assertIn("host's run also has HitmanCoop-previous.log", text)

    def escort(self, log, start="10:02:00", end="10:03:00"):
        return paired.escort([line(at, text, "DEBUG") for at, text in log], start, end, "00000000000000aa")

    def test_the_escort_counts_if_the_host_drove_him_from_start_to_end(self):
        him, other = "00000000000000aa is a puppet of the partner's game now", "00000000000000bb runs its own AI again: ours to run now"
        self.assertIn("E5 counts", self.escort([("10:00:00", him), ("10:02:30", other), ("10:09:00", "x")]))
        self.assertIn("E5 counts", self.escort([("10:00:00", him), ("10:03:10", "00000000000000aa runs its own AI again: ours to run now"), ("10:09:00", "x")]))

    def test_the_escort_does_not_count_if_the_guests_game_ran_him_at_any_time(self):
        him, back = "00000000000000aa is a puppet of the partner's game now", "00000000000000aa runs its own AI again: our 47 is on it"
        late = self.escort([("10:00:00", "00000000000000bb is a puppet of the partner's game now"), ("10:02:40", him), ("10:09:00", "x")])
        self.assertIn("does NOT count", late)
        self.assertIn("10:02:00 to 10:02:40", late)
        between = self.escort([("10:00:00", him), ("10:02:10", back), ("10:02:15", him), ("10:09:00", "x")])
        self.assertIn("5 of 60 s", between)
        self.assertIn("10:02:10 to 10:02:15  our 47 is on it", between)
        never = self.escort([("10:00:00", "00000000000000bb is a puppet of the partner's game now"), ("10:01:00", "our line 1 sent, speaker 00000000000000aa"), ("10:09:00", "x")])
        self.assertIn("never the host's puppet", never)
        gone = self.escort([("10:00:00", him), ("10:02:30", "no longer together in a mission (epoch 1): 1 puppets released"), ("10:09:00", "x")])
        self.assertIn("10:02:30 to 10:03:00  the games were not together", gone)

    def test_an_escort_the_log_does_not_cover_is_no_answer(self):
        him = "00000000000000aa is a puppet of the partner's game now"
        self.assertIn("does not cover", self.escort([("10:00:00", him), ("10:02:30", "x")]))
        self.assertIn("log level", self.escort([("10:00:00", "x"), ("10:09:00", "x")]))

    def test_an_npc_the_log_never_names_may_have_another_id(self):
        text = self.escort([("10:00:00", "00000000000000bb is a puppet of the partner's game now"), ("10:09:00", "x")])
        self.assertIn("never names 00000000000000aa", text)
        self.assertIn("--npc", text)
        self.assertNotIn("does NOT count", text)

    def test_an_escort_after_midnight(self):
        him = "00000000000000aa is a puppet of the partner's game now"
        log = [("23:55:00", him), ("00:10:00", "x")]
        self.assertIn("E5 counts", self.escort(log, "00:01:00", "00:03:00"))
        self.assertIn("E5 counts", self.escort(log, "23:59:00", "00:03:00"))

    def test_values_are_listed_by_name_where_the_game_data_has_one(self):
        guest = paired.read([line("10:00:00", "differs: 00000000000003ec here 1, host 0 (for 2.0 s)")])
        self.assertIn("Butler met", paired.report(guest, guest, {0x3ec: "Butler met (valuebool_basic)"}))

    def test_midnight_does_not_end_the_run(self):
        self.assertEqual(paired.read([line("23:59:50", "a"), line("00:00:10", "b")])["span"], 20.0)

    def test_the_report_names_both_games_and_the_values(self):
        host = paired.read([line("10:00:00", CHECK), line("10:00:01", "act 3, 00000000000003ec pin a22af3b5: refused, not possible here (any more) after 0.1 s"),
                            line("10:00:02", "act 4, 00000000000003ec pin a22af3b5: done after 0.1 s"),
                            line("10:00:03", "the partner's 00000000000003ec went from 0 to 1: taken (1 here now)"),
                            line("10:00:04", "the partner's 00000000000003ed went from 0 to 1: taken (1 here now)"),
                            line("10:00:05", "the partner's 00000000000003ec went from 2 to 4: not taken, this game's has changed since (3 here now)"),
                            line("10:00:06", "the partner's 00000000000003ec went from 2 to 3: so already (3 here now)")])
        guest = paired.read([line("10:00:00", "differs: 00000000000003ec here 1, host 0 (for 2.0 s)"), line("10:00:01", "x", "WARN"), line("10:00:02", "no more values are named in this run")])
        text = paired.report(host, guest)
        self.assertIn("1.00 %", text)
        self.assertRegex(text, r"partner's actions this game refused\s+1\s+0\n")
        self.assertRegex(text, r"partner's values this game took / did not\s+2 / 1\s+0 / 0\n")
        self.assertIn("not complete", text)
        self.assertIn("00000000000003ec", text)
        self.assertIn("nothing logged", text)


if __name__ == "__main__":
    unittest.main()
