#!/usr/bin/env python3
"""Compare HITMAN Co-op story-sync logs from a paired run.

Usage:
  python tools/analyze-story-run.py <host.log> <client.log> [--max-events N]

Reads one or more HitmanCoop.log files, checks that discovery and build settings agree,
lines up talk requests/grants/results and prompt blocking, summarizes gate correction
outcomes and story-NPC ownership transitions, and lists the worst sync-check drift.
Only the Python standard library is used.
"""
from __future__ import annotations

import argparse
import collections
import os
import re
import sys
from datetime import datetime

LINE_RE = re.compile(
    r"^(?P<ts>\d{4}-\d{2}-\d{2} \d{2}:\d{2}:\d{2}\.\d{3})\s+[+-]?\d+(?:\.\d+)?\s+"
    r"(?P<level>[A-Z]+)\s+(?P<category>\S+)\s*\|\s?(?P<message>.*)$"
)
TALK_INPUT_RE = re.compile(r"^talk input ((?:pin )?\S+)=([01]) on activation ([0-9a-fA-F]+)$")
TALK_MSG_RE = re.compile(
    r"^talk ([RGHADCS]) actor ([0-9a-fA-F]+) prompt ([0-9a-fA-F]+) serial (\d+) token (\d+)$"
)
TALK_RESULT_RE = re.compile(
    r"^talk result ([DC]) actor ([0-9a-fA-F]+) serial (\d+) replay failed=([01])$"
)
TALK_LATE_RESULT_RE = re.compile(
    r"^talk result D actor ([0-9a-fA-F]+) serial (\d+) applied after timeout$"
)
TALK_DROPPED_RE = re.compile(r"^talk request ([0-9a-fA-F]+) dropped: (.+)$")
TALK_REJECTED_RE = re.compile(
    r"^talk request rejected actor ([0-9a-fA-F]+) prompt ([0-9a-fA-F]+) serial (\d+)$"
)
TALK_RETRIED_RE = re.compile(
    r"^talk request ([0-9a-fA-F]+) actor ([0-9a-fA-F]+) retried unanswered grant "
    r"([0-9a-fA-F]+) \(serial (\d+) -> (\d+)\)$"
)
TALK_RETRY_FAILED_RE = re.compile(
    r"^talk request ([0-9a-fA-F]+) actor ([0-9a-fA-F]+) could not retry unanswered grant "
    r"([0-9a-fA-F]+)$"
)
TALK_ACTOR_RE = re.compile(
    r"^talk actor ([0-9a-fA-F]+) (resolved|lost) prompt ([0-9a-fA-F]+) pin (\S+) "
    r"termination (\S+)$"
)
TALK_BLOCK_RE = re.compile(
    r"^talk prompt ([0-9a-fA-F]+) (blocked|released) actor ([0-9a-fA-F]+)"
    r"(?: serial (\d+) reason=(.+?) active=([0-9a-fA-F]+) completed=([0-9a-fA-F]+))?$"
)
OLD_BLOCK_RE = re.compile(r"^peer talk prompt ([0-9a-fA-F]+) (blocked|released)$")
DIRECTOR_RE = re.compile(
    r"^talk director actor ([0-9a-fA-F]+) (active|released) reason=([a-z ]+?)"
    r"(?: prompt=([0-9a-fA-F]+) serial (\d+)(?: destination=([0-9a-fA-F]+))?)?$"
)
GATE_CORRECTING_RE = re.compile(
    r"^host gate ([0-9a-fA-F]+) correcting to ([01]), dispatched=([01])$"
)
GATE_CORRECTED_RE = re.compile(
    r"^host gate ([0-9a-fA-F]+) corrected to ([01]) via ([0-9a-fA-F]+) pin (.+?) "
    r"\(attempt (\d+)\)$"
)
GATE_VALUE_RE = re.compile(r"^host gate ([0-9a-fA-F]+) = ([01])$")
GATE_MISSING_RE = re.compile(
    r"^host gate ([0-9a-fA-F]+) cannot be corrected to ([01]): no writable input$"
)
GATE_FAILED_RE = re.compile(
    r"^host gate ([0-9a-fA-F]+) correction to ([01]) had no effect after (\d+) attempts$"
)
OWNER_RE = re.compile(r"^(\d+) NPCs change hands \(([^)]*)\):(.*)$")
OWNER_TOKEN_RE = re.compile(r"([0-9a-fA-F]+)>([ch])")
CHECK_RE = re.compile(
    r"^sync check: (\d+) NPCs in both games: (\d+) in the same place, (\d+) 1-5 m apart, "
    r"(\d+) over 5 m; (\d+) only in the partner's game, (\d+) only in ours, "
    r"(\d+) alive in one and down in the other(.*)$"
)
WORST_RE = re.compile(r"([0-9a-fA-F]+) ([\d.]+) m \(([^()]*)\)")
TALK_PROMPT_GATES_RE = re.compile(
    r"^talk prompt gates: (\d+) of (\d+), (\d+) state controllers, (\d+) gate states and "
    r"(\d+) additional destinations$"
)
HOST_GATES_RE = re.compile(
    r"^host mission gates: (\d+)(?: \((\d+) value gates, (\d+) with writable inputs\))?$"
)
TALK_ACTORS_RE = re.compile(r"^talk actors: (\d+) of (\d+) resolved$")


