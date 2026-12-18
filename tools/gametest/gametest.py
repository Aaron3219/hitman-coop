#!/usr/bin/env python3
"""HITMAN Co-op in-game tests: drives the real game through the mod's test channel, with the test
bot (HitmanCoop-NetTest.exe bot) as the partner and a local relay, and writes what it saw.

    python -I tools/gametest/gametest.py --game "C:/.../steamapps/common/HITMAN 3" [scenarios...]
        scenarios: smoke (default), npc, restart, netsim, installers; "all" runs every one
        --keep        leave the tested build installed (default: put back what was there)
        --version V   the build to test (default: the one in plugin/Src/CoopText.h), from
                      _dist/HitmanCoop-V (run tools/package.ps1 first)
        --no-shots    no screenshots

Each run gets tools/gametest/results/<time>/: report.md and report.json (every check, passed or
not, with what was seen), HitmanCoop.log, the bot's and the relay's output, the status timeline
(status.jsonl) and screenshots. Steam copies only (it starts the game the way Steam does), and the
game must be closed when it starts. The game's files are backed up first and put back after.

What the scenarios check:
  smoke    the mod loads (version, the build for this game, the log's header, patches applied),
           the title screen comes up, the game closes cleanly, no crash report.
  npc      into Freeform Training, host, the bot joins (through a local relay): in sync, the
           partner's stand-in shows; the bot stands away from 47 so the host hands it NPCs:
           they become puppets here, follow the bot's positions (walking and standing), the
           sync check finds them in place, their AI is skipped; the bot stops sending them:
           they get their own AI back; the bot comes back: they return to the host.
  restart  (after npc) the mission restarted with the bot in it: no crash, in sync again.
  story    with a person at the game (not part of "all"-style unattended runs): hosts from the
           title screen, the bot joins, the person loads a story mission and presses one Talk To.
           Checks that the host found the conversations, that its story state reaches the guest,
           that a conversation the host starts and ends is told to the guest, and that the host
           grants and completes one the bot asks for as the guest. Works on protocol 47, 49, 50.
  installers  no game needed: fake 3.290 and 3.280 game folders (with another mod already in),
           the Windows installer and, through WSL, the Linux one: the right build goes in, the
           other mod stays, uninstall puts everything back.
  netsim   no game needed (any PC, CI): the bot's host mode and the bot through a local relay that
           adds 60 ms each way, jitter and 3% loss: NPC hand-over, puppets following the bot's
           walking NPCs, the sync check, puppets released when their stream stops, the health line.
"""

import argparse
import collections
import datetime
import json
import os
import re
import shutil
import socket
import struct
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, os.path.join(ROOT, "tools"))
sys.path.insert(0, HERE)  # (python -I leaves the script's own folder out)
import gamecfg  # noqa: E402  (the game's encrypted settings file, as the setup reads and writes it)
import story  # noqa: E402  (each build's story messages and log lines, for the story scenario)
STEAM_APP_ID = "1659040"


class Failed(Exception):
    pass


def exe_version(path):
    """The version numbers in a PE file's VS_FIXEDFILEINFO ("3.290.1"), as the mod reads them."""
    with open(path, "rb") as f:
        data = f.read()
    at = data.find(b"\xbd\x04\xef\xfe")
    while at >= 0:
        if at + 16 <= len(data) and struct.unpack_from("<I", data, at + 4)[0] == 0x00010000:
            ms, ls = struct.unpack_from("<II", data, at + 8)
            return f"{ms >> 16}.{ms & 0xFFFF}.{ls >> 16}"
        at = data.find(b"\xbd\x04\xef\xfe", at + 1)
    return "unknown"


class Report:
    def __init__(self, folder):
        self.folder = folder
        self.checks = []
        self.metrics = {}
        self.notes = []
        self.started = time.time()

    def check(self, name, ok, seen=""):
        self.checks.append({"name": name, "ok": bool(ok), "seen": str(seen)[:600], "at": round(time.time() - self.started, 1)})
        print(f"  [{'PASS' if ok else 'FAIL'}] {name}" + (f": {str(seen)[:200]}" if seen != "" else ""), flush=True)
        return bool(ok)

    def note(self, text):
        self.notes.append(text)
        print(f"  - {text}", flush=True)

    def write(self):
        passed = sum(c["ok"] for c in self.checks)
        with open(os.path.join(self.folder, "report.json"), "w", encoding="utf-8") as f:
            json.dump({"passed": passed, "total": len(self.checks), "checks": self.checks, "metrics": self.metrics, "notes": self.notes}, f, indent=2)
        lines = [f"# HITMAN Co-op game test, {datetime.datetime.now():%Y-%m-%d %H:%M}", "", f"**{passed} of {len(self.checks)} checks passed.**", ""]
        lines += ["| | Check | Seen |", "|---|---|---|"]
        for c in self.checks:
            lines.append(f"| {'PASS' if c['ok'] else '**FAIL**'} | {c['name']} | {c['seen'].replace('|', '/')[:300]} |")
        if self.metrics:
            lines += ["", "## Measured", ""] + [f"- {k}: {v}" for k, v in self.metrics.items()]
        if self.notes:
            lines += ["", "## Notes", ""] + [f"- {n}" for n in self.notes]
        with open(os.path.join(self.folder, "report.md"), "w", encoding="utf-8") as f:
            f.write("\n".join(lines) + "\n")
        return passed, len(self.checks)


class Game:
    """The game, the mod's test channel (a command file and the status JSON) and its log."""

    def __init__(self, folder, results, shots):
        self.folder = folder
        self.retail = os.path.join(folder, "Retail")
        self.mods = os.path.join(self.retail, "mods")
        self.results = results
        self.shots = shots
        self.cmd = os.path.join(results, "coop-cmd.txt")
        self.status_path = self.cmd + ".status"
        self.log_path = os.path.join(self.mods, "HitmanCoop.log")
        self.backup = os.path.join(results, "backup")
        self.backed_up = []
        self.process = None
        self.timeline = open(os.path.join(results, "status.jsonl"), "a", encoding="utf-8")
        self.last_status_line = None

    # --- installing the build under test, and putting things back -----------------------------

    def install(self, stage, log_level="debug"):
        version = exe_version(os.path.join(self.retail, "HITMAN3.exe"))
        payload = os.path.join(stage, "files-3.280" if version.startswith("3.280.") and os.path.isdir(os.path.join(stage, "files-3.280")) else "files")
        if not os.path.isfile(os.path.join(payload, "mods", "HitmanCoop.dll")):
            raise Failed(f"no build in {payload}: run tools/package.ps1 first")
        os.makedirs(self.backup, exist_ok=True)
        keep = [os.path.relpath(os.path.join(d, n), payload) for d, _, files in os.walk(payload) for n in files]
        keep += ["mods.ini", os.path.join("mods", "HitmanCoop.ini"), "thumbs.dat"]
        for rel in keep:
            src = os.path.join(self.retail, rel)
            if os.path.exists(src):
                dst = os.path.join(self.backup, rel)
                os.makedirs(os.path.dirname(dst), exist_ok=True)
                shutil.copy2(src, dst)
            self.backed_up.append(rel)
        for d, _, files in os.walk(payload):
            for n in files:
                rel = os.path.relpath(os.path.join(d, n), payload)
                os.makedirs(os.path.dirname(os.path.join(self.retail, rel)), exist_ok=True)
                shutil.copy2(os.path.join(d, n), os.path.join(self.retail, rel))
        # 0.13.96: the game's own settings file tuned as the setup tunes it (restore() puts the
        # game's file back): the game must start and play with it.
        thumbs = os.path.join(self.retail, "thumbs.dat")
        self.thumbs_tuned = False
        if os.path.exists(thumbs):
            plain, ok = gamecfg.decrypt(open(thumbs, "rb").read())
            if ok and b"OnlineDisableAutoReconnect=1" in plain:
                open(thumbs, "wb").write(gamecfg.encrypt(plain.replace(b"OnlineDisableAutoReconnect=1", b"OnlineDisableAutoReconnect=0")))
                self.thumbs_tuned = True
        ini = os.path.join(self.retail, "mods.ini")
        text = open(ini, encoding="utf-8", errors="replace").read() if os.path.exists(ini) else ""
        if not re.search(r"^\s*\[HitmanCoop\]\s*$", text, re.I | re.M):
            with open(ini, "a", encoding="utf-8") as f:
                f.write(("" if text.endswith("\n") or not text else "\n") + "[HitmanCoop]\n")
        # The mod loader's first-start "send crash reports?" box sat over the game's pause menu: the
        # game stayed paused, its AI never ran, and knock-outs and kills did nothing (the "body"
        # failures in some runs). Answered here, as the setup does.
        text = open(ini, encoding="utf-8", errors="replace").read()
        if not re.search(r"^\s*crash_reporting\s*=", text, re.I | re.M):
            if re.search(r"^\s*\[sdk\]\s*$", text, re.I | re.M):
                text = re.sub(r"^(\s*\[sdk\]\s*)$", r"\1\ncrash_reporting = false", text, count=1, flags=re.I | re.M)
            else:
                text = "[sdk]\ncrash_reporting = false\n" + text
            open(ini, "w", encoding="utf-8").write(text)
        # (Chat toasts on: the story scenario tells the person at the game what to do through them.)
        self.set_ini({("general", "test_control"): self.cmd, ("log", "level"): log_level, ("notifications", "chat"): "true"})
        return version, os.path.basename(payload)

    def set_ini(self, values):
        """Sets keys in mods/HitmanCoop.ini, keeping everything else."""
        path = os.path.join(self.mods, "HitmanCoop.ini")
        lines = open(path, encoding="utf-8", errors="replace").read().splitlines() if os.path.exists(path) else []
        for (section, key), value in values.items():
            start = next((i for i, l in enumerate(lines) if l.strip().lower() == f"[{section}]"), None)
            if start is None:
                lines += [f"[{section}]", f"{key} = {value}"]
                continue
            end = next((i for i in range(start + 1, len(lines)) if lines[i].strip().startswith("[")), len(lines))
            at = next((i for i in range(start + 1, end) if lines[i].split("=")[0].strip().lower() == key), None)
            if at is None:
                lines.insert(end, f"{key} = {value}")
            else:
                lines[at] = f"{key} = {value}"
        with open(path, "w", encoding="utf-8") as f:
            f.write("\n".join(lines) + "\n")

    def restore(self):
        for rel in self.backed_up:
            saved = os.path.join(self.backup, rel)
            live = os.path.join(self.retail, rel)
            if os.path.exists(saved):
                shutil.copy2(saved, live)
            elif os.path.exists(live):
                os.remove(live)  # we added it

    # --- the game process -------------------------------------------------------------------

    def running(self):
        out = subprocess.run(["tasklist", "/FI", "IMAGENAME eq HITMAN3.exe", "/NH"], capture_output=True, text=True).stdout
        return "HITMAN3.exe" in out

    def launch(self):
        for name in (self.cmd, self.status_path, self.cmd + ".trace", self.cmd + ".crash", self.cmd + ".crash.caught"):
            if os.path.exists(name):
                os.remove(name)
        env = dict(os.environ, SteamAppId=STEAM_APP_ID, SteamGameId=STEAM_APP_ID)
        self.process = subprocess.Popen([os.path.join(self.retail, "HITMAN3.exe")], cwd=self.retail, env=env)
        self.launched_at = time.time()

    def close(self, timeout=60):
        """Asks the game to close (as the window's X does); forced only if it hangs."""
        if not self.running():
            return "not running"
        subprocess.run(["powershell", "-NoProfile", "-Command",
                        "Get-Process HITMAN3 -ErrorAction SilentlyContinue | ForEach-Object { $_.CloseMainWindow() | Out-Null }"], capture_output=True)
        end = time.time() + timeout
        while time.time() < end:
            if not self.running():
                return "closed"
            time.sleep(1)
        subprocess.run(["taskkill", "/F", "/IM", "HITMAN3.exe"], capture_output=True)
        time.sleep(3)
        return "killed (didn't close in time)"

    # --- the test channel -------------------------------------------------------------------

    def status(self):
        for _ in range(10):
            try:
                with open(self.status_path, encoding="utf-8") as f:
                    text = f.read()
                data = json.loads(text)
                if text != self.last_status_line:
                    self.last_status_line = text
                    self.timeline.write(json.dumps({"t": round(time.time() - self.launched_at, 2), "s": data}) + "\n")
                return data
            except (OSError, ValueError):
                time.sleep(0.1)
        return None

    def wait(self, what, test, timeout):
        """Waits until test(status) is true; returns that status. Raises Failed with the last one."""
        end = time.time() + timeout
        last = None
        while time.time() < end:
            if not self.running():
                raise Failed(f"the game closed while waiting for {what}")
            s = self.status()
            if s is not None:
                last = s
                try:
                    if test(s):
                        return s
                except (KeyError, TypeError, IndexError):
                    pass
            time.sleep(0.5)
        raise Failed(f"no {what} in {timeout} s (last status: state {last and last.get('state')}, scene {last and last.get('scene')})")

    def command(self, text, timeout=10):
        """Writes one command; returns once the mod has taken it (it deletes the file)."""
        end = time.time() + timeout
        while os.path.exists(self.cmd) and time.time() < end:
            time.sleep(0.1)
        with open(self.cmd, "w", encoding="utf-8") as f:
            f.write(text + "\n")
        while os.path.exists(self.cmd):
            if time.time() > end:
                raise Failed(f"the mod didn't take the command '{text}'")
            time.sleep(0.1)

    def press(self, action, then=1.5):
        self.command("press " + action)
        time.sleep(then)

    def log(self):
        try:
            with open(self.log_path, encoding="utf-8", errors="replace") as f:
                return f.read().splitlines()
        except OSError:
            return []

    def wait_log(self, pattern, timeout, since=0):
        end = time.time() + timeout
        rx = re.compile(pattern)
        while time.time() < end:
            for line in self.log()[since:]:
                if rx.search(line):
                    return line
            time.sleep(0.5)
        return None

    def shot(self, name):
        if not self.shots:
            return
        out = os.path.join(self.results, name + ".png")
        subprocess.run(["powershell", "-NoProfile", "-ExecutionPolicy", "Bypass", "-File", os.path.join(HERE, "shot.ps1"), "-Out", out,
                        "-Process", "HITMAN3", "-MaxWidth", "1280"], capture_output=True)


