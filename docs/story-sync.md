# Story sync validation

Use protocol 49 on both PCs. SceneInfo and SceneReady now negotiate script
sharing as part of the reliable mission handshake. The host initializes world
sync while handling SceneReady so a press in the same receive batch is valid.
Protocol 49 combines the extended drag format from main with the story handshake. Earlier development builds reused protocol numbers with different formats.

## What changed

Generated conversation members can have different IDs across content builds.
On Dartmoor the scene scan found names for **0 of 857** dialogue placements
because the blueprint was already unavailable. The blueprint constructor now
captures numeric mappings while names are available. Scene traversal uses the
same key rule for both peers. A replay can finish inside the receiving scene,
and a cue held across a sync gap is eligible only while the line is still active.

The same blueprint lifetime problem hid mission pin connections and forwardings.
The loader copies wiring and the scanner resolves member IDs against the live
factory. Incompatible layouts are skipped. Placement diagnostics distinguish
blocked writes from movement after a successful placement.

## Evidence from earlier builds

**Protocol 42, Steam host and Epic client, game 3.300.1.** Across Dartmoor and
Dubai, 423 of 424 sends matched a receipt. The last send fell outside the other
log. No received key was unknown. Both games resolved all 34 butler cues.
There were 321 observed replay starts and three attempts with no observed start.
Receipts also include narration, skips and lines already playing. Receipt counts
alone cannot establish what either player heard.

**Protocol 43, solo Steam.** Dartmoor went from zero reachable outcome targets
to 459 and Dubai from zero to 844. Dartmoor repeated the same counts on restart.
These are discovery counts. They do not measure agreement between players.

| Mission | Named dialogue placements | Outcome targets | Skipped factories | Scan time |
| --- | ---: | ---: | ---: | ---: |
| Dartmoor | 854/857 | 459 | 7 | 0.89 s |
| Dubai | 573/586 | 844 | 2 | 0.91 s |
| Miami | 895/966 | 1,807 | 19 | 2.72 s |
| Paris | 0/63 | 1,120 | 14 | 1.67 s |
| Sapienza | 1/312 | 1,240 | 9 | 1.72 s |

## Paired Dartmoor follow-up on protocol 43

Both PCs found 459 outcome targets. The client sent the butler's introduction
(`83690860086a56e5`) and the next line (`80ffd40a56004e0b`). On the host the
second line played with handle 2 and started again locally with handle 3 about
3.1 seconds later. The introduction also restarted locally about 13.6 seconds
after receipt. The players deliberately used prompts that remained available.
The host entered the escort stage later than the client. The logs show the
repeated audio but do not record which prompt condition stayed true.

Across both logs, all 13 entries in the worst-NPC lists with a remote driver
and a discrepancy of at least five metres reported movement after placement.
These are samples and can include the same NPC several times. At one check a
walker was seven metres away while its last placement target was only 0.3 m
from the driver's reported position. Neither peer reported rejected or missing
placements in the ten-second statistics. Both reported protected placements.

## Paired Dartmoor run on protocol 45

Both PCs bound all 34 Talk To prompts. After restart the guest pressed
“Ask butler to start investigation” twice and the host pressed “Ask butler
to see crime scene” twice. These are separate buttons with the same escort
destination. Blocking each button independently left the alternative usable.
Control switched four times in about 15 seconds. The guest's objective went
back to the previous stage before returning to escort. Both players reported
a stationary butler. Objective events alone cannot confirm that his AI began
the escort. The first run also had combat before the missed foyer meeting.

The largest sampled discrepancy was 26.3 m. The receiving game reported a
placement target within 0.1 m of the driver's position and subsequent motion.
The logs do not identify which native code moved the actor.

## Host authority in protocol 49

