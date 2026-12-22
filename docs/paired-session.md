# The paired session

One evening with two real games. It answers what one PC cannot, and decides whether story scenes may
run in one game and be shown in the other ([sync-design.md](sync-design.md), section 11).
Plan about 90 minutes, and ten for a try-out on an earlier day.

| Part | Mode | Question |
|---|---|---|
| 1 | `old` | How well does mission and NPC sync do today? The numbers later runs are compared with |
| 2 | `compare` | Do two games agree on the mission values? Which ones drift, and when? |
| 3 | `new` | Do the new value sync and the answered actions work between two real games? |
| 4 | either | **E5:** does an NPC driven by the host look right to the guest during an escort? |
| all | | **E7:** how long until the new driver's first position after an NPC changes hands (from the logs) |

One build covers every part: main, with the new sync behind switches.

## Before

1. Both players extract the same kit, `HitmanCoop-paired-p54.zip`, anywhere outside the game's folder.
   Both need game 3.290 or newer. The kit asks for the game's folder, the one with `Retail` in it.
   Steam: right-click the game, Manage, Browse local files. Epic: the three dots at the game, Manage,
   the folder symbol at "Installation".
2. Both run `Paired.cmd` with the game closed. The first run puts the player's own files aside, in
   `Retail\HitmanCoop-paired-backup` in the game's folder.
3. It prints twelve letters of the build and the mode. **Both players must read out the same letters and
   the same mode.** If the new sync is on in one game only, both screens say so once the mission has
   started: stop there, and pick the mode again.
4. The host is the player with the better connection, the same one all evening.

`Paired.cmd` is needed again before each part (to pick the mode) and after it (`save`). Picking the next
mode saves a forgotten log first, under the mode it was played in. Always do one of the two before
starting the game again: the mod keeps only two logs.

## Try-out, on an earlier day (10 minutes)

It shows whether the evening can answer its questions at all, while there is still time to change
something.

1. Both: `Paired.cmd`, `compare`. If it says that Windows does not let it write, do what it says.
2. Play together in Dartmoor (below), walk around for two minutes. Both press `F2` and read out the line
   that starts with "Mission sync is".
3. Both close the game, then `Paired.cmd`, `save`. It must say "Saved". If it says "Nothing new to save",
   the mod cannot write its log: start the game's launcher as administrator and try again.
4. `restore`.