class Partner:
    """A local relay and the test bot joining through it."""

    def __init__(self, results, nettest):
        self.results = results
        self.nettest = nettest
        self.cmd = os.path.join(results, "bot-cmd.txt")
        self.out_path = os.path.join(results, "bot.log")
        self.relay = None
        self.bot = None

    def start_relay(self, port=47100):
        self.relay_out = open(os.path.join(self.results, "relay.log"), "w")
        self.relay = subprocess.Popen([sys.executable, "-I", os.path.join(ROOT, "server", "relay.py"), "--bind", "127.0.0.1", "--port", str(port)],
                                      stdout=self.relay_out, stderr=subprocess.STDOUT)
        time.sleep(1.5)
        if self.relay.poll() is not None:
            raise Failed("the relay didn't start (see relay.log)")
        return f"127.0.0.1:{port}"

    def join(self, code, relay):
        self.bot_out = open(self.out_path, "w")
        self.bot = subprocess.Popen([self.nettest, "bot", code, self.cmd, "--relay", relay], stdout=self.bot_out, stderr=subprocess.STDOUT,
                                    stdin=subprocess.DEVNULL)

    def send(self, text):
        end = time.time() + 10
        while os.path.exists(self.cmd) and time.time() < end:
            time.sleep(0.1)
        with open(self.cmd, "w", encoding="utf-8") as f:
            f.write(text + "\n")
        time.sleep(0.6)

    def output(self):
        try:
            with open(self.out_path, encoding="utf-8", errors="replace") as f:
                return f.read().splitlines()
        except OSError:
            return []

    def stop(self):
        for p in (self.bot, self.relay):
            if p and p.poll() is None:
                p.terminate()
                try:
                    p.wait(10)
                except subprocess.TimeoutExpired:
                    p.kill()


# --- reading the mod's log ---------------------------------------------------------------------

# Why a puppet whose owner dropped it runs its own AI again. Up to protocol 49 it stayed the
# partner's and the log said so; from protocol 50 the host takes it back as a recovery hand-over.
RELEASED_BY_OWNER = r"absent in the owner's game|handoff \S+ .*reason=recovery"


def last_line(lines, pattern):
    rx = re.compile(pattern)
    for line in reversed(lines):
        if rx.search(line):
            return line
    return None


def numbers(line, pattern):
    m = re.search(pattern, line or "")
    return [float(x) for x in m.groups()] if m else None


# --- the menus ---------------------------------------------------------------------------------

def to_title(g, r):
    s = g.wait("the title screen", lambda s: "frontend/mainmenu" in s.get("scene", "").lower(), 180)
    time.sleep(8)  # the title screen takes input a moment after it shows
    return s


def to_freeform(g, r):
    """From the title screen into ICA Facility, Freeform Training (menus as of game 3.290.1, 2026-11)."""
    g.press("KBMButtonA", 25)   # PRESS ENTER TO PLAY
    g.press("KBMButtonB", 3)    # a popup, if any
    g.press("KBMButtonR1"); g.press("KBMButtonR1", 3)  # Destinations: ICA Facility first
    g.press("KBMButtonA", 4)    # ICA Facility
    g.press("KBMButtonRight"); g.press("KBMButtonRight")  # Freeform Training
    g.press("KBMButtonA", 4)    # spoiler alert
    g.press("KBMButtonA", 5)    # confirm
    g.press("KBMButtonDown")    # Play
    g.press("KBMButtonA", 5)
    g.wait("Freeform Training loaded", lambda s: s.get("inScene") and s.get("location") == "thefacility", 180)
    time.sleep(40)              # the intro
    g.press("KBMButtonA", 4)    # the "Freeform Training" box
    g.shot("freeform")


# --- scenarios -----------------------------------------------------------------------------------

def scenario_smoke(g, r, ctx):
    g.launch()
    s = to_title(g, r)
    r.check("the mod reports this version", s.get("version") == ctx["version"], s.get("version"))
    r.check("it knows the game version", s.get("game") == ctx["game"], s.get("game"))
    log = g.log()
    head = "\n".join(log[:12])
    r.check("the log opens with the build line", (f"HitmanCoop build for game {ctx['game'][:5]}" in head or (ctx['game'].startswith("3.300.") and "HitmanCoop build for game 3.290" in head)), (last_line(log[:12], r"\bstart\b") or "")[:200])
    r.check("the log names Windows and the hardware", re.search(r"Windows \d+\.\d+ build", head) is not None)
    r.check("the log names the mod loader", "mod loader ZHMModSDK.dll" in head, last_line(log[:12], "mod loader"))
    patches = numbers(last_line(log[:15], "game patches:"), r"game patches: (\d+) of (\d+)")
    r.check("every game patch applied", patches is not None and patches[0] == patches[1] and patches[1] > 0, patches)
    r.check("log lines carry date, game time, level and category", re.match(r"\d{4}-\d\d-\d\d \d\d:\d\d:\d\d\.\d{3} +[+-]\d+\.\d\d  (INFO|WARN|ERROR|DEBUG|TRACE) ", log[0] if log else "") is not None,
            log[0][:120] if log else "(no log)")
    r.check("the log is at debug level for testing", s.get("log", {}).get("level") == "DEBUG", s.get("log"))
    files = last_line(log[:25], r"game files:")
    r.check("the game starts with its settings file tuned for co-op, and the mod sees it", getattr(g, "thumbs_tuned", False) and
            "tuned for co-op" in (files or ""), (files or "")[-120:])

    # 0.13.95: the watch on Steam and IOI's servers, and the update signature check, in the game.
    s0 = len(g.log())
    g.command("online")
    line = g.wait_log(r"online *\| IOI servers:", 6, s0)
    r.check("the online watch reads the game's online state and Steam", line is not None and "Steam:" in line, (line or "")[-200:])
    upd = os.path.join(ROOT, "_dist", f"update-{ctx['version']}", "update.txt")
    if os.path.exists(upd) and os.path.exists(upd + ".sig"):
        g.command("verifysig " + upd)
        # (The log's category column is 8 wide: "verifysi".)
        r.check("the mod accepts its signed update.txt", g.wait_log(r"verifysi\w* *\| signed", 6, s0) is not None)
    g.shot("title")
    # The CO-OP window on the title screen (F2 works in the menus).
    g.command("openwindow on")
    time.sleep(1.5)
    g.shot("ui-title")
    g.command("openwindow off")
    time.sleep(1.0)