Both players must enable scripted actions before scene synchronization. The
session passes their joint decision into BeginWorldSync. A live conversation
has one actor, prompt and host serial. A guest request (R) adds a press token.
The host sends a guest grant (G) or announces its own interaction (H). The
guest acknowledges the serial (A). The host repeats unanswered grants for
three seconds. Duplicate grants do not start a second conversation. D and C
report completion and cancellation. S recovers an idle serial. If a host
conversation ends before A arrives, the full snapshot includes H immediately
before D. Both use the original serial, so a guest that missed H can apply
the completion fork once. A late acknowledgement retires that H only.

In the two stock Talk To templates the single-press helper sends Completed
to Activated.SetTrue. SetValue feeds the separate shared busy indicator.
The mod watches Completed and the activation input. Unresolved actors keep
native behavior. Only the initiator starts the player-specific scene. A guest
rechecks the token, actor, native conditions, two-second deadline and distance
within half a metre of the original range.

OnStart or observed playback arms completion for the active attempt. The
other PC invokes the template's native completion fork, including speaker
cleanup and Lambic termination. The host allows up to 1.5 seconds for
delayed effects. Native cleanup is required. A branch may skip a reachable
flag or write its existing value, so unchanged public state alone cannot
cancel a completed conversation. Only a single observed inactive-to-active
destination transition can retain control and suppress a prompt. Ambiguous
transitions fall back to normal ownership. A matching output after a different start of the
same underlying scene cannot always be attributed by the engine.

Full gate snapshots carry the latest result per actor. They are assembled
before application and refreshed every five seconds. Guest correction skips
controllers and values involved in an active interaction. The rest of the
mission can continue to converge. A writer that dispatched without effect
gets six attempts, followed by a cooldown and a retry on a subsequent full
snapshot. A missing input is not retried for the same target. Successful
direct and indirect outcomes still require in-game checks.

## Protocol 48 solo observations (e74eefc)

The Dartmoor run recorded five completed grants on one actor and 19 further
button events during the second grant. No additional grant started during
that interval. All 34 prompts resolved, but discovery found zero outcomes
for every prompt and no alternate writers for the 106 value gates. The
movement probe never selected an actor. Ambient tension is 1, while the
original filter only allowed 0 (undefined).

The cached mission blueprint has 39 outgoing links across those 34 prompts.
The three investigation introductions share one escort destination. The
information and conclusion prompts use conditional outputs forwarded from
other scenes. A native Done alone cannot confirm those branches ran.

On subsequent runs compare the following with the baseline.

- Check `partial wiring` for member ID coverage. A mismatch previously
  discarded the entire factory. The old log does not identify which seven
  factories mismatched.
- Check `talk edge` for filtered or unresolved targets, then `talk wiring`
  for reachable states and values. The crime scene request should find an
  escort state. Check `talk verify` for actual changes.
- The initiator's prompt should become busy once native activity is observed
  and release after cleanup unless a reached destination still blocks it.
- Require a motion hold, checkpoint samples and release before drawing
  conclusions about the background actor.

## Offline validation

Build the checker with `COOP_BUILD_TESTS=ON`. It reads numeric records from
the Python adapter and uses the same slot binding, scene key, relay, write
and outcome traversal code as the plugin. No game or SDK process is started.

```powershell
cmake --build _build --config RelWithDebInfo --target coop_mission_check
uv run --offline -m unittest tools/test_mission_check.py tools/test_story_run.py
uv run --offline tools/check-mission.py _build/61abd80908fb2a.tblu _build/4f945201f83ab1.tblu _build/solo-e74eefc.log --replay
```

The last command uses locally extracted Dartmoor data. The second file
contains the factory (TEMP), despite its extension. For another mission,
supply the corresponding 64-bit little-endian BIN1 blueprint and factory,
then a debug log containing the brick's `talk wiring` lines. Use
`--brick <hex>` if the factory filename isn't its resource ID. Resource
data and player logs stay outside version control.

