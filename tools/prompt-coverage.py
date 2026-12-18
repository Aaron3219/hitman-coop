"""What decides whether a Talk To prompt shows, read from the game's own mission data.

Every Talk To placement lists authored conditions: enable, start and outer usable ones decide
whether it is offered, busy ones whether its actor is free. This follows each condition down to
what it finally reads and sorts those inputs by what keeping two games in agreement on them
takes:

  shared value / shared state   mission state something sets: one game can own it and send it
  scene running                 another scripted scene is playing: follows who runs scenes
  hero ...                      47's own disguise, items or place: differs between two players
  NPC ...                       where an NPC is or what it does: follows who runs that NPC
  line playing                  a dialogue line is being spoken: follows who plays lines

It reads the archives of an installed game (nothing is written, nothing is extracted to disk):

    uv run tools/prompt-coverage.py --game "<game folder>" --brick 004f945201f83ab1
    uv run tools/prompt-coverage.py --game "<game folder>" --all --csv prompts.csv

--brick is a mission factory's resource id (Dartmoor's story brick above); --all takes every
factory in the game whose blueprint places a Talk To. --watched <log> and --gates <log> compare
with a real run: a protocol 47 log holding a `script list` reply (every entity that build
watches), or a protocol 49/50 log with `host gate` lines (only the gates that changed in that
run: that build logs no full list, so its column is a lower bound). Only members placed directly
in the brick are matched to those keys.

Not read: which conditions are and-ed, or-ed or inverted; references into a template's exposed
entities; platform-specific properties; property and pin overrides from other bricks.

Entity types are named by the game's own template names (ValueBool_Basic, State, DramaSituation,
...) and native class names, so nothing here is specific to one mission.
"""
import argparse
import collections
import csv
import glob
import os
import re
import struct
import sys
import zlib

MASK = (1 << 64) - 1
XOR = bytes([0xDC, 0x45, 0xA6, 0x9C, 0xD3, 0x72, 0x4C, 0xAB])
TALK_TEMPLATE = "dramahelper_talkto"
# The two Talk To templates, as plugin/Src/MissionGraph.h knows them (c_TalkTo, c_TalkToLambic). A
# resource id is a hash of the resource's path: the same in every game build.
TALK_TEMPLATE_IDS = (0x00C0E761C7C18EA7, 0x0091B55E6C41F785)
# A prompt's own condition lists (the Talk To template's property aliases), and the properties a
# condition reads another value through.
OFFER_LISTS = ("m_aEnableConditions", "m_aStartConditions", "m_aOuterUsableConditions")
BUSY_LIST = "BusyConditions"
ONE_SHOT = "m_bTerminateOnDone"
READS_THROUGH = ("m_aValues", "m_rState", "m_rCondition", "m_rValue", "m_rValueEntity")
PROPERTY_NAMES = OFFER_LISTS + (BUSY_LIST,) + READS_THROUGH + ("m_aValueEntities", "m_pActor", "m_rActor", "m_eidParent")
# Properties whose names aren't known, by their id: the characters a volume trigger tests, and the
# states of a state machine.
UNNAMED_PROPERTIES = {0x68837771: "characters", 0x7CFD2085: "states"}
SETTER_PINS = {"SetTrue", "SetFalse", "SetValue", "SetCurrent", "Toggle"}
SHARED = ("shared value", "shared state")


# --- the game's archives (RPKG) -----------------------------------------------------------------

