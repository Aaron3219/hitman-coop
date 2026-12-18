"""Regression tests for the story run diagnostics."""
import contextlib
import io
import runpy
import tempfile
import unittest
from pathlib import Path

analyzer = runpy.run_path(str(Path(__file__).with_name("analyze-story-run.py")))


class StoryDiagnostics(unittest.TestCase):
    def test_final_resolution_and_live_writer_name(self):
        with tempfile.TemporaryDirectory() as folder:
            log = Path(folder) / "probe.log"
            prefix = "2026-12-17 21:46:06.275  +43318.39  DEBUG script  | "
            log.write_text(
                prefix + "talk actors: 0 of 34 resolved\n" +
                prefix + "talk actors: 34 of 34 resolved\n" +
                prefix + "host gate abcd corrected to 1 via 1234 pin SetTrue (a7b0c81d) (attempt 1)\n",
                encoding="utf-8")
            run = analyzer["parse_log"](str(log), 0)
            self.assertEqual([x["pin"] for x in run.gate_corrected], ["SetTrue (a7b0c81d)"])
            with contextlib.redirect_stdout(io.StringIO()) as output:
                analyzer["print_attention"]([run])
            self.assertNotIn("only 0 of 34", output.getvalue())

    def test_numeric_input_and_multiword_block_reason(self):
        with tempfile.TemporaryDirectory() as folder:
            log = Path(folder) / "probe.log"
            prefix = "2026-12-17 21:46:06.275  +43318.39  DEBUG script  | "
            log.write_text(
                prefix + "talk input pin a7b0c81d=1 on activation abcd\n" +
                prefix + "talk prompt abcd blocked actor 1234 serial 2 reason=active grant active=abcd completed=0\n",
                encoding="utf-8")
            run = analyzer["parse_log"](str(log), 0)
            self.assertEqual([x["pin"] for x in run.talk_inputs], ["pin a7b0c81d"])
            self.assertEqual([x["reason"] for x in run.talk_blocks], ["active grant"])

    def test_grant_retries_and_native_checkpoints(self):
        with tempfile.TemporaryDirectory() as folder:
            log = Path(folder) / "probe.log"
            messages = [
                ("start", "HITMAN Co-op test protocol 50"),
                ("script", "one-shot solo story and motion probe armed"),
                ("script", "talk wiring 34 button=1 finish=1 states=0 values=0"),
                ("script", "talk R actor 12 prompt 34 serial 0 token 7"),
                ("script", "talk G actor 12 prompt 34 serial 1 token 7"),
                ("script", "talk G actor 12 prompt 34 serial 1 token 7"),
                ("script", "talk A actor 12 prompt 34 serial 1 token 0"),
                ("script", "talk verify 34 serial 1 active=0 unterminated=0 expected=1 changed=0 ok=0"),
                ("motion", "checkpoint 12 drift=1.500 rows=08 corrected=0.000 rowsAfter=00"),
                ("motion", "checkpoint 12 drift=9.216 rows=08 corrected=0.000 rowsAfter=00"),
                ("motion", "checkpoint 34 drift=20.391 rows=18 corrected=0.000 rowsAfter=00"),
                ("npc", "handoff 0000000000000012 version=3 driver=1 reason=director sample=101 xyz=1,2,3"),
            ]
            log.write_text("".join(
                f"2026-12-17 12:15:21.617   +123.45  DEBUG {tag} | {msg}\n"
                for tag, msg in messages
            ), encoding="utf-8")
            output = io.StringIO()
            with contextlib.redirect_stdout(output):
                self.assertEqual(analyzer["main"]([str(log)]), 0)
            report = output.getvalue()
            self.assertIn("A=1", report)
            self.assertIn("unmatched G=0", report)
            self.assertIn("native verification failed", report)
            self.assertIn("drift=1.500", report)
            self.assertIn("peak pre-correction drift 20.391 m", report)
            self.assertIn("actor=0000000000000012 peak=9.216 m", report)
            self.assertIn("version=3 driver=1 reason=director", report)
            self.assertNotIn("protocol versions seen", report)
            self.assertIn("no reachable outcomes", report)


    def write_run(self, folder, name, protocol, checks, hands=()):
        lines = [("start", f"HITMAN Co-op test protocol {protocol}")]
        lines += [("check", (
            f"sync check: {compared} NPCs in both games: {compared - few - over} in the same place, "
            f"{few} 1-5 m apart, {over} over 5 m; 0 only in the partner's game, 0 only in ours, "
            f"{life} alive in one and down in the other" +
            (f". Worst: 00000000000000aa {worst} m (we run it; there a puppet)" if worst else "")
        )) for compared, few, over, life, worst in checks]
        lines += [("npc", f"1 NPCs change hands ({why}): 00000000000000aa>c") for why in hands]
        log = Path(folder) / name
        log.write_text("".join(
            f"2026-12-18 12:{40 + index:02d}:00.000   +1.00  DEBUG {tag} | {msg}\n"
            for index, (tag, msg) in enumerate(lines)
        ), encoding="utf-8")
        return str(log)

    def report(self, *logs):
        output = io.StringIO()
        with contextlib.redirect_stdout(output):
            self.assertEqual(analyzer["main"](list(logs)), 0)
        return output.getvalue()

    def test_scorecard_rates_any_build_by_its_sync_checks(self):
        with tempfile.TemporaryDirectory() as folder:
            log = self.write_run(folder, "host.log", 47,
                                 [(100, 4, 0, 0, "2.0"), (100, 0, 2, 1, "8.8"), (100, 0, 0, 0, "")],
                                 hands=("contact", "claim"))
            report = self.report(log)
            self.assertIn("--- Build-neutral scorecard ---", report)
            self.assertIn("protocol 47", report)
            self.assertIn("3 checks over 2.0 min", report)
            self.assertIn("1-5 m apart 1.33%", report)
            self.assertIn("over 5 m 0.67%", report)
            self.assertIn("checks with any NPC over 5 m 1 of 3", report)
            self.assertIn("alive/down mismatches 1", report)
            self.assertIn("peak 8.8 m", report)
            self.assertIn("NPCs changing hands 2 (1.0/min)", report)
            self.assertNotIn("expected 50", report)
            self.assertNotIn("protocol versions", report)

    def test_scorecard_says_when_a_log_has_no_sync_checks(self):
        with tempfile.TemporaryDirectory() as folder:
            report = self.report(self.write_run(folder, "solo.log", 50, []))
            self.assertIn("no sync checks (not a paired run", report)

    def test_logs_from_different_builds_are_flagged(self):
        with tempfile.TemporaryDirectory() as folder:
            host = self.write_run(folder, "host.log", 47, [(100, 0, 0, 0, "")])
            client = self.write_run(folder, "client.log", 50, [(100, 0, 0, 0, "")])
            self.assertIn("protocol versions differ between logs: [47, 50]", self.report(host, client))


if __name__ == "__main__":
    unittest.main()