For a resource-only scan omit the log and supply `--talk-type` and/or
`--lambic-type` using the relevant template resource indices from **that
blueprint**. These indices are local to the file. For example, the cached
Dartmoor pair above uses `--talk-type 77`. This mode checks the graph without
requiring a prior game session. The synthetic test generates a separate
Lambic blueprint with a two-target setter and an interrupted interaction.

The adapter independently calculates prompt keys and follows authored
state and boolean references, including arrays. Every expected target
must occur in the C++ traversal. Missing prompt keys, missing expected
targets, empty evidence and layout-dependent results fail the check.
Additional inferred targets are listed separately. Relay types are inferred
from matching input and output ports. Only direct brick members and local
references are checked. Overrides, cross-brick links, native type reflection,
factory lifetimes and private presentation filters still need live evidence.

Use `--replay` for a single complete solo mission with button events and
actor resolutions. It feeds the recorded press order and terminal decisions
through two copies of the grant state machine. The host scenario drops the
announcement and delivers the result twice. The guest scenario acknowledges
the grant. Neither simulates native AI or decides whether a mission branch
actually ran. The core suite separately simulates walking, ownership changes,
packet loss and latency.

For the saved protocol 48 run, 34 keys matched across 44,348 members.
32 prompts had 34 direct prompt-target pairs. The other two call actions
such as `NextState` or `PickupOnTarget` without identifying a single target
flag or state. Those actions remain outside the target coverage count.
The three tested layouts are original, reversed and reversed with an extra
live slot. A successful offline scan cannot establish which factories
failed to bind in the old run.

## One-shot solo diagnostic

The developer can place an empty `HitmanCoop-story-probe.once` in Retail/mods
before launch. The plugin renames it with a .used suffix and enables local
host grants for this process only. Connecting to a peer disables the probe.
Use a fresh mission without saving. A background actor walking 25–70 metres
away is held in place for 2.5 seconds, then released. Actors already involved
in a known conversation or local interaction are excluded. This isolates
local movement from transport and ownership transfers.

Compare `talk button`, `talk input`, `talk native`, `talk activation`,
`talk OnDone` and `talk verify`. A solo H is local and has no peer receipt.
The second game-loop callback checks and corrects drift after an accepted
placement. A rejected placement clears the pin before the checkpoint. The
next placement logs residual error. The hexadecimal row bits 01, 02, 04, 08 and 10 indicate
alignment, root motion, input, output and cached translation respectively.
These samples narrow down when native movement changes. They cannot identify
the exact writer by themselves.

## Historical paired Dartmoor run on protocol 47 (fc1ab6d)

Both copies bound 34 prompts and discovered 159 gates. Neither log recorded a
grant. The logs lack evidence of the original press, actor resolution and hook
path. The guest recorded 1,504 correction attempts, with 1,494 failed dispatches
on 28 keys and ten successful dispatches on seven keys. Successful dispatch
did not establish convergence in that build. A handoff reversed in 5 ms,
followed by measured drift of up to 39.1 metres on the host. A two-second
story claim grace now reduces ownership changes during stalls. Whether the
same walking drift remains in protocol 49 needs a runtime check.

## Remaining multiplayer checks

1. **Progress and repeats.** In the paired run, a butler line played again
   about five seconds later. Four more lines restarted in order on the other
   PC after 9.4 seconds. Stage transitions were about six seconds apart in
   Dartmoor and seven in Dubai. Check whether both scenes still advance
   independently with the recovered wiring. If so, trace who starts and ends
   each conversation and consider a shared execution ID and line sequence.
   A longer duplicate window could suppress legitimate repeats.
2. **NPC control.** The butler diverged by up to 6.9 m and a Dubai story NPC
   by up to 43.4 m after restart. Check ownership changes and movement during
   local conversations. Use the receiving peer's `check` and `npc` entries to
   distinguish protected interactions, missing entities, rejected placements
   and subsequent movement. Verify that stage changes also reach both players.
