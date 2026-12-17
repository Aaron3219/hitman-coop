# Story sync validation

Use the same protocol 47 build on both PCs with `scripted_actions` enabled. The story and body sync
branches used protocol 45 for different formats. Earlier voice test
builds also reused protocol numbers 41-44.

## Host authority in protocol 47

The host arbitrates stock Talk To and Talk To Lambic interactions by scene
placement and revision. The first accepted request reserves the NPC. The
initiator runs the native scene and the existing voice channel carries the
lines. The other player receives the completion output. The host checks the
initiator and revision before accepting that output. An abort releases the
reservation. A repeatable option can become available again after a reset.

The scanner follows the completion wiring to the underlying values and
controller states. This lets several prompts lead to the same transition
even through different setters. The private busy flag hides the prompt on
each machine. Shared action outputs with a known positive mission effect
and a replayable non-player payload also go through the host. Actions with
private presentation, unknown wiring or a hero reference retain their
existing handling. The host accepts requests for permanent progress flags
from local interactions, but guests cannot write arbitrary controller states.

The host samples shared values every 100 ms and sends changes on the ordered
mission channel. Every five seconds, and on joining, it sends the current
values and changed talk revisions. Peers compare live properties before
applying a setter. A snapshot never starts a conversation. Inactive state
members have no independent setter, so only the current member is sent.
An unresolved template or a mismatched scene key can limit coverage. If a
blueprint bypasses the pin hooks, the activation poll can catch a request
only after native dispatch has begun.

## Earlier changes

Generated conversation members can have different IDs across content builds.
On Dartmoor the scene scan found names for **0 of 857** dialogue placements
because the blueprint was already unavailable. The blueprint constructor now
captures numeric mappings while names are available. Scene traversal uses the
same key rule for both peers. A replay can finish inside the receiving scene,
and a cue held across a sync gap is eligible only while the line is still active.

The same blueprint lifetime problem hid mission pin connections and forwardings.
The loader copies wiring and the scanner resolves member IDs against the live
factory. Incompatible layouts are skipped. A local Talk To activation used to
release the remote NPC before ownership changed. It now requests control through
the session. Placement diagnostics distinguish blocked writes from movement
after a successful placement.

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

## Earlier observations to retest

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

## Short paired regression run

Enable debug logging on both PCs. Keep the Steam host and Epic client roles
for comparison. See [BUILDING.md](../BUILDING.md) for cue diagnostics.

- Start fresh in Dartmoor. Have the client initiate the detective route with
  the butler while the host stays within earshot. Follow the butler through
  the next objective change. Compare prompts, speech, location and arrival
  on both PCs. Let each conversation finish without skipping.
- Repeat with both players pressing at once, then with the host initiating.
  Check that only one player receives the grant and the other loses the
  prompt. Check the alternative introductions to the same escort, then
  verify that later questions remain available. Interrupt a conversation,
  retry it, and reconnect after a completed one. No line should restart on
  receipt of a snapshot. Check the `script` log for the placement key,
  revision and phase (0 ready, 1 host, 2 guest, 3 used).
- In Dubai, follow the same mission story on both PCs through an NPC escort
  and the next objective. Restart once and repeat with the other player
  initiating. Check that the NPC reaches the same place and the objective
  advances once for both. If time permits, compare one exchange in Paris or
  Sapienza and reconnect during a long line.
- Save both players' `Retail\mods\HitmanCoop.log` and, if rotated,
  `HitmanCoop-previous.log` before another launch. Note which player initiated
  each scene and the approximate time of any discrepancy. Compare `keys`,
  `script`, `voice`, `OpportunityStageEvent`, `npc` and `check` entries.
  Align clocks using matched sends and receipts before measuring delays.