def norm_id(value: str) -> str:
    return f"{int(value, 16):016x}"


class RunLog:
    def __init__(self, path: str, index: int):
        self.path = path
        self.index = index
        self.name = f"Log {chr(ord('A') + index)}"
        self.short_name = os.path.splitext(os.path.basename(path))[0]
        self.start_ts = ""
        self.end_ts = ""
        self.protocols = set()
        self.builds = []
        self.game = ""
        self.store = ""
        self.player = ""
        self.log_level = ""
        self.input_hook = ""
        self.motion_sync = ""
        self.discovery = []  # (ts, kind, message)
        self.native = []
        self.talk_inputs = []
        self.talk_wiring = []
        self.talk_messages = []
        self.talk_results = []
        self.talk_late_results = []
        self.talk_dropped = []
        self.talk_rejected = []
        self.talk_retried = []
        self.talk_retry_failed = []
        self.talk_actors = []
        self.talk_blocks = []
        self.directors = []
        self.gate_correcting = []
        self.gate_corrected = []
        self.gate_values = []
        self.gate_missing = []
        self.gate_failed = []
        self.owner_events = []
        self.handoffs = []
        self.checks = []
        self.parse_errors = 0

    @property
    def label(self) -> str:
        person = self.player or self.short_name
        where = " / ".join(x for x in (self.store, self.game) if x)
        return f"{self.name}: {self.short_name} ({person}{'; ' + where if where else ''})"


