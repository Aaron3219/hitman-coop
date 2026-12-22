"""What a paired run shows, from the two players' logs.

    uv run tools/paired-report.py <host's run> <guest's run>
    uv run tools/paired-report.py <host's run> <guest's run> --escort 21:03:10 21:05:40
    uv run tools/paired-report.py <host's run> <guest's run> --game "<game folder>"

A run is a zip or folder the kit saved, or a HitmanCoop.log. NPC agreement and hand-over times come from
the ten-second lines both games write, mission values from the guest's lines about them.

--escort takes the guest's clock at the start and the end of the escort and says whether E5 counts: whether
the host's game drove the butler (or --npc) all the time in between. --game reads the names of the values
that differed from the game's mission data (up to a minute)."""
import argparse
import collections
import os
import re
import struct
import sys
import zipfile

LOG_LINE = re.compile(r"\d{4}-\d\d-\d\d \d\d:\d\d:\d\d")
TIME = re.compile(r"(\d\d):(\d\d):(\d\d)(?:\.(\d+))?")
CHECK = re.compile(r"sync check: (\d+) NPCs in both games: (\d+) in the same place, (\d+) 1-5 m apart, (\d+) over 5 m; "
                   r"(\d+) only in the partner's game, (\d+) only in ours, (\d+) alive in one")
HANDS = re.compile(r"\| (\d+) changed hands,")
DRIFT = re.compile(r"puppet drift avg ([\d.]+) m, max ([\d.]+) m")
FIRST = re.compile(r"first data after (\d+) hand-overs avg ([\d.]+) s, max ([\d.]+) s")
DIFFERS = re.compile(r"\bdiffers: ([0-9a-f]{16}) here (.*?), host (.*?) \(for")
EQUAL = re.compile(r"\bequal again: ([0-9a-f]{16})")
TOTALS = re.compile(r"(mission sync: \d+ keys.*|values compared: \d+ keys in .*)")
LEFT_OUT = re.compile(r"\d+ of the mission's \d+ parts left out.*")
REFUSED = re.compile(r"\| act \d+, [0-9a-f]{16} pin [0-9a-f]{8}: refused")
OFFERED = re.compile(r"\| the partner's [0-9a-f]{16} went from -?\d+ to -?\d+: (taken|not taken)\b")
# The templates a mission brick is known by: the scene and the two Talk Tos (tools/mission-census.py).
SCENE_TEMPLATES = (0x00BD25C96EAAC850, 0x00C0E761C7C18EA7, 0x0091B55E6C41F785)
HOLDER_TEMPLATES = ("state", "value", "persistent")
PARTIAL = "(part of the check was lost)"  # every NPC of the lost part counts as only in one game
PUPPET = re.compile(r"\b([0-9a-f]{16}) is a puppet of the partner's game now")
OWN_AI = re.compile(r"\b([0-9a-f]{16}) runs its own AI again: (.*)")
APART = "no longer together in a mission"
TOGETHER = "together in the mission (epoch"
BUTLER = "031d7b88f0c24755"  # Dartmoor's, who walks the players in
DAY = 86400.0


def seconds(line):
    """The line's time of day in seconds, or None."""
    m = TIME.search(line[:40])
    if not m:
        return None
    return int(m[1]) * 3600 + int(m[2]) * 60 + int(m[3]) + float("0." + (m[4] or "0"))


def timed(lines):
    """Every line with its time in seconds since the first day of the log, None before the first time."""
    at, days = None, 0.0
    for line in lines:
        t = seconds(line)
        if t is not None:
            if at is not None and t + days < at - DAY / 2:
                days += DAY  # past midnight
            at = t + days
        yield at, line


