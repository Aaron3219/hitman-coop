#!/usr/bin/env python3
"""One game kept running for hands-on test-channel work, a command at a time.

gametest.py runs whole scenarios and closes the game. This keeps it open between calls, for
experiments where the next command depends on what the last one showed:

    python -I tools/gametest/session.py start --game "<game folder>" --version bl-p50probe
    python -I tools/gametest/session.py mission            # waits until a mission is loaded
    python -I tools/gametest/session.py enter dartmoor     # or: loads it through the menus by itself
    python -I tools/gametest/session.py do "probe find 0061abd80908fb2a:2a9bbad124e5b27b"
    python -I tools/gametest/session.py log --grep "voice|event" --last 20
    python -I tools/gametest/session.py bot                # hosts, and the test bot joins as the partner
    python -I tools/gametest/session.py bot "at 10 20 3"   # a command for the bot (see NetTest.cpp)
    python -I tools/gametest/session.py join               # the bot hosts and the game joins it as the guest
    python -I tools/gametest/session.py bot "stall 5"      # a command for the host bot (see RunHostBot)
    python -I tools/gametest/session.py stop                # closes the game, puts its files back

start installs the build from _dist/HitmanCoop-<version> as gametest.py does (the game's files are
backed up first) and launches the game; the session's folder is remembered in
tools/gametest/results/session.json until stop. do prints the log lines its command caused.
"""

import argparse
import datetime
import json
import os
import re
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import gametest  # noqa: E402

STATE = os.path.join(HERE, "results", "session.json")


def load():
    if not os.path.exists(STATE):
        sys.exit("no session: run start first")
    with open(STATE, encoding="utf-8") as f:
        state = json.load(f)
    game = gametest.Game(state["game"], state["results"], False)
    game.backed_up = state["backed_up"]
    game.thumbs_tuned = state["thumbs_tuned"]
    game.launched_at = state["launched_at"]
    return state, game


def live(state, game):
    """Refuses unless the game this session started is still the one running, and its mod is up:
    commands must never reach a game that was restarted, or one that is still starting."""
    pids = game.pids()
    if state.get("pid") not in pids:
        sys.exit("the game this session started is not running any more (restarted or closed): "
                 "run stop, then start again" if pids else "the game is not running: run stop")
    s = game.fresh_status()
    if s is None:
        sys.exit("the mod has not written its status in the last 3 s: the game is starting, loading or hung; try again in a moment")
    return s


def start(args):
    if os.path.exists(STATE):
        sys.exit("a session is open already: run stop first")
    settings = {}
    for item in args.set or []:
        name, _, value = item.partition("=")
        section, _, key = name.partition(".")
        if not section or not key or not value:
            sys.exit(f"--set wants section.key=value, not {item!r}")
        settings[(section, key)] = value
    folder = os.path.abspath(args.game)
    stage = os.path.join(gametest.ROOT, "_dist", f"HitmanCoop-{args.version}")
    if not os.path.isdir(stage):
        sys.exit(f"no {stage}")
    results = os.path.join(HERE, "results", datetime.datetime.now().strftime("%Y%m%d-%H%M%S") + "-session")
    os.makedirs(results)
    game = gametest.Game(folder, results, False)
    if game.running():
        sys.exit("HITMAN is running: close it first")
    try:
        version, payload = game.install(stage)
        if settings:
            game.set_ini(settings)  # the game's own ini is put back at stop, with the rest
        game.launch()
    except BaseException:
        game.restore()  # there is no session yet for stop to end
        raise
    with open(STATE, "w", encoding="utf-8") as f:
        json.dump({"game": folder, "results": results, "stage": stage, "backed_up": game.backed_up, "thumbs_tuned": game.thumbs_tuned,
                   "launched_at": game.launched_at, "pid": game.process.pid}, f)
    print(f"game {version}, installed {payload} from {stage}\nresults in {results}", flush=True)
    game.wait("the title screen", lambda s: "frontend/mainmenu" in s.get("scene", "").lower(), 180)
    # The game's own process, in case the launcher started it under another one.
    pids = game.pids()
    if len(pids) == 1:
        with open(STATE, encoding="utf-8") as f:
            state = json.load(f)
        state["pid"] = pids[0]
        with open(STATE, "w", encoding="utf-8") as f:
            json.dump(state, f)
    print("at the title screen")


def mission(args):
    """Waits for a mission that has finished loading: in a scene, and the mod's status current. With
    --new, only a mission load that starts after this call counts (a reload, a restart)."""
    state, game = load()

    def loaded():
        """Mission loads in the log, and whether the newest has reached the running level state."""
        lines = game.log()
        starts = [i for i, line in enumerate(lines) if "scene   | loading assembly:/_pro/scenes/missions" in line.lower()]
        running = bool(starts) and any("level   | state 10" in line for line in lines[starts[-1]:])
        return len(starts), running

    before = loaded()[0] if args.new else -1
    end = time.time() + args.timeout
    while time.time() < end:
        if state.get("pid") not in game.pids():
            sys.exit("the game this session started is not running any more: run stop, then start again")
        s = game.fresh_status()
        count, running = loaded()
        if s and s.get("inScene") and s.get("location") and count > before and running:
            print(f"in {s.get('location')} ({s.get('scene')})", flush=True)
            return
        time.sleep(1)
    sys.exit("no mission within the time")


def enter(args):
    """From the title screen into a mission through the game's own menus, with nobody at the keyboard."""
    state, game = load()
    s = live(state, game)
    if "frontend/mainmenu" not in s.get("scene", "").lower():
        sys.exit(f"not at the title screen (in {s.get('scene')})")
    s = gametest.to_mission(game, args.place)
    print(f"in {s.get('location')} ({s.get('scene')})")