def scenario_npc(g, r, ctx):
    if not g.running():
        g.launch()
        to_title(g, r)
    to_freeform(g, r)
    p = ctx["partner"]
    relay = p.start_relay()
    g.command(f"relay {relay}")
    g.command("host")
    s = g.wait("a join code", lambda s: s.get("relay", {}).get("code"), 30)
    code = s["relay"]["code"]
    r.check("hosting gives a join code", bool(code), code)
    start = len(g.log())
    p.join(code, relay)
    s = g.wait("the bot in sync", lambda s: s.get("synced"), 60)
    r.check("the bot joins and syncs", s.get("synced"), s.get("state"))
    g.wait("the stand-in shown", lambda s: s.get("partnerSpawned"), 30)
    time.sleep(3)
    g.shot("together")
    # The CO-OP window, as F2 opens it: the Play page with the partner, then Settings.
    g.command("openwindow on")
    time.sleep(1.5)
    g.shot("ui-play-together")
    g.command("page 3")
    time.sleep(1.0)
    g.shot("ui-settings")
    g.command("page 0")
    g.command("openwindow off")
    time.sleep(1.0)
    # The partner's silhouette in Instinct (the game's glow on the stand-in), for two glow types:
    # Ctrl (Instinct) held while the screenshot is taken.
    import ctypes
    # Every glow type the game has, each without and with Instinct (Ctrl held, sent as a hardware
    # scan code: the game reads raw input), 0 (none) first to compare against:
    # tools/gametest/glowcolours.py measures each one's colour around the partner.
    import ctypes
    from ctypes import wintypes

    class KEYBDINPUT(ctypes.Structure):
        _fields_ = [("wVk", wintypes.WORD), ("wScan", wintypes.WORD), ("dwFlags", wintypes.DWORD), ("time", wintypes.DWORD),
                    ("dwExtraInfo", ctypes.c_size_t)]

    class INPUT(ctypes.Structure):
        class _U(ctypes.Union):
            _fields_ = [("ki", KEYBDINPUT), ("pad", ctypes.c_byte * 32)]
        _anonymous_ = ("u",)
        _fields_ = [("type", wintypes.DWORD), ("u", _U)]

    def ctrl(down):
        i = INPUT(type=1)
        i.ki = KEYBDINPUT(0, 0x1D, 0x0008 | (0 if down else 0x0002), 0, 0)
        ctypes.windll.user32.SendInput(1, ctypes.byref(i), ctypes.sizeof(INPUT))

    # Where the game keeps its glow colours (the trace file lists them).
    g.command("glowsettings")
    g.command("shotnoise")  # a shot by our 47: the calm NPCs in earshot (trace)
    r.check("the game's Instinct colours took the partner colour", g.wait_log(r"instinct colours: [1-9]\d* render settings recoloured", 10, 0) is not None)
    for glow in (-1, 0):  # -1 (the default): the game's own glow, allies type recoloured; 0: the mod draws it
        g.command(f"glow {glow}")
        time.sleep(1.0)
        g.shot("no-instinct")
        ctrl(True)
        try:
            time.sleep(1.3)
            g.shot(f"instinct-glow{glow}")
            g.command("standindump")
        finally:
            ctrl(False)
        time.sleep(0.6)
    g.command("glow -1")
    r.check("the log says they are together", g.wait_log(r"sync +\| together in the mission", 10, start) is not None)

    # Standing together, the host runs every NPC. The AI-skip counter counts the stand-in's too:
    # its rate now (stand-in only) against the rate with puppets says whether theirs is skipped.
    s0, t0 = g.status()["npc"]["skippedThinks"], time.time()
    time.sleep(12)
    s = g.status()
    rate0 = (s["npc"]["skippedThinks"] - s0) / (time.time() - t0)
    r.check("standing together, every NPC is the host's", s["npc"]["puppets"] == 0 and s["npc"]["clientOwns"] == 0, s.get("shared"))
    stats = last_line(g.log(), r"stats +\| together")
    r.check("a health line every 10 s", stats is not None, (stats or "")[:300])
    check = s["npc"]["check"]
    r.check("the sync check ran and found the games agree", check["compared"] > 0 and check["outOfPlace"] == 0, check)

    # The bot stands where a calm NPC is ~25 m from 47: the host hands NPCs near it to the bot.
    spot = numbers(s.get("shared", ""), r"spot (-?[\d.]+) (-?[\d.]+) (-?[\d.]+)")
    if not spot:
        r.check("found a spot with NPCs away from 47", False, s.get("shared"))
        return
    p.send("at {:.1f} {:.1f} {:.1f}".format(*spot))
    s = g.wait("NPCs handed to the bot", lambda s: s["npc"]["clientOwns"] > 0, 30)
    r.check("NPCs near the bot are handed to it", s["npc"]["clientOwns"] > 0, s.get("shared"))
    s = g.wait("puppets", lambda s: s["npc"]["puppets"] > 0, 15)
    r.check("they become puppets here once their positions arrive", s["npc"]["puppets"] > 0, s["npc"])
    skipped0, t1 = s["npc"]["skippedThinks"], time.time()

    p.send("npcwalk 1.2")
    time.sleep(22)
    s = g.status()
    g.shot("puppets-walking")
    rate1 = (s["npc"]["skippedThinks"] - skipped0) / (time.time() - t1)
    r.metrics["AI thinks skipped per second (stand-in only / with puppets)"] = (round(rate0, 1), round(rate1, 1))
    r.check("the puppets' AI is skipped (more skipped with puppets than for the stand-in alone)", rate1 > rate0 * 1.3 + 0.5,
            f"{rate0:.1f}/s before, {rate1:.1f}/s with {s['npc']['puppets']} puppets")
    log = g.log()
    stats = last_line(log, r"stats +\| together")
    drift = numbers(stats, r"puppet drift avg ([\d.]+) m, max ([\d.]+) m")
    r.metrics["puppet drift (walking)"] = drift
    r.check("puppets stay where they are put (drift under 0.3 m)", drift is not None and drift[0] < 0.3, (stats or "")[-250:])
    check = s["npc"]["check"]
    r.metrics["sync check (bot runs NPCs)"] = check
    # The bot walks its NPCs on made-up circles, through walls: the game pushes one back out, and
    # the mod gives that one its own AI ("doesn't stay where it is put"). Those are counted apart.
    stuck = {l.split("| ", 1)[-1].split(" ")[0] for l in g.log()[start:] if "doesn't stay where it is put" in l}
    worst_id = (check.get("worst") or " ").split(" ")[0]
    flagged = check["outOfPlace"] == 1 and worst_id in stuck
    if flagged:
        r.note(f"sync check: {worst_id} out of place, flagged by the mod as not staying put (the bot's path for it goes through the level)")
    r.check("the sync check finds them in place (but NPCs the mod flagged as not staying put)", check["compared"] > 0 and (check["outOfPlace"] == 0 or flagged), check)
    perf = last_line(log, r"perf +\|")
    r.metrics["perf"] = (perf or "")[40:]
    r.check("no 'AI isn't being skipped' warning", "ISN'T BEING SKIPPED" not in (perf or ""), (perf or "")[-200:])

    # 0.13.96: world pins. Every puppet's skeleton is held where the bot's game has it. First as
    # things are, then with every puppet's body put down turned by 90 degrees on purpose: the pins
    # must turn each one back by that much (and the screenshot must look like the first one).
    # pins: NPCs, put right, max, <10, 10-45, 45-80, 80-100, 100+, already right, unusable
    pin_rx = (r"pins: (\d+) NPCs, (\d+) poses put right \(up to (\d+) deg; by angle <10:(\d+) 10-45:(\d+) 45-80:(\d+) 80-100:(\d+) 100\+:(\d+)\), "
              r"(\d+) already right, (\d+) unusable")
    line = g.wait_log(r"perf +\|.*pins: ", 25, len(g.log()))
    pins = numbers(line, pin_rx)
    r.metrics["pins (walking)"] = (line or "")[-230:]
    total = (pins[1] + pins[8] + pins[9]) if pins else 0
    r.check("pins: puppets are pinned, the engine's world matrix is recognised, few poses unusable (under 10%)",
            pins is not None and pins[0] > 0 and pins[9] < 0.1 * total and "not recognised" not in (line or ""), (line or "")[-230:])
    # (47 stays where it is: walked up to the bot's puppets, the host's game takes them back, as it
    # should since 0.15.0's ranges, and there would be none left to check.)
    g.shot("pins-on")
    g.command("pins yaw 90")
    time.sleep(3)
    line = g.wait_log(r"perf +\|.*pins: ", 25, len(g.log()))
    pins = numbers(line, pin_rx)
    r.metrics["pins (bodies turned 90 deg)"] = (line or "")[-230:]
    r.check("pins: bodies put down turned by 90 degrees are turned back by 80-100 degrees (most corrections)",
            pins is not None and pins[1] > 0 and pins[6] > 0.8 * pins[1], (line or "")[-230:])
    g.shot("pins-on-turned-90")
    g.command("pins off")
    time.sleep(2)
    g.shot("pins-off-turned-90")
    g.command("pins on")
    g.command("pins yaw 0")
    time.sleep(1)
    r.check("no crash with the pins", g.running())

    p.send("npcstill")
    time.sleep(12)
    r.metrics["sync check (standing)"] = g.status()["npc"]["check"]

    # The bot removes them from its scene: the local copies can resume.
    before = g.status()["npc"]["puppets"]
    p.send("npcdrop")
    s = g.wait("puppets released", lambda s: s["npc"]["puppets"] < before, 15)
    r.check("NPCs removed by their owner get local AI back", s["npc"]["puppets"] < before, f"{before} -> {s['npc']['puppets']}")
    r.check("the log says why", g.wait_log(RELEASED_BY_OWNER, 5, start) is not None)
    p.send("npcback")
    s = g.wait("puppets again", lambda s: s["npc"]["puppets"] > 0, 15)
    r.check("they become puppets again when the positions come back", s["npc"]["puppets"] > 0, s["npc"])

    # The bot comes back to 47: after the hold, every NPC is the host's again.
    p.send("orbit")
    s = g.wait("NPCs back with the host", lambda s: s["npc"]["clientOwns"] == 0 and s["npc"]["puppets"] == 0, 40)
    r.check("NPCs return to the host when the bot comes back", s["npc"]["puppets"] == 0, s.get("shared"))
    changes = [l for l in g.log()[start:] if "NPCs change hands" in l]
    r.metrics["hand-over messages"] = len(changes)
    r.check("no flipping back and forth (under 12 hand-over messages)", len(changes) < 12, len(changes))
    g.shot("back-together")
    r.note("bot: " + " / ".join(l for l in p.output() if "Shared NPCs" in l)[-400:])


def scenario_bodies_setup(g, r, ctx):
    """In a mission with the bot (as the npc scenario starts), unless already."""
    if g.status() and g.status().get("synced"):
        return
    if not g.running():
        g.launch()
        to_title(g, r)
    to_freeform(g, r)
    p = ctx["partner"]
    relay = p.start_relay()
    g.command(f"relay {relay}")
    g.command("host")
    code = g.wait("a join code", lambda s: s.get("relay", {}).get("code"), 30)["relay"]["code"]
    p.join(code, relay)
    r.check("the bot joins and syncs", g.wait("the bot in sync", lambda s: s.get("synced"), 60).get("synced"))
    time.sleep(5)


