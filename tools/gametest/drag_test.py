"""Run the private Dartmoor drag replay using the installed mod's test channel."""
import argparse
import hashlib
import json
import math
import msvcrt
import os
from pathlib import Path
import re
import socket
import subprocess
import sys
import time
from contextlib import suppress
from datetime import datetime

ROOT = Path(__file__).resolve().parents[2]
DATA = ROOT / "_dist" / "drag-test"
BOT = DATA / "DragTest.exe"
TAPE = DATA / "real30.bin"
PAIRED = DATA / "paired45.bin"
SHA = "00f54dffa7e7872c41a92a5d1dd1b96ccae6aaf4f7e7214c56b1beab39e8c2a9"
XYZ = r"\(([-.\d]+), ([-.\d]+), ([-.\d]+)\)"


def wait(fn, timeout, message):
    until = time.monotonic() + timeout
    while time.monotonic() < until:
        result = fn()
        if result:
            return result
        time.sleep(.1)
    raise RuntimeError(message)


def send(path, command):
    # Poll reads and deletes a single command. Publish only complete lines.
    wait(lambda: not path.exists(), 3, "Der letzte Befehl wurde noch nicht gelesen.")
    tmp = path.with_name(path.name + f".{os.getpid()}.tmp")
    tmp.write_bytes((command + "\n").encode())
    tmp.rename(path)
    wait(lambda: not path.exists(), 4, f"Keine Antwort auf {command.split()[0]}.")


def start(args, log, cwd):
    with log.open("wb") as stream:
        return subprocess.Popen(args, cwd=cwd, stdin=subprocess.DEVNULL, stdout=stream,
                                stderr=subprocess.STDOUT, creationflags=subprocess.CREATE_NO_WINDOW)


def stop(proc):
    if proc and proc.poll() is None:
        proc.terminate()
        proc.wait(timeout=4)


class Channel:
    def __init__(self, exe):
        self.ini = exe.parent / "mods" / "hitmancoop.ini"
        raw = self.ini.read_bytes()
        def setting(name):
            m = re.search(rb"(?im)^[ \t]*" + name + rb"[ \t]*=([^\r\n]*)", raw)
            return m[1].strip().decode("utf-8") if m else ""
        self.previous = setting(b"coop_server")
        cmd = setting(b"test_control")
        if not cmd:
            raise RuntimeError("Der Testkanal ist in hitmancoop.ini deaktiviert.")
        self.cmd = Path(cmd)
        self.status = Path(cmd + ".status")
        self.log = self.ini.with_name("HitmanCoop.log")
        if setting(b"level").lower() not in ("debug", "trace"):
            raise RuntimeError("Der Test braucht die Logstufe debug.")
        state = wait(self.read, 6, "Kein aktueller Spielstatus. Ist die Mod geladen?")
        if state["state"] != "Idle":
            raise RuntimeError("Laufende Co-op-Sitzung erkannt. Bitte zuerst trennen.")
        if not state["inScene"] or "scene_bulldog.entity" not in state["scene"] or not state.get("local"):
            raise RuntimeError("Bitte Dartmoor laden und kurz auf freier Fläche stehen bleiben.")

    def read(self):
        try:
            if time.time() - self.status.stat().st_mtime < 5:
                return json.loads(self.status.read_bytes())
        except (OSError, ValueError):
            pass
        return {}

    def ask(self, command, pattern, timeout=4):
        with self.log.open("r", encoding="utf-8", errors="replace") as log:
            log.seek(0, 2)
            send(self.cmd, command)
            def match():
                for line in log:
                    found = re.search(pattern, line)
                    if found:
                        return found
            return wait(match, timeout, f"Keine Logantwort auf {command}.")

    def body(self):
        line = self.ask("body", r"body\s*\| (.*(?:dead=|none within|no 47).*)")[1]
        m = re.search(r"^(.+) at " + XYZ + r".*dead=1 dragged=0 dumped=0 hidden=0", line)
        if not m:
            raise RuntimeError("Bitte näher an einen frei liegenden toten NPC gehen (unter 30 m).")
        return m[1], tuple(map(float, m.groups()[1:]))

    def identify(self):
        name, pos = self.body()
        line = self.ask("npcs", r"actors not alive(.*)")[1]
        matches = [actor for actor, *coords in re.findall(
            r"npc ([0-9a-fA-F]{16}) dead=1 enabled=1 activated=1 hidden=0 startEnabled=\d at " + XYZ, line)
            if math.dist(pos, tuple(map(float, coords))) < .13]
        if len(matches) != 1:
            raise RuntimeError("Körper nicht eindeutig zugeordnet. Bitte einen einzelnen Körper wählen.")
        return matches[0], name, pos

    def place(self, actor, target):
        current, name, pos = self.identify()
        if current != actor:
            raise RuntimeError("Der nächste Körper hat gewechselt. Bitte stehen bleiben.")
        if math.dist(pos, target) < .35:
            return pos
        coords = " ".join(f"{v:.3f}" for v in target)
        result = self.ask("bodymove " + coords, r"bodymove\s*\| (.*)")[1]
        if not result.endswith(": moving"):
            raise RuntimeError("Platzierung fehlgeschlagen. " + result)
        # The ragdoll can roll after placement. Replay is translated to its
        # actual resting position, so allow that movement once it settles.
        started = time.monotonic()
        last = None
        stable = 0
        def arrived():
            nonlocal last, stable
            who, at = self.body()
            close = who == name and math.dist(at, target) < 1.6
            stable = stable + 1 if close and last and math.dist(at, last) < .04 else 0
            last = at
            return at if stable >= 3 and time.monotonic() - started > 2 else None
        wait(arrived, 22, "Körper erreicht den Start nicht. Bitte auf freie, ebene Fläche wechseln.")
        actual, _, pos = self.identify()
        if actual != actor or math.dist(pos, target) > 1.6:
            raise RuntimeError("Körper am Start nicht mehr eindeutig.")
        return pos

    def restore(self, address):
        # The mod can persist the temporary relay when hosting. Restore only our own value.
        if self.read().get("state") == "Idle":
            send(self.cmd, "relay " + self.previous)
        raw = self.ini.read_bytes()
        fixed = re.sub(rb"(?im)^([ \t]*coop_server[ \t]*=[ \t]*)" + re.escape(address.encode()) + rb"(?=[ \t]*\r?$)",
                       lambda m: m[1] + self.previous.encode(), raw)
        if fixed != raw:
            self.ini.write_bytes(fixed)