def do(args):
    state, game = load()
    s = live(state, game)
    if args.mission and not (s.get("inScene") and s.get("location")):
        sys.exit(f"not in a mission (in {s.get('scene')}): the command was not sent")
    before = len(game.log())
    game.command(args.command, 15)
    time.sleep(args.seconds)
    lines = game.log()[before:]
    wanted = re.compile(args.grep) if args.grep else None
    for line in lines:
        text = line[36:] if len(line) > 36 else line   # (past the date and the game clock)
        if wanted is None or wanted.search(text):
            print(text)
    if not lines:
        print("(no log lines)")


def log(args):
    _, game = load()
    wanted = re.compile(args.grep) if args.grep else None
    lines = [line for line in game.log() if wanted is None or wanted.search(line)]
    for line in lines[-args.last:]:
        print(line[11:])


def bot(args):
    """Hosts and lets the test bot join through a local relay; with text, sends the bot a command."""
    state, game = load()
    partner = gametest.Partner(state["results"], os.path.join(state["stage"], "Test-Connection.exe"))
    if args.command:
        if not state.get("bot"):
            sys.exit("no bot yet: run bot without a command first")
        before = len(partner.output())
        partner.send(args.command)
        time.sleep(args.seconds)
        for line in partner.output()[before:]:
            print(line)
        return
    if state.get("bot"):
        sys.exit("the bot has joined already")
    live(state, game)
    relay = partner.start_relay()
    # Remembered at once, so stop ends the relay even if the join below fails.
    state["helpers"] = [partner.relay.pid]
    with open(STATE, "w", encoding="utf-8") as f:
        json.dump(state, f)
    game.command(f"relay {relay}")
    game.command("host")
    code = game.wait("a join code", lambda s: s.get("relay", {}).get("code"), 30)["relay"]["code"]
    partner.join(code, relay)
    state["bot"] = [partner.relay.pid, partner.bot.pid]
    with open(STATE, "w", encoding="utf-8") as f:
        json.dump(state, f)
    s = game.wait("the bot in sync", lambda s: s.get("synced"), 90)
    print(f"hosting with code {code}; the bot is in sync ({s.get('state')})")


def join(args):
    """The test bot hosts through a local relay and the game joins it as the guest."""
    state, game = load()
    if state.get("bot"):
        sys.exit("a bot is running already")
    live(state, game)
    partner = gametest.Partner(state["results"], os.path.join(state["stage"], "Test-Connection.exe"))
    relay = partner.start_relay()
    state["helpers"] = [partner.relay.pid]
    with open(STATE, "w", encoding="utf-8") as f:
        json.dump(state, f)
    code = partner.host(relay)
    state["bot"] = [partner.relay.pid, partner.bot.pid]
    with open(STATE, "w", encoding="utf-8") as f:
        json.dump(state, f)
    game.command(f"relay {relay}")
    game.command(f"join {code}")
    s = game.wait("in sync with the host bot", lambda s: s.get("synced"), args.timeout)
    print(f"joined the host bot with code {code}; in sync ({s.get('state')})")


def stop(args):
    state, game = load()
    for pid in set(state.get("bot", []) + state.get("helpers", [])):
        subprocess.run(["taskkill", "/F", "/PID", str(pid)], capture_output=True)
    closed = game.close() if game.running() else "not running"
    game.restore()
    for name in ("HitmanCoop.log", "HitmanCoop-crash.txt"):
        path = os.path.join(game.mods, name)
        if os.path.exists(path):
            import shutil
            shutil.copy2(path, state["results"])
    os.remove(STATE)
    print(f"game {closed}; its files are put back; log kept in {state['results']}")


def main():
    for stream in (sys.stdout, sys.stderr):
        stream.reconfigure(encoding="utf-8", errors="replace")
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = parser.add_subparsers(dest="what", required=True)
    p = sub.add_parser("start")
    p.add_argument("--game", required=True)
    p.add_argument("--version", required=True)
    p.add_argument("--set", action="append", help="an ini setting for this run, section.key=value (repeatable)")
    p.set_defaults(run=start)
    p = sub.add_parser("mission")
    p.add_argument("--timeout", type=int, default=900)
    p.add_argument("--new", action="store_true", help="wait for a mission load that starts after this call")
    p.set_defaults(run=mission)
    p = sub.add_parser("enter")
    p.add_argument("place", choices=sorted(gametest.DESTINATIONS))
    p.set_defaults(run=enter)

    p = sub.add_parser("do")
    p.add_argument("command")
    p.add_argument("--mission", action="store_true", help="send it only while the game is in a mission")
    p.add_argument("--seconds", type=float, default=1.0, help="how long to collect log lines after the command was taken")
    p.add_argument("--grep", help="only lines matching this")
    p.set_defaults(run=do)
    p = sub.add_parser("log")
    p.add_argument("--grep")
    p.add_argument("--last", type=int, default=40)
    p.set_defaults(run=log)
    p = sub.add_parser("bot")
    p.add_argument("command", nargs="?")
    p.add_argument("--seconds", type=float, default=1.0)
    p.set_defaults(run=bot)
    p = sub.add_parser("join")
    p.add_argument("--timeout", type=int, default=120)
    p.set_defaults(run=join)
    p = sub.add_parser("stop")
    p.set_defaults(run=stop)
    args = parser.parse_args()
    try:
        args.run(args)
    except gametest.Failed as error:
        sys.exit(str(error))


if __name__ == "__main__":
    main()