| F2 says | Then |
|---|---|
| "off, values are compared" | All parts as planned |
| the same, and some parts left out, with few of the values | As planned; those values are not compared |
| the same, and parts left out with a large share of the values (one part holds most of Dartmoor's story) | The two copies of the game differ there. Skip parts 2 and 3, play part 1 and part 4, and keep both logs: which values differ has to be solved first |

**Playing together:** both start the mission. The host presses `F2` and clicks HOST; a Steam friend is
invited with the button beside their name, anyone else gets the join code. The other player takes the
invite, or presses `F2`, types the code under "Join a friend" and clicks JOIN.

## Rules for every part

- Dartmoor, "Death in the Family", the default start and suit. Restart the game for each part.
- No kills and no fights unless a step says so.
- When something looks wrong, write the clock time (with seconds) and what each player saw. The logs
  carry the same clock.
- If a game crashes or has to be restarted: `Paired.cmd`, `save` before starting it again, then go on
  from where you were. The crash report is saved with the log.
- Agree by voice who presses what. Never both press the same prompt at once, except where asked.

**Before step 1 of parts 2 and 3** both press `F2` and read out the line that starts with "Mission sync
is": "off, values are compared" in part 2, "on" in part 3.

## The route (parts 1 to 3, about 15 minutes each)

The butler talks to nobody but the private investigator. For his prompts it is enough that one of you wears
the investigator's clothes.

1. **Stand.** Both at the start, 60 seconds still, once the partner appears. The game stops for about a
   second when the partner first appears; that is known. Then both track the detective's mission story in
   the pause menu: without that there is no marker to follow in step 2.
2. **The disguise.** The host knocks out the private investigator where nobody sees it and takes his
   clothes. (This one is allowed.) At first he stands with two guards. About three minutes after the intro
   he walks up the drive to the house: wait for him there, past the second pair of guards, where nobody is
   within 10 m of him for about half a minute. Missed him? Halfway up the drive a maid meets him and takes
   him inside, so restart the mission. The guest does nothing.
3. **Host talks.** The host **leaves every weapon behind** (47 is searched at the door) and goes to the main
   entrance as the investigator. Halfway up the drive a maid has a prompt: use it and follow her. At the
   door a guard searches 47, and in the foyer Alexa Carlisle speaks first. After that the butler has
   "Introduce yourself": use it. From the maid to the butler takes about two minutes. The guest watches
   from behind the host.
4. **Escort (E5).** The butler leads the way to the dead man's room. The host walks **right beside him** to
   the end. The guest stays **behind the host, always further from the butler than the host is**, with a
   clear view, and watches only him: feet, turns, doors, stairs, where he stops. The guest writes down the
   clock time when he sets off and when he stops. (An NPC is run by the game of the player nearest to him:
   with the guest closer, the guest sees his own butler, and the answer is about nothing.)
5. **Guest acts.** The guest, alone, picks up one item and opens one locked thing.
6. **Guest talks.** The host looks around the dead man's room first (his note, the floor plan) until the
   objective changes, then waits in another room, still as the investigator. The guest uses the next prompt
   the butler has. If he has none for the guest, write that down.
7. **Undo.** The host changes into another disguise, and later back. The host's objective goes back to
   "get the disguise" meanwhile and returns with it: that is the game itself, not a fault.
8. **Crossing.** Both walk past one patrolling guard from opposite sides, three times.
9. **Same press** (part 3 only). Both press the **same** interaction at the same moment, three times. One
   of them may be told "That was already done".
10. **Apart.** Two minutes: one player in the garden, the other upstairs.
11. **Restart.** The host restarts the mission. Now the guest does steps 2 and 3, and the host watches.

**After part 1, before part 2:** the guest sends the zip of part 1, and the host runs the report on it with
the times from step 4 (see "After"). If it does not say "E5 counts", play steps 1 to 4 again until it does,
in the same mode: this is the question the evening is for.

## Answers (fill in as you play)

| Step | Question | Part 1 | Part 2 | Part 3 |
|---|---|---|---|---|
| 2 | Did the guest's objective move on by itself? | | | |
| 3 | Is the prompt gone on both screens once pressed? | | | |
| 3 | Did each hear every line once? | | | |
| 4 | The butler set off / stopped at (guest's clock) | | | |
| 5 | Did the host see the item gone and the lock open? | | | |
| 6 | Prompt gone on both, every line once? | | | |
| 7 | Did an objective fail, or not come back with the disguise? | | | |
| 8 | Did the guard jump, slide or turn on the spot? | | | |
| 9 | The same result in both games, all three times? | - | - | |
| 10 | With Instinct: does anyone stand below the floor, or several on one spot? | | | |
| 11 | As 2 and 3, with the roles swapped | | | |

## Part 4: judging the escort (E5)

After the runs the guest answers, for step 4 only:

| Seen on the guest's screen | never | once | often |
|---|---|---|---|
| The butler slid without moving his feet | | | |
| He jumped more than a step | | | |
| He walked through a door, wall or person | | | |
| His talking, gestures or mouth were missing or late | | | |
| He stood in a different pose than for the host | | | |
| The scene felt broken | | | |

**Counts** only for a part where the report says "E5 counts": the host's game drove him the whole way.
**Passed** if nothing is "often" and the scene never felt broken. If it fails, the scenes part changes as
the spec says under "If E5 fails": a story scene then runs in the game that drives its NPCs, instead of
one game being picked first. The value sync, the actions and the scene table stay.

## After

1. `Paired.cmd`, `save` after every part, then `restore`: it puts the player's own files back and keeps a
   copy of what it replaces in the kit's folder. Do not install or update the mod before `restore`.
2. Put the zips from both `runs` folders on one PC, and for each part, with the guest's times from step 4:

   ```
   uv run tools/paired-report.py <host's zip> <guest's zip> --escort 21:03:10 21:05:40 --game "<game folder>"
   ```

   It says first if the two runs do not belong together (another mode, another build), then the numbers
   side by side, then which mission values differed, by name where the game's data has one (this takes up
   to a minute), then whether the host's game drove the butler during the escort, and when it did not. He is
   `031d7b88f0c24755`, in Steam's and Epic's copy; for anyone else, or in another mission, `--npc <id>`.

## Reading it

| Result | Then |
|---|---|
| Step 2: the guest's objective moved on by itself | The mission story fix (pull request 20) is confirmed with two players |
| Part 2: every value that differed was equal again later, or runs by itself (a timer, smoke, an idle: in Miami about 8 of 1,481 at any time) | The value sync can replace main's story values |
| Part 2: a value "still different at the end" that runs by nothing of the kind | Which game is right? The host's: the value sync repairs it. Neither: it belongs to one player and leaves the catalogue by a rule, never by name |
| Part 3: values as in part 2 or better, and none of these rows clearly worse than in part 1: over 5 m apart, alive in one and down in the other, only in one game, warnings and errors (all per check or per minute, so the runs need not be equally long); and no answer in the table above worse | Switch the value sync and the actions on for everyone |
| Part 3: the row "partner's values this game took / did not" in the host's column | Each is something only the guest's game did. Its line in the host's log (`the partner's ... went from ... to ...: taken`) has the time: if the host's story went wrong then, decision D7 is up again |
| Part 3: an action refused that should have worked | The host's log has a line `act ... refused` at that time, with the reason |
| Two lines of values in one part | One per start of the mission: step 11 restarts it, and each start counts afresh |

**Hand-overs (E7).** The row "until the new driver's first position (E7)", in the column of the game that
**receives** the NPC as a puppet; the guest's column matters most, since the host drives most of them. It
decides how long a granted scene waits for its cast (decision D3, 1.0 s today):

| Longest hand-over | Then |
|---|---|
| under 0.5 s | D3 stays as written |
| 0.5 to 1.0 s | D3 stays, but the first second of a scene can show on a puppet: compare the E5 answers |
| over 1.0 s | Raise D3's bound, or hand NPCs over before the scene is granted |