def scenario_bodies(g, r, ctx):
    """A body knocked out by 47: moved as the partner's word moves it (out of sight), pulled where
    it can be seen, and dragged as the partner's stream drags it; then the pause screen."""
    scenario_bodies_setup(g, r, ctx)
    start = len(g.log())
    # A body: the loneliest civilian knocked out, else killed, else the nearest NPC (one ignored
    # both the knock-out and the kill once, right after coming back from the bot: 2026-11-03).
    line = None
    for place, down in [("lonely 0.7", "knockout 3 1"), ("lonely 0.7", "takedown 2 1"), ("behind 0.7", "takedown 2 1")]:
        g.command(place)
        time.sleep(2)
        g.command(down)
        time.sleep(9)  # it falls and comes to rest
        g.command("body")
        line = g.wait_log(r"body +\| .* at \(-?[\d.]+, -?[\d.]+, -?[\d.]+\)", 5, start)
        if line:
            break
        r.note(f"no body after '{place}' + '{down}'")
    r.check("a body to move (knocked out, or killed)", line is not None, line)
    if not line:
        return
    g.shot("body-before")
    done_rx = r"body +\| .* (lies where the partner left it|couldn't be pulled)"

    def moved(what, command, shot_after=None, wait=12, at_least=1.0):
        s0 = len(g.log())
        g.command(command)
        if shot_after:
            time.sleep(shot_after)
            g.shot(what + "-moving")
        done = g.wait_log(done_rx, wait, s0)
        # (0.13.95: "(0.26 m off, pulled 2.6 m, moved 2.4 m, 0 hops, try 1)": how far it really went.)
        off = numbers(done, r"\(([\d.]+) m off, pulled [\d.]+ m, moved ([\d.]+) m")
        r.metrics[what + ": m off, m moved"] = off
        r.check(f"{what}: it really moved (over {at_least:g} m) and lies where it was put (under 0.6 m off)",
                done is not None and "lies where" in done and off and off[1] > at_least and off[0] < 0.6, done)
        g.shot(what + "-done")
        return s0

    moved("moved out of sight (the partner's word)", "bodymove here")
    moved("pulled in sight", "bodymove pull", shot_after=0.8)
    # (The drag's target is a fixed spot ahead of our 47: how far that is from where the body lies
    # depends on where it fell, under a metre this layout.)
    s0 = moved("dragged (the partner's stream)", "bodymove drag", shot_after=1.5, wait=15, at_least=0.5)
    r.check("dragged, it is pulled along", g.wait_log(r"pulled along with their drag", 2, s0) is not None)
    g.command("bodymove")
    r.note(g.wait_log(r"bodymove *\| \d+ being placed", 5, s0) or "(no bodymove summary)")

    # The partner's pause screen (its preview: the game isn't paused for it).
    g.command("pausescreen")
    time.sleep(1.2)
    g.shot("pause-screen")
    r.check("no crash through all of it", g.running() and not os.path.exists(g.cmd + ".crash"))

def scenario_bodyprobe(g, r, ctx):
    """Engine probe: each way of moving a body, on a knocked out NPC, where it really ends up."""
    scenario_bodies_setup(g, r, ctx)
    start = len(g.log())
    g.command("lonely 0.7"); time.sleep(2)
    g.command("knockout 3 1"); time.sleep(9)
    for m in (0, 1, 4, 2, 3):
        s0 = len(g.log())
        g.command(f"bodyprobe {m} 3")
        time.sleep(1.0)
        g.shot(f"probe-{m}-1s")
        time.sleep(2.5)
        g.shot(f"probe-{m}-end")
        for line in g.log()[s0:]:
            if "bodyprobe" in line:
                r.note(line.split("| ", 1)[-1])
        time.sleep(1.5)
    r.check("no crash through the probe", g.running() and not os.path.exists(g.cmd + ".crash"))


def scenario_restart(g, r, ctx):
    s = g.status()
    if not s or not s.get("synced"):
        r.check("restart needs the npc scenario first", False)
        return

    for who, restart in (("local", g.command), ("partner", ctx["partner"].send)):
        epoch, scene = s["epoch"], s["scene"]
        skipped = s["npc"]["emptyCandidates"]
        start = len(g.log())
        restart("restart")
        r.check(f"{who} restart clears the old scene", g.wait_log(r"scene\s+\| clearing \(", 30, start) is not None)
        s = g.wait(f"a new synced mission after the {who} restart",
                   lambda s: s.get("inScene") and s.get("synced") and s.get("scene") == scene and s["epoch"] != epoch,
                   150)
        r.check(f"{who} restart returns to co-op without a crash", g.running() and not os.path.exists(g.cmd + ".crash"),
                f"epoch {epoch} to {s['epoch']}")
        r.check(f"{who} restart without the NPC scan guard skipping an actor",
                s["npc"]["emptyCandidates"] == skipped,
                f"skip count {skipped} to {s['npc']['emptyCandidates']}")
        registry = re.findall(r"lifetime\s*\| level (?:7|8|9|10): .* enabled IDs \d+ empty (\d+) \(first -?\d+\) invalid (\d+)",
                              "\n".join(g.log()[start:]))
        r.check(f"{who} restart publishes only live enabled actor slots during activation",
                bool(registry) and all(empty == invalid == "0" for empty, invalid in registry), registry)
        since = "\n".join(g.log()[start:])
        r.check(f"{who} restart deletes the stand-in inside the game's clear",
                re.search(r"lifetime\s*\| deleted the stand-in with the scene's entities", since) is not None
                and re.search(r"lifetime\s*\| kept the stand-in", since) is None,
                (re.findall(r"lifetime\s*\| (?:deleted|kept) the stand-in.*", since) or ["neither line"]))
        g.shot(f"after-{who}-restart")


def scenario_pickup(g, r, ctx):
    """A real pickup by our 47 (E pressed by an item): ZHMModSDK issue #362 says the game crashes on
    every pickup on 3.300 with the mod loader in. In a mission (after npc)."""
    if not g.status() or not g.status().get("inScene"):
        r.check("pickup needs the npc scenario first", False)
        return
    import ctypes
    from ctypes import wintypes

    class KEYBDINPUT(ctypes.Structure):
        _fields_ = [("wVk", wintypes.WORD), ("wScan", wintypes.WORD), ("dwFlags", wintypes.DWORD), ("time", wintypes.DWORD),
                    ("dwExtraInfo", ctypes.c_size_t)]

    class INPUT(ctypes.Structure):
        class _U(ctypes.Union):
            _fields_ = [("ki", KEYBDINPUT), ("pad", ctypes.c_byte * 32)]
        _anonymous_ = ("u",)
        _fields_ = [("type", wintypes.DWORD), ("u", _U)]

    def key(scan, down):
        i = INPUT(type=1)
        i.ki = KEYBDINPUT(0, scan, 0x0008 | (0 if down else 0x0002), 0, 0)
        ctypes.windll.user32.SendInput(1, ctypes.byref(i), ctypes.sizeof(INPUT))

    start = len(g.log())
    picked = None
    for attempt in range(3):
        s0 = len(g.log())
        # The nearest loose item laid on the floor in front of 47 (no walking to it: a spot by an
        # item can be inside a wall or off the level).
        g.command("pickup bring")
        line = g.wait_log(r"pickup *\| ", 6, s0) or ""
        m = re.search(r"pickup *\| (\d+) (.*) brought to", line)
        if not m:
            r.check("a loose item to pick up near 47", False, line[-150:])
            return
        item, name = m.group(1), m.group(2)
        time.sleep(2.0)
        g.shot(f"pickup-before-{attempt}")
        # F (pick up, as the game's prompt shows): tapped, then held a moment (some items take a hold).
        key(0x21, True); time.sleep(0.15); key(0x21, False)
        time.sleep(1.0)
        key(0x21, True); time.sleep(0.9); key(0x21, False)
        time.sleep(2.5)
        if not g.running():
            break
        s1 = len(g.log())
        g.command(f"pickup check {item}")
        held = g.wait_log(r"pickup *\| ", 6, s1) or ""
        if "held by 47" in held:
            picked = name
            break
    r.metrics["pickup"] = picked or "nothing picked up"
    r.check("the game runs on after 47 picks an item up (SDK issue #362)", g.running() and not os.path.exists(g.cmd + ".crash"))
    r.check("47 holds the item", picked is not None, picked)
    g.shot("pickup-after")
    time.sleep(3)
    r.check("still running 3 s after the pickup", g.running())


def check_peer_item_pickup(g, r, partner):
    """Cover both a map item and a drop with its own inventory ID in the other game."""
    since = len(g.log())
    g.command("standinitem placed")
    pattern = r"\| placed (\d+) repo ([0-9A-Fa-f-]+)"
    line = g.wait_log(pattern, 2, since)
    if not r.check("there is a nearby scene item for the pickup test", line, line):
        return
    placed, repo = re.search(pattern, line).groups()

    def check_models(name, *patterns):
        deadline = time.monotonic() + 6
        while True:
            since = len(g.log())
            g.command(f"standinitem status {placed}")
            state = g.wait_log(r"\| models", 1, since) or ""
            if all(re.search(p, state) for p in patterns):
                return r.check(name, True, state)
            if time.monotonic() >= deadline:
                return r.check(name, False, state)
            time.sleep(0.2)

    original_hidden = rf"placed {placed} entity \d+ visible 0 pickup 0"
    carried = rf"{repo} slot 0 entity \d+ visible 1 pickup 0"
    stowed = rf"{repo} slot -1 entity \d+ visible 0 pickup 0"
    try:
        partner.send(f"itemid {placed}")
        partner.send("takeitem")
        partner.send(f"hold {repo}")
        check_models("the partner picks up a scene item", original_hidden, carried)

        # The original can disappear into inventory. Its drop then has a new ID and
        # no scene spawner to hide the copy when it goes back into the partner's hand.
        partner.send("itemid 3")
        for cycle in (1, 2):
            partner.send(f"dropitem {repo}")
            check_models(f"drop {cycle} shows only the pickable copy", original_hidden, stowed,
                         r"world 3 entity \d+ visible 1 pickup 1")
            partner.send("takeitem")
            partner.send(f"hold {repo}")
            time.sleep(3)  # Check again after the dropped model's placement pin would expire.
            check_models(f"pickup {cycle} leaves no visible floor copy", original_hidden, carried,
                         r"world 3 entity \d+ visible 0 pickup 0")
    finally:
        partner.send("hold")
        partner.send("itemid 1")