def record(bot, command, botlog, actor, name):
    temp = PAIRED.with_suffix(".tmp")
    temp.unlink(missing_ok=True)
    send(command, "record " + actor)
    wait(lambda: "RECORD READY" in botlog.read_text(errors="replace"), 5, "Bot nicht aufnahmebereit.")
    print(f"Jetzt {name} am Fuß 8–12 Sekunden auf ebener Fläche ziehen, umkehren und loslassen.")
    started = False

    def finished():
        nonlocal started
        log = botlog.read_text(errors="replace")
        if bot.poll() is not None or "CAPTURE ERROR" in log:
            raise RuntimeError("Aufnahme zu kurz oder unterbrochen. Bitte erneut aufnehmen.")
        if "CAPTURE START" in log and not started:
            print("Nativer Griffpunkt erkannt. Aufnahme läuft." if "CAPTURE START NATIVE" in log else
                  "Hand und Körperteil erkannt. Aufnahme mit berechnetem Griffpunkt läuft.")
            started = True
        if log.count("WAITING FOR CONTACT") > 150 and not started:
            raise RuntimeError("Kein gemeinsamer Griffpunkt vom Spiel. Bitte Mod und Körper prüfen.")
        return re.search(r"CAPTURED (\d+) ([\d.]+)", log)

    result = wait(finished, 120, "Keine vollständige Aufnahme des gewählten Körpers.")
    if subprocess.run([BOT, "--check-paired", temp.name], cwd=DATA, timeout=10).returncode:
        raise RuntimeError("Lücken oder wechselnder Griff in der Aufnahme. Bitte erneut aufnehmen.")
    temp.replace(PAIRED)
    print(f"{result[1]} Bilder in {result[2]} s gespeichert. Für die Wiedergabe ohne -Record starten.")


def monitor(channel, bot, seconds, report):
    print("Wiedergabe läuft. Zum Beenden im Testfenster Enter drücken.")
    gaps = {}
    with channel.log.open(encoding="utf-8", errors="replace") as log, report.open("w", encoding="utf-8") as out:
        log.seek(0, 2)
        send(bot[1], " ".join(["play", *map(str, bot[2])]))
        started = time.monotonic()
        missing = 0
        while not seconds or time.monotonic() - started < seconds:
            if msvcrt.kbhit() and msvcrt.getwch() in ("\r", "\x1b"):
                break
            state = channel.read()
            missing = 0 if state.get("synced") and state.get("partnerSpawned") else missing + 1
            if bot[0].poll() is not None or missing > 25:
                raise RuntimeError("Verbindung zum Testbot verloren.")
            for line in log:
                if not re.search(r"body\s*\| .*?(?:drag|partner's hands)", line):
                    continue
                out.write(line)
                out.flush()
                m = re.search(r"drag residual ([0-9.]+) cm, ([0-9.]+) deg", line)
                if m:
                    label = ("Abstand zum nativen Griffpunkt" if "native anchor" in line else
                             "Abstand Handgriff zum Körperteil" if "arm grip" in line else
                             "Knöchel zum Fingergriff" if "finger gap" in line else "Abweichung vom aufgenommenen Griff")
                    gaps.setdefault(label, []).append(float(m[1]))
                    print(f"{label} {m[1]} cm, {m[2]}°")
                elif "drag playback" in line or "native drag" in line or "fallback" in line:
                    print(line.split("|", 1)[-1].strip())
            if not gaps and time.monotonic() - started > 15:
                raise RuntimeError("Keine Griffmessung. Bitte dieselbe Figur wie bei der Aufnahme verwenden und drag.log prüfen.")
            time.sleep(.15)
    for label, values in gaps.items():
        print(f"{label} – {len(values)} Messungen, Mittelwert {sum(values)/len(values):.1f} cm, Maximum {max(values):.1f} cm.")