def parse_log(path: str, index: int) -> RunLog:
    log = RunLog(path, index)
    with open(path, "r", encoding="utf-8-sig", errors="replace") as handle:
        for raw in handle:
            raw = raw.rstrip("\r\n")
            match = LINE_RE.match(raw)
            if not match:
                if raw.strip():
                    log.parse_errors += 1
                continue
            ts = match.group("ts")
            level = match.group("level")
            category = match.group("category")
            msg = match.group("message")
            if not log.start_ts:
                log.start_ts = ts
            log.end_ts = ts

            if (category == "motion" and msg.startswith(("before ", "checkpoint ", "solo probe ", "driver "))) or (
                category == "script" and msg.startswith((
                    "negotiated story authority", "one-shot solo", "talk button ", "talk verify ",
                    "talk activation ", "talk native ", "talk OnDone ", "talk fork failed",
                ))
            ):
                log.native.append((ts, msg))
            if category == "start":
                if msg.startswith("HITMAN Co-op "):
                    protocol = re.search(r"protocol (\d+)", msg)
                    if protocol:
                        log.protocols.add(int(protocol.group(1)))
                    loglevel = re.search(r"log level (\w+)", msg)
                    if loglevel:
                        log.log_level = loglevel.group(1).lower()
                    build = re.search(
                        r"HITMAN Co-op (\S+) by [^,]+, (.*?) \((ZHMModSDK \S+)\)", msg
                    )
                    if build:
                        text = f"{build.group(1)}, {build.group(2)} ({build.group(3)})"
                        if text not in log.builds:
                            log.builds.append(text)
                elif msg.startswith("game "):
                    game = re.match(r"game ([^,]+), ([^,]+), running", msg)
                    if game:
                        log.game, log.store = game.group(1), game.group(2)
                elif msg.startswith("input pin hook:"):
                    log.input_hook = msg.split(":", 1)[1].strip()
                elif msg.startswith("character motion sync:"):
                    log.motion_sync = msg.split(":", 1)[1].strip()
                elif msg.startswith("settings:"):
                    player = re.search(r"general\.player_name\s*=\s*([^,]+)", msg)
                    if player:
                        log.player = player.group(1).strip()
                continue

            if category == "script":
                wiring = re.fullmatch(r"talk wiring [0-9a-fA-F]+ button=\d finish=\d states=(\d+) values=(\d+)", msg)
                if wiring:
                    log.talk_wiring.append(sum(map(int, wiring.groups())))
                    continue
                if msg.startswith(("talk prompt gates:", "host mission gates:", "talk actors:", "wiring:", "keys:")):
                    kind = msg.split(":", 1)[0]
                    log.discovery.append((ts, kind, msg))

                match = TALK_INPUT_RE.match(msg)
                if match:
                    log.talk_inputs.append({
                        "ts": ts, "pin": match.group(1), "value": int(match.group(2)),
                        "activation": norm_id(match.group(3)),
                    })
                    continue

                match = TALK_MSG_RE.match(msg)
                if match:
                    log.talk_messages.append({
                        "ts": ts, "cmd": match.group(1), "actor": norm_id(match.group(2)),
                        "prompt": norm_id(match.group(3)), "serial": int(match.group(4)),
                        "token": int(match.group(5)),
                    })
                    continue

                match = TALK_RESULT_RE.match(msg)
                if match:
                    log.talk_results.append({
                        "ts": ts, "cmd": match.group(1), "actor": norm_id(match.group(2)),
                        "serial": int(match.group(3)), "replay_failed": match.group(4) == "1",
                    })
                    continue

                match = TALK_LATE_RESULT_RE.match(msg)
                if match:
                    log.talk_late_results.append({
                        "ts": ts, "actor": norm_id(match.group(1)), "serial": int(match.group(2)),
                    })
                    continue

                match = TALK_DROPPED_RE.match(msg)
                if match:
                    log.talk_dropped.append({
                        "ts": ts, "prompt": norm_id(match.group(1)), "reason": match.group(2),
                    })
                    continue

                match = TALK_REJECTED_RE.match(msg)
                if match:
                    log.talk_rejected.append({
                        "ts": ts, "actor": norm_id(match.group(1)),
                        "prompt": norm_id(match.group(2)), "serial": int(match.group(3)),
                    })
                    continue

                match = TALK_RETRIED_RE.match(msg)
                if match:
                    log.talk_retried.append({
                        "ts": ts, "prompt": norm_id(match.group(1)), "actor": norm_id(match.group(2)),
                        "old_prompt": norm_id(match.group(3)),
                        "old_serial": int(match.group(4)), "new_serial": int(match.group(5)),
                    })
                    continue

                match = TALK_RETRY_FAILED_RE.match(msg)
                if match:
                    log.talk_retry_failed.append({
                        "ts": ts, "prompt": norm_id(match.group(1)), "actor": norm_id(match.group(2)),
                        "old_prompt": norm_id(match.group(3)),
                    })
                    continue

                match = TALK_ACTOR_RE.match(msg)
                if match:
                    log.talk_actors.append({
                        "ts": ts, "actor": norm_id(match.group(1)), "state": match.group(2),
                        "prompt": norm_id(match.group(3)), "pin": match.group(4),
                        "termination": match.group(5),
                    })
                    continue

                match = TALK_BLOCK_RE.match(msg)
                if match:
                    log.talk_blocks.append({
                        "ts": ts, "prompt": norm_id(match.group(1)), "state": match.group(2),
                        "actor": norm_id(match.group(3)),
                        "serial": int(match.group(4)) if match.group(4) else None,
                        "reason": match.group(5) or "legacy",
                        "active": norm_id(match.group(6)) if match.group(6) else "",
                        "completed": norm_id(match.group(7)) if match.group(7) else "",
                        "legacy": match.group(4) is None,
                    })
                    continue

                match = OLD_BLOCK_RE.match(msg)
                if match:
                    log.talk_blocks.append({
                        "ts": ts, "prompt": norm_id(match.group(1)), "state": match.group(2),
                        "actor": "", "serial": None, "reason": "legacy",
                        "active": "", "completed": "", "legacy": True,
                    })
                    continue

                match = DIRECTOR_RE.match(msg)
                if match:
                    log.directors.append({
                        "ts": ts, "actor": norm_id(match.group(1)), "state": match.group(2),
                        "reason": match.group(3), "prompt": norm_id(match.group(4)) if match.group(4) else "",
                        "serial": int(match.group(5)) if match.group(5) else None,
                        "destination": norm_id(match.group(6)) if match.group(6) else "",
                    })
                    continue

                match = GATE_CORRECTING_RE.match(msg)
                if match:
                    log.gate_correcting.append({
                        "ts": ts, "gate": norm_id(match.group(1)), "wanted": int(match.group(2)),
                        "dispatched": match.group(3) == "1",
                    })
                    continue

                match = GATE_CORRECTED_RE.match(msg)
                if match:
                    log.gate_corrected.append({
                        "ts": ts, "gate": norm_id(match.group(1)), "wanted": int(match.group(2)),
                        "writer": norm_id(match.group(3)), "pin": match.group(4),
                        "attempt": int(match.group(5)),
                    })
                    continue

                match = GATE_VALUE_RE.match(msg)
                if match:
                    log.gate_values.append({
                        "ts": ts, "gate": norm_id(match.group(1)), "value": int(match.group(2)),
                    })
                    continue

                match = GATE_MISSING_RE.match(msg)
                if match:
                    log.gate_missing.append({
                        "ts": ts, "gate": norm_id(match.group(1)), "wanted": int(match.group(2)),
                    })
                    continue

                match = GATE_FAILED_RE.match(msg)
                if match:
                    log.gate_failed.append({
                        "ts": ts, "gate": norm_id(match.group(1)), "wanted": int(match.group(2)),
                        "attempts": int(match.group(3)),
                    })
                    continue

            if category == "npc":
                handoff = re.match(r"handoff ([0-9a-fA-F]+) (version=.*)", msg)
                if handoff:
                    log.handoffs.append((ts, norm_id(handoff[1]), handoff[2]))
                    continue
                match = OWNER_RE.match(msg)
                if match:
                    changes = [
                        (norm_id(tok.group(1)), tok.group(2))
                        for tok in OWNER_TOKEN_RE.finditer(match.group(3))
                    ]
                    log.owner_events.append({
                        "ts": ts, "count": int(match.group(1)), "summary": match.group(2),
                        "changes": changes,
                    })
                    continue

            if category == "check":
                match = CHECK_RE.match(msg)
                if match:
                    rest = match.group(8)
                    worst_raw = ""
                    if ". Worst: " in rest:
                        worst_raw = rest.split(". Worst: ", 1)[1]
                    worst = []
                    for entry_match in WORST_RE.finditer(worst_raw):
                        worst.append({
                            "id": norm_id(entry_match.group(1)),
                            "distance": float(entry_match.group(2)),
                            "why": entry_match.group(3),
                        })
                    log.checks.append({
                        "ts": ts, "level": level, "compared": int(match.group(1)),
                        "same": int(match.group(2)), "few": int(match.group(3)),
                        "over": int(match.group(4)), "only_theirs": int(match.group(5)),
                        "only_ours": int(match.group(6)), "life_differs": int(match.group(7)),
                        "worst": worst, "worst_raw": worst_raw,
                        "complete": "(part of the check was lost)" not in rest,
                    })
                    continue
    return log