def scenario_extras(g, r, ctx):
    """0.13.96, in a mission with the bot: the flight recorder, the guarded calls, held items given
    to the stand-in over and over (the rifle crash), the script sync's list, NPC ids, game files."""
    if not g.status() or not g.status().get("synced"):
        r.check("extras needs the npc scenario first", False)
        return
    start = len(g.log())
    log = g.log()
    r.check("the log says how the game's settings file stands", last_line(log[:25], r"game files: thumbs\.dat") is not None,
            (last_line(log[:25], "game files:") or "")[-140:])
    names = numbers(last_line(log[:25], "crash reports:"), r"crash reports: (\d+) of the mod's functions")
    r.check("crash reports can name the mod's functions", names is not None and names[0] > 1000, last_line(log[:25], "crash reports:"))

    # A fault inside a guarded call: caught, the game goes on, and it is in the crash file as caught.
    g.command("guardtest")
    time.sleep(2)
    crash = g.cmd + ".crash.caught"
    text = open(crash, encoding="utf-8", errors="replace").read() if os.path.exists(crash) else ""
    r.check("a fault in a guarded call is caught and the game goes on", g.running() and "caught by the mod" in text and "guardtest" in text, text[:200])
    r.check("the report names the mod's function and what the mod was doing", "FaultForTest" in text and "the mod was in:" in text and "code:" in text,
            [l for l in text.splitlines() if "hitmancoop" in l.lower()][:2])

    camera = "F3F8AC31-195D-4701-9E7C-775D621A405A"
    for slot, attach in (("hand", 0), ("back", 3)):
        since = len(g.log())
        g.command(f"standinitem {attach} 0 {camera}")
        handled = g.wait_log(rf"\|\s+attach {attach} weapon 0 \[{camera}\]", 5, since)
        request = g.wait_log(rf"(?i)(asked for {camera}|{camera} can't be made here)", 2, since)
        r.check(f"the stand-in's {slot} skips creating the camera", bool(handled) and not request and g.running(),
                request or handled or "stand-in command result missing")
        g.command(f"standinitem {attach} 0 off")

    partner = ctx["partner"]
    repo = "1A11A060-358C-4054-98EC-D3491AF1D7C6"

    def model_id(pattern):
        deadline = time.monotonic() + 8
        while g.running() and time.monotonic() < deadline:
            since = len(g.log())
            g.command("standinitem status")
            line = g.wait_log(pattern, 1, since)
            if line:
                return re.search(pattern, line).group(1)
        return None

    partner.send(f"hold {repo}")
    hand = model_id(rf"{repo} slot 0 entity (\d+) visible 1 pickup 0")
    partner.send(f"hold back {repo}")
    back = model_id(rf"{repo} slot 3 entity (\d+) visible 1 pickup 0")
    r.check("hand to back keeps one visible, non-interactive model", hand is not None and back == hand, (hand, back))

    partner.send(f"dropitem {repo}")
    loose = model_id(r"world 1 entity (\d+) visible 1 pickup 1")
    parked = model_id(rf"{repo} slot -1 entity (\d+) visible 0 pickup 0")
    r.check("dropping leaves the world item as the visible, pickable model", loose is not None and parked == hand, (loose, parked))

    partner.send("takeitem")
    retired = model_id(r"world 1 entity (\d+) visible 0 pickup 0")
    partner.send(f"hold {repo}")
    redrawn = model_id(rf"{repo} slot 0 entity (\d+) visible 1 pickup 0")
    r.check("picking up hides the world model and reuses the visible hand model",
            loose is not None and retired == loose and hand is not None and redrawn == hand, (loose, retired, hand, redrawn))
    partner.send(f"dropitem {repo}")
    redropped = model_id(r"world 1 entity (\d+) visible 1 pickup 1")
    r.check("dropping again reuses the same pickable world model", loose is not None and redropped == loose, (loose, redropped))
    partner.send("takeitem")
    check_peer_item_pickup(g, r, partner)

    # The flight recorder: holds the detail the log leaves out, and saves.
    g.command("blackbox")
    time.sleep(1.5)
    box = g.cmd + ".blackbox.txt"
    lines = open(box, encoding="utf-8", errors="replace").read().splitlines() if os.path.exists(box) else []
    cats = {l[26:36].strip() for l in lines if len(l) > 38}
    r.metrics["flight recorder"] = f"{len(lines)} lines, categories {sorted(cats)[:14]}"
    r.check("the flight recorder saves, with more than the log has", len(lines) > 100 and {"standin", "npctable"} <= cats, sorted(cats)[:12])

    # The level's interactions, for the script sync, and NPCs by repository id.
    s0 = len(g.log())
    g.command("script list 6")
    g.command("pins")
    time.sleep(2)
    out = g.log()[s0:]
    sc = numbers(last_line(out, r"interactions watched"), r"(\d+) interactions watched, (\d+) of a shared kind")
    r.metrics["script sync"] = (last_line(out, r"interactions watched") or "")[-170:]
    r.check("the level's interactions are found for the script sync", sc is not None and sc[0] > 5 and sc[1] > 0, sc)
    # 47 used nothing all this time: the level's own pins (its "use" prompts repeat one all the
    # time) must never have been told to the partner as his doing.
    told = numbers(last_line(out, r"interactions watched"), r"pins seen, (\d+) told")
    rep = numbers(last_line(out, r"interactions watched"), r"(\d+) repeating")
    r.check("the script sync tells nothing while 47 uses nothing (the level's repeating pins are recognised)",
            told is not None and told[0] == 0 and rep is not None and rep[0] > 0, (last_line(out, r"interactions watched") or "")[-170:])
    ids = numbers(last_line(out, r"known by repository id"), r"(\d+) of (\d+) NPCs known by repository id")
    r.metrics["NPC ids"] = (last_line(out, r"known by repository id") or "")[-90:]
    r.check("NPCs are known by repository id (for claims from the game's own events)", ids is not None and ids[0] > 0, ids)
    r.check("still running", g.running())
    g.shot("extras")


# --- the story scenario: a person plays the host, the bot is the guest ---------------------------

def poll(find, timeout, g=None, every=0.5, p=None):
    """Calls find() until it returns something, for up to timeout seconds. None if it never does."""
    end = time.time() + timeout
    while True:
        found = find()
        if found:
            return found
        if time.time() >= end:
            return None
        if g is not None and not g.running():
            raise Failed("the game closed in the middle of the story scenario")
        if p is not None and p.bot is not None and p.bot.poll() is not None:
            raise Failed("the bot exited in the middle of the story scenario (see bot.log)")
        time.sleep(every)


def ask(r, p, text):
    """Tells the person at the game what to do: a chat toast from the bot, a beep, and the report."""
    r.note("YOU: " + text)
    p.send("chat " + text)
    try:
        import winsound
        winsound.Beep(880, 250)
    except Exception:
        pass


def bot_stamp(line):
    found = re.match(r"\[\s*([\d.]+)\]", line)
    return float(found.group(1)) if found else None


def bot_sent_at(lines, text, since):
    """When the bot said it sent the event whose command text ends in `text`, in its own seconds."""
    for line in lines[since:]:
        if "Sent world event" in line and text in line:
            return bot_stamp(line)
    return None


def answer_time(lines, text, since, answer_index):
    """Seconds from the bot sending `text` to the answer on that line of its output, or None."""
    sent, got = bot_sent_at(lines, text, since), bot_stamp(lines[answer_index])
    return None if sent is None or got is None else round(got - sent, 2)