def run(args):
    if args.check:
        if hashlib.sha256(TAPE.read_bytes()).hexdigest() != SHA:
            raise RuntimeError("Die Referenzaufnahme ist beschädigt.")
        subprocess.run([BOT, "--check-drag"], cwd=DATA, check=True, stdout=subprocess.DEVNULL, timeout=10)
    clip = PAIRED if PAIRED.exists() else DATA / "paired44.bin"
    if not args.record and (not args.check or clip.exists()):
        if subprocess.run([BOT, "--check-paired", clip.name], cwd=DATA, timeout=10).returncode:
            raise RuntimeError("Griffaufnahme fehlt oder ist ungültig. Bitte zuerst mit -Record starten.")
    channel = Channel(args.game)
    actor, name, _ = channel.identify()
    print(f"Dartmoor geladen. Nächster Körper ist {name}.")
    if args.check:
        return
    logs = DATA / "logs" / datetime.now().strftime("%Y%m%d-%H%M%S")
    logs.mkdir(parents=True)
    print(f"Protokolle unter {logs}")
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as sock:
        sock.bind(("127.0.0.1", 0))
        port = sock.getsockname()[1]
    address = f"127.0.0.1:{port}"
    relay = bot = None
    changed = hosted = False
    command = logs / "bot.txt"
    try:
        relaylog = logs / "relay.log"
        relay = start([sys.executable, "-I", ROOT / "server/relay.py", "--bind", "127.0.0.1",
                       "--port", str(port)], relaylog, ROOT)
        wait(lambda: relay.poll() is None and address in relaylog.read_text(errors="replace"), 6,
             "Lokaler Relay-Server startet nicht.")
        if channel.read().get("state") != "Idle":
            raise RuntimeError("Spiel ist bereits verbunden.")
        changed = True
        send(channel.cmd, "relay " + address)
        # The status JSON retains the previous code even while Idle. Only
        # consume the notification written after this host command.
        hosted = True
        code = channel.ask("host", r"notify\s*\| Join code: ([A-Z0-9]{6})\b", 12)[1]
        botlog = logs / "bot.log"
        bot = start([BOT, "bot", code, command, "--relay", address], botlog, DATA)
        def synced():
            if bot.poll() is not None:
                details = botlog.read_text(errors="replace").strip().splitlines()
                raise RuntimeError("Bot beendet. " + (details[-1] if details else str(bot.returncode)))
            state = channel.read()
            return state.get("synced") and state.get("partnerSpawned")
        wait(synced, 35, "Bot konnte nicht synchronisieren. Die Mod muss Protokoll 45 verwenden.")
        if args.record:
            record(bot, command, botlog, actor, name)
            return
        if clip != PAIRED:
            print("Vorhandene Aufnahme ohne nativen Griffpunkt wird verwendet.")
        send(command, "paired" if clip == PAIRED else "paired44")
        wait(lambda: "PAIRED READY" in botlog.read_text(errors="replace"), 5, "Griffaufnahme nicht geladen.")
        print("Bot verbunden. Körper wird vor dir platziert. Bitte kurz stehen bleiben.")
        send(command, "stage " + actor)
        stage = wait(lambda: re.search(r"STAGE ([-.\d]+) ([-.\d]+) ([-.\d]+)", botlog.read_text(errors="replace")),
                     5, "Startposition fehlt.")
        pos = channel.place(actor, tuple(map(float, stage.groups())))
        monitor(channel, (bot, command, pos), args.seconds, logs / "drag.log")
    finally:
        if bot and bot.poll() is None:
            with suppress(Exception):
                send(command, "release")
                time.sleep(.5)
                send(command, "quit")
                bot.wait(timeout=3)
            stop(bot)
        if hosted:
            with suppress(Exception):
                state = wait(channel.read, 2, "Kein Status")
                # The last status can still say Idle immediately after host.
                if state.get("peer") in ("", "Test bot"):
                    send(channel.cmd, "leave")
                    time.sleep(.6)
                    wait(lambda: channel.read().get("state") == "Idle", 5, "Noch verbunden")
        stop(relay)
        if changed:
            channel.restore(address)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("game", type=Path)
    parser.add_argument("--seconds", type=int, default=0)
    parser.add_argument("--check", action="store_true")
    parser.add_argument("--record", action="store_true")
    try:
        run(parser.parse_args())
    except KeyboardInterrupt:
        print("Test beendet.")
    except (OSError, RuntimeError, subprocess.SubprocessError) as exc:
        sys.exit(f"Test abgebrochen. {exc}")