def parse_errors_logs(logs):
    return sum(log.parse_errors for log in logs)


def print_header(logs):
    print("=== Story sync run analysis ===")
    for log in logs:
        print(f"  {log.label}")
        print(f"    range: {log.start_ts or '?'} .. {log.end_ts or '?'}")
        protocols = ",".join(str(p) for p in sorted(log.protocols)) or "?"
        print(f"    protocol {protocols} | log level {log.log_level or '?'} | "
              f"input pin hook: {log.input_hook or 'missing'} | motion sync: {log.motion_sync or 'missing'}")
        if log.builds:
            print(f"    build: {log.builds[0]}")
        if log.parse_errors:
            print(f"    unparsed non-empty lines: {log.parse_errors}")


def print_discovery(logs):
    print("\n--- Discovery ---")
    found = False
    for log in logs:
        lines = [entry for entry in log.discovery if entry[1] in
                 ("talk prompt gates", "host mission gates", "talk actors")]
        if not lines:
            continue
        found = True
        print(f"  {log.name} ({log.short_name}):")
        for ts, _, msg in lines:
            print(f"    {ts[11:]}  {msg}")
    if not found:
        print("  (no talk prompt gates / host mission gates / talk actors lines found)")


def print_talk(logs, max_events):
    print("\n--- Talk To authority ---")
    inputs = [(log, item) for log in logs for item in log.talk_inputs]
    messages = sorted(
        [(log, item) for log in logs for item in log.talk_messages],
        key=lambda pair: (pair[1]["ts"], pair[0].index),
    )
    results = sorted(
        [(log, item) for log in logs for item in log.talk_results],
        key=lambda pair: (pair[1]["ts"], pair[0].index),
    )
    late_results = [(log, item) for log in logs for item in log.talk_late_results]
    dropped = [(log, item) for log in logs for item in log.talk_dropped]
    rejected = [(log, item) for log in logs for item in log.talk_rejected]
    retried = [(log, item) for log in logs for item in log.talk_retried]
    retry_failed = [(log, item) for log in logs for item in log.talk_retry_failed]
    actor_events = [(log, item) for log in logs for item in log.talk_actors]

    if inputs:
        counts = collections.Counter((item["pin"], item["value"]) for _, item in inputs)
        activates = sorted({item["activation"] for _, item in inputs})
        print(f"  talk inputs: {len(inputs)} ({', '.join(f'{pin}={value} x{n}' for (pin, value), n in sorted(counts.items()))})")
        print(f"    activations seen in inputs: {', '.join(activates[:12])}"
              + (f" (+{len(activates) - 12} more)" if len(activates) > 12 else ""))
    else:
        print("  talk inputs: none (no `talk input ... on activation` lines)")

    if not messages and not results:
        print("  talk protocol lines: none (no `talk R/G/H/A/D/C/S` or `talk result` lines)")
    else:
        cmd_counts = collections.Counter(item["cmd"] for _, item in messages)
        print("  talk messages (sender logs): " + " ".join(
            f"{cmd}={cmd_counts.get(cmd, 0)}" for cmd in "RGHACDS" if cmd_counts.get(cmd, 0)
        ) + (f"  total={len(messages)}" if messages else ""))
        result_counts = collections.Counter(item["cmd"] for _, item in results)
        failed = sum(1 for _, item in results if item["replay_failed"])
        print("  local results: " + " ".join(
            f"{cmd}={result_counts.get(cmd, 0)}" for cmd in "DC" if result_counts.get(cmd, 0)
        ) + (f"  replay-failed={failed}" if failed else ""))
        if late_results:
            print(f"  late D results applied after timeout: {len(late_results)}")
        if messages:
            print(f"  timeline ({min(len(messages), max_events)} of {len(messages)}):")
            for log, item in messages[:max_events]:
                token = f" token={item['token']}" if item["cmd"] in "RGH" else ""
                print(f"    {item['ts'][11:]} {log.name} {item['cmd']} actor={item['actor']} "
                      f"prompt={item['prompt']} serial={item['serial']}{token}")
            if len(messages) > max_events:
                print(f"    ... {len(messages) - max_events} more talk messages")

    if retried or retry_failed:
        print(f"  unanswered-grant retries: retried={len(retried)}, failed-to-retry={len(retry_failed)}")
        for log, item in retried[:max_events]:
            print(f"    {item['ts'][11:]} {log.name} retried prompt={item['prompt']} actor={item['actor']} "
                  f"(old prompt={item['old_prompt']} serial {item['old_serial']} -> {item['new_serial']})")
        for log, item in retry_failed[:max_events]:
            print(f"    {item['ts'][11:]} {log.name} could-not-retry prompt={item['prompt']} "
                  f"actor={item['actor']} old prompt={item['old_prompt']}")
    if rejected:
        print(f"  rejected talk requests: {len(rejected)}")
        for log, item in rejected[:max_events]:
            print(f"    {item['ts'][11:]} {log.name} rejected actor={item['actor']} "
                  f"prompt={item['prompt']} serial={item['serial']}")
    if dropped:
        reasons = collections.Counter(item["reason"] for _, item in dropped)
        print(f"  dropped local talk requests: {len(dropped)} ({', '.join(f'{k}: {v}' for k, v in sorted(reasons.items()))})")
    if actor_events:
        last = {}
        for log, item in actor_events:
            last[item["actor"]] = item
        resolved = sum(1 for item in last.values() if item["state"] == "resolved")
        print(f"  talk actor resolution transitions: {len(actor_events)} "
              f"(latest: {resolved} resolved, {len(last) - resolved} lost)")
        for log, item in actor_events[:max_events]:
            print(f"    {item['ts'][11:]} {log.name} actor={item['actor']} {item['state']} "
                  f"prompt={item['prompt']} pin={item['pin']} termination={item['termination']}")
        if len(actor_events) > max_events:
            print(f"    ... {len(actor_events) - max_events} more actor transitions")

    blocks = sorted(
        [(log, item) for log in logs for item in log.talk_blocks],
        key=lambda pair: (pair[1]["ts"], pair[0].index),
    )
    if blocks:
        reasons = collections.Counter(item["reason"] for _, item in blocks)
        print(f"  prompt block transitions: blocked={sum(1 for _, i in blocks if i['state'] == 'blocked')}, "
              f"released={sum(1 for _, i in blocks if i['state'] == 'released')}; "
              f"reasons: {', '.join(f'{k}={v}' for k, v in sorted(reasons.items()))}")
        for log, item in blocks[:max_events]:
            extra = ""
            if item["serial"] is not None:
                extra = f" serial={item['serial']} active={item['active']} completed={item['completed']}"
            print(f"    {item['ts'][11:]} {log.name} prompt={item['prompt']} "
                  f"{item['state']} actor={item['actor']} reason={item['reason']}{extra}")
        if len(blocks) > max_events:
            print(f"    ... {len(blocks) - max_events} more prompt transitions")

    print_request_grant_matching(logs)


