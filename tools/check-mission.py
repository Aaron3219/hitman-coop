"""Check one extracted Glacier BIN1 blueprint/factory pair against the C++ story graph."""
import argparse
from collections import defaultdict
from pathlib import Path
import re
import struct
import subprocess
import sys
import zlib

MASK = (1 << 64) - 1
ACTIVATIONS = {"P": 0x429E3EE9D6F947CB, "L": 0x48AE16BC01D9B548}


def prompt_key(brick, member, kind):
    # Independent reference for SceneKeys, limited to direct brick members.
    golden, prime = 0x9E3779B97F4A7C15, 0x100000001B3
    key = (brick * golden & MASK) | 1
    for part in (member, ACTIVATIONS[kind]):
        key = ((key ^ part) * prime + golden) & MASK
    return ((key ^ (0xAC71 + golden + (key << 6) + (key >> 2))) * prime & MASK) | 1


class Resource:
    """Offsets are relative to the data section, never the trailing relocation tables."""
    def __init__(self, raw):
        if len(raw) < 16 or raw[:6] != b"BIN1\x00\x08":
            raise ValueError("expected little-endian 64-bit BIN1")
        length = struct.unpack_from(">I", raw, 8)[0]
        if length > len(raw) - 16:
            raise ValueError("truncated BIN1")
        self.data = raw[16:16 + length]

    def read(self, fmt, pos):
        if pos < 0 or pos + struct.calcsize("<" + fmt) > len(self.data):
            raise ValueError(f"invalid offset {pos}")
        return struct.unpack_from("<" + fmt, self.data, pos)

    def array(self, offset, stride):
        start, end = self.read("QQ", offset)
        if start == end == MASK:
            return range(0)
        if start > end or end > len(self.data) or (end - start) % stride:
            raise ValueError(f"invalid array at {offset}")
        return range(start, end, stride)

    def string(self, pos):
        length, start = self.read("I4xQ", pos)
        length &= 0x3FFFFFFF
        if start + length > len(self.data):
            raise ValueError(f"invalid string at {pos}")
        return self.data[start:start + length]


def crc(name):
    return zlib.crc32(name)


def read_resources(blueprint, factory):
    # Layouts from Glacier/EntityFactory.h (STemplateEntityBlueprint/Factory).
    members = blueprint.array(8, 168)
    objects = factory.array(16, 112)
    if not 0 < len(members) == len(objects) <= 500000 or blueprint.read("i", 4) != factory.read("i", 8):
        raise ValueError("incompatible resource pair")
    ids = [blueprint.read("Q", pos + 40)[0] for pos in members]
    types = [blueprint.read("i", pos + 32)[0] for pos in members]
    if len(set(ids)) != len(ids):
        raise ValueError("ambiguous member IDs")
    links = []
    for kind, field in (("C", 56), ("I", 80), ("O", 104)):
        for pos in blueprint.array(field, 56):
            a, b = blueprint.read("ii", pos)
            if 0 <= a < len(ids) and 0 <= b < len(ids):
                links.append((kind, a, b, blueprint.string(pos + 8), blueprint.string(pos + 24)))
    effects = defaultdict(set)
    properties = {crc(b"m_rState"): "S", crc(b"m_rValueEntity"): "B", crc(b"m_aValueEntities"): "A"}
    for i, pos in enumerate(objects):
        for field in (40, 64):
            for entry in factory.array(pos + field, 24):
                prop, data = factory.read("I12xQ", entry)
                kind = properties.get(prop)
                if not kind or data == MASK:
                    continue
                for ref in factory.array(data, 32) if kind == "A" else (data,):
                    external, target = factory.read("ii", ref + 8)
                    if external == -1 and 0 <= target < len(ids):
                        effects[i].add(("S" if kind == "S" else "B", target))
    return ids, types, links, effects


def compare(expected, actual):
    if not any(targets for _, targets in expected.values()):
        raise ValueError("no independent target evidence")
    if expected.keys() != actual.keys():
        raise ValueError("prompt set mismatch")
    errors = []
    for i, (key, targets) in expected.items():
        got, values = actual[i]
        if got != key or not targets.issubset(values):
            errors.append(f"{key:016x} got key {got:016x}, missing {[hex(t) for t in targets - values]}")
    if errors:
        raise ValueError("\n".join(errors))


def trace(lines):
    """Translate a single solo mission into input and expected lifecycle records."""
    actors = {}
    for line in lines:
        if match := re.search(r"talk actor (\w+) (resolved|lost) prompt (\w+)", line):
            actors[match[3]] = int(match[1], 16) if match[2] == "resolved" else 0
        elif match := re.search(r"talk button (\w+) Completed deferred=1", line):
            actor = actors.get(match[1])
            if not actor:
                raise ValueError(f"unresolved press {match[1]}")
            yield f"B {actor} {int(match[1], 16)} 0"
        elif match := re.search(r"talk H actor (\w+) prompt (\w+) serial (\d+)", line):
            yield f"H {int(match[1], 16)} {int(match[2], 16)} {match[3]}"
        elif match := re.search(r"talk result ([DC]) actor (\w+) serial (\d+)", line):
            yield f"{match[1]} {int(match[2], 16)} 0 {match[3]}"


