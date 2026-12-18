"""What the story scenario needs to read and write: each build's story messages and log lines.

The builds speak different story protocols, and the scenario runs against any of them:

  protocol 47 (main)    Coop_TalkRequest / Coop_TalkState: 14 binary bytes; Coop_StoryState: 9-byte
                        entries. The bot sends and prints these as hex (worldeventhex, "... hex ...").
  protocol 49 and 50    Coop_Talk: one text line, "<R|G|H|A|D|C|S|N> <prompt> <actor> <serial> [token]";
                        Coop_Gate: a header line, then "full" or "delta" and one line per entry.

Only reading and writing: no game, no waiting. tools/test_gametest_story.py covers it.
"""

import collections
import re
import struct

Talk = collections.namedtuple("Talk", "key revision phase command")

# Protocol 47's Coop_TalkState phases and commands (plugin/Src/StorySync.h on main).
READY, HOST, GUEST, USED = 0, 1, 2, 3
REQUEST, CANCEL, DONE, PROCEED, SUCCESS = 1, 2, 3, 4, 5


def protocol_of(log_lines):
    """The protocol the game's log says it speaks, or None before its start line."""
    for line in log_lines:
        found = re.search(r"start\s*\| .*\bprotocol (\d+)", line)
        if found:
            return int(found.group(1))
    return None


# --- protocol 47: binary talk and value messages ------------------------------------------------

def pack_talk(key, revision, phase, command):
    return struct.pack("<QIBB", key, revision, phase, command).hex()


def unpack_talk(data):
    return Talk(*struct.unpack("<QIBB", data)) if len(data) == 14 else None


def unpack_values(data):
    """Coop_StoryState's (key, value) entries, or None if it isn't whole entries."""
    if not data or len(data) % 9:
        return None
    return [struct.unpack_from("<QB", data, at) for at in range(0, len(data), 9)]


def talk_lines_47(log_lines, since=0):
    """(line index, key, revision, phase, command) for each talk change the host logged."""
    out = []
    for index, line in enumerate(log_lines[since:], since):
        found = re.search(r"\| talk ([0-9a-f]{16}) rev (\d+) phase (\d) command (\d)", line)
        if found:
            out.append((index, int(found.group(1), 16), int(found.group(2)), int(found.group(3)), int(found.group(4))))
    return out


def talk_keys_47(log_lines, since=0):
    """Talk keys from a `script list` reply: the shared entries named 'conversation scene'."""
    keys = []
    for line in log_lines[since:]:
        for key in re.findall(r"#\d+ key (\d+) type 0 shared 'conversation scene'", line):
            if int(key) not in keys:
                keys.append(int(key))
    return keys


# --- protocol 49 and 50: text talk messages and gate revisions ----------------------------------

def prompts_50(log_lines, since=0):
    """(prompt key, actor) for each prompt whose actor is resolved now, in the order first seen."""
    actors = {}
    for line in log_lines[since:]:
        found = re.search(r"\| talk actor ([0-9a-f]{16}) (resolved|lost) prompt ([0-9a-f]{16})", line)
        if not found:
            continue
        key = int(found.group(3), 16)
        if found.group(2) == "resolved":
            actors[key] = int(found.group(1), 16)
        else:
            actors.pop(key, None)
    return list(actors.items())


def talk_sent_50(log_lines, command, since=0):
    """(line index, actor, prompt, serial, token) for each talk message of that kind the host sent."""
    out = []
    for index, line in enumerate(log_lines[since:], since):
        found = re.search(r"\| talk (\w) actor ([0-9a-f]{16}) prompt ([0-9a-f]{16}) serial (\d+) token (\d+)", line)
        if found and found.group(1) == command:
            out.append((index, int(found.group(2), 16), int(found.group(3), 16), int(found.group(4)), int(found.group(5))))
    return out


def talk_results_50(log_lines, since=0):
    """(line index, 'D' or 'C', actor, serial) for each talk the host closed."""
    out = []
    for index, line in enumerate(log_lines[since:], since):
        found = re.search(r"\| talk result ([DC]) actor ([0-9a-f]{16}) serial (\d+)", line)
        if found:
            out.append((index, found.group(1), int(found.group(2), 16), int(found.group(3))))
    return out


# --- what the bot printed ----------------------------------------------------------------------

def text_events(bot_lines, name, since=0):
    """(line index, payload) of each world event of that name the bot printed as text."""
    marker = f"Host world event {name}:"
    out = []
    for index, line in enumerate(bot_lines[since:], since):
        at = line.find(marker)
        if at >= 0:
            out.append((index, line[at + len(marker):]))
    return out


def hex_events(bot_lines, name, since=0):
    """(line index, bytes) of each world event of that name the bot printed in hex."""
    marker = f"Host world event hex {name}:"
    out = []
    for index, line in enumerate(bot_lines[since:], since):
        at = line.find(marker)
        if at < 0:
            continue
        try:
            out.append((index, bytes.fromhex(line[at + len(marker):].strip())))
        except ValueError:
            pass
    return out


def gate_revisions(bot_lines, since=0):
    """(line index, 'full' or 'delta', entry lines) of each Coop_Gate revision's first part.

    The bot prints the header on its own stamped line and the body on the bare lines after it.
    """
    out = []
    for index, header in text_events(bot_lines, "Coop_Gate", since):
        body = []
        for line in bot_lines[index + 1:]:
            if line.startswith("["):
                break
            body.append(line)
        if body and body[0] in ("full", "delta"):
            out.append((index, body[0], [line for line in body[1:] if line]))
    return out
