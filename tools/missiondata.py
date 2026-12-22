"""Reading an installed game's mission data: its archives, and a brick's blueprint and factory.

Nothing is written and nothing is extracted to disk. tools/prompt-coverage.py and
tools/mission-census.py are built on this.
"""
import collections
import glob
import os
import re
import struct
import zlib

MASK = (1 << 64) - 1
GOLDEN, PRIME = 0x9E3779B97F4A7C15, 0x100000001B3   # what the mod mixes its keys with
XOR = bytes([0xDC, 0x45, 0xA6, 0x9C, 0xD3, 0x72, 0x4C, 0xAB])
# The entity-reference properties a brick is read for: a prompt's condition lists (the Talk To
# template's property aliases), what a condition reads another value through, what a setter
# writes, and how a scene names its cast: its roles, the NPC or provider behind each role, the NPCs
# a provider can bring, and 47's own place in it (m_rHeroRole, beside the roles).
OFFER_LISTS = ("m_aEnableConditions", "m_aStartConditions", "m_aOuterUsableConditions")
BUSY_LIST = "BusyConditions"
ONE_SHOT = "m_bTerminateOnDone"
READS_THROUGH = ("m_aValues", "m_rState", "m_rCondition", "m_rValue", "m_rValueEntity")
WRITES = ("m_rValueEntity", "m_aValueEntities", "m_rState")
PROPERTY_NAMES = OFFER_LISTS + (BUSY_LIST,) + READS_THROUGH + (
    "m_aValueEntities", "m_pActor", "m_rActor", "m_eidParent", "m_aRoles", "m_rActorProvider", "m_aWaypoints",
    "m_aProviders", "m_aActors", "m_rHeroRole")
# Properties whose names aren't known, by their id: the characters a volume trigger tests, and the
# states of a state machine.
UNNAMED_PROPERTIES = {0x68837771: "characters", 0x7CFD2085: "states"}


# --- the game's archives (RPKG) -----------------------------------------------------------------

def member_key(parent_key, member_id):
    """The key of a template's member, from the key of its placement (Hop in plugin/Src/SceneKeys.h)."""
    return ((parent_key ^ member_id) * PRIME + GOLDEN) & MASK


def entity_key(brick_id, member_id):
    """The key both games' mod names an entity placed directly in a brick by (plugin/Src/SceneKeys.h)."""
    return member_key((brick_id * GOLDEN) & MASK | 1, member_id)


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

    def __init__(self, folder, names=None):
        """names: resource id -> the type name to use for it, where a template's own name won't do."""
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
        self.names = dict(names or {})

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
            if resource in self.names and resource in self.where:
                name = self.names[resource]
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
                elif kind == "ASEB" and self.entry(resource)[5]:
                    # An entity with aspects added to it: what it is, is its first reference.
                    self.type_names[resource] = kind   # (a reference back to itself ends here)
                    name = self.type_name(self.entry(resource)[5][0])
                else:
                    name = kind
            self.type_names[resource] = name.lower()
        return self.type_names[resource]

    def factories_of(self, blueprint_id):
        """The factories made from that blueprint (a template has one)."""
        found = []
        for resource, archive in sorted(self.where.items()):
            entry = archive.entries[resource]
            if entry[3] == "TEMP" and blueprint_id in entry[5]:
                try:
                    if self.blueprint_of(resource) == blueprint_id:
                        found.append(resource)
                except (ValueError, struct.error, IndexError):
                    continue
        return found

    def bricks_using(self, templates):
        """(factory, blueprint) of every brick whose blueprint refers to one of those templates.

        A blueprint can have several factories (variants of one brick): each is its own brick.
        """
        templates = set(templates)
        if not any(resource in self.where for resource in templates):
            raise ValueError("this game has none of those templates where they are expected")
        users = {r for r, a in self.where.items() if a.entries[r][3] == "TBLU" and not templates.isdisjoint(a.entries[r][5])}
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

    def inner_ids(self, blueprint_id, wanted):
        """type name -> the ids of its template's own members, for the templates a brick places that wanted(name) picks."""
        found = {}
        for resource in self.entry(blueprint_id)[5]:
            if resource in self.where and self.entry(resource)[3] == "TBLU" and wanted(self.type_name(resource)):
                template = Bin1(self.read(resource))
                found[self.type_name(resource)] = [template.read("Q", at + 0x28)[0] for at in template.array(8, 168)]
        return found

    def load_brick(self, factory_id, blueprint_id):
        """The brick of that factory and blueprint, its members' types named."""
        refs = self.entry(blueprint_id)[5]
        return Brick.load(Bin1(self.read(blueprint_id)), Bin1(self.read(factory_id)),
                          lambda index: self.type_name(refs[index]) if 0 <= index < len(refs) else "unknown")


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

    def __init__(self, names, types, ids=None, refs=None, links=None, exposed_inputs=None, exposed_outputs=None, outside=None):
        self.names, self.types = names, types
        self.ids = ids or list(range(1, len(names) + 1))
        self.refs = collections.defaultdict(list, refs or {})   # member -> [(property, member)]
        # member -> [property]: references that are set and lead out of this brick (into another
        # brick, or to an entity one exposes), one entry each. What they name is not followed.
        self.outside = collections.defaultdict(list, outside or {})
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
        # A member can expose a pin of something inside it (pin forwardings).
        # exposed_inputs: (the exposing member, its pin, the member inside, that member's input pin).
        # exposed_outputs: (the member inside, its output pin, the exposing member, its pin).
        self.inputs_through = collections.defaultdict(list)    # (inside, input pin) -> [(exposer, pin)]
        self.outputs_from = collections.defaultdict(list)      # (exposer, pin) -> [(inside, output pin)]
        for exposer, pin, inside, inside_pin in exposed_inputs or []:
            self.inputs_through[(inside, inside_pin)].append((exposer, pin))
        for inside, inside_pin, exposer, pin in exposed_outputs or []:
            self.outputs_from[(exposer, pin)].append((inside, inside_pin))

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

        def leaves(at):
            """Set, and not a member of this brick (an unset reference is -1, -1)."""
            return target(at) is None and factory.read("ii", at + 8) != (-1, -1)

        refs, outside = {}, {}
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
                        elif leaves(ref):
                            outside.setdefault(member, []).append(name)
            if found:
                refs[member] = found
        links = []
        for at in blueprint.array(0x38, 56):
            source, sink = blueprint.read("ii", at)
            if 0 <= source < count and 0 <= sink < count:
                links.append((source, sink, blueprint.string(at + 8), blueprint.string(at + 24)))
        def forwardings(offset):
            found = []
            for at in blueprint.array(offset, 56):
                source, sink = blueprint.read("ii", at)
                if 0 <= source < count and 0 <= sink < count:
                    found.append((source, blueprint.string(at + 8), sink, blueprint.string(at + 24)))
            return found
        brick = cls(names, types, ids, refs, links, forwardings(0x50), forwardings(0x68), outside)
        brick.one_shot = flags
        return brick


