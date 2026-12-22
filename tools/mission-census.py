"""What writes mission state, and how scenes are cast, counted from the game's own mission data.

Two questions docs/sync-design.md rests on, for one brick or for every brick in the game that
places a scene:

  Who causes each write?  Every input that writes a value or a state (a setter pin on the value,
  or any pin of a setter that names it) is followed back along its wires to what starts the
  signal: a scene, the player, an area trigger, an NPC's act or line, an NPC's life or death, a
  prop, a timer, a cutscene, a mission event, or another value or state changing. Things that
  only pass a signal on are walked through, and so are pins a member exposes for something
  inside it; a value worked out from others is followed to what it reads. If the wiring gives one kind of cause per writing input, a hook that only
  sees the entity and the pin can still tell whose write it is.

  How are scenes cast?  How many scenes write state through their outputs, and how many roles
  (participants) a scene has: with one, who runs a scene is who drives its NPC; with several,
  they have to agree. Two kinds of scene are counted, apart and together: one placed in a brick,
  and the one inside every Talk To (the template holds a scene with one role, the Talk To's
  actor, and 47). For each role: is its NPC placed in the brick, brought by a provider that can
  only bring one NPC, one of several a provider can bring, or not to be told from the brick.
  47 is not a role: a scene binds the player beside its roles (m_rHeroRole).

    uv run tools/mission-census.py --game "<game folder>" --brick 004f945201f83ab1
    uv run tools/mission-census.py --game "<game folder>" --all --csv census.csv
    uv run tools/mission-census.py --game "<game folder>" --all --catalogue

--catalogue checks the mission catalogue's rule (plugin/Src/CatalogueRules.h, check C6): of the
values each brick's story reads or sets, which the catalogue keeps and which it leaves out, by type.

Types are named by the game's own template and class names and sorted by those names, so the
counts depend on that naming: what could not be sorted is listed, never dropped. One brick at a
time: wires and references into other bricks are not followed, and a pin exposed with nothing
wired to it inside its brick is counted as such.
"""
import argparse
import collections
import csv
import os
import statistics
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from missiondata import BUSY_LIST, OFFER_LISTS, READS_THROUGH, WRITES, Game  # noqa: E402

SCENE_TEMPLATE_ID = 0x00BD25C96EAAC850   # DramaSituation (c_DramaSituation in plugin/Src/MissionGraph.h)
SCENE = "dramasituation"
# The two Talk To templates (c_TalkTo, c_TalkToLambic in plugin/Src/MissionGraph.h), both named as
# one type as tools/prompt-coverage.py does. Each instance holds one scene of its own: main()
# checks the installed game's templates against TALK_TO_SCENE before counting on it.
TALK_TO_TEMPLATE_IDS = (0x00C0E761C7C18EA7, 0x0091B55E6C41F785)
TALK_TO = "dramahelper_talkto"
TALK_TO_SCENE = (1, True)   # one role, and 47 bound
SCENE_KINDS = {SCENE: "placed", TALK_TO: "Talk To"}
HERO_ROLE = "m_rHeroRole"
# How a role's NPC is known from the brick, best first.
CAST = ("placed", "through a provider", "one of several", "not resolved")
PROVIDES = ("m_aWaypoints", "m_aProviders", "m_aActors", "m_rActor", "m_pActor", "m_rActorProvider")
WRITING_PINS = {"SetTrue", "SetFalse", "SetValue", "Toggle", "Increment", "Decrement"}
VALUES = ("valuebool", "valueint_", "valuefloat", "valuevector", "valuecolor", "zvaluebool", "zpersistentbool")
# A value type that takes what it holds from others (by reference or by working it out), or sets one.
WORKED_OUT = ("_set", "_get", "_operation", "_operation_signal", "_poll", "_changed", "_comparator", "_proxy", "_delayed",
              "_preserved", "_evaluation", "_entityproperty")
CAUSES = ("a scene", "the player", "an area trigger", "an NPC or a line", "an NPC's life or death", "a prop", "a timer", "a cutscene",
          "a mission event", "other state")
