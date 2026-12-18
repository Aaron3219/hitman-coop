# Baseline comparison run

One script, played once per build, so "which build syncs better" is measured instead of
remembered. It compares builds by what the players see and by log lines every build writes. The
build-specific checks stay in [Story sync validation](story-sync.md).

## Builds

Both PCs install the same `HitmanCoop.dll` for a run. Compare the SHA-256 that
`tools/save-run.ps1` prints; a mismatch voids the run.

| Label | Source | Protocol | Game 3.290 DLL SHA-256 |
|---|---|---|---|
| `main-p47` | `origin/main` 498f9d3 (v42), Aaron's build | 47 | `adf8e166…d96c` as installed on 2026-12-18; Aaron to confirm it is his v42 |
| `story-p49` | e895753, `_dist/story-p49-e895753` | 49 | `4378d147…fc6e` |
| `story-p50` | 32e59c9, `_dist/story-p50-wip` | 50 | `519ce929…e46d` |

`story-p49` against `story-p50` isolates the negotiated NPC handoff and the grant that waits for
cast ownership: both exist only in protocol 50.

## Rules

- Same roles every run: the Steam player hosts, the Epic player joins. Same mission, same
  starting location, same suit.
- Debug logging on both PCs.
- No combat, no kills, no bodies. They move NPCs for reasons unrelated to what is compared.
- Play all three builds in one sitting. Start the game fresh for each build.
- One player keeps the tally below while playing. Write the clock time next to anything odd.

## Script (Dartmoor, about ten minutes per build)

1. **Idle floor.** Both spawn, stand still for 60 seconds after the partner appears.
2. **Guest talks.** Host stands within earshot. Guest presses the butler's Talk To. Host presses
   nothing.
3. **Escort.** Let the conversation finish without skipping. Both follow the escort to its end,
   the guest close, the host about 15 metres behind.
4. **Host talks.** Host takes the next question from the same NPC. Guest watches.
5. **Guest alone.** Host walks to another floor. Guest advances one mission-story step alone
   (a step that needs a pickup or an interaction, not a conversation).
6. **Crossing.** Both walk past the same patrolling guard from opposite sides three times, so it
   changes hands.
7. **Restart.** Host restarts the mission. Repeat step 2 with the roles swapped (host presses).

## Tally (one per build)

| Observation | Count |
|---|---|
| A line or scene played a second time | |
| A line one player heard and the other did not | |
| Talk To prompt missing, stuck, or usable by both at once | |
| Objective or mission-story step differs between the two screens | |
| Step 5 progress did not reach the host, or was undone for the guest | |
| NPC visibly teleported, slid, or stood somewhere else for the partner | |
| Escort NPC ended in a different place for the two players | |

## After each build

On each PC, before starting the game again:

```powershell
./tools/save-run.ps1 -GameDir "<game folder>" -Label story-p50 -Who max
```

Send the partner's folder across, then:

```
uv run tools/analyze-story-run.py <host log> <client log>
```

Read the `Build-neutral scorecard` section. It uses the ten-second `sync check` line and the
`NPCs change hands` line, which every build writes:

- **NPCs 1-5 m apart / over 5 m**: share of all NPC comparisons, so runs of different lengths
  compare. Step 1 alone gives the floor.
- **Alive/down mismatches** and **only in one game**: should be zero in this script.
- **NPCs changing hands per minute**: lower is calmer; step 6 should produce a few, not a storm.

The scorecard says nothing about mission progress. That half of the comparison is the tally.

## Reading the result

A build is better on NPCs when its drift shares and peak are lower on the same script, and
better on missions when its tally is lower. One run per build is a small sample: treat a
difference as real only if it is large or shows up again on a second mission (Dubai, same
script with its own escort).