def read(lines):
    """One game's log as numbers."""
    r = {"mode": "", "build": "", "previous": False, "npcs": [0] * 7, "checks": 0, "partial": 0, "hands": 0, "unnamed": False, "left_out": "", "drift_max": 0.0, "drift": [], "first": [0, 0.0, 0.0],
         "totals": [], "values": collections.OrderedDict(), "refused": 0, "taken": 0, "not taken": 0, "warnings": 0, "span": 0.0, "together": 0.0}
    began = at = since = None  # since: together in the mission
    totals = ""  # the last count of the sync run the line belongs to

    def end_of_run():
        """A restart starts every value and every count afresh."""
        nonlocal totals, since
        if since is not None:
            r["together"] += at - since
        since = None
        if totals:
            r["totals"].append(totals)
        totals = ""
        for v in r["values"].values():
            if v["since"] is not None:
                v["for"] += at - v["since"]
                v.update(since=None, still=v["still"] + 1)

    for at, line in timed(lines):
        began = at if began is None else began
        if m := CHECK.search(line):
            r["checks"] += 1
            found = [int(n) for n in m.groups()]
            if PARTIAL in line:
                r["partial"] += 1
                found[4] = found[5] = 0
            r["npcs"] = [a + b for a, b in zip(r["npcs"], found)]
        if m := HANDS.search(line):
            r["hands"] += int(m[1])
        if m := DRIFT.search(line):
            r["drift"].append(float(m[1]))
            r["drift_max"] = max(r["drift_max"], float(m[2]))
        if m := FIRST.search(line):
            n = int(m[1])
            r["first"] = [r["first"][0] + n, r["first"][1] + n * float(m[2]), max(r["first"][2], float(m[3]))]
        if m := TOTALS.search(line):
            totals = m[1]
        if APART in line or TOGETHER in line:
            end_of_run()
            since = at if APART not in line else None
        r["unnamed"] |= "no more values are named" in line
        if m := LEFT_OUT.search(line):
            r["left_out"] = m[0].strip().rstrip(".")
        if m := DIFFERS.search(line):
            v = r["values"].setdefault(m[1], {"times": 0, "for": 0.0, "here": "", "host": "", "since": None, "still": 0, "first": line[:24].strip()})
            v.update(times=v["times"] + 1, here=m[2], host=m[3], since=at)
        if (m := EQUAL.search(line)) and m[1] in r["values"] and r["values"][m[1]]["since"] is not None:
            v = r["values"][m[1]]
            v["for"] += at - v["since"]
            v.update(since=None)
        r["refused"] += bool(REFUSED.search(line))
        if m := OFFERED.search(line):
            r[m[1]] += 1
        r["warnings"] += bool(re.search(r"\b(WARN|ERROR)\b", line))
    end_of_run()
    r["span"] = (at - began) if at is not None else 0.0
    return r


def share(part, whole):
    return f"{100.0 * part / whole:.2f} %" if whole else "-"


def rate(count, per):
    """Runs are never equally long: only what is counted per check or per minute compares."""
    return f"{count / per:.2f}" if per else "-"


def puppet_times(lines, npc):
    """When this game had the NPC as the partner's puppet, as [from, to, why it ended], and whether it had any puppet."""
    times, any_puppet, at = [], False, None
    for at, line in timed(lines):
        if m := PUPPET.search(line):
            any_puppet = True
            if m[1] == npc and not (times and times[-1][1] is None):
                times.append([at, None, ""])
        elif times and times[-1][1] is None:
            if APART in line:
                times[-1][1:] = at, "the games were not together"
            elif (m := OWN_AI.search(line)) and m[1] == npc:
                times[-1][1:] = at, m[2].strip()
    if times and times[-1][1] is None:
        times[-1][1] = at
    return times, any_puppet


def clock(at):
    return f"{int(at) // 3600 % 24:02}:{int(at) // 60 % 60:02}:{int(at) % 60:02}"