NO_DRIVER = "exposed, nothing wired in this brick"
PLAYER_WORDS = ("itemspawner", "pickup", "scan", "interaction", "activator", "setpiecehelper", "targetbyoutfit")
AREA_WORDS = ("volumetrigger", "distancetrigger", "lookattrigger", "areatrigger", "proximitytrigger", "listenerdistance")
LIFE_WORDS = ("death", "alivecondition", "pacif")
NPC_WORDS = ("actor", "npc", "behavior", "dialog", "rolelistener", "actstate", "speak")
EVENT_WORDS = ("objective", "gameevent", "contract", "exit_", "missionend")
WALK = 8  # steps back from a writing input before giving up


def is_value(name):
    """A type that holds a value something sets, not one that works it out from others."""
    return name.startswith(VALUES) and not name.endswith(WORKED_OUT)


def is_worked_out(name):
    return name.startswith(VALUES) and name.endswith(WORKED_OUT)


def is_holder(name):
    return name == "state" or is_value(name)


def is_setter(name):
    return name.endswith("_set") or name == "statecontrol" or name.endswith("controlproxy")


def cause_of(name):
    """The kind of cause a member of this type is, or None for one that passes a signal on."""
    if name == "dramahelper_talkto" or "dialogueoptions" in name:
        return "the player"
    if name.startswith("drama"):
        return "a scene"
    if is_holder(name):
        return "other state"
    if "sequence" in name or "cutscene" in name:
        return "a cutscene"
    if any(word in name for word in EVENT_WORDS):
        return "a mission event"
    if any(word in name for word in LIFE_WORDS):
        return "an NPC's life or death"
    if name.startswith("herospawn"):
        return "a mission event"
    if any(word in name for word in PLAYER_WORDS) or name.startswith(("hero", "zhero")):
        return "the player"
    if any(word in name for word in AREA_WORDS):
        return "an area trigger"
    if name.split("_")[0] == "setpiece":
        return "a prop"
    if name.startswith(("timer", "zrand")) or "random" in name:
        return "a timer"
    if name.split("_")[0] == "act" or name == "conversation" or any(word in name for word in NPC_WORDS):
        return "an NPC or a line"
    return None


def signal_causes(brick, source, pin, depth=0, seen=None):
    """{(kind, member)}: what can make this member signal that output pin."""
    seen = set() if seen is None else seen
    if (source, pin) in seen:
        return set()
    seen.add((source, pin))
    name = brick.types[source]
    kind = cause_of(name)
    if kind:
        return {(kind, source)}
    if depth >= WALK:
        return {("not sorted: " + name, source)}
    found = set()
    inside = brick.outputs_from.get((source, pin))
    if inside:
        # A pin this member exposes for something inside it: that is where the signal comes from.
        for member, member_pin in inside:
            found |= signal_causes(brick, member, member_pin, depth + 1, seen)
        return found
    # It passes on, or works out, what reaches it: anything wired to it can be behind its output.
    for other, _, other_pin, _ in brick.incoming[source]:
        found |= signal_causes(brick, other, other_pin, depth + 1, seen)
    for (member, _), exposers in brick.inputs_through.items():
        if member == source:
            for exposer, exposed in exposers:
                found |= input_causes(brick, exposer, exposed, depth + 1, seen)
    if not found:
        # Nothing triggers it by wire, so it signals when what it reads (by reference) moves.
        # Where a wire does trigger it (a poll), that trigger is the cause and what it reads is
        # only the value it passes on.
        for prop, read in brick.refs[source]:
            if prop in READS_THROUGH:
                found |= signal_causes(brick, read, "", depth + 1, seen)
    if not found:
        derived = is_worked_out(name) or name in ("state_get", "enableconditions", "zinvertedcondition")
        found = {("other state" if derived else "not sorted: " + name, source)}
    return found


def input_causes(brick, member, pin, depth=0, seen=None):
    """{(kind, member)}: what can signal this input pin of this member."""
    seen = set() if seen is None else seen
    found = set()
    for other, _, other_pin, in_pin in brick.incoming[member]:
        if in_pin == pin:
            found |= signal_causes(brick, other, other_pin, depth + 1, seen)
    for exposer, exposed in brick.inputs_through.get((member, pin), ()):
        behind = input_causes(brick, exposer, exposed, depth + 1, seen)
        found |= behind or {(NO_DRIVER, exposer)}
    return found