def print_request_grant_matching(logs):
    requests = [item for log in logs for item in log.talk_messages if item["cmd"] == "R"]
    grants_g = [item for log in logs for item in log.talk_messages if item["cmd"] == "G"]
    grants_h = [item for log in logs for item in log.talk_messages if item["cmd"] == "H"]
    if not requests and not grants_g and not grants_h:
        return
    grant_by_key = collections.defaultdict(list)
    for grant in grants_g:
        grant_by_key[(grant["actor"], grant["prompt"], grant["token"])].append(grant)
    req_by_key = collections.defaultdict(list)
    for request in requests:
        req_by_key[(request["actor"], request["prompt"], request["token"])].append(request)

    matched_requests = []
    unmatched_requests = []
    matched_grant_keys = set()
    for request in requests:
        key = (request["actor"], request["prompt"], request["token"])
        candidates = [g for g in grant_by_key.get(key, []) if g["serial"] > request["serial"]]
        if candidates:
            matched_requests.append((request, candidates[-1]))
            matched_grant_keys.update(id(g) for g in candidates if g["serial"] == candidates[-1]["serial"])
        else:
            unmatched_requests.append(request)
    unmatched_grants = [g for g in grants_g if id(g) not in matched_grant_keys]
    print(f"  request/grant matching: R->G matched={len(matched_requests)}, "
          f"unmatched R={len(unmatched_requests)}, unmatched G={len(unmatched_grants)}, H={len(grants_h)}")
    for request in unmatched_requests[:20]:
        print(f"    unmatched R: actor={request['actor']} prompt={request['prompt']} "
              f"serial={request['serial']} token={request['token']} ts={request['ts'][11:]}")
    for grant in unmatched_grants[:20]:
        print(f"    unmatched G: actor={grant['actor']} prompt={grant['prompt']} "
              f"serial={grant['serial']} token={grant['token']} ts={grant['ts'][11:]}")

    reports = [item for log in logs for item in log.talk_results]
    # Guest reports are logged as talk D/C from the sender; host commits are `talk result`.
    report_by_actor_serial = collections.defaultdict(list)
    for item in reports:
        report_by_actor_serial[(item["actor"], item["serial"])].append(item)
    guest_reports = [item for log in logs for item in log.talk_messages if item["cmd"] in "DC"]
    if guest_reports or reports:
        print("  result commits:")
        for key, items in sorted(report_by_actor_serial.items()):
            cmds = "/".join(sorted({item["cmd"] for item in items}))
            failed = any(item["replay_failed"] for item in items)
            print(f"    actor={key[0]} serial={key[1]} -> {cmds}"
                  + (" (replay failed)" if failed else ""))
        if guest_reports:
            guest_keys = sorted({(item["actor"], item["serial"]) for item in guest_reports})
            print(f"    guest D/C reports: {len(guest_reports)} across {len(guest_keys)} actor/serial pairs")