def scenario_story(g, r, ctx):
    """Talk To and story state between a person's game (the host) and the bot (the guest).

    The person loads a story mission and presses one Talk To; everything else is the bot's. Each
    build speaks its own story protocol (see story.py), so the steps are the same and the
    messages differ. What it checks:
      - the host found the mission's conversations, and its story state reaches the guest unasked;
      - a conversation the host starts is announced to the guest, and so is its end;
      - a conversation the guest asks for is granted or refused by the host, and one the guest
        reports finished is completed in the host's game.
    The bot has no game: it cannot play a scene, so "finished" is the bot's word alone, and it
    does not ask for the conversation's NPC as a real guest's game would.
    """
    p = ctx["partner"]
    if not g.running():
        g.launch()
        to_title(g, r)
    if p.bot is None:
        relay = p.start_relay()
        g.command(f"relay {relay}")
        g.command("host")
        code = g.wait("a join code", lambda s: s.get("relay", {}).get("code"), 30)["relay"]["code"]
        p.join(code, relay)
        # Before the person spends minutes loading: a bot that never connected shows no toasts.
        g.wait("the bot connected", lambda s: s.get("state") == "Connected", 40)
    protocol = story.protocol_of(g.log())
    r.check("story: the log names the protocol", protocol is not None, protocol)
    old = protocol == 47
    r.metrics["story protocol"] = protocol

    ask(r, p, "Load a story mission now (Dartmoor is the reference). Waiting up to 15 minutes.")
    mark = len(g.log())
    s = g.wait("a story mission with the bot in sync",
               lambda s: s.get("inScene") and s.get("synced") and s.get("location") not in ("", "thefacility"), 900)
    r.metrics["story mission"] = s.get("location")
    time.sleep(12)  # the intro, and the actors of the conversations resolving

    # The bot far from everyone: the host hands NPCs near the partner over, and a conversation
    # whose NPC the guest runs is another test.
    here = (g.status() or {}).get("local") or [0, 0, 0]
    p.send(f"at {here[0] + 300:.1f} {here[1] + 300:.1f} {here[2]:.1f}")
    time.sleep(4)  # an owner check and a hand-over, should any NPC stand where the bot went
    away = poll(lambda: (g.status() or {}).get("npc", {}).get("clientOwns") == 0, 45, g)
    r.check("story: with the bot far away every NPC is the host's", bool(away), (g.status() or {}).get("shared"))

    # --- what the host found in the mission ---
    log = g.log()
    if old:
        found = last_line(log[mark:], r"host-controlled conversations")
        counts = numbers(found, r"(\d+) host-controlled conversations, (\d+) scripted actions, (\d+) shared mission values")
        r.check("story: the host found the mission's conversations", bool(counts and counts[0] > 0), (found or "")[-140:])
        r.metrics["story discovery (conversations, scripted actions, shared values)"] = counts
    else:
        # (Logged at sync: before the mark if an earlier scenario left the game in this mission.)
        authority = g.wait_log(r"negotiated story authority: (on|off)", 20, mark) or last_line(g.log(), r"negotiated story authority: (on|off)")
        r.check("story: story authority is on with the bot", bool(authority and authority.endswith("on")), (authority or "")[-60:])
        gates = last_line(g.log()[mark:], r"talk prompt gates: \d+ of \d+")
        actors = last_line(g.log()[mark:], r"talk actors: \d+ of \d+ resolved")
        prompts = story.prompts_50(g.log(), mark)
        r.check("story: the host found the mission's conversations", len(prompts) > 0, f"{len(prompts)} prompts with an actor")
        r.metrics["story discovery"] = " / ".join(x.split("| ", 1)[-1] for x in (gates, actors) if x)

    # --- the host's story state reaches the guest unasked ---
    since = len(p.output())
    if old:
        got = poll(lambda: story.hex_events(p.output(), "Coop_StoryState", since), 14, g)
        values = [v for _, data in got or [] for v in (story.unpack_values(data) or [])]
        r.check("story: the host's mission values reach the guest", bool(values), f"{len(values)} values in {len(got or [])} messages")
        r.metrics["story snapshot"] = f"{len(values)} values, {sum(1 for _, v in values if v)} not false"
    else:
        got = poll(lambda: [x for x in story.gate_revisions(p.output(), since) if x[1] == "full"], 14, g)
        r.check("story: the host's gate snapshot reaches the guest", bool(got), f"{len(got[0][2])} entries" if got else "")
        r.metrics["story snapshot"] = f"full revision, {len(got[0][2])} entries" if got else None

    # --- a conversation the host starts ---
    taken = None  # the key of the conversation the person used
    ask(r, p, "Press Talk To on an NPC and let the conversation play to its end. Waiting 7 minutes.")
    log_at, bot_at = len(g.log()), len(p.output())
    if old:
        def host_began():
            logged = [t for t in story.talk_lines_47(g.log(), log_at) if t[3] == story.HOST]
            if logged:
                return logged
            # The host skips the log line when the change falls on a snapshot frame: the bot's copy then.
            return [(len(g.log()) - 1, t.key, t.revision, t.phase, t.command) for _, d in story.hex_events(p.output(), "Coop_TalkState", bot_at)
                    for t in [story.unpack_talk(d)] if t and t.phase == story.HOST][:1]
        began = poll(host_began, 420, g, p=p)
        if not r.check("story: the host's Talk To is logged as the host's conversation", bool(began), began and f"{began[0][1]:016x} rev {began[0][2]}"):
            r.note("no Talk To was pressed in time: the host-conversation checks are skipped")
        else:
            index, key, revision = began[0][:3]
            taken = key
            talk_at = max(bot_at, len(p.output()) - 20)  # (roughly where the conversation began in the bot's output)
            told = poll(lambda: [t for _, d in story.hex_events(p.output(), "Coop_TalkState", bot_at)
                                 for t in [story.unpack_talk(d)] if t and t.key == key and t.phase == story.HOST], 6, g)
            r.check("story: the guest is told the host is in that conversation", bool(told), told and told[0])
            def host_ended():
                logged = [t for t in story.talk_lines_47(g.log(), index + 1) if t[1] == key and t[3] != story.HOST]
                if logged:
                    return logged
                return [(0, t.key, t.revision, t.phase, t.command) for _, d in story.hex_events(p.output(), "Coop_TalkState", bot_at)
                        for t in [story.unpack_talk(d)] if t and t.key == key and t.revision > revision and t.phase != story.HOST][:1]
            ended = poll(host_ended, 300, g, p=p)
            how = ended and ("finished" if ended[0][4] in (story.DONE, story.PROCEED, story.SUCCESS) else "cancelled")
            r.check("story: the host's conversation ends in the log", bool(ended), ended and f"{how}: phase {ended[0][3]} command {ended[0][4]}")
            r.metrics["story host conversation"] = how
            if ended:
                told = poll(lambda: [t for _, d in story.hex_events(p.output(), "Coop_TalkState", bot_at)
                                     for t in [story.unpack_talk(d)] if t and t.key == key and t.revision >= ended[0][2] and t.phase != story.HOST], 6, g)
                r.check("story: the guest is told how it ended", bool(told and told[0].command == ended[0][4]), told and told[0])
            # Changes only: the 5 s snapshot repeats every value, whether it moved or not.
            before, moved = {}, set()
            for at, d in story.hex_events(p.output(), "Coop_StoryState", bot_at):
                for value_key, value in story.unpack_values(d) or []:
                    if at >= talk_at and before.get(value_key, value) != value:
                        moved.add(value_key)
                    before[value_key] = value
            r.metrics["story values that changed for the guest from the host conversation on"] = len(moved)
    else:
        began = poll(lambda: story.talk_sent_50(g.log(), "H", log_at), 420, g, p=p)
        if not r.check("story: the host's Talk To is announced as the host's conversation", bool(began), began and f"prompt {began[0][2]:016x} actor {began[0][1]:016x} serial {began[0][3]}"):
            r.note("no Talk To was announced in time (not pressed, or the cast was not the host's within 1.5 s): the host-conversation checks are skipped")
            dropped = last_line(g.log()[log_at:], r"talk request [0-9a-f]{16} dropped")
            if dropped:
                r.note("host: " + dropped.split("| ", 1)[-1])
        else:
            index, actor, key, serial = began[0][:4]
            taken = key
            talk_at = max(bot_at, len(p.output()) - 20)
            wire = f"{key} {actor} {serial}"
            told = poll(lambda: [x for x in story.text_events(p.output(), "Coop_Talk", bot_at) if x[1] == "H " + wire], 6, g)
            r.check("story: the guest is told the host is in that conversation", bool(told), told and told[0][1])
            p.send("worldevent Coop_Talk A " + wire)  # as a guest's game answers
            ended = poll(lambda: [x for x in story.talk_results_50(g.log(), index) if x[2] == actor and x[3] == serial], 300, g, p=p)
            how = ended and ("finished" if ended[0][1] == "D" else "cancelled")
            r.check("story: the host's conversation ends in the log", bool(ended), ended and f"{how}: result {ended[0][1]}")
            r.metrics["story host conversation"] = how
            if ended:
                told = poll(lambda: [x for x in story.gate_revisions(p.output(), bot_at) if f"{ended[0][1]} {wire}" in x[2]], 10, g)
                r.check("story: the guest is told how it ended", bool(told), told and told[0][2][:4])
            deltas = [x for x in story.gate_revisions(p.output(), talk_at) if x[1] == "delta"]
            r.metrics["story gate entries that changed for the guest from the host conversation on"] = sum(len(x[2]) for x in deltas)

    # --- conversations the guest asks for ---
    ask(r, p, "Hands off now: the bot asks for conversations as the guest. Watch the NPCs, about 2 minutes.")
    limit = 40
    tally = collections.Counter()
    granted = None
    if old:
        log_at = len(g.log())
        g.command("script list 1000000")  # all of them: conversations have no place and sort last
        poll(lambda: story.talk_keys_47(g.log(), log_at), 8, g)
        time.sleep(0.7)  # the reply is one long line: read it once it is whole
        keys = story.talk_keys_47(g.log(), log_at)
        r.check("story: the game lists its conversations for the bot to ask for", bool(keys), f"{len(keys)} keys")
        keys = [k for k in keys if k != taken]
        if len(keys) > limit:
            r.note(f"asking for the first {limit} of {len(keys)} conversations only")
        for key in keys[:limit]:
            # Asked at revision 0 first. The host answers a request at its own revision with a
            # grant or a refusal, both one revision on; any other request with what it has, and
            # then the bot asks once more at that revision.
            revision, outcome = 0, "no answer"
            for attempt in range(2):
                bot_at = len(p.output())
                request = story.pack_talk(key, revision, story.READY, story.REQUEST)
                p.send("worldeventhex Coop_TalkRequest " + request)
                # (Ready at the revision asked with is the 5 s snapshot's copy, not an answer.)
                answer = poll(lambda: [(i, t) for i, d in story.hex_events(p.output(), "Coop_TalkState", bot_at)
                                       for t in [story.unpack_talk(d)]
                                       if t and t.key == key and not (t.phase == story.READY and t.revision == revision)], 2.5, g, 0.2, p)
                if not answer:
                    break
                at, talk = answer[0]
                if talk.phase == story.GUEST and talk.revision == revision + 1:
                    granted = (key, talk.revision, answer_time(p.output(), request, bot_at, at))
                    break
                if talk.phase != story.READY:
                    outcome = "busy or used"
                    break
                outcome = "refused"
                revision = talk.revision
            if granted:
                break
            tally[outcome] += 1
        r.metrics["story guest requests not granted"] = dict(tally)
        if r.check("story: the host grants a conversation the guest asks for", bool(granted), granted and f"{granted[0]:016x} rev {granted[1]}, answered in {granted[2]} s"):
            key, revision = granted[:2]
            r.metrics["story guest grant answered in (s)"] = granted[2]
            poll(lambda: (g.status() or {}).get("npc", {}).get("clientOwns"), 3, g)  # (set on the host's next actor scan)
            r.metrics["story NPCs handed to the guest with the grant"] = (g.status() or {}).get("npc", {}).get("clientOwns")
            end = None
            for command in (story.DONE, story.PROCEED, story.SUCCESS, story.CANCEL):
                bot_at = len(p.output())
                p.send("worldeventhex Coop_TalkRequest " + story.pack_talk(key, revision, story.READY, command))
                answer = poll(lambda: [t for _, d in story.hex_events(p.output(), "Coop_TalkState", bot_at)
                                       for t in [story.unpack_talk(d)] if t and t.key == key and t.revision > revision], 3, g, 0.2, p)
                if answer:
                    end = (command, answer[0])
                    break
            r.check("story: the host completes a conversation the guest reports finished",
                    bool(end and end[0] != story.CANCEL and end[1].command == end[0]),
                    end and f"sent command {end[0]}, host answered phase {end[1].phase} command {end[1].command}")
            r.metrics["story guest conversation"] = end and ("cancelled only" if end[0] == story.CANCEL else f"command {end[0]}, host phase {end[1].phase}")
    else:
        prompts = [x for x in story.prompts_50(g.log(), mark) if x[0] != taken]
        if len(prompts) > limit:
            r.note(f"asking for the first {limit} of {len(prompts)} conversations only")
        for number, (key, actor) in enumerate(prompts[:limit]):
            serial, token = 0, 1000 + number
            for _ in range(2):
                bot_at = len(p.output())
                request = f"R {key} {actor} {serial} {token}"
                log_at = len(g.log())  # (before sending: the host's refusal is logged within the send's own wait)
                p.send("worldevent Coop_Talk " + request)
                answer = poll(lambda: [(i, x.split()) for i, x in story.text_events(p.output(), "Coop_Talk", bot_at)
                                       if x[:1] in ("G", "N", "S") and x.split()[1:3] == [str(key), str(actor)]], 3, g, 0.2, p)
                if not answer:
                    # Protocol 49 refuses without a message: its log says so.
                    said_no = last_line(g.log()[log_at:], rf"talk request rejected actor {actor:016x} prompt {key:016x}")
                    tally["refused" if said_no else "no answer"] += 1
                    break
                at, parts = answer[0]
                if parts[0] == "G":
                    granted = (key, actor, int(parts[3]), answer_time(p.output(), request, bot_at, at))
                    break
                if parts[0] == "N":
                    tally["refused"] += 1
                    break
                serial = int(parts[3])  # the host is further on with this actor: ask again with its serial
            else:
                tally["serial never matched"] += 1
            if granted:
                break
        r.metrics["story guest requests not granted"] = dict(tally)
        if r.check("story: the host grants a conversation the guest asks for", bool(granted),
                   granted and f"prompt {granted[0]:016x} actor {granted[1]:016x} serial {granted[2]}, answered in {granted[3]} s"):
            key, actor, serial = granted[:3]
            wire = f"{key} {actor} {serial}"
            r.metrics["story guest grant answered in (s)"] = granted[3]
            log_at, bot_at = len(g.log()), len(p.output())
            p.send("worldevent Coop_Talk A " + wire)
            p.send("worldevent Coop_Talk D " + wire)
            ended = poll(lambda: [x for x in story.talk_results_50(g.log(), log_at) if x[2] == actor and x[3] == serial], 10, g, p=p)
            verify = last_line(g.log()[log_at:], rf"talk verify {key:016x} serial {serial} ")
            r.check("story: the host completes a conversation the guest reports finished", bool(ended and ended[0][1] == "D"),
                    (f"result {ended[0][1]}" if ended else "no result") + (" / " + verify.split("| ", 1)[-1] if verify else ""))
            r.metrics["story guest conversation"] = ended and f"result {ended[0][1]}"
            if ended:
                told = poll(lambda: [x for x in story.gate_revisions(p.output(), bot_at) if f"{ended[0][1]} {wire}" in x[2]], 10, g)
                r.check("story: the guest is told the host's result", bool(told), told and told[0][2][:4])

    r.check("story: the bot is still in sync at the end", bool((g.status() or {}).get("synced")), (g.status() or {}).get("state"))
    g.shot("story-end")
    ask(r, p, "Story test done. The game closes by itself.")
    time.sleep(4)