def writing_inputs(brick):
    """{(member, input pin): {(kind, member)}} for every input that writes a value or state."""
    exposed = collections.defaultdict(set)
    for inside, pin in brick.inputs_through:
        exposed[inside].add(pin)
    inputs = {}
    for member, name in enumerate(brick.types):
        setter = is_setter(name)
        if not setter and not is_holder(name):
            continue
        for pin in {pin for _, _, _, pin in brick.incoming[member]} | exposed[member]:
            if setter or pin in WRITING_PINS:
                inputs[(member, pin)] = input_causes(brick, member, pin)
    return inputs


def kinds_of(causes):
    return {kind for kind, _ in causes}


def holder_causes(brick, inputs):
    """{holder: kinds of cause of everything that writes it}: its own pins, its setters, its state machine."""
    found = {member: set() for member, name in enumerate(brick.types) if is_holder(name)}
    for (member, _), causes in inputs.items():
        if member in found:
            found[member] |= kinds_of(causes)
        else:
            for prop, target in brick.refs[member]:
                if (prop in WRITES or prop == "states") and target in found:
                    found[target] |= kinds_of(causes)
    return found


def scene_writes(brick, scene, depth=0, seen=None):
    """The values and states a scene's own outputs reach, through setters and what passes signals on."""
    seen = set() if seen is None else seen
    found = set()
    for _, sink, _, pin in brick.outgoing[scene]:
        if sink in seen:
            continue
        seen.add(sink)
        name = brick.types[sink]
        if is_holder(name):
            if pin in WRITING_PINS:
                found.add(sink)
        elif is_setter(name):
            found |= {target for prop, target in brick.refs[sink] if prop in WRITES or prop == "states"} or {sink}
        elif cause_of(name) is None and depth < 3:
            found |= scene_writes(brick, sink, depth + 1, seen)
    return found


def is_npc(name):
    return "actor" in name and "provider" not in name


def provided(brick, provider, seen=None):
    """(the NPCs placed in this brick that a provider can bring, whether those are all it can bring).

    A provider names NPCs by its waypoints, by a list of NPCs, or by other providers. A waypoint
    is an act, and the act names who plays it: usually a role of that NPC's own scene, whose
    provider is followed in turn. One that names none of those (it picks by keyword, or sits in
    another brick) can bring NPCs the brick does not say.
    """
    seen = set() if seen is None else seen
    if is_npc(brick.types[provider]):
        return {provider}, True
    if provider in seen:
        return set(), False
    seen.add(provider)
    named = [target for prop, target in brick.refs[provider] if prop in PROVIDES]
    found, complete = set(), bool(named) and not any(prop in PROVIDES for prop in brick.outside[provider])
    for target in named:
        npcs, whole = provided(brick, target, seen)
        found |= npcs
        complete = complete and whole
    return found, complete


def scene_cast(brick, scene):
    """One entry of CAST per role of a scene: how its NPC is known from the brick.

    A role is one NPC taking part; 47 is not a role (see binds_hero). A Talk To has one role, its actor.
    """
    if brick.types[scene] == TALK_TO:
        roles = [[target for prop, target in brick.refs[scene] if prop == "m_pActor"]]
    else:
        roles = [[target for prop, target in brick.refs[role] if prop == "m_rActorProvider"]
                 for prop, role in brick.refs[scene] if prop == "m_aRoles"]
        roles += [[] for prop in brick.outside[scene] if prop == "m_aRoles"]
    cast = []
    for providers in roles:
        if not providers:
            cast.append("not resolved")
        elif is_npc(brick.types[providers[0]]):
            cast.append("placed")
        else:
            npcs, complete = provided(brick, providers[0])
            cast.append("not resolved" if not npcs or not complete else "through a provider" if len(npcs) == 1 else "one of several")
    return cast


def scene_roles(brick, scene):
    """(roles, how many of them bind an NPC placed in this brick) for a scene."""
    cast = scene_cast(brick, scene)
    return len(cast), cast.count("placed")


def binds_hero(brick, scene):
    """Whether a scene binds the player: every Talk To does, a placed scene by its hero role."""
    return brick.types[scene] == TALK_TO or HERO_ROLE in brick.outside[scene] or any(prop == HERO_ROLE for prop, _ in brick.refs[scene])


def scenes_inside(brick):
    """(roles, whether 47 is bound) of each scene placed in a brick: for a template, the scenes every instance of it holds."""
    return [(len(scene_cast(brick, scene)), binds_hero(brick, scene)) for scene, name in enumerate(brick.types) if name == SCENE]