3. **Coverage.** Compare raw cue keys on Paris and Sapienza before changing
   fallback behavior. Low name coverage may be fine if IDs already agree.
   Check skipped factories against any missing outcomes and investigate
   replay attempts logged as `no start seen here` with the speaker and handle.
4. **Load cost.** Dartmoor and Dubai scans previously took about 0.28 s.
   Profile repeated factory resolution and catalog memory across restarts
   before optimizing. These single-run timings cover the scan, not frame time.

## Protocol 49 paired run checklist

Use the same `HitmanCoop.dll` on both PCs (compare its SHA-256), with debug
logging on both. Keep the Steam host and Epic client roles for comparison.
Back up both `Retail\mods\HitmanCoop.log` and `HitmanCoop-previous.log` before
launching. Keep unrelated gameplay out of the test window so the log stays
readable.

### 1. Discovery only

Check the following lines before interpreting results.

- Both startups log `protocol 49`, `input pin hook: on` and `log level debug`,
  and both report the same game version. Look for `negotiated story authority: on` after sync.
- The mission loads; `script` lines show `talk prompt gates: n of n`,
  `talk actors: n of n resolved` (allow a few seconds for actor resolution),
  and `host mission gates: N (... value gates, W with writable inputs)`.
  If there are value gates, W should be non-zero. Note any missing prompts.

### 2. One guest press

Start fresh in Dartmoor with the host within earshot and the client pressing
a butler Talk To prompt. The host does not press.

- Guest logs a button or input event followed by `talk R ...`.
- Host logs `talk G ...` with the next serial and the same token. The guest sends A.
- Both sides log `talk prompt ... blocked ... reason=active grant` (the host
  blocks every prompt for that actor; the initiator blocks alternatives), and
  the host logs `talk director ... active reason=active grant`.
- If no `talk` lines appear, stop here: the press did not reach the hook or
  was not sent.

### 3. Completion and escort

Let the conversation finish without skipping, then follow the escort.

- Guest logs `talk D ...`; host logs `talk result D ... replay failed=0`.
  The host switches to `talk director ... active reason=completed destination`
  when a destination state is known, and sibling prompts stay blocked.
- Walk the host away after the destination ends. Expect
  `talk director ... released reason=destination left current` (or
  `destination missing` / `no active grant`), followed by a normal `npc`
  ownership handoff if the client is now closer.
- If the actor stays forced to the host, or a stale sibling prompt remains,
  record the actor/prompt key and approximate time.

### 4. Optional cancellation and gates

- Cancel one conversation (or move away during the grant) and check for
  `talk C ...`, `talk director ... released reason=no active grant`, and the
  prompt returning after the mission resets it.
- When a mission gate converges, expect
  `host gate ... corrected to ... via <entity> pin <pin> (attempt N)`.
  Capture `cannot be corrected ... no writable input` or
  `... had no effect after N attempts` if it does not.
- Keep `check` entries for remaining NPC drift, but do not mix motion
  experiments into this validation pass.

### After the run

Save both logs (or use Save bug report) and run:

```
uv run tools/analyze-story-run.py <host.log> <client.log>
```

The analyzer checks protocol/build/log settings, discovery counts, matches
`R/G/H/A/D/C/S` messages and grants, lists prompt block reasons, gate writers
and failures, director and ownership transitions, sync-check drift, and
attention items. It uses only the Python standard library.

### Longer regression pass

- In Dubai, follow the same mission story on both PCs through an NPC escort
  and the next objective. Restart once and repeat with the other player
  initiating. Where possible, cancel and retry a conversation and check
  that repeatable prompts return. Check that the NPC reaches the same place
  and the objective advances once for both. If time permits, compare one
  exchange in Paris or Sapienza and reconnect during a long line.
- Note which player initiated each scene and the approximate time of any
  discrepancy. Compare `keys`, `script`, `voice`, `OpportunityStageEvent`,
  `npc` and `check` entries. Align clocks using matched sends and receipts
  before measuring delays.