def scenario_netsim(r, ctx):
    """No game: the bot's host mode (a fake mission, NPCs walking circles) and the bot, through a
    local relay that adds lag, jitter and loss. Checks NPC sharing end to end over a bad link."""
    results, nettest = ctx["results"], ctx["nettest"]
    relay_log = open(os.path.join(results, "relay.log"), "w")
    relay = subprocess.Popen([sys.executable, "-I", os.path.join(ROOT, "server", "relay.py"), "--bind", "127.0.0.1", "--port", "47199",
                              "--lag", "60", "--jitter", "25", "--loss", "3"], stdout=relay_log, stderr=subprocess.STDOUT)
    host_out = open(os.path.join(results, "host.log"), "w")
    procs = [relay]
    try:
        time.sleep(1.5)
        # The local relay uses a join code. Leave the game's default host port alone.
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as probe:
            probe.bind(("", 0))
            port = str(probe.getsockname()[1])
        host = subprocess.Popen([nettest, "host", port, "--relay", "127.0.0.1:47199", "--seconds", "300"], stdout=host_out, stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL)
        procs.append(host)

        def host_lines():
            with open(os.path.join(results, "host.log"), encoding="utf-8", errors="replace") as f:
                return f.read().splitlines()

        def wait_host(pattern, timeout, since=0):
            end = time.time() + timeout
            while time.time() < end:
                for line in host_lines()[since:]:
                    if re.search(pattern, line):
                        return line
                time.sleep(0.25)
            return None

        line = wait_host(r"JOIN CODE:\s+(\S+)", 20)
        r.check("netsim: the host gets a join code from the relay", line is not None, line)
        if not line:
            return
        code = re.search(r"JOIN CODE:\s+(\S+)", line).group(1)
        partner = Partner(results, nettest)
        partner.join(code, "127.0.0.1:47199")
        procs.append(partner.bot)
        r.check("netsim: the bot joins and they are together", wait_host(r"sync: together in the mission", 30) is not None)

        time.sleep(14)
        stats = last_line(host_lines(), r"INFO stats: together")
        r.check("netsim: a health line every 10 s, with the link figures", stats is not None and "link rtt" in stats, (stats or "")[:250])
        rtt = numbers(stats, r"link rtt (\d+) ms")
        r.metrics["netsim rtt (relay adds 2 x 60 ms + jitter)"] = rtt
        r.check("netsim: the measured round trip reflects the added lag", rtt is not None and rtt[0] >= 100, rtt)
        check = wait_host(r"sync check: \d+ NPCs", 15)  # the first comes 5 s in; a part may be lost
        r.check("netsim: the sync check finds every NPC in place", check is not None and " 0 over 5 m" in check, (check or "")[:250])

        # The eight-actor fixture reaches a second row at z=40 (FakeWorld::Center).
        since = len(host_lines())
        partner.send("at 80 0 40")
        r.check("netsim: NPCs near the bot are handed to it", wait_host(r"to the client", 15, since) is not None)
        partner.send("npcwalk 1.2")
        time.sleep(24)
        lines = host_lines()
        stats = last_line(lines, r"INFO stats: together")
        puppets = numbers(stats, r"(\d+) puppets")
        r.check("netsim: they are puppets on the host", puppets is not None and puppets[0] > 0, (stats or "")[:300])
        check = last_line(lines, r"sync check: \d+ NPCs")
        r.metrics["netsim sync check (bot runs NPCs, walking, lossy link)"] = (check or "")[40:]
        r.check("netsim: walking puppets are where the bot has them", check is not None and " 0 over 5 m" in check, (check or "")[:300])
        held = numbers(stats, r"(\d+) held a frame, (\d+) dropped")
        r.metrics["netsim messages held a frame / dropped"] = held

        # A reliable removal releases actors missing from the bot's scene.
        since = len(host_lines())
        partner.send("npcdrop")
        r.check("netsim: NPCs removed by their owner get local AI back", wait_host(RELEASED_BY_OWNER, 14, since) is not None)
        since = len(host_lines())
        partner.send("npcback")
        time.sleep(12)
        stats = last_line(host_lines()[since:], r"INFO stats: together")
        puppets = numbers(stats, r"(\d+) puppets")
        r.check("netsim: and become puppets again when they come back", puppets is not None and puppets[0] > 0, (stats or "")[:200])

        # The bot comes back: the host runs everything again once the hold is over.
        partner.send("orbit")
        time.sleep(16)
        stats = last_line(host_lines(), r"INFO stats: together")
        puppets = numbers(stats, r"(\d+) puppets")
        r.check("netsim: NPCs go back to the host when the bot comes back", puppets is not None and puppets[0] == 0, (stats or "")[:200])
        changes = [l for l in host_lines() if "change hands" in l]
        r.check("netsim: no flipping back and forth", len(changes) < 12, len(changes))

        since = len(host_lines())
        partner.send("quit")
        r.check("netsim: the host logs the partner leaving, with the link summary", wait_host(r"partner gone: .*rtt", 15, since) is not None)
    finally:
        for p in reversed(procs):
            if p.poll() is None:
                p.terminate()
                try:
                    p.wait(10)
                except subprocess.TimeoutExpired:
                    p.kill()


def fake_game(folder, version, loader):
    """A game folder whose Retail/HITMAN3.exe says it is game `version`: a copy of a small PE file
    (an SDK DLL) with its version numbers changed."""
    retail = os.path.join(folder, "Retail")
    os.makedirs(retail, exist_ok=True)
    data = bytearray(open(loader, "rb").read())
    at = data.find(b"\xbd\x04\xef\xfe")
    while at >= 0 and struct.unpack_from("<I", data, at + 4)[0] != 0x00010000:
        at = data.find(b"\xbd\x04\xef\xfe", at + 1)
    major, minor, build = (int(x) for x in version.split("."))
    struct.pack_into("<IIII", data, at + 8, (major << 16) | minor, build << 16, (major << 16) | minor, build << 16)
    open(os.path.join(retail, "HITMAN3.exe"), "wb").write(bytes(data))
    return retail


def sha(path):
    import hashlib
    return hashlib.sha256(open(path, "rb").read()).hexdigest() if os.path.exists(path) else None


