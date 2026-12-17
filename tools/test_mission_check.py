import contextlib
import io
import runpy
import struct
import tempfile
import unittest
from pathlib import Path
from types import SimpleNamespace

check = runpy.run_path(str(Path(__file__).with_name("check-mission.py")))
runner = Path(__file__).resolve().parents[1] / "_build/plugin/RelWithDebInfo/coop_mission_check.exe"


def resource(blob):
    header = bytearray(16)
    header[:6] = b"BIN1\x00\x08"
    struct.pack_into(">I", header, 8, len(blob))
    return header + blob


class MissionResources(unittest.TestCase):
    @unittest.skipUnless(runner.is_file(), "build coop_mission_check first")
    def test_synthetic_array_setter_and_cancel_retry(self):
        # A Lambic interaction wired to one setter with two boolean targets.
        blueprint = bytearray(1024)
        struct.pack_into("<QQ", blueprint, 8, 208, 880)
        for i in range(4):
            struct.pack_into("<Q", blueprint, 208 + 168 * i + 40, 100 + i)
        struct.pack_into("<i", blueprint, 208 + 32, 7)
        struct.pack_into("<QQ", blueprint, 56, 880, 936)
        struct.pack_into("<ii", blueprint, 880, 0, 1)
        for offset, start, name in [(888, 944, b"OnDone"), (904, 960, b"SetTrue")]:
            struct.pack_into("<I4xQ", blueprint, offset, len(name), start)
            blueprint[start:start + len(name)] = name
        factory = bytearray(672)
        struct.pack_into("<QQ", factory, 16, 96, 544)
        struct.pack_into("<QQ", factory, 96 + 112 + 40, 544, 568)
        struct.pack_into("<I12xQ", factory, 544, 0x9D0952A2, 568)
        struct.pack_into("<QQ", factory, 568, 592, 656)
        struct.pack_into("<ii", factory, 600, -1, 2)
        struct.pack_into("<ii", factory, 632, -1, 3)
        key = f'{check["prompt_key"](0x12, 100, "L"):016x}'
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder)
            args = SimpleNamespace(blueprint=path / "test.tblu", factory=path / "12.temp",
                                   log=path / "test.log", brick=None, runner=runner, replay=True,
                                   talk_type=None, lambic_type=None)
            args.blueprint.write_bytes(resource(blueprint))
            args.factory.write_bytes(resource(factory))
            lines = [f"talk wiring {key} button=1", f"talk actor ab resolved prompt {key} pin SetTrue"]
            for serial, result in enumerate("CD", 1):
                lines.extend([f"talk button {key} Completed deferred=1",
                              f"talk H actor ab prompt {key} serial {serial} token 0",
                              f"talk result {result} actor ab serial {serial} replay failed=0"])
            args.log.write_text("\n".join(lines), encoding="utf-8")
            output = io.StringIO()
            with contextlib.redirect_stdout(output):
                check["run"](args)
            self.assertEqual(output.getvalue().count("2 prompt-target pairs"), 3)
            self.assertEqual(output.getvalue().count("2 grants, 0 blocked repeats, 2 results"), 2)
            args.log, args.replay, args.lambic_type = None, False, 7
            with contextlib.redirect_stdout(io.StringIO()):
                check["run"](args)
            args.lambic_type = 8
            with self.assertRaises(ValueError):
                check["run"](args)

    def test_bounds_and_null_arrays(self):
        blob = bytearray(80)
        blob[:4] = b"BIN1"
        blob[4:6] = bytes([0, 8])
        struct.pack_into(">I", blob, 8, 64)
        struct.pack_into("<QQ", blob, 16, 2**64 - 1, 2**64 - 1)
        self.assertEqual(list(check["Resource"](blob).array(0, 32)), [])
        for start, end in [(32, 96), (48, 32), (32, 63)]:
            struct.pack_into("<QQ", blob, 16, start, end)
            with self.assertRaises(ValueError):
                check["Resource"](blob).array(0, 32)
        with self.assertRaises(ValueError):
            check["Resource"](blob[:-1])

    def test_independent_key_matches_recorded_placement(self):
        self.assertEqual(check["prompt_key"](0x4F945201F83AB1, 0xDF42CED4E0BC7E3E, "P"), 0xC59CE01DD2219233)

    def test_no_direct_targets_does_not_count_as_success(self):
        with self.assertRaises(ValueError):
            check["compare"]({1: (123, set())}, {1: (123, set())})
        with self.assertRaises(ValueError):
            check["compare"]({1: (123, {2, 3})}, {1: (123, {2})})
        with self.assertRaises(ValueError):
            check["compare"]({1: (123, {2})}, {1: (124, {2})})

    def test_solo_trace_uses_actor_at_press_time(self):
        lines = [
            "talk actor ab resolved prompt cd pin SetTrue termination false",
            "talk button cd Completed deferred=1",
            "talk H actor ab prompt cd serial 1 token 0",
            "talk button cd Completed deferred=1",
            "talk result C actor ab serial 1 replay failed=0",
        ]
        self.assertEqual(list(check["trace"](lines)), [
            "B 171 205 0", "H 171 205 1", "B 171 205 0", "C 171 0 1"])
        with self.assertRaises(ValueError):
            list(check["trace"](lines[1:]))
