"""Tests for the story scenario's wire and log helpers (tools/gametest/story.py)."""
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).with_name("gametest")))
import story  # noqa: E402

STAMP = "2026-12-18 12:39:41.168   +8327.25  "


class Protocol(unittest.TestCase):
    def test_read_from_the_start_line(self):
        lines = [STAMP + "INFO  start   | HITMAN Co-op 0.15.0, HitmanCoop build for game 3.290, protocol 47, log level debug"]
        self.assertEqual(story.protocol_of(lines), 47)

    def test_missing_start_line(self):
        self.assertIsNone(story.protocol_of([STAMP + "INFO  net     | hosting"]))


class TalkStateWire(unittest.TestCase):
    def test_request_is_fourteen_little_endian_bytes(self):
        self.assertEqual(story.pack_talk(0x1122334455667788, 3, 0, 1), "8877665544332211" "03000000" "00" "01")

    def test_round_trip(self):
        talk = story.unpack_talk(bytes.fromhex(story.pack_talk(0xabc, 7, 2, 0)))
        self.assertEqual((talk.key, talk.revision, talk.phase, talk.command), (0xabc, 7, 2, 0))

    def test_other_sizes_are_not_talk_states(self):
        self.assertIsNone(story.unpack_talk(b"\x01" * 13))

    def test_story_state_entries(self):
        data = (5).to_bytes(8, "little") + b"\x01" + (9).to_bytes(8, "little") + b"\x03"
        self.assertEqual(story.unpack_values(data), [(5, 1), (9, 3)])

    def test_story_state_with_a_torn_entry_is_refused(self):
        self.assertIsNone(story.unpack_values(b"\x00" * 10))


class BotOutput(unittest.TestCase):
    def test_text_events_with_their_line_index(self):
        lines = ["[   12.00] Host world event Coop_Talk:G 77 88 1 5", "[   12.10] ping 4 ms, synced"]
        self.assertEqual(story.text_events(lines, "Coop_Talk"), [(0, "G 77 88 1 5")])

    def test_since_skips_earlier_lines(self):
        lines = ["[ 1.00] Host world event Coop_Talk:H 1 2 3", "[ 2.00] Host world event Coop_Talk:H 4 5 6"]
        self.assertEqual(story.text_events(lines, "Coop_Talk", 1), [(1, "H 4 5 6")])

    def test_binary_events_come_from_the_hex_line(self):
        lines = ["[ 1.00] Host world event Coop_TalkState:\x88w",
                 "[ 1.00] Host world event hex Coop_TalkState:" + story.pack_talk(0xabc, 1, 1, 0)]
        (index, data), = story.hex_events(lines, "Coop_TalkState")
        self.assertEqual(index, 1)
        self.assertEqual(story.unpack_talk(data).phase, 1)

    def test_a_gate_revision_spans_the_lines_after_its_header(self):
        lines = ["[ 3.00] Host world event Coop_Gate:12 0 1", "full", "D 77 88 2", "900 121976041 2 1",
                 "[ 3.50] ping 4 ms, synced", "[ 8.00] Host world event Coop_Gate:13 0 1", "delta", "900 121976041 2 0"]
        self.assertEqual(story.gate_revisions(lines), [
            (0, "full", ["D 77 88 2", "900 121976041 2 1"]),
            (5, "delta", ["900 121976041 2 0"]),
        ])


class HostLog(unittest.TestCase):
    def test_protocol_47_talk_lines(self):
        lines = [STAMP + "DEBUG script  | talk 00000000000000ff rev 1 phase 1 command 0",
                 STAMP + "DEBUG script  | talk 00000000000000ff rev 2 phase 3 command 3"]
        self.assertEqual(story.talk_lines_47(lines), [(0, 0xff, 1, 1, 0), (1, 0xff, 2, 3, 3)])

    def test_protocol_47_candidates_are_conversation_scenes(self):
        reply = (STAMP + "DEBUG script  | 600 interactions watched, 400 of a shared kind; 0 pins seen "
                 "script: #0 key 111 type 3 shared 'door' 2.0 m "
                 "script: #1 key 222 type 0 shared 'conversation scene' 1000000.0 m "
                 "script: #2 key 333 type 0 own-sync 'conversation request' 1000000.0 m "
                 "script: #3 key 444 type 0 shared 'conversation scene' 1000000.0 m")
        self.assertEqual(story.talk_keys_47([reply]), [222, 444])

    def test_protocol_50_prompts_keep_their_latest_actor(self):
        lines = [STAMP + "DEBUG script  | talk actor 000000000000000a resolved prompt 00000000000000f1 pin Completed termination false",
                 STAMP + "DEBUG script  | talk actor 000000000000000b resolved prompt 00000000000000f2 pin Completed termination false",
                 STAMP + "DEBUG script  | talk actor 000000000000000b lost prompt 00000000000000f2 pin Completed termination false"]
        self.assertEqual(story.prompts_50(lines), [(0xf1, 0xa)])

    def test_protocol_50_sent_messages(self):
        lines = [STAMP + "DEBUG script  | talk H actor 000000000000000a prompt 00000000000000f1 serial 2 token 0"]
        self.assertEqual(story.talk_sent_50(lines, "H"), [(0, 0xa, 0xf1, 2, 0)])

    def test_protocol_50_results(self):
        lines = [STAMP + "DEBUG script  | talk result D actor 000000000000000a serial 2 replay failed=0"]
        self.assertEqual(story.talk_results_50(lines), [(0, "D", 0xa, 2)])


if __name__ == "__main__":
    unittest.main()