def print_directors(logs, max_events):
    events = sorted(
        [(log, item) for log in logs for item in log.directors],
        key=lambda pair: (pair[1]["ts"], pair[0].index),
    )
    print("\n--- Host-directed story actors ---")
    if not events:
        print("  (no `talk director` lines; old build or no director evaluated)")
        return
    active_now = set()
    for _, item in events:
        if item["state"] == "active":
            active_now.add(item["actor"])
        else:
            active_now.discard(item["actor"])
    print(f"  transitions: {len(events)} (active at end: {len(active_now)})")
    for log, item in events[:max_events]:
        print(f"    {item['ts'][11:]} {log.name} actor={item['actor']} {item['state']} "
              f"reason={item['reason']} prompt={item['prompt'] or '-'} "
              f"serial={item['serial'] if item['serial'] is not None else '-'} "
              f"destination={item['destination'] or '-'}")
    if len(events) > max_events:
        print(f"    ... {len(events) - max_events} more director transitions")


def print_gates(logs, max_events):
    print("\n--- Mission gate corrections ---")
    correcting = [(log, item) for log in logs for item in log.gate_correcting]
    corrected = [(log, item) for log in logs for item in log.gate_corrected]
    values = [(log, item) for log in logs for item in log.gate_values]
    missing = [(log, item) for log in logs for item in log.gate_missing]
    failed = [(log, item) for log in logs for item in log.gate_failed]
    if not (correcting or corrected or missing or failed):
        print("  (no host gate correction lines)")
        return
    unique_correcting = {item["gate"] for _, item in correcting}
    dispatched = sum(1 for _, item in correcting if item["dispatched"])
    print(f"  logged attempts: {len(correcting)} ({len(unique_correcting)} unique gates, "
          f"{dispatched} dispatched)")
    print(f"  host gate value-change logs: {len(values)}")
    if corrected:
        writers = collections.Counter((item["pin"], item["writer"]) for _, item in corrected)
        print(f"  corrections verified by immediate value read: {len(corrected)} "
              f"({len({item['gate'] for _, item in corrected})} unique gates)")
        for (pin, writer), count in sorted(writers.items(), key=lambda pair: (-pair[1], pair[0]))[:12]:
            print(f"    writer {pin} via {writer}: {count}")
        for log, item in corrected[:max_events]:
            print(f"    {item['ts'][11:]} {log.name} gate={item['gate']} -> {item['wanted']} "
                  f"via {item['writer']} pin={item['pin']} attempt={item['attempt']}")
        if len(corrected) > max_events:
            print(f"    ... {len(corrected) - max_events} more verified corrections")
    else:
        print("  corrections verified by immediate value read: none "
              "(old build, or every observed correction failed)")
    if missing:
        print(f"  no-writable-input failures: {len(missing)} lines, "
              f"{len({item['gate'] for _, item in missing})} unique gates")
        for log, item in missing[:20]:
            print(f"    {item['ts'][11:]} {log.name} gate={item['gate']} wanted={item['wanted']}")
    if failed:
        print(f"  no-effect terminal failures: {len(failed)} lines, "
              f"{len({item['gate'] for _, item in failed})} unique gates")
        for log, item in failed[:20]:
            print(f"    {item['ts'][11:]} {log.name} gate={item['gate']} wanted={item['wanted']} "
                  f"attempts={item['attempts']}")


def print_ownership(logs, story_actors, max_events):
    print("\n--- Ownership handoffs ---")
    events = [(log, item) for log in logs for item in log.owner_events]
    total_changes = sum(item["count"] for _, item in events)
    story_events = []
    for log, item in events:
        for npc, owner in item["changes"]:
            if npc in story_actors:
                story_events.append((log, item["ts"], npc, owner))
    print(f"  handoff lines: {len(events)} ({total_changes} NPC changes); "
          f"story-actor handoffs: {len(story_events)}")
    if story_events:
        for log, ts, npc, owner in story_events[:max_events]:
            print(f"    {ts[11:]} {log.name} {npc} -> {'client' if owner == 'c' else 'host'}")
        if len(story_events) > max_events:
            print(f"    ... {len(story_events) - max_events} more story-actor handoffs")
    for log in logs:
        details = [(ts, actor, msg) for ts, actor, msg in log.handoffs if actor in story_actors]
        for ts, actor, msg in details[:max_events]:
            print(f"    {ts[11:]} {log.name} {actor} {msg}")


def print_native(log, story_actors, max_events):
    if not log.native:
        return
    print(f"\n--- Native story and motion events ({log.name}) ---")
    peaks = {}
    for ts, msg in log.native:
        match = re.match(r"(?:checkpoint|before) ([0-9a-fA-F]+) .*?\bdrift=(\d+(?:\.\d+)?)", msg)
        if match:
            actor = norm_id(match[1])
            peaks[actor] = max(peaks.get(actor, (-1, "")), (float(match[2]), ts))
    if peaks:
        actor = max(peaks, key=peaks.get)
        drift, ts = peaks[actor]
        print(f"  peak pre-correction drift {drift:.3f} m at {ts[11:]} actor={actor}")
        for actor in sorted(story_actors.intersection(peaks), key=peaks.get, reverse=True)[:max_events]:
            drift, ts = peaks[actor]
            print(f"  story actor={actor} peak={drift:.3f} m at {ts[11:]}")
    for ts, msg in log.native[:max_events]:
        print(f"  {ts[11:]} {msg}")