def escort(guest_lines, start, end, npc=BUTLER):
    """Whether what the guest saw of the NPC between two clock times was the host's puppet (E5)."""
    stamps = [at for at, _ in timed(guest_lines) if at is not None]
    start = seconds(start) + (DAY if stamps and seconds(start) < stamps[0] else 0.0)
    end = seconds(end)
    while end < start:
        end += DAY
    if not stamps or start < stamps[0] or end > stamps[-1]:
        return f"Escort: the guest's log does not cover {clock(start)} to {clock(end)}" + (f" (it runs from {clock(stamps[0])} to {clock(stamps[-1])})." if stamps else ".")
    times, any_puppet = puppet_times(guest_lines, npc)
    if not any_puppet:
        return "Escort: the guest's log names no puppet at all, so E5 does not count (is its log level debug?)."
    if not any(npc in line for line in guest_lines):
        return (f"Escort: the guest's log never names {npc}. Either the guest's own game ran him all along, or that copy of the game "
                "knows him by another id: look for him in both logs and pass his id with --npc.")
    own, at, why = [], start, "not the host's yet" if times else "never the host's puppet in this log"
    for since, until, ended in times:
        if since > at and at < end:
            own.append((at, min(since, end), why))
        at, why = max(at, until), ended
    if at < end:
        own.append((at, end, why))
    if not own:
        return f"Escort: the host's game drove {npc} from start to end: E5 counts."
    return "\n".join([f"Escort: E5 does NOT count. The guest's own game ran {npc} for {sum(b - a for a, b, _ in own):.0f} of {end - start:.0f} s:"]
                     + [f"  {clock(a)} to {clock(b)}  {why}" for a, b, why in own])


def value_names(game_folder, keys):
    """key -> what the mission data calls it: values placed directly in a brick, and those inside a value or
    state template there (a state machine is one), by the name of its placement."""
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
    from missiondata import Game, entity_key, member_key
    left, names = set(keys), {}
    game = Game(game_folder)
    for brick_id, blueprint_id in game.bricks_using(SCENE_TEMPLATES):
        if not left:
            break
        try:
            brick = game.load_brick(brick_id, blueprint_id)
            inside = game.inner_ids(blueprint_id, lambda name: name.startswith(HOLDER_TEMPLATES))
        except (ValueError, struct.error, IndexError, KeyError):
            continue
        for at, member in enumerate(brick.ids):
            key = entity_key(brick_id, member)
            for found in {key, *(member_key(key, inner) for inner in inside.get(brick.types[at], ()))} & left:
                left.discard(found)
                names[found] = f"{brick.names[at]} ({brick.types[at]})"
    return names


def differences(host, guest):
    """What makes two runs no pair, or an incomplete one: to be read before any number."""
    out = []
    if host["mode"] and guest["mode"] and host["mode"] != guest["mode"]:
        out.append(f"The two games were in different modes: host {host['mode']}, guest {guest['mode']}. The new sync was off; play the part again.")
    if host["build"] and guest["build"] and host["build"] != guest["build"]:
        out.append(f"The two games ran different builds: host {host['build'][:12]}, guest {guest['build'][:12]}.")
    if left := guest["left_out"] or host["left_out"]:
        out.append(f"{left}. The values below are about the others only; both logs name the parts ('bricks left out of the sync').")
    if guest["mode"] in ("compare", "new") and not guest["totals"] and host["totals"]:
        out.append("The runs look the wrong way round: only the guest's game counts values, and here only the first run has. Give the host's run first.")
    out += [f"The {who}'s run also has HitmanCoop-previous.log: the game was started again in this part. Give that file by itself to read it."
            for who, r in (("host", host), ("guest", guest)) if r["previous"]]
    return out


def still_text(starts):
    return f"  (still different at the end of {starts} start{'s' if starts > 1 else ''} of the mission)" if starts else ""