def scene_tags(brick, scene):
    """What a scene is counted under."""
    cast, hero, writes = scene_cast(brick, scene), binds_hero(brick, scene), bool(scene_writes(brick, scene))
    tags = ["no roles" if not cast else "one role" if len(cast) == 1 else "several roles"]
    if writes:
        tags.append("write state")
    if hero:
        tags.append("bind the hero")
        if not cast:
            tags.append("bind only the hero")
        if writes:
            tags += ["bind the hero, write state"] + (["bind only the hero, write state"] if not cast else [])
    elif len(cast) == 1:
        tags.append("one NPC and no hero")
    if cast:
        tags.append("cast " + max(cast, key=CAST.index))
    return tags, cast


# --- the mission catalogue's rule (docs/sync-design.md, check C6) --------------------------------

# The run-time catalogue (plugin/Src/CatalogueRules.h) takes a brick's own state holders and those
# inside value templates placed in it: a value template keeps a value of its own and is told by its
# root entity's name. This is the same rule, by the names this tool uses.
def kept_by_catalogue(name):
    """Whether the run-time catalogue keeps a member of this type as mission state (CatalogueRules.h).
    Floats are left out: no scene's or Talk To's condition refers to one. So is what a profile keeps
    between playthroughs (persistent bools): it is one player's own."""
    if name == "state":
        return True
    if not name.startswith(("state_", "valuebool", "valueint", "zvaluebool", "zvalueint", "zstateentity", "zhm5valueentity_")):
        return False
    return "interpolator" not in name and "float" not in name and not name.endswith(WORKED_OUT)


# What only reports a game's own player, sound, camera or effects (CatalogueRules.h, IsLocalWriter).
LOCAL_WRITERS = {
    "zaieventemitterentity", "zaudioevententity", "zcurveevaluator", "zfloatrangecomparatorentity", "zherosensorconditionentity",
    "zherostateconditionentity", "zhm5hmstatesoundcontroller", "zhm5instinctsoundcontroller", "zhm5trespasssoundcontroller",
    "zmenusoundcontrollerentity", "zparticleemitterboxentity", "zparticleemitterpointentity", "zplayerinvegetationqueryentity",
    "zrangetestentity", "zsoundambienceinsideoutsideswitch", "zsoundambiencetrigger", "ztriggerswitchentity", "zuioptioncondition",
    "zwaveformgeneratorentity", "zweaponsoundcontroller"}


def only_local_writers(brick, member):
    """Something in the brick writes it, and nothing but this game's own player or sound does."""
    writers = {brick.types[source] for source, sink, _, _ in brick.links if sink == member}
    return bool(writers) and writers <= LOCAL_WRITERS


def story_values(brick):
    """The members a brick's story reads or sets: what its scenes' and Talk Tos' conditions finally read
    (through conditions, getters and operations), and what their outputs set."""
    found = collections.defaultdict(set)
    for member, name in enumerate(brick.types):
        if name not in (SCENE, TALK_TO):
            continue
        stack, seen = [t for prop, t in brick.refs[member] if prop in OFFER_LISTS + (BUSY_LIST,)], set()
        while stack:
            leaf = stack.pop()
            if leaf in seen:
                continue
            seen.add(leaf)
            further = [t for prop, t in brick.refs[leaf] if prop in READS_THROUGH]
            if is_holder(brick.types[leaf]) or not further:
                if brick.types[leaf].startswith(("valuebool", "valueint", "valuefloat", "state", "zvalue", "zstate", "persistentbool")):
                    found[leaf].add("read")
            else:
                stack += further
        for target in scene_writes(brick, member):
            found[target].add("set")
    return found


def catalogue_check(brick):
    """Per kind of type: how many of the members the story reads or sets the catalogue keeps or leaves out."""
    kept, left = collections.Counter(), collections.Counter()
    for member in story_values(brick):
        name = brick.types[member]
        # A state counts through its machine, which is sent as one value: which of its states is current.
        in_machine = any(prop == "states" and brick.types[owner] == "statecontrol" for prop, owner in brick.referenced_by[member])
        if only_local_writers(brick, member):
            left[name + ", written by one game's own player or sound"] += 1
            continue
        (kept if in_machine or kept_by_catalogue(name) else left)[name] += 1
    return kept, left