def print_checks(logs, max_events):
    print("\n--- Sync checks / motion drift ---")
    checks = [(log, item) for log in logs for item in log.checks]
    if not checks:
        print("  (no sync check lines)")
        return
    over_events = [(log, item) for log, item in checks if item["over"] > 0]
    max_distances = {}
    for log, item in checks:
        for worst in item["worst"]:
            prev = max_distances.get(worst["id"])
            if prev is None or worst["distance"] > prev[0]:
                max_distances[worst["id"]] = (worst["distance"], worst["why"])
    top_distance = max((val[0] for val in max_distances.values()), default=0.0)
    top_over = max((item["over"] for _, item in checks), default=0)
    print(f"  checks: {len(checks)}; checks with >5 m: {len(over_events)}; "
          f"max over-5m count: {top_over}; largest listed distance: {top_distance:.1f} m")
    if max_distances:
        print("  worst NPCs (max listed distance):")
        for npc, (distance, why) in sorted(max_distances.items(), key=lambda pair: -pair[1][0])[:10]:
            print(f"    {npc} {distance:.1f} m ({why})")
    if over_events:
        print(f"  over-5m check events ({min(len(over_events), max_events)} of {len(over_events)}):")
        for log, item in over_events[:max_events]:
            print(f"    {item['ts'][11:]} {log.name} over={item['over']} {item['worst_raw'][:220]}")
        if len(over_events) > max_events:
            print(f"    ... {len(over_events) - max_events} more over-5m checks")


def check_minutes(checks):
    stamp = "%Y-%m-%d %H:%M:%S.%f"
    try:
        first = datetime.strptime(checks[0]["ts"], stamp)
        last = datetime.strptime(checks[-1]["ts"], stamp)
    except ValueError:
        return 0.0
    return (last - first).total_seconds() / 60.0


def print_scorecard(logs):
    """Rates every build by lines all of them log, so runs of different builds compare.

    The shares are per NPC and per check (an NPC apart in three checks counts three times), which
    keeps runs of different lengths and NPC counts comparable.
    """
    print("\n--- Build-neutral scorecard ---")
    for log in logs:
        protocols = ",".join(str(p) for p in sorted(log.protocols)) or "?"
        head = f"  {log.name} protocol {protocols}:"
        if not log.checks:
            print(f"{head} no sync checks (not a paired run, or the partner never got in sync)")
            continue
        minutes = check_minutes(log.checks)
        compared = sum(item["compared"] for item in log.checks) or 1
        few = sum(item["few"] for item in log.checks)
        over = sum(item["over"] for item in log.checks)
        peak = max((worst["distance"] for item in log.checks for worst in item["worst"]), default=0.0)
        hands = sum(item["count"] for item in log.owner_events)
        rate = f" ({hands / minutes:.1f}/min)" if minutes > 0 else ""
        print(f"{head} {len(log.checks)} checks over {minutes:.1f} min")
        print(f"    NPCs 1-5 m apart {100.0 * few / compared:.2f}% | over 5 m {100.0 * over / compared:.2f}% | "
              f"checks with any NPC over 5 m {sum(1 for item in log.checks if item['over'])} of {len(log.checks)} | "
              f"peak {peak:.1f} m")
        print(f"    alive/down mismatches {sum(item['life_differs'] for item in log.checks)} | "
              f"only in one game {sum(item['only_theirs'] + item['only_ours'] for item in log.checks)} | "
              f"NPCs changing hands {hands}{rate}")


def collect_story_actors(logs):
    actors = set()
    for log in logs:
        for item in log.talk_messages:
            actors.add(item["actor"])
        for item in log.talk_actors:
            actors.add(item["actor"])
        for item in log.talk_blocks:
            if item["actor"] and item["actor"] != "0" * 16:
                actors.add(item["actor"])
        for item in log.directors:
            actors.add(item["actor"])
    return actors