def report(host, guest, names=None):
    rows = [("minutes logged / together in the mission", lambda r: f"{r['span'] / 60:.1f} / {r['together'] / 60:.1f}"),
            ("NPC comparisons", lambda r: str(r["npcs"][0]) + (f" ({r['partial']} of {r['checks']} checks partly lost)" if r["partial"] else "")),
            ("  1-5 m apart", lambda r: share(r["npcs"][2], r["npcs"][0])),
            ("  over 5 m apart", lambda r: share(r["npcs"][3], r["npcs"][0])),
            ("  alive in one, down in the other, per check", lambda r: rate(r["npcs"][6], r["checks"])),
            ("  only in one game, per check", lambda r: rate(r["npcs"][4] + r["npcs"][5], r["checks"] - r["partial"])),
            ("NPCs changed hands", lambda r: str(r["hands"])),
            ("  until the new driver's first position (E7)",
             lambda r: f"avg {r['first'][1] / r['first'][0]:.3f} s, max {r['first'][2]:.3f} s of {r['first'][0]}" if r["first"][0] else "-"),
            ("puppets off their place, worst", lambda r: f"{r['drift_max']:.2f} m"),
            ("partner's actions this game refused", lambda r: str(r["refused"])),
            ("partner's values this game took / did not", lambda r: f"{r['taken']} / {r['not taken']}"),
            ("warnings and errors, per minute together", lambda r: rate(r["warnings"], r["together"] / 60))]
    out = differences(host, guest) + [f"{'':46}{'host':>34}{'guest':>34}"]
    out += [f"{name:46}{get(host):>34}{get(guest):>34}" for name, get in rows]
    out += ["", "mission values, as the guest last counted them (one line per start of the mission):"]
    out += ["  " + t for t in guest["totals"]] or ["  nothing logged: neither compare nor new was on"]
    if guest["unnamed"]:
        out += ["  More values differed than the log names: the list below is not complete."]
    values = sorted(guest["values"].items(), key=lambda kv: -kv[1]["for"])
    if values:
        out += ["", f"{len(values)} values differed for 2 s or more; longest first:",
                f"  {'key':18}{'times':>6}{'seconds':>9}  {'guest / host at the last':26}{'first at':25}name"]
        out += [f"  {k:18}{v['times']:>6}{v['for']:>9.0f}  {v['here'] + ' / ' + v['host']:26}{v['first']:25}{(names or {}).get(int(k, 16), '')}{still_text(v['still'])}"
                for k, v in values]
    return "\n".join(out)


def load(path):
    """A run the kit saved (its zip or folder), or a single log, as numbers."""
    log, about, previous = open_run(path)
    r = read(log)
    if not any(LOG_LINE.match(line) for line in log):
        raise SystemExit(f"{path}: no co-op log in it")
    r.update(lines=log, previous=previous, mode=about.get("mode", ""), build=about.get("build", ""))
    return r


def open_run(path):
    """The log's lines, what run.txt says, and whether an earlier log of the same part is there too."""
    if zipfile.is_zipfile(path):
        with zipfile.ZipFile(path) as z:
            files = {name: z.read(name) for name in z.namelist() if name.endswith((".log", ".txt"))}
    else:
        folder = path if os.path.isdir(path) else None
        files = {}
        for name in ("HitmanCoop.log", "HitmanCoop-previous.log", "run.txt") if folder else (path,):
            if os.path.exists(at := os.path.join(folder, name) if folder else path):
                with open(at, "rb") as f:
                    files[name if folder else "HitmanCoop.log"] = f.read()
    text = {name: data.decode("utf-8-sig", errors="replace") for name, data in files.items()}
    about = dict(line.split(": ", 1) for line in text.get("run.txt", "").splitlines() if ": " in line)
    return text.get("HitmanCoop.log", "").splitlines(), about, "HitmanCoop-previous.log" in text


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("host")
    p.add_argument("guest")
    p.add_argument("--escort", nargs=2, metavar=("START", "END"), help="the guest's clock (HH:MM:SS) when the escort began and ended")
    p.add_argument("--npc", default=BUTLER, help="who was escorted, by the id in the log (default: Dartmoor's butler)")
    p.add_argument("--game", help="the game folder: name the values that differed")
    a = p.parse_args()
    if a.escort and None in map(seconds, a.escort):
        p.error("--escort wants two clock times, HH:MM:SS")
    host, guest = load(a.host), load(a.guest)
    names = value_names(a.game, {int(k, 16) for k in guest["values"]}) if a.game and guest["values"] else None
    print(report(host, guest, names))
    if a.escort:
        print("\n" + escort(guest["lines"], *a.escort, a.npc))


if __name__ == "__main__":
    main()