def census(brick):
    """One brick's counts, and the types behind inputs that could not be sorted."""
    inputs = writing_inputs(brick)
    holders = holder_causes(brick, inputs)
    row = collections.Counter()
    row["values"] = sum(1 for name in brick.types if is_value(name))
    row["states"] = sum(1 for name in brick.types if name == "state")
    row["worked-out value entities"] = sum(1 for name in brick.types if is_worked_out(name))
    row["writing inputs"] = len(inputs)
    unsorted = collections.Counter()
    for causes in inputs.values():
        kinds = kinds_of(causes)
        known = {kind for kind in kinds if kind in CAUSES}
        for kind in kinds:
            if kind.startswith("not sorted: "):
                unsorted[kind[12:]] += 1
        if not kinds:
            row["inputs: nothing wired"] += 1
        elif kinds == {NO_DRIVER}:
            row["inputs: " + NO_DRIVER] += 1
        elif len(known) > 1:
            row["inputs: several kinds"] += 1
        elif known and kinds != known:
            row["inputs: one kind and something not sorted"] += 1
        elif known:
            kind = next(iter(known))
            row["inputs: " + kind] += 1
            if kind == "a scene" and len({member for _, member in causes}) > 1:
                row["inputs: a scene, more than one"] += 1
        else:
            row["inputs: not sorted"] += 1
    for kinds in holders.values():
        known = {kind for kind in kinds if kind in CAUSES}
        if not kinds:
            row["holders: no writer in this brick"] += 1
        elif kinds == {"other state"}:
            row["holders: written only by other state"] += 1
        elif len(known) > 1:
            row["holders: several kinds of cause"] += 1
    for scene, name in enumerate(brick.types):
        if name not in SCENE_KINDS:
            continue
        tags, cast = scene_tags(brick, scene)
        for scenes in ("scenes", SCENE_KINDS[name] + " scenes"):
            row[scenes] += 1
            for tag in tags:
                row[scenes + ": " + tag] += 1
        row["roles"] += len(cast)
        for how in cast:
            row["roles: " + ROLE_COLUMN.get(how, how)] += 1
    return row, unsorted


ROLE_COLUMN = {"placed": "bind an NPC in the brick"}
SCENE_TAGS = ("write state", "one role", "several roles", "no roles", "one NPC and no hero", "bind the hero", "bind the hero, write state",
              "bind only the hero", "bind only the hero, write state") + tuple("cast " + how for how in CAST)
SCENE_COLUMNS = tuple(scenes + tag for scenes in ("scenes", "placed scenes", "Talk To scenes") for tag in ("",) + tuple(": " + tag for tag in SCENE_TAGS))
INPUT_COLUMNS = tuple("inputs: " + cause for cause in CAUSES) + (
    "inputs: one kind and something not sorted", "inputs: several kinds", "inputs: not sorted", "inputs: " + NO_DRIVER,
    "inputs: nothing wired", "inputs: a scene, more than one")
COLUMNS = ("values", "states", "worked-out value entities", "holders: written only by other state", "holders: several kinds of cause",
           "holders: no writer in this brick", "writing inputs") + INPUT_COLUMNS + SCENE_COLUMNS + (
    "roles",) + tuple("roles: " + ROLE_COLUMN.get(how, how) for how in CAST)


def one_cause(row, with_state=True):
    return sum(row["inputs: " + cause] for cause in CAUSES if with_state or cause != "other state")