def print_attention(logs):
    print("\n--- Attention / sanity checks ---")
    notes = []

    protocols = set()
    for log in logs:
        protocols.update(log.protocols)
        if log.talk_wiring and not any(log.talk_wiring):
            notes.append(f"{log.name}: no reachable outcomes for any of {len(log.talk_wiring)} talk prompts")
        if any(msg.startswith("one-shot solo") for _, msg in log.native) and not any(
                msg.startswith("checkpoint ") for _, msg in log.native):
            notes.append(f"{log.name}: solo motion probe recorded no checkpoints")
        for ts, msg in log.native:
            if msg.endswith("ok=0") or msg.startswith("talk fork failed"):
                notes.append(f"{log.name} {ts[11:]} native verification failed: {msg}")
            elif msg == "negotiated story authority: off":
                notes.append(f"{log.name} {ts[11:]} story authority disabled")
    if len(protocols) > 1:
        notes.append(f"protocol versions differ between logs: {sorted(protocols)} (not one paired run)")
    elif any(not log.protocols for log in logs):
        notes.append("protocol version missing from a log (no startup line)")

    games = {log.game for log in logs}
    if len(games) > 1 or any(not log.game for log in logs):
        notes.append("game versions differ or are missing: " + ", ".join(
            f"{log.short_name}: {log.game or '?'}" for log in logs
        ))
    for log in logs:
        if not log.input_hook:
            notes.append(f"{log.name} ({log.short_name}) has no input pin hook start line (old build or wrong DLL)")
        elif log.input_hook != "on":
            notes.append(f"{log.name} ({log.short_name}) input pin hook: {log.input_hook}")
        if log.log_level != "debug":
            notes.append(f"{log.name} ({log.short_name}) log level is {log.log_level or 'unknown'} (debug needed for talk/gate lines)")

    has_talk = any(log.talk_messages or log.talk_results or log.talk_inputs for log in logs)
    if not has_talk:
        notes.append("no talk input/talk R/G/H/A/D/C/S/talk result lines in any log")
    elif not any(log.talk_messages for log in logs):
        notes.append("talk/input lines exist but no talk R/G/H/A/D/C/S messages were sent")

    requests = [item for log in logs for item in log.talk_messages if item["cmd"] == "R"]
    grants_g = [item for log in logs for item in log.talk_messages if item["cmd"] == "G"]
    if requests:
        grant_keys = collections.defaultdict(list)
        for grant in grants_g:
            grant_keys[(grant["actor"], grant["prompt"], grant["token"])].append(grant)
        unmatched = [
            req for req in requests
            if not any(g["serial"] > req["serial"] for g in grant_keys.get(
                (req["actor"], req["prompt"], req["token"]), []))
        ]
        if unmatched:
            notes.append(f"{len(unmatched)} talk request(s) had no matching G grant in the logs")

    rejected = sum(len(log.talk_rejected) for log in logs)
    dropped = sum(len(log.talk_dropped) for log in logs)
    if rejected:
        notes.append(f"{rejected} talk request(s) rejected by the host")
    if dropped:
        notes.append(f"{dropped} local talk request(s) dropped before sending")

    for log in logs:
        final_actors = None
        for _, kind, msg in log.discovery:
            if kind == "talk prompt gates":
                match = TALK_PROMPT_GATES_RE.match(msg)
                if match and int(match.group(1)) < int(match.group(2)):
                    notes.append(f"{log.name}: only {match.group(1)} of {match.group(2)} talk prompts have a presence binding")
            elif kind == "host mission gates":
                match = HOST_GATES_RE.match(msg)
                if match and match.group(2) is not None and int(match.group(3)) == 0 and int(match.group(2)) > 0:
                    notes.append(f"{log.name}: host found value gates but none with writable inputs")
            elif kind == "talk actors":
                final_actors = TALK_ACTORS_RE.match(msg)
        if final_actors and int(final_actors.group(1)) < int(final_actors.group(2)):
            notes.append(f"{log.name}: only {final_actors.group(1)} of {final_actors.group(2)} talk actors resolved")

    if any(not log.discovery for log in logs):
        for log in logs:
            if not log.discovery:
                notes.append(f"{log.name} ({log.short_name}) has no script discovery lines (wrong mission or log level)")

    gates_correcting = sum(len(log.gate_correcting) for log in logs)
    gates_corrected = sum(len(log.gate_corrected) for log in logs)
    gates_missing = sum(len(log.gate_missing) for log in logs)
    gates_failed = sum(len(log.gate_failed) for log in logs)
    if gates_correcting and not gates_corrected:
        notes.append(f"{gates_correcting} gate correction attempt(s) logged but no verified correction success lines")
    if gates_missing:
        notes.append(f"{gates_missing} gate correction(s) failed with no writable input")
    if gates_failed:
        notes.append(f"{gates_failed} gate correction(s) had no effect after retries")

    for log in logs:
        if log.talk_retried or log.talk_retry_failed:
            notes.append(f"{log.name}: unanswered-grant retries: {len(log.talk_retried)} recovered, "
                         f"{len(log.talk_retry_failed)} failed")
        if log.talk_late_results:
            notes.append(f"{log.name}: {len(log.talk_late_results)} late D result(s) applied after timeout")

    checks = [(log, item) for log in logs for item in log.checks]
    over_events = [(log, item) for log, item in checks if item["over"] > 0]
    if over_events:
        top = max(
            (worst["distance"] for _, item in over_events for worst in item["worst"]),
            default=0.0,
        )
        notes.append(f"{len(over_events)} sync check(s) reported NPCs over 5 m apart (max listed {top:.1f} m)")

    if notes:
        for note in notes:
            print(f"  [ATTN] {note}")
    else:
        print("  [OK] No obvious anomalies found in the parsed lines.")


def main(argv=None):
    parser = argparse.ArgumentParser(
        description="Summarize a paired HITMAN Co-op story-sync run from HitmanCoop logs."
    )
    parser.add_argument("logs", nargs="+", help="HitmanCoop log files (host and guest, any order)")
    parser.add_argument("--max-events", type=int, default=80,
                        help="maximum lines printed per timeline section (default 80)")
    args = parser.parse_args(argv)
    max_events = max(1, args.max_events)

    missing = [path for path in args.logs if not os.path.isfile(path)]
    if missing:
        for path in missing:
            print(f"error: no such log: {path}", file=sys.stderr)
        return 2

    logs = [parse_log(path, index) for index, path in enumerate(args.logs)]
    print_header(logs)
    print_discovery(logs)
    print_talk(logs, max_events)
    story_actors = collect_story_actors(logs)
    for log in logs:
        print_native(log, story_actors, max_events)
    print_directors(logs, max_events)
    print_gates(logs, max_events)
    print_ownership(logs, story_actors, max_events)
    print_checks(logs, max_events)
    print_scorecard(logs)
    print_attention(logs)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
