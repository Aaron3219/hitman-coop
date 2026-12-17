"""Regression tests for the story run diagnostics."""
import contextlib
import io
import runpy
import tempfile
import unittest
from pathlib import Path

analyzer = runpy.run_path(str(Path(__file__).with_name("analyze-story-run.py")))


class StoryDiagnostics(unittest.TestCase):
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
                ("script", "one-shot solo story and motion probe armed"),
                ("script", "talk wiring 34 button=1 finish=1 states=0 values=0"),
                ("script", "talk R actor 12 prompt 34 serial 0 token 7"),
                ("script", "talk G actor 12 prompt 34 serial 1 token 7"),
                ("script", "talk G actor 12 prompt 34 serial 1 token 7"),
                ("script", "talk A actor 12 prompt 34 serial 1 token 0"),
                ("script", "talk verify 34 serial 1 active=0 unterminated=0 expected=1 changed=0 ok=0"),
                ("motion", "checkpoint 12 drift=1.500 rows=08 corrected=0.000 rowsAfter=00"),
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
            self.assertIn("no reachable outcomes", report)


if __name__ == "__main__":
    unittest.main()