def report(total, unsorted, rows):
    """The totals as text lines. rows: each brick's counts, for the spread."""
    def share(part, whole):
        return f"{100.0 * part / whole:.1f}%" if whole else "-"
    inputs, scenes, holders = total["writing inputs"], total["scenes"], total["values"] + total["states"]
    cast = total["scenes: one role"] + total["scenes: several roles"]
    lines = [f"{len(rows)} brick{'' if len(rows) == 1 else 's'} with a scene or a value: {total['values']} values, {total['states']} states, "
             f"{inputs} writing inputs, {scenes} scenes.",
             f"({total['worked-out value entities']} more entities work a value out from others or pass one on; they are not counted as state.)",
             "who causes a writing input:"]
    lines += [f"  {total['inputs: ' + cause]:7d}  {cause}" for cause in CAUSES]
    lines += [f"  {total['inputs: one kind and something not sorted']:7d}  one of those, and something not sorted",
              f"  {total['inputs: several kinds']:7d}  several kinds",
              f"  {total['inputs: not sorted']:7d}  not sorted",
              f"  {total['inputs: ' + NO_DRIVER]:7d}  {NO_DRIVER}",
              f"  {total['inputs: nothing wired']:7d}  nothing wired",
              f"one kind of cause: {one_cause(total)} of {inputs} ({share(one_cause(total), inputs)}); "
              f"one kind that is not other state: {one_cause(total, False)} ({share(one_cause(total, False), inputs)})",
              f"scene-caused inputs that more than one scene can signal: {total['inputs: a scene, more than one']} of {total['inputs: a scene']}"]
    shares = [100.0 * one_cause(row) / row["writing inputs"] for row in rows if row["writing inputs"] >= 50]
    if len(shares) > 1:
        lines.append(f"per brick with 50 inputs or more ({len(shares)}): median {statistics.median(shares):.1f}% of one kind, "
                     f"lowest {min(shares):.1f}%, highest {max(shares):.1f}%")
    lines += ["values and states:",
              f"  {total['holders: written only by other state']:7d}  written only by other state changing ({share(total['holders: written only by other state'], holders)})",
              f"  {total['holders: several kinds of cause']:7d}  written by several kinds of cause ({share(total['holders: several kinds of cause'], holders)})",
              f"  {total['holders: no writer in this brick']:7d}  with no writer in their own brick ({share(total['holders: no writer in this brick'], holders)})",
              f"{scenes} scenes: {total['placed scenes']} placed in a brick, {total['Talk To scenes']} inside a Talk To",
              "  scenes that | all | placed | Talk To"]
    for tag, text in (("write state", "write state through their own outputs"),
                      ("one role", "have one role (one NPC taking part)"), ("several roles", "have several roles"), ("no roles", "have no roles"),
                      ("one NPC and no hero", "have one role and do not bind the hero"),
                      ("bind the hero", "bind the hero (47)"), ("bind the hero, write state", "bind the hero, and write state"),
                      ("bind only the hero", "bind only the hero (no roles)"), ("bind only the hero, write state", "bind only the hero, and write state"),
                      ("cast placed", "cast known: every role an NPC placed in the brick"),
                      ("cast through a provider", "cast known: every role one NPC, some through a provider"),
                      ("cast one of several", "cast narrowed: some role one of several NPCs a provider names"),
                      ("cast not resolved", "cast not known: some role not resolved from the brick")):
        lines.append(f"  {text} | {total['scenes: ' + tag]:5d} | {total['placed scenes: ' + tag]:6d} | {total['Talk To scenes: ' + tag]:7d}")
    roles = total["roles"]
    lines += [f"share of all scenes that write state: {share(total['scenes: write state'], scenes)}; of placed scenes: "
              f"{share(total['placed scenes: write state'], total['placed scenes'])}",
              f"of the scenes with roles, one role: {total['scenes: one role']} of {cast} ({share(total['scenes: one role'], cast)}); "
              f"of the placed ones: {total['placed scenes: one role']} of {total['placed scenes: one role'] + total['placed scenes: several roles']} "
              f"({share(total['placed scenes: one role'], total['placed scenes: one role'] + total['placed scenes: several roles'])})",
              f"one role and the hero not bound (who runs the scene is who drives its NPC): {total['scenes: one NPC and no hero']} of {scenes} "
              f"({share(total['scenes: one NPC and no hero'], scenes)})",
              f"roles: {roles}; an NPC placed in the brick {total['roles: bind an NPC in the brick']} ({share(total['roles: bind an NPC in the brick'], roles)}), "
              f"one NPC through a provider {total['roles: through a provider']} ({share(total['roles: through a provider'], roles)}), "
              f"one of several NPCs {total['roles: one of several']} ({share(total['roles: one of several'], roles)}), "
              f"not resolved from the brick {total['roles: not resolved']} ({share(total['roles: not resolved'], roles)})"]
    if unsorted:
        lines.append("types behind writing inputs that were not sorted: " + ", ".join(f"{name} {count}" for name, count in unsorted.most_common(20)))
    return lines


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--game", required=True, help="the game folder (the one with Runtime in it)")
    parser.add_argument("--brick", action="append", default=[], type=lambda text: int(text, 16), help="a mission factory's resource id, hex")
    parser.add_argument("--all", action="store_true", help="every brick in the game whose blueprint refers to the scene template or a Talk To")
    parser.add_argument("--csv", help="write one line per brick here")
    parser.add_argument("--largest", type=int, default=0, help="also list this many bricks, largest by scenes")
    parser.add_argument("--catalogue", action="store_true",
                        help="check the mission catalogue's rule (check C6): which values the story reads or sets it keeps")
    args = parser.parse_args(argv)
    if not args.all and not args.brick:
        parser.error("give --brick or --all")
    try:
        game = Game(args.game, {resource: TALK_TO for resource in TALK_TO_TEMPLATE_IDS})
        pairs = (game.bricks_using((SCENE_TEMPLATE_ID,) + TALK_TO_TEMPLATE_IDS) if args.all
                 else [(brick, game.blueprint_of(brick)) for brick in args.brick])
        # A Talk To is counted as one scene with one role and 47: hold the game's own templates to that.
        for template in TALK_TO_TEMPLATE_IDS:
            if template in game.where:
                inside = [scenes_inside(game.load_brick(factory, template)) for factory in game.factories_of(template)]
                if not inside or any(scenes != [TALK_TO_SCENE] for scenes in inside):
                    raise ValueError(f"the Talk To template {template:016x} does not hold one scene with one role and 47: {inside}")
    except ValueError as error:
        raise SystemExit(str(error))

    total, unsorted, rows, skipped = collections.Counter(), collections.Counter(), [], 0
    kept_all, left_all, left_where = collections.Counter(), collections.Counter(), collections.defaultdict(set)
    for number, (factory_id, blueprint_id) in enumerate(pairs, 1):
        try:
            brick = game.load_brick(factory_id, blueprint_id)
        except (ValueError, struct.error, IndexError, KeyError) as error:
            print(f"skipped {factory_id:016x}: {error}", file=sys.stderr)
            skipped += 1
            continue
        if args.catalogue:
            kept, left = catalogue_check(brick)
            kept_all.update(kept)
            left_all.update(left)
            for name in left:
                left_where[name].add(factory_id)
        row, unknown = census(brick)
        if row["scenes"] or row["values"] or row["states"]:
            hint = next((name for name in brick.names if name.startswith("Scenario_")), "")
            rows.append((factory_id, hint, len(brick.names), row))
            total.update(row)
            unsorted.update(unknown)
        if args.all and number % 50 == 0:
            print(f"  read {number} of {len(pairs)} bricks", file=sys.stderr, flush=True)

    if args.all:
        print(f"{len(pairs)} bricks refer to the scene template or a Talk To; {skipped} could not be read")
    for line in report(total, unsorted, [row for _, _, _, row in rows]):
        print(line)
    if args.catalogue:
        print(f"the mission catalogue keeps {sum(kept_all.values())} of {sum(kept_all.values()) + sum(left_all.values())} values the story reads or sets")
        print("  kept, by type: " + ", ".join(f"{name} {count}" for name, count in kept_all.most_common()))
        print("  left out, by type (the bricks with each):")
        for name, count in left_all.most_common():
            print(f"    {count:5d} {name}  ({len(left_where[name])} bricks, e.g. {min(left_where[name]):016x})")
    if args.largest:
        print("largest bricks: id, name hint, scenes, one role / several / none, writing inputs, of one kind, not other state")
        for factory_id, hint, _, row in sorted(rows, key=lambda item: -item[3]["scenes"])[:args.largest]:
            print(f"  {factory_id:016x} {hint[:24]:24s} {row['scenes']:5d}  {row['scenes: one role']:5d} /{row['scenes: several roles']:4d} /{row['scenes: no roles']:5d}"
                  f"  {row['writing inputs']:6d} {one_cause(row):6d} {one_cause(row, False):6d}")
    if args.csv:
        with open(args.csv, "w", newline="", encoding="utf-8") as out:
            writer = csv.writer(out)
            writer.writerow(("brick", "name hint", "members") + COLUMNS)
            for factory_id, hint, members, row in rows:
                writer.writerow((f"{factory_id:016x}", hint, members) + tuple(row[column] for column in COLUMNS))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
