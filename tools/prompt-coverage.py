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
import os
import re
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from missiondata import (  # noqa: E402
    BUSY_LIST, MASK, OFFER_LISTS, ONE_SHOT, READS_THROUGH, Bin1, Brick, Game, lz4_block)

TALK_TEMPLATE = "dramahelper_talkto"
# The two Talk To templates, as plugin/Src/MissionGraph.h knows them (c_TalkTo, c_TalkToLambic). A
# resource id is a hash of the resource's path: the same in every game build. Both count as a
# Talk To, whatever their root entity is called.
TALK_TEMPLATE_IDS = (0x00C0E761C7C18EA7, 0x0091B55E6C41F785)
SETTER_PINS = {"SetTrue", "SetFalse", "SetValue", "SetCurrent", "Toggle"}
SHARED = ("shared value", "shared state")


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
        game = Game(args.game, {resource: TALK_TEMPLATE for resource in TALK_TEMPLATE_IDS})
        pairs = game.bricks_using(TALK_TEMPLATE_IDS) if args.all else [(brick, game.blueprint_of(brick)) for brick in args.brick]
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
            brick = game.load_brick(factory_id, blueprint_id)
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