def scenario_installers(r, ctx):
    """No game: fake game folders (3.290.1 and 3.280.0, one with another mod and its loader), the
    Windows installer (and the Linux one through WSL, if there is one): the right build goes in,
    the other mod stays, uninstall puts the folder back as it was."""
    stage = ctx["stage"]
    root = os.path.join(ctx["results"], "installers")
    for version, folder in (("3.290.1", "files"), ("3.280.0", "files-3.280")):
        game = os.path.join(root, "win-" + version, "HITMAN 3")
        retail = fake_game(game, version, os.path.join(stage, "files", "ZHMModSDK.dll"))
        # Someone else's mod and mod loader there already.
        os.makedirs(os.path.join(retail, "mods"), exist_ok=True)
        open(os.path.join(retail, "ZHMModSDK.dll"), "wb").write(b"their loader")
        open(os.path.join(retail, "mods", "Other.dll"), "wb").write(b"their mod")
        open(os.path.join(retail, "mods.ini"), "w").write("[sdk]\n[Other]\n")
        before = {os.path.relpath(os.path.join(d, n), retail): sha(os.path.join(d, n)) for d, _, fs in os.walk(retail) for n in fs}
        out = subprocess.run(["powershell", "-NoProfile", "-ExecutionPolicy", "Bypass", "-File", os.path.join(stage, "installer.ps1"),
                              "-GamePath", game, "-Quiet", "-NoFirewall"], capture_output=True, text=True, timeout=120)
        ours = sha(os.path.join(stage, folder, "ZHMModSDK.dll"))
        r.check(f"installers: Windows, game {version}: the {folder} build goes in", out.returncode == 0 and sha(os.path.join(retail, "ZHMModSDK.dll")) == ours and
                sha(os.path.join(retail, "mods", "HitmanCoop.dll")) == sha(os.path.join(stage, folder, "mods", "HitmanCoop.dll")),
                (out.stdout + out.stderr).strip().splitlines()[-1:] if out.returncode else "")
        ini = open(os.path.join(retail, "mods.ini")).read()
        r.check(f"installers: Windows, game {version}: the other mod is kept on", "[Other]" in ini and "[HitmanCoop]" in ini, ini.replace("\n", " "))
        out = subprocess.run(["powershell", "-NoProfile", "-ExecutionPolicy", "Bypass", "-File", os.path.join(stage, "installer.ps1"),
                              "-GamePath", game, "-Uninstall", "-Quiet", "-NoFirewall"], capture_output=True, text=True, timeout=120)
        after = {os.path.relpath(os.path.join(d, n), retail): sha(os.path.join(d, n)) for d, _, fs in os.walk(retail) for n in fs if not n.startswith("HitmanCoop-install")}
        r.check(f"installers: Windows, game {version}: uninstall puts it back as it was", out.returncode == 0 and after == before,
                sorted(set(after.items()) ^ set(before.items()))[:4])

    # The setup (no PowerShell): install, an update over an older install (the backups must stay the
    # player's own files, not our older ones), uninstall back to the original folder.
    setup = os.path.join(ctx["stage"], "HitmanCoop-Setup.exe")
    if not os.path.exists(setup):
        r.note("installers: no HitmanCoop-Setup.exe in the stage")
    else:
        for version, folder in (("3.290.1", "files"), ("3.280.0", "files-3.280")):
            game = os.path.join(root, "setup-" + version, "HITMAN 3")
            retail = fake_game(game, version, os.path.join(stage, "files", "ZHMModSDK.dll"))
            os.makedirs(os.path.join(retail, "mods"), exist_ok=True)
            open(os.path.join(retail, "ZHMModSDK.dll"), "wb").write(b"their loader")
            open(os.path.join(retail, "mods", "Other.dll"), "wb").write(b"their mod")
            open(os.path.join(retail, "mods.ini"), "w").write("[sdk]\n[Other]\n")
            # 0.13.96: a settings file as the game ships it (3.290.1: with the line; 3.280.0: without).
            thumbs = os.path.join(retail, "thumbs.dat")
            shipped = b"# System config file for the engine\r\n\r\n[application]\r\nForceVSync=0\r\n" + \
                (b"OnlineDisableAutoReconnect=1\r\n" if version == "3.290.1" else b"") + b"NO_RESOURCEDB=1\r\n\r\n[Hitman5]\r\nusegamecontroller=1\r\n"
            open(thumbs, "wb").write(gamecfg.encrypt(shipped))
            before = {os.path.relpath(os.path.join(d, n), retail): sha(os.path.join(d, n)) for d, _, fs in os.walk(retail) for n in fs}
            log = os.path.join(root, "setup-" + version + ".log")

            def run(*extra):
                return subprocess.run([setup, "--silent", "--game", game, "--log", log, *extra], capture_output=True, text=True, timeout=180)

            out = run()
            said = open(log, encoding="utf-8", errors="replace").read().strip().splitlines()[-1:] if os.path.exists(log) else []
            r.check(f"installers: setup, game {version}: the {folder} build goes in", out.returncode == 0 and
                    sha(os.path.join(retail, "ZHMModSDK.dll")) == sha(os.path.join(stage, folder, "ZHMModSDK.dll")) and
                    sha(os.path.join(retail, "mods", "HitmanCoop.dll")) == sha(os.path.join(stage, folder, "mods", "HitmanCoop.dll")), said)
            tuned, ok = gamecfg.decrypt(open(thumbs, "rb").read())
            kept = os.path.join(retail, "thumbs.dat.before-hitmancoop")
            r.check(f"installers: setup, game {version}: the game's settings file is tuned, still valid, and the original kept",
                    ok and b"OnlineDisableAutoReconnect=0\r\n" in tuned and b"OnlineDisableAutoReconnect=1" not in tuned and
                    tuned.replace(b"OnlineDisableAutoReconnect=0\r\n", b"OnlineDisableAutoReconnect=1\r\n" if version == "3.290.1" else b"") == shipped and
                    os.path.exists(kept) and gamecfg.decrypt(open(kept, "rb").read())[0] == shipped, tuned[-120:])
            r.check(f"installers: setup, game {version}: the mod's function names are installed", os.path.getsize(os.path.join(retail, "mods", "HitmanCoop.sym")) > 50000)
            # An "older version" of ours in place, then the update over it: the backup must still hold
            # their loader only.
            open(os.path.join(retail, "mods", "HitmanCoop.dll"), "wb").write(b"our older version")
            open(os.path.join(retail, "ZHMModSDK.dll"), "wb").write(b"our older loader")
            out2 = run()
            backups = [os.path.join(d, n) for d, _, fs in os.walk(os.path.join(retail, "HitmanCoop-backup")) for n in fs]
            r.check(f"installers: setup, game {version}: an update backs up nothing of ours", out2.returncode == 0 and
                    all(open(b, "rb").read() in (b"their loader",) for b in backups) and len(backups) == 1, [os.path.relpath(b, retail) for b in backups])
            out3 = run("--uninstall", "--remove-settings")
            after = {os.path.relpath(os.path.join(d, n), retail): sha(os.path.join(d, n)) for d, _, fs in os.walk(retail) for n in fs if not n.startswith("HitmanCoop-install")}
            r.check(f"installers: setup, game {version}: uninstall puts it back as it was", out3.returncode == 0 and after == before,
                    sorted(set(after.items()) ^ set(before.items()))[:4])
            # Asked not to touch the game's settings: not touched.
            out4 = run("--no-game-tweaks")
            r.check(f"installers: setup, game {version}: --no-game-tweaks leaves the game's settings file alone", out4.returncode == 0 and
                    sha(thumbs) == before["thumbs.dat"] and not os.path.exists(kept))
            run("--uninstall", "--remove-settings")

    wsl = shutil.which("wsl.exe") or shutil.which("wsl")
    if not wsl:
        r.note("installers: no WSL here, the Linux installer wasn't run")
        return

    def linux(path):
        p = os.path.abspath(path).replace("\\", "/")
        return "/mnt/" + p[0].lower() + p[2:]

    for version, folder in (("3.290.1", "files"), ("3.280.0", "files-3.280")):
        game = os.path.join(root, "linux-" + version, "HITMAN 3")
        retail = fake_game(game, version, os.path.join(stage, "files", "ZHMModSDK.dll"))
        out = subprocess.run([wsl, "bash", linux(os.path.join(stage, "installer.sh")), "--game", linux(game), "--quiet", "--no-firewall"],
                             capture_output=True, text=True, timeout=180)
        ours = sha(os.path.join(stage, folder, "ZHMModSDK.dll"))
        r.check(f"installers: Linux, game {version}: the {folder} build goes in", out.returncode == 0 and sha(os.path.join(retail, "ZHMModSDK.dll")) == ours,
                (out.stdout + out.stderr).strip().splitlines()[-2:])
        out = subprocess.run([wsl, "bash", linux(os.path.join(stage, "installer.sh")), "--game", linux(game), "--uninstall", "--quiet", "--no-firewall"],
                             capture_output=True, text=True, timeout=180)
        left = sorted(os.path.relpath(os.path.join(d, n), retail) for d, _, fs in os.walk(retail) for n in fs)
        r.check(f"installers: Linux, game {version}: uninstall leaves only the game", out.returncode == 0 and left == ["HITMAN3.exe"], left[:5])


GAME_SCENARIOS = {"extras": scenario_extras, "smoke": scenario_smoke, "npc": scenario_npc, "bodies": scenario_bodies, "bodyprobe": scenario_bodyprobe, "restart": scenario_restart, "pickup": scenario_pickup, "story": scenario_story}
SCENARIOS = list(GAME_SCENARIOS) + ["netsim", "installers"]


def main():
    # (Piped, Windows gives stdout its ANSI code page: a log line with a BOM or a name with an accent stopped the run.)
    for s_Stream in (sys.stdout, sys.stderr):
        s_Stream.reconfigure(encoding="utf-8", errors="replace")
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--game", help="the game folder (the one with Retail in it), a Steam copy; not needed for netsim")
    ap.add_argument("--version")
    ap.add_argument("--keep", action="store_true")
    ap.add_argument("--no-shots", action="store_true")
    ap.add_argument("scenarios", nargs="*", default=["smoke"])
    a = ap.parse_args()

    # "all" is every scenario that runs unattended: story waits for a person at the game.
    names = [n for n in SCENARIOS if n != "story"] if a.scenarios == ["all"] else a.scenarios
    for n in names:
        if n not in SCENARIOS:
            sys.exit(f"unknown scenario {n} (have: {', '.join(SCENARIOS)})")

    version = a.version or re.search(r'c_ModVersion = "([^"]+)"', open(os.path.join(ROOT, "plugin", "Src", "CoopText.h")).read()).group(1)
    stage = os.path.join(ROOT, "_dist", f"HitmanCoop-{version}")
    nettest = os.path.join(stage, "Test-Connection.exe")
    if not os.path.isdir(stage):
        sys.exit(f"no {stage}: run tools/package.ps1 first")

    game_names = [n for n in names if n in GAME_SCENARIOS]
    folder = None
    if game_names:
        if not a.game:
            sys.exit("--game is needed for " + ", ".join(game_names))
        folder = os.path.abspath(a.game)
        if not os.path.isfile(os.path.join(folder, "Retail", "HITMAN3.exe")):
            sys.exit(f"no Retail/HITMAN3.exe under {folder}")
        if "steamapps" not in folder.lower():
            sys.exit("Steam copies only: this starts the game the way Steam does")

    results = os.path.join(HERE, "results", datetime.datetime.now().strftime("%Y%m%d-%H%M%S"))
    os.makedirs(results)
    r = Report(results)
    print(f"HITMAN Co-op {version} tests: {', '.join(names)}\nresults in {results}", flush=True)
    ctx = {"version": version, "results": results, "nettest": nettest, "stage": stage}

    if "installers" in names:
        print("== installers", flush=True)
        scenario_installers(r, ctx)

    if "netsim" in names:
        print("== netsim", flush=True)
        scenario_netsim(r, ctx)

    if game_names:
        g = Game(folder, results, not a.no_shots)
        if g.running():
            sys.exit("HITMAN is running: close it first")
        game, payload = g.install(stage)
        r.note(f"game {game}, installed {payload} from {stage}")
        ctx.update({"game": game, "partner": Partner(results, nettest)})
        try:
            for n in game_names:
                print(f"== {n}", flush=True)
                try:
                    GAME_SCENARIOS[n](g, r, ctx)
                except Failed as e:
                    r.check(f"{n}: got through", False, str(e))
                    g.shot(f"failed-{n}")
                    break
        finally:
            ctx["partner"].stop()
            closed = g.close()
            # Put the game folder back first: nothing after this may stop that (a locked report
            # file once did, and the next run backed up the tested build as "the original").
            if not a.keep:
                g.restore()
            r.check("the game closes cleanly", closed == "closed", closed)
            r.check("no crash report", not os.path.exists(g.cmd + ".crash") and not os.path.exists(os.path.join(g.mods, "HitmanCoop-crash.txt")))
            for name in ("HitmanCoop.log", "HitmanCoop-crash.txt"):
                if os.path.exists(os.path.join(g.mods, name)):
                    shutil.copy2(os.path.join(g.mods, name), results)
            for name in (g.cmd + ".crash", g.cmd + ".crash.caught"):
                if os.path.exists(name):
                    try:
                        shutil.copy2(name, results)
                    except OSError as e:
                        r.note(f"couldn't copy {os.path.basename(name)}: {e}")

    passed, total = r.write()
    print(f"{passed} of {total} checks passed: {os.path.join(results, 'report.md')}", flush=True)
    sys.exit(0 if passed == total else 1)


if __name__ == "__main__":
    main()