def run(args):
    ids, types, links, effects = read_resources(Resource(args.blueprint.read_bytes()), Resource(args.factory.read_bytes()))
    brick = args.brick if args.brick is not None else int(args.factory.stem, 16)
    log = args.log.read_text(encoding="utf-8-sig") if args.log else ""
    indices = {"P": args.talk_type, "L": args.lambic_type}
    if args.log and any(v is not None for v in indices.values()):
        raise ValueError("use either logged keys or resource indices")
    if not log and (args.replay or all(v is None for v in indices.values())):
        raise ValueError("supply a log for replay, or template indices for resource-only checks")
    if args.talk_type is not None and args.talk_type == args.lambic_type:
        raise ValueError("prompt types must have different resource indices")
    logged = {int(k, 16) for k in re.findall(r"talk wiring ([\da-fA-F]+) ", log)}
    prompts = {}
    records = []
    for i, member in enumerate(ids):
        for kind in ACTIVATIONS:
            key = prompt_key(brick, member, kind)
            selected = key in logged if log else types[i] == indices[kind]
            if selected:
                prompts[i] = (key, set())
                records.append(f"{kind} {i} 0")
    if not log and not prompts:
        raise ValueError("no members match the supplied template indices")
    if not prompts or (log and len(prompts) != len(logged)):
        raise ValueError(f"matched {len(prompts)}/{len(logged)} keys. Supply a single brick's log and resource ID")

    # The independent oracle follows direct authored references only. Additional
    # transitive effects are reported separately and never used to satisfy a missing ID.
    for kind, a, b, src, dst in links:
        if kind == "C" and a in prompts and src != b"OnStart" and dst in (b"SetTrue", b"SetFalse", b"SetValue", b"SetCurrent"):
            prompts[a][1].update(ids[t] for _, t in effects[b])
    for i, targets in effects.items():
        for kind, target in sorted(targets):
            records.append(f"{kind} {i} {target}")
    # Native type reflection isn't in BIN1. Infer relay candidates only when
    # both the incoming and outgoing port shapes occur on the same member.
    incoming = {(b, dst) for kind, a, b, src, dst in links if kind != "O"}
    for kind, a, b, src, dst in links:
        if src.startswith(b"Out") and (a, b"In") in incoming:
            records.append(f"F {a} 0")
        if src in (b"PollTrue", b"PollFalse", b"OnTrue", b"OnFalse") and (a, b"Poll") in incoming:
            records.append(f"R {a} 0")
    for kind, a, b, src, dst in links:
        records.append(f"{kind} {a} {b} {crc(src)} {crc(dst)} {int(src.startswith(b'Out'))}")
    body = " ".join(map(str, ids)) + "\n" + "\n".join(records) + "\n"
    print(f"{len(ids)} members, {len(prompts)} matching prompts, "
          f"{sum(bool(v) for _, v in prompts.values())} with direct references")
    first = None
    for layout, label in enumerate(("original", "reversed", "reversed + extra slot")):
        result = subprocess.run([args.runner.resolve()], input=f"{brick} {len(ids)} {layout}\n" + body,
                                capture_output=True, text=True, timeout=60, check=True)
        actual = {}
        for line in result.stdout.splitlines():
            index, key, *targets = map(int, line.split())
            actual[index] = (key, set(targets))
        compare(prompts, actual)
        if first is not None and actual != first:
            raise ValueError("layout changed the results")
        first = actual
        print(f"{label} passed, {sum(len(v) for _, v in actual.values())} prompt-target pairs")
    for i, (key, targets) in prompts.items():
        extra = first[i][1] - targets
        if not targets or extra:
            print(f"{key:016x} direct={len(targets)} additional={len(extra)}")
    if args.replay:
        events = "\n".join(trace(log.splitlines())) + "\n"
        for mode in ("host", "guest"):
            result = subprocess.run([args.runner.resolve(), mode], input=events,
                                    capture_output=True, text=True, timeout=60, check=True)
            print(f"{mode} replay: {result.stdout.strip()}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("blueprint", "factory"):
        parser.add_argument(name, type=Path)
    parser.add_argument("log", nargs="?", type=Path, help="single brick debug log instead of template indices")
    parser.add_argument("--talk-type", type=int, help="Talk To resource index in this blueprint")
    parser.add_argument("--lambic-type", type=int, help="Lambic Talk To resource index in this blueprint")
    parser.add_argument("--brick", type=lambda x: int(x, 16), help="hex factory ID, defaults to filename stem")
    parser.add_argument("--runner", type=Path, default=Path("_build/plugin/RelWithDebInfo/coop_mission_check.exe"))
    parser.add_argument("--replay", action="store_true", help="replay one complete solo grant trace from both roles")
    try:
        run(parser.parse_args())
    except (OSError, ValueError, subprocess.SubprocessError) as error:
        sys.exit(f"mission check failed: {error}")