def lz4_block(source, size, first=None):
    """One LZ4 block, decompressed (the archives hold no frames). With first, only that many bytes."""
    out = bytearray()
    at, end = 0, len(source)
    while at < end:
        if first is not None and len(out) >= first:
            return bytes(out[:first])
        token = source[at]
        at += 1
        literals = token >> 4
        if literals == 15:
            while True:
                more = source[at]
                at += 1
                literals += more
                if more != 255:
                    break
        out += source[at:at + literals]
        at += literals
        if at >= end:
            break
        offset = source[at] | (source[at + 1] << 8)
        at += 2
        length = token & 15
        if length == 15:
            while True:
                more = source[at]
                at += 1
                length += more
                if more != 255:
                    break
        length += 4
        start = len(out) - offset
        if offset == 0 or start < 0:
            raise ValueError("corrupt LZ4 block")
        if offset >= length:
            out += out[start:start + length]
        else:  # an overlapping match repeats what it has just written
            chunk = bytes(out[start:])
            out += (chunk * (length // offset + 1))[:length]
    if first is not None:
        if len(out) < first:
            raise ValueError("the block ends before the bytes asked for")
        return bytes(out[:first])
    if len(out) != size:
        raise ValueError(f"LZ4 block is {len(out)} bytes, expected {size}")
    return bytes(out)


class Archive:
    """One .rpkg: where each resource is, its type and what it refers to."""

    def __init__(self, path):
        self.file = open(path, "rb")
        magic = self.file.read(4)
        if magic == b"2KPR":
            self.file.read(9)
        elif magic != b"GKPR":
            raise ValueError(f"{path} is not an rpkg")
        count, table_size, info_size = struct.unpack("<III", self.file.read(12))
        self.deleted = []
        if "patch" in os.path.basename(path).lower():
            deleted = struct.unpack("<I", self.file.read(4))[0]
            self.deleted = list(struct.unpack(f"<{deleted}Q", self.file.read(8 * deleted)))
        table = self.file.read(table_size)
        info = self.file.read(info_size)
        self.entries = {}
        at = 0
        for index in range(count):
            resource, offset, packed = struct.unpack_from("<QQI", table, index * 20)
            kind, refs_size, _, size = struct.unpack_from("<4sIII", info, at)
            refs = ()
            if refs_size:
                refs_count = struct.unpack_from("<I", info, at + 24)[0] & 0x3FFFFFFF
                refs = struct.unpack_from(f"<{refs_count}Q", info, at + 28 + refs_count)
            at += 24 + refs_size
            self.entries[resource] = (offset, packed & 0x3FFFFFFF, bool(packed & 0x80000000), kind[::-1].decode("ascii", "replace"), size, refs)

    def read(self, resource, first=None):
        """A resource's bytes; with first, only its beginning (a header is cheap to reach)."""
        offset, packed, scrambled, _, size, _ = self.entries[resource]
        self.file.seek(offset)
        wanted = (packed or size) if first is None else min(packed or size, first * 2 + 64)
        raw = self.file.read(wanted)
        if scrambled:
            raw = bytes(byte ^ XOR[index % 8] for index, byte in enumerate(raw))
        if not packed:
            return raw if first is None else raw[:first]
        return lz4_block(raw, size) if first is None else lz4_block(raw, size, first)


class Game:
    """Every archive of an installed game, later patches over earlier ones."""

    def __init__(self, folder):
        def order(path):
            found = re.match(r"(chunk|dlc)(\d+)(?:patch(\d+))?\.rpkg$", os.path.basename(path).lower())
            return (found.group(1), int(found.group(2)), int(found.group(3) or 0)) if found else ("zz", 0, 0)
        paths = sorted(glob.glob(os.path.join(folder, "Runtime", "*.rpkg")), key=order)
        if not paths:
            raise ValueError(f"no archives in {os.path.join(folder, 'Runtime')}")
        # A patch's deletions take a resource out of its own chunk only: another chunk can still
        # hold it (Dartmoor's blueprint uses types a later chunk's patch lists as deleted).
        chunks = collections.defaultdict(dict)
        for path in paths:
            archive = Archive(path)
            chunk = chunks[order(path)[:2]]
            for resource in archive.deleted:
                chunk.pop(resource, None)
            for resource in archive.entries:
                chunk[resource] = archive
        self.where = {}
        for _, chunk in sorted(chunks.items()):
            self.where.update(chunk)
        self.type_names = {}

    def entry(self, resource):
        return self.where[resource].entries[resource]

    def read(self, resource, first=None):
        return self.where[resource].read(resource, first)

    def blueprint_of(self, factory_id):
        """The blueprint a factory was made from: the reference its header names."""
        if factory_id not in self.where or self.entry(factory_id)[3] != "TEMP":
            raise ValueError(f"{factory_id:016x} is not a factory (TEMP) in this game")
        refs = self.entry(factory_id)[5]
        index = struct.unpack_from("<i", self.read(factory_id, 24), 20)[0]
        if not 0 <= index < len(refs) or refs[index] not in self.where or self.entry(refs[index])[3] != "TBLU":
            raise ValueError(f"{factory_id:016x} names no blueprint")
        return refs[index]

    def type_name(self, resource):
        """A type's name: its template's root entity, or its native class."""
        if resource not in self.type_names:
            name = "unknown"
            if resource in TALK_TEMPLATE_IDS and resource in self.where:
                name = TALK_TEMPLATE  # (both templates count as a Talk To, whatever their root is called)
            elif resource in self.where:
                kind = self.entry(resource)[3]
                if kind == "TBLU":
                    blueprint = Bin1(self.read(resource))
                    members = list(blueprint.array(8, 168))
                    root = blueprint.read("i", 4)[0]
                    if 0 <= root < len(members):
                        name = blueprint.string(members[root] + 0x38)
                elif kind == "CBLU":
                    words = re.findall(rb"[A-Za-z_][A-Za-z0-9_]{3,}", self.read(resource))
                    name = next((word.decode() for word in words if word != b"BIN1"), kind)
                else:
                    name = kind
            self.type_names[resource] = name.lower()
        return self.type_names[resource]

    def talk_bricks(self):
        """(factory, blueprint) of every brick whose blueprint refers to the Talk To template.

        A blueprint can have several factories (variants of one brick): each is its own brick.
        """
        if not any(resource in self.where for resource in TALK_TEMPLATE_IDS):
            raise ValueError("this game has no Talk To template where it is expected")
        users = {r for r, a in self.where.items() if a.entries[r][3] == "TBLU" and not set(TALK_TEMPLATE_IDS).isdisjoint(a.entries[r][5])}
        pairs = []
        for resource, archive in sorted(self.where.items()):
            entry = archive.entries[resource]
            if entry[3] == "TEMP" and users.intersection(entry[5]):
                try:
                    blueprint = self.blueprint_of(resource)
                except (ValueError, struct.error, IndexError):
                    continue
                if blueprint in users:
                    pairs.append((resource, blueprint))
        return pairs


# --- a brick's blueprint and factory (BIN1) -----------------------------------------------------

class Bin1:
    """Offsets are relative to the data section; the type names sit in a section after it."""

    def __init__(self, raw):
        if len(raw) < 16 or raw[:6] != b"BIN1\x00\x08":
            raise ValueError("expected little-endian 64-bit BIN1")
        length = struct.unpack_from(">I", raw, 8)[0]
        self.data = raw[16:16 + length]
        self.types = []
        tail, at = raw[16 + length:], 0
        while at + 8 <= len(tail):
            section, size = struct.unpack_from("<II", tail, at)
            if section == 0x3989BF9F:
                where = at + 12 + 4 * struct.unpack_from("<I", tail, at + 8)[0]
                count = struct.unpack_from("<I", tail, where)[0]
                where += 4
                for _ in range(count):
                    where = (where + 3) & ~3
                    name_size = struct.unpack_from("<I", tail, where + 8)[0]
                    self.types.append(tail[where + 12:where + 12 + name_size - 1].decode("utf-8", "replace"))
                    where += 12 + name_size
            at += 8 + size

    def read(self, fmt, at):
        return struct.unpack_from("<" + fmt, self.data, at)

    def array(self, at, stride):
        start, end = self.read("QQ", at)
        if start == end or start == MASK:
            return range(0)
        if start > end or end > len(self.data) or (end - start) % stride:
            raise ValueError(f"invalid array at {at}")
        return range(start, end, stride)

    def string(self, at):
        length, start = self.read("I4xQ", at)
        return self.data[start:start + (length & 0x3FFFFFFF)].decode("utf-8", "replace")


class Brick:
    """A brick's members: names, types, entity references and pin connections.

    Layouts from Glacier/EntityFactory.h (STemplateEntityBlueprint and STemplateEntityFactory).
    """

    def __init__(self, names, types, ids=None, refs=None, links=None):
        self.names, self.types = names, types
        self.ids = ids or list(range(1, len(names) + 1))
        self.refs = collections.defaultdict(list, refs or {})   # member -> [(property, member)]
        self.links = links or []                                 # (from, to, output pin, input pin)
        self.one_shot = set()                                    # members authored to end for good once done
        self.referenced_by = collections.defaultdict(list)
        for member, targets in self.refs.items():
            for prop, target in targets:
                self.referenced_by[target].append((prop, member))
        self.incoming, self.outgoing = collections.defaultdict(list), collections.defaultdict(list)
        for link in self.links:
            self.outgoing[link[0]].append(link)
            self.incoming[link[1]].append(link)

    @classmethod
    def load(cls, blueprint, factory, type_name):
        """type_name(index) names a member's type by its index into the blueprint's references."""
        members, objects = list(blueprint.array(8, 168)), list(factory.array(16, 112))
        if len(members) != len(objects):
            raise ValueError("blueprint and factory do not belong together")
        count = len(members)
        names = [blueprint.string(at + 0x38) for at in members]
        types = [type_name(blueprint.read("i", at + 0x20)[0]) for at in members]
        ids = [blueprint.read("Q", at + 0x28)[0] for at in members]
        wanted = {zlib.crc32(name.encode()): name for name in PROPERTY_NAMES}
        wanted.update(UNNAMED_PROPERTIES)
        one_shot = zlib.crc32(ONE_SHOT.encode())
        flags = set()

        def target(at):
            scene, index = factory.read("ii", at + 8)
            return index if scene == -1 and 0 <= index < count else None

        refs = {}
        for member, at in enumerate(objects):
            found = []
            for field in (0x28, 0x40):
                for entry in factory.array(at + field, 24):
                    prop, kind, data = factory.read("I4xQQ", entry)
                    name = wanted.get(prop)
                    kind = factory.types[kind] if kind < len(factory.types) else ""
                    if prop == one_shot and kind == "bool" and data != MASK and factory.read("B", data)[0]:
                        flags.add(member)
                    if not name or data == MASK or "SEntityTemplateReference" not in kind:
                        continue
                    for ref in (factory.array(data, 32) if kind.startswith("TArray") else (data,)):
                        if target(ref) is not None:
                            found.append((name, target(ref)))
            if found:
                refs[member] = found
        links = []
        for at in blueprint.array(0x38, 56):
            source, sink = blueprint.read("ii", at)
            if 0 <= source < count and 0 <= sink < count:
                links.append((source, sink, blueprint.string(at + 8), blueprint.string(at + 24)))
        brick = cls(names, types, ids, refs, links)
        brick.one_shot = flags
        return brick


# --- what a prompt's conditions read ------------------------------------------------------------

WIRING = ("_set", "_get", "_operation", "_poll", "_changed")
HERO_KINDS = ("hero disguise or items", "hero in area")


def classify(type_name, brick=None, member=None):
    """What kind of thing a condition's final input is, from its type's name."""
    name = type_name.lower()
    if name == "state":
        return "shared state"
    if name.startswith(("valuebool", "valueint", "valuefloat", "state_")):
        # (A setter, a getter or an operation holds nothing of its own: an input only when what it reads can't be followed.)
        return "other: " + name if name.endswith(WIRING) else "shared value"
    if name.startswith("drama"):
        return "scene running"
    if "volumetrigger" in name:
        # Whose place it tests: the characters it lists, or 47 when it lists none (the stock use).
        characters = [t for prop, t in brick.refs[member] if prop == "characters"] if brick is not None else [None]
        hero = not characters or any(t is not None and ("hero" in brick.types[t] or "hero" in brick.names[t].lower()) for t in characters)
        return "hero in area" if hero else "character in area"
    if "hero" in name or "inventory" in name or "disguise" in name or "outfit" in name:
        return "hero disguise or items"
    if "dialog" in name or "speak" in name:
        return "line playing"
    if name.split("_")[0] in ("act", "setpiece") or name.startswith(("actstate", "zact")) or "actor" in name or "npc" in name:
        return "NPC act or state"
    return "other: " + name


def inputs_of(brick, prompt, lists, through_scenes=False):
    """What the conditions in those lists finally read: {member: the condition nodes on the way to it}.

    A scene is an input (is it running?). With through_scenes, the conditions that scene itself
    waits for are followed too: what it takes for both games to agree the scene may run.
    """
    stack = [(t, ()) for prop, t in brick.refs[prompt] if prop in lists]
    seen, leaves = set(), collections.defaultdict(set)
    while stack:
        member, path = stack.pop()
        if (member, path[-1:]) in seen:
            continue
        seen.add((member, path[-1:]))
        kind = classify(brick.types[member], brick, member)
        further = [t for prop, t in brick.refs[member] if prop in READS_THROUGH]
        if kind == "scene running":
            leaves[member].update(path)
            if through_scenes and member != prompt:
                stack += [(t, path + (member,)) for prop, t in brick.refs[member] if prop in OFFER_LISTS + (BUSY_LIST,)]
        elif further and kind != "shared state":
            stack += [(t, path + (member,)) for t in further]
        else:
            leaves[member].update(path)
    return leaves


def writer_sources(brick, member):
    """The members whose outputs set this value or state: straight onto it, or through a setter."""
    sources = {source for source, _, _, pin in brick.incoming[member] if pin in SETTER_PINS}
    for prop, user in brick.referenced_by[member]:
        if prop in ("m_rValueEntity", "m_aValueEntities", "m_rState") and brick.types[user].endswith("_set"):
            sources.update(source for source, _, _, _ in brick.incoming[user])
    return sources


def has_writer(brick, member):
    """Whether anything authored sets this: a pin, a setter that names it, or the state machine it is a state of."""
    return bool(writer_sources(brick, member)) or any(prop == "states" for prop, _ in brick.referenced_by[member]) or \
        any(prop in ("m_rValueEntity", "m_aValueEntities", "m_rState") and brick.types[user].endswith("_set") for prop, user in brick.referenced_by[member])


def set_by_the_hero_only(brick, member):
    """Shared in the game's data, but only ever set by something 47 does: a pickup, a scan, walking in."""
    sources = writer_sources(brick, member)

    def heros(source):
        name = brick.types[source]
        return "itemspawner" in name or "pickup" in name or "scan" in name or classify(name, brick, source) in HERO_KINDS
    return bool(sources) and all(heros(source) for source in sources)


def outcome_targets(brick, prompt):
    """Values and states a prompt's own outputs set, one step away: directly or through a setter."""
    targets = set()
    for _, sink, output, pin in brick.outgoing[prompt]:
        if output == "OnStart":
            continue
        if pin in SETTER_PINS and classify(brick.types[sink]) in SHARED:
            targets.add(sink)
        if brick.types[sink].endswith("_set"):
            targets.update(t for prop, t in brick.refs[sink] if prop in ("m_rValueEntity", "m_aValueEntities", "m_rState"))
    return targets


def by_kind(brick, leaves):
    kinds = collections.defaultdict(set)
    for leaf in leaves:
        kinds[classify(brick.types[leaf], brick, leaf)].add(leaf)
    return kinds


def analyse(brick):
    """One row per Talk To prompt: what its conditions read, by kind, and what its outputs set."""
    rows = []
    for prompt, type_name in enumerate(brick.types):
        if type_name != TALK_TEMPLATE:
            continue
        offer = inputs_of(brick, prompt, OFFER_LISTS)
        busy = inputs_of(brick, prompt, (BUSY_LIST,))
        deep = inputs_of(brick, prompt, OFFER_LISTS + (BUSY_LIST,), through_scenes=True)
        paths = collections.defaultdict(set)
        for found in (offer, busy):
            for leaf, path in found.items():
                paths[leaf].update(path)
        rows.append({"prompt": prompt, "name": brick.names[prompt], "offer": by_kind(brick, offer), "busy": by_kind(brick, busy),
                     "behind": by_kind(brick, set(deep) - set(offer) - set(busy)), "paths": paths,
                     "outcomes": outcome_targets(brick, prompt), "one_shot": prompt in brick.one_shot,
                     "actor": next((t for prop, t in brick.refs[prompt] if prop == "m_pActor"), None)})
    return rows


def same_outcome_groups(rows):
    """Prompts that set a value or state another prompt also sets: one action behind several prompts."""
    by_target = collections.defaultdict(set)
    for row in rows:
        for target in row["outcomes"]:
            by_target[target].add(row["prompt"])
    return {target: prompts for target, prompts in by_target.items() if len(prompts) > 1}


def same_input_groups(rows):
    """Prompts on one actor whose offer conditions read exactly the same inputs: alternatives of each other."""
    groups = collections.defaultdict(set)
    for row in rows:
        leaves = frozenset(leaf for members in row["offer"].values() for leaf in members)
        if leaves and row["actor"] is not None:
            groups[(row["actor"], leaves)].add(row["prompt"])
    return [prompts for prompts in groups.values() if len(prompts) > 1]


# --- keys, as the mod tells a placed entity by (plugin/Src/SceneKeys.h) -------------------------

GOLDEN, PRIME = 0x9E3779B97F4A7C15, 0x100000001B3


def mix(a, b):
    return ((a ^ ((b + GOLDEN + (a << 6) + (a >> 2)) & MASK)) * PRIME) & MASK


def value_keys(brick_id, member_id):
    """The keys a mission value or stage placed directly in a brick is told by: as a value, as a watched entity."""
    chain = ((((brick_id * GOLDEN) & MASK | 1) ^ member_id) * PRIME + GOLDEN) & MASK
    return mix(mix(chain, 0x5C71) | 1, 0xAC71) | 1, mix(chain, 0xAC71) | 1


def keys_in_log(path, pattern, base):
    text = open(path, encoding="utf-8", errors="replace").read()
    return {int(key, base) for key in re.findall(pattern, text)}


# --- the report ---------------------------------------------------------------------------------

BUILT_IN = ("every prompt also reads, built into the Talk To template itself: the actor is alive, not poisoned, calm and sees no threat; "
            "47 stands in talking range; no other Talk To is playing (one token for the whole mission); and the prompt has not ended for good")


def buckets(prompts, kinds_of):
    def only(row, allowed):
        return all(kind in allowed for kind in kinds_of(row))
    return [
        (sum(1 for row in prompts if not kinds_of(row)), "nothing authored"),
        (sum(1 for row in prompts if kinds_of(row) and only(row, SHARED)), "shared values and states only"),
        (sum(1 for row in prompts if kinds_of(row) and only(row, SHARED + HERO_KINDS) and not only(row, SHARED)),
         "shared state plus the hero's own disguise, items or place"),
        (sum(1 for row in prompts if not only(row, SHARED + HERO_KINDS)), "also scenes running, NPCs or lines playing"),
    ]


def summarise(all_rows, bricks, told):
    """The totals over every brick, as text lines. told: label -> the (brick, member) a build sent."""
    lines = []
    prompts = [row for rows in all_rows.values() for row in rows]

    def collect(part):
        found = collections.defaultdict(set)
        for brick_id, rows in all_rows.items():
            for row in rows:
                for kind, members in row[part].items():
                    found[kind].update((brick_id, member) for member in members)
        return found
    offer, busy, behind = collect("offer"), collect("busy"), collect("behind")
    paths = collections.defaultdict(set)
    for brick_id, rows in all_rows.items():
        for row in rows:
            for leaf, path in row["paths"].items():
                paths[(brick_id, leaf)].update((brick_id, node) for node in path)

    def table(found, compare=True):
        for kind, members in sorted(found.items(), key=lambda item: -len(item[1])):
            sent = ""
            if compare and kind in SHARED:
                for label, keys in told.items():
                    above = sum(1 for member in members if member not in keys and paths[member] & keys)
                    sent += f"; {label}: {len(members & keys)} sent, {above} more under a sent condition"
            lines.append(f"  {len(members):6d}  {kind}{sent}")

    lines.append(f"{len(prompts)} Talk To prompts in {len(all_rows)} bricks.")
    lines.append(f"whether a prompt is offered (its enable, start and outer usable conditions) reads {sum(len(m) for m in offer.values())} distinct inputs:")
    table(offer)
    lines.append(f"whether its actor is busy (its busy conditions) reads {sum(len(m) for m in busy.values())}:")
    table(busy)
    lines.append(f"the scenes named there wait for {sum(len(m) for m in behind.values())} more of their own:")
    table(behind, compare=False)
    lines.append(BUILT_IN + ".")

    shared = {member for found in (offer, busy) for kind in SHARED for member in found.get(kind, ())}
    latched = sum(1 for brick_id, member in shared if set_by_the_hero_only(bricks[brick_id], member))
    unwritten = sum(1 for brick_id, member in shared if not has_writer(bricks[brick_id], member))
    lines.append(f"of the {len(shared)} shared inputs: {latched} are only ever set by something 47 does (a pickup, a scan, walking in); "
                 f"{unwritten} have no writer in their own brick")
    lines.append("prompts by what their offer conditions read:")
    lines += [f"  {count:6d}  {text}" for count, text in buckets(prompts, lambda row: row["offer"])]
    lines.append("and with the actor's busy conditions:")
    lines += [f"  {count:6d}  {text}" for count, text in buckets(prompts, lambda row: set(row["offer"]) | set(row["busy"]))]
    outcome = sum(len(set().union(*same_outcome_groups(rows).values())) for rows in all_rows.values() if same_outcome_groups(rows))
    inputs = sum(len(group) for rows in all_rows.values() for group in same_input_groups(rows))
    lines.append(f"prompts that set what another prompt also sets (one action, several prompts): {outcome}")
    lines.append(f"prompts on one actor reading exactly the same inputs as another (alternatives of each other): {inputs}")
    lines.append(f"prompts authored to end for good once done ({ONE_SHOT}): {sum(1 for row in prompts if row['one_shot'])}")
    others = collections.Counter(kind[7:] for row in prompts for part in ("offer", "busy") for kind in row[part] if kind.startswith("other"))
    if others:
        lines.append("input types not sorted into a kind (prompts reading them): " + ", ".join(f"{name} {count}" for name, count in others.most_common(25)))
    return lines


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--game", required=True, help="the game folder (the one with Runtime in it)")
    parser.add_argument("--brick", action="append", default=[], type=lambda text: int(text, 16), help="a mission factory's resource id, hex")
    parser.add_argument("--all", action="store_true", help="every brick in the game that places a Talk To")
    parser.add_argument("--csv", help="write one line per prompt here")
    parser.add_argument("--watched", help="a protocol 47 host log with a `script list` reply (every entity it watches)")
    parser.add_argument("--gates", help="a protocol 49/50 host log with `host gate` lines (only gates that changed in that run)")
    parser.add_argument("--prompts", action="store_true", help="list every prompt")
    args = parser.parse_args(argv)
    if not args.all and not args.brick:
        parser.error("give --brick or --all")
    try:
        game = Game(args.game)
        pairs = game.talk_bricks() if args.all else [(brick, game.blueprint_of(brick)) for brick in args.brick]
    except ValueError as error:
        raise SystemExit(str(error))

    logs = {}
    if args.watched:
        logs["protocol 47 watches"] = keys_in_log(args.watched, r"#\d+ key (\d+) type [0-9a-f]+ shared '", 10)
    if args.gates:
        logs["protocol 49/50 changed in its run"] = keys_in_log(args.gates, r"host gate ([0-9a-f]{16}) = ", 16)
    told = {label: set() for label in logs}
    all_rows, bricks = {}, {}
    for number, (factory_id, blueprint_id) in enumerate(pairs, 1):
        try:
            blueprint, factory = Bin1(game.read(blueprint_id)), Bin1(game.read(factory_id))
            refs = game.entry(blueprint_id)[5]
            brick = Brick.load(blueprint, factory, lambda index: game.type_name(refs[index]) if 0 <= index < len(refs) else "unknown")
        except (ValueError, struct.error, IndexError, KeyError) as error:
            print(f"skipped {factory_id:016x}: {error}", file=sys.stderr)
            continue
        rows = analyse(brick)
        if rows:
            all_rows[factory_id], bricks[factory_id] = rows, brick
        for label, keys in logs.items():
            told[label].update((factory_id, member) for member, member_id in enumerate(brick.ids) if keys.intersection(value_keys(factory_id, member_id)))
        if args.all and number % 25 == 0:
            print(f"  read {number} of {len(pairs)} bricks", file=sys.stderr, flush=True)

    if args.all:
        print(f"{len(pairs)} bricks refer to a Talk To template; {len(all_rows)} place at least one prompt")
    if logs:
        print("(a build's keys are matched to members placed directly in the brick only)")
    for line in summarise(all_rows, bricks, told):
        print(line)

    if args.prompts or args.csv:
        def cell(kinds):
            return "; ".join(f"{kind} {len(members)}" for kind, members in sorted(kinds.items()))
        table = []
        for brick_id, rows in all_rows.items():
            brick = bricks[brick_id]
            for row in sorted(rows, key=lambda row: row["name"]):
                actor = brick.names[row["actor"]] if row["actor"] is not None else ""
                table.append((f"{brick_id:016x}", row["name"], actor, "yes" if row["one_shot"] else "", len(row["outcomes"]), cell(row["offer"]), cell(row["busy"])))
        if args.prompts:
            for line in table:
                print("  " + " | ".join(str(item) for item in line))
        if args.csv:
            with open(args.csv, "w", newline="", encoding="utf-8") as out:
                writer = csv.writer(out)
                writer.writerow(("brick", "prompt", "actor", "one-shot", "outcome targets", "offer inputs", "busy inputs"))
                writer.writerows(table)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
