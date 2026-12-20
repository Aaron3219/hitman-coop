# Mission and NPC sync: design

Status: proposal, 2026-12-19. Not implemented. This replaces the by-cause design,
which is kept as `docs/sync-design-by-cause.md` with its
data tables, experiment write-ups and review response. This document refers to
those instead of repeating them.

Audience: the two of us. It assumes you know both branches: `origin/main` at
protocol 47 and `worktree/story-npc-authority` at protocol 50. Since this was
written, main also holds a puppet's movement order (pull request 13, E35) and
ends the held order when the NPC is handed back (E36, E37).

Where things are. On main: the census tools this design rests on
(`tools/mission-census.py`, `tools/prompt-coverage.py`), and the experiment
tooling: the probe, the scene hold with release by replay, the per-frame NPC
trace, the test bot's NPC moves and the kept-open session tool (BUILDING.md,
"Experiments in the real game"). The cause trace and the story scenario are on
`worktree/story-npc-authority`. The experiments marked "on main" ran on
`probe-on-main`, a local branch with the same tooling and a few dead ends
(the write watch, position seeding). Results folders under
`tools/gametest/results/` are local.

How to read it. Each claim is one of four things, and says which:

- **Shown**: seen in an experiment, or read from the game's data or the code.
  Experiments are solo, on Dartmoor; the test bot was used only where noted.
- **Inferred**: follows from what is shown, not tested.
- **Decided**: a choice this design makes.
- **Open**: needs an experiment or a decision from us.

Nothing about two real games has been observed for any design. Figures marked
"scratch" were counted with throwaway scripts over the census functions and are
not printed by `tools/mission-census.py` yet.

## The problem

Both games run the whole mission script, and the mod repairs the difference
afterwards. A prompt one player used stays on offer for the other, lines play
twice, story stages change seconds apart. Both branches fixed those per symptom
and now carry per-mission entity ids and nine tuned time constants each.

Earlier fixes failed for one reason: they replicated what a scene or an act
caused while both games still ran the scene or the act. Each game then got the
consequence twice, or the two copies disagreed.

## The model

**Each cause runs in one game. What it signals reaches both games' wiring once.
The host's state is the reference.**

| Thing | Where it runs | Why there |
|---|---|---|
| A story scene | The game where its own conditions hold, on the host's say. If they hold in both, the host. | A scene about one player (their 47, their disguise, an NPC seeing them) is only true in that player's game |
| A player's act: an interaction, a Talk To press | That player's game, on the host's say | It is the only game with that 47 |
| An NPC's mind and body | The game driving it, as today | The NPC reacts to the player it is near |
| The mission's state: values and states | Both games' wiring computes it. The host's copy is the reference. | One of the two has to be |

What travels:

| What | Direction | Form |
|---|---|---|
| **Outputs**: what a scene or an act signals to the rest of the script | From the game that ran it to the other | The output pin, in order, once |
| **Asks and grants**: may I run this scene, may I do this act | To the host and back | Request and answer |
| **State**: every shared value and state | Host to guest | The value, with the host's sequence number |
| **Presence**: is this player in that volume, in that disguise | Both ways | A bit per condition and player, as today |
| **Scene lifecycle**: running, done, ended for good | From the game that ran it | Part of the scene table |
| **Lines** | From the game that ran the scene | Keyed events |
| **NPC stream** | From the driver | Unreliable, fenced by `authority`, as today |

A scene's inside (its acts, its dialogue, its timing) runs once. Its outputs are
the scene's interface to the rest of the wiring, and the other game's wiring gets
exactly those, so it derives the same consequences itself: state, props, further
scenes. The host's state stream then finds almost everything already equal, and
corrects what is not.

This is host-authoritative: the host decides who runs what, and its state wins.
It differs from the by-cause design in that nothing needs to know what caused a
write, and nothing needs to drop a write. That design needed both, and experiment
E14 showed the second has no mechanism through the hooks we have.

It differs from protocol 46 ("replicate every pin event") in one thing, which is
the whole point: the receiving game does not also run the scene or the act.

## What it rests on

| Finding | Kind | Source |
|---|---|---|
| Every leaf value and state a prompt reads can be written natively, and holds: 56 of 56 bools and states | Shown | E0, E6 |
| A scene's controller is told its conditions and never asks. Withholding that notification keeps the scene from starting, through its conditions announcing themselves again | Shown, 2 scenes | E2, E10, E11 |
| A held controller also misses a stop, so a hold only goes on a scene that is not running | Shown, 1 scene | E12 |
| Wired writes never pass the input-pin hook: 0 of the brick's 636 writing inputs | Shown, 2 runs | E14 |
| A bool or state that changes announces it with an output of its own or of its instance: 344 of 344 changes, on 85 of the brick's 471 keys. Nearly all such outputs sat inside another signal (9 of 21,879 did not); whether the root of that chain names the cause was not measured | Shown, 1 run, bools and states only | E14 |
| An output can be held in the output-pin hook and signalled later. Both branches hold the Talk To press; main holds a guest's interaction and fires it on the host | Shown, in play | both branches |
| Signalling a scene's output on a copy that did not run it works: main's host does it when a guest's Talk To ends | Shown, in play, Talk To only | `origin/main` |
| A Talk To started, spoke, ended and wrote state in a game that did not drive its NPC | Shown, 1 run, mission not at rest, NPC handed over by a bug | E13 |
| A story scene displaces its NPC's routine scene, and the routine resumes afterwards | Shown, 1 NPC | E4 |
| Letting a held scene go by replaying what was withheld works, and leaves a scene alone whose condition went false meanwhile | Shown, 4 scenes | E16 |
| A held scene marked "ended for good" does not start when let go, and starts once the mark is cleared | Shown, 1 scene | E17 |
| A running scene with no condition list stops, and starts again, when its controller is told so directly | Shown, 5 routines | E30 |
| A scene's lifecycle can be given to a game that did not run it: write the field its condition answers from, tell the one condition that reads it to re-evaluate, and everything above follows | Shown, 1 scene and 1 prompt | E21 |
| A sensor's output can be signalled by hand; what is wired to it follows, and the sensor's own answer stays as it was | Shown, 2 sensors | E21 |
| A puppet looks right to the player watching it | **Open**, needs two players | E5 |

## Scenes

**Decided.** A **story scene** is one that writes shared state through its own
outputs, binds 47, or sits in a Talk To. Everything else is a routine.

**Shown (scratch):** that is 3,069 of the game's 15,136 scenes and 172 of
Dartmoor's 474. A wider rule that also counts writes by the acts and lines inside
a scene gives 4,236 and 199; on Dartmoor the 27 extra are mostly patrols, loops
and ambient talk, and five are reactions that write state, such as "React to
bell". The narrow rule is chosen so that guards on patrol are not held.
What it costs is listed under "Known gaps".

### One rule for who runs a scene

1. **Both games hold every story scene**, from mission load.
2. A held controller that is told its enable and start conditions are both true
   **asks** the host. A scene with no condition list counts as told true at load;
   such a scene is held by telling its controller that its own, empty enable
   operation is false, which stopped and restarted five running routines (E30).
3. **If both games ask, or only the host does, the host runs it. If only the
   guest asks, the guest runs it**, provided the shared keys the scene's
   conditions read have the same values in the guest as on the host. The ask
   carries those values. If they differ, the guest is ahead of the host or
   wrong, and the ask waits: the guest's own state is a prediction, and a scene
   is not started on one.
4. The game that runs it lets its controller go. The other keeps holding and is
   sent the scene's outputs, its lifecycle and its lines.
5. **An NPC's story scenes run in one game at a time.** While a scene is running,
   another scene that needs one of its NPCs is granted to the same game, where
   the engine arbitrates between them as it always did. If only the other game
   asks for it, the host uses the scenes' authored priority lists: when the
   asker outranks the running scene, the host ends that grant and gives the asker
   one; otherwise the asker waits.

**Shown (scratch):** 2,646 of 2,886 placed story scenes carry a priority list, and
154 have no condition list at all. The priority property's name is a hash match,
not read from a header.

That one rule places every kind of scene without knowing what kind it is:

| Scene | Who asks | Runs in |
|---|---|---|
| Reads only shared state | Both, because both have the state | The host |
| A Talk To | The game where it was pressed | That game |
| Gated on a player's place, disguise or items | The game whose player satisfies it | That game |
| Gated on an NPC seeing or hearing 47 | The game that drives the NPC and whose 47 it sees | That game |
| Gated on two per-player facts that different players satisfy | Neither | Nowhere, which is right: no one player satisfies it |

So per-player facts need no replication for scenes: each game answers its own
scene conditions from its own player. **Shown (scratch):** 446 scenes bind 47, and
818 of the 2,623 other state-writing placed scenes read a per-player input. The
earlier draft sent those bits to the host and had the host work out whose scene
it was; 66 of the 151 placed scenes about 47 that read a per-player input (of
263) read a kind of condition the mod
cannot send today, and a scene gated on "an NPC sees 47" cannot be computed for
the guest in the host's game at all, because NPCs do not perceive the partner's
stand-in.

**Open decision:** when both ask, "the host" is the simple tie-break. "The game
already driving the scene's NPCs" would mean fewer handovers and fewer puppets
near the guest. It is not chosen here because it has not been thought through
against a paired run.

**Known limit.** A scene that binds 47 and reads only shared state (78 of the 263
placed ones, scratch: 47's remark after a clue, banter during an escort) is asked by both
and runs on the host, so the host's 47 speaks even when the guest's deed set it
off. State is right; the speaker may not be. Picking the right 47 needs to know
who caused the state, which is what this design avoids. It can be added later
as a hint without touching correctness.

### Holding and letting go

- A hold is placed at mission load, before the script's first notification, in a
  game that is in a session. A host that was playing alone holds its story
  controllers that are not running when a guest connects; those already running
  are the host's.
- **Letting go replays** the withheld `(listener, condition, value)` calls into
  the original method. That needs no knowledge of the scene's conditions.
  **Shown (E16):** it starts a held scene at once, on four scenes with three
  kinds of condition, and it does not start one whose condition went false
  again while it was held. The game passes the condition as a reference to a
  temporary on the caller's stack, so the hold keeps a copy of what it points at
  and replays that.
- **A scene that has run** in this mission is granted again only to a game whose
  own conditions for it went false and came true again since. The scene table
  says what has run, also to a guest that joins late.
- **A held copy of a scene that ran elsewhere** is dealt with by its kind
  (E17). One authored to end for good gets `m_bIsTerminated` written: a held
  scene marked that way was told its condition was true and did not start, and
  started at once when the mark was cleared. A repeatable one is let go
  *without* replay, so its controller hears nothing until its conditions next
  change (inferred from how a release without telling behaved in E11). `Done`
  is no lever: on a scene that never ran it changed no field, and whether the
  scene then started differed between two runs.
- A controller whose entity is deleted, or whose scene is cleared, has its record
  dropped without a replay.
- The hooked method is found by its code bytes, recorded once and checked at
  load. Today the probe takes a slot number typed by hand. A game where the
  check fails does not hold scenes, and story sync is off for that session.

### The scene table

The host keeps one record per story scene per mission run: who runs it, a
revision, whether it is running, how often it has run, whether it ended for good.

- **Asks are level, not events.** A game asks for as long as its held controller
  would start, and withdraws when that stops. The host looks again when a scene
  ends. Nothing needs a retry timer.
- **The revision fences a grant.** Outputs and lines carry it; the host refuses
  any under another revision.
- **The host ends a grant** when an NPC of the scene's cast leaves the runner
  (contact, chase, a knock-out, a death), when a scene that outranks it has to
  run in the other game, or when the runner stops asking before the scene
  started. It sends `SceneEnd` with a new revision, and the runner's
  controller is told its enable condition is false. Whether a running scene
  ends cleanly that way is open (E18).
- **Release.** The runner sends release after the scene's last output. The host
  commits the outputs, then the release. Neither game treats the scene as over
  before that, so a prompt does not come back for a round trip.
- **The table answers lifecycle** in every game that holds the scene, the host
  included: conditions that read "is this scene running, done, ended for good"
  are answered from the table. **Shown (E21):** no hook is needed for "running":
  a scene's answer as a condition is its `m_bIsRunning` field, so the holding
  game writes that field on its held copy and signals `ForceUpdateValue` on each
  operation that reads the scene directly; what is above those follows by
  itself. "Ended for good" is cached in a `ZDramaStateCondition`'s own value and
  can be written the same way.
  The host's own Talk To press goes through the table like the guest's.
- **The game that last ran a scene keeps reporting its lifecycle** after the
  release, by polling its own copy. The mission can reset a scene that ended for
  good (104 story scenes authored to end for good have `Reset` wired; scratch),
  and a wired `Reset` passes no hook.

### What a scene sends

**Decided.** While a scene runs, each of its **boundary outputs** is sent to the
other game, which signals the same output on its own held copy. The engine there
delivers it to whatever is wired, exactly as if the scene had run.

- A boundary output is an output of the scene itself. That set is known from the
  brick.
- An output of something inside the scene with a wire leading out of it (an act
  wired straight to a setter) is also a boundary output. **Shown (scratch):** 86
  of the 446 scenes about 47 have one. Signalling an inner output on a held copy
  would also reach whatever it is wired to inside the scene; whether that
  disturbs the held scene is open (E33). If it does, the key such a wire writes
  is sent as its value under the grant instead: the one case where a value
  travels from the guest.
- An output is queued in the hook before the game's function runs, so it travels
  ahead of the state it causes, and it carries the sender's own sequence number.
  The receiving game's wiring has then already done the write when the host's
  value for it arrives, and the two agree.
- An output also reaches other scenes' input pins: 400 `Done`, 53 `Reset` and 7
  `Start` wires lead from one story scene to another (scratch). `Done` reaching a
  held copy that never ran changed none of its fields (E17), but its effect on
  a later start was not consistent, so this stays open. Any output a held copy
  sends that the mod did not signal is swallowed.
- `origin/main` sends one command when a guest's Talk To ends and the host
  signals `Proceed`, `Success` or `OnDone` on its Talk To. This is that, for every
  output of every story scene, in both directions.

### When the runner is lost

A scene whose release never arrived counts as not run. Continuing a scene from
the middle is not supported: no scene input wired in Dartmoor is a seek.

**Open decision:** what the guest does when the host is gone. Letting every hold
go would start every scene whose conditions still hold, including ones that
already ran. E17 gives the two levers that prevent it (see "Holding and letting
go"), each seen on one scene. Recommended: let go under those rules, once the
whole procedure has been run solo against the bot as host; until then story
sync ends, holds stay, and the game says so.

## Acts

**Decided.** A discrete thing a player does that the script hears of is held in
the guest and asked of the host.

1. The guest's output-pin hook holds the act's output and sends
   `Request{seq, key, pin, value, applied}`. `seq` is the guest's own counter;
   `applied` is the host sequence number the guest had applied.
2. The host refuses if the key is unknown, or if a value that output's wiring
   writes has changed since `applied`: the other player got there first. It
   answers `accept` or `reject` naming `seq`, and gives the same answer if asked
   again.
3. On accept the host signals the output on its own copy. Its wiring runs once.
4. On accept the guest signals its held output inside the apply scope. Its wiring
   runs once.
5. On reject the guest drops it. Nothing ran, so nothing is undone.
6. The host's own act is not asked. Its output is queued for the guest as the
   host's game signals it, ahead of the state it causes, and the guest signals it
   on its own copy. Both branches send a fired act to the partner today
   (`Coop_Pin`), main after the state.

**Shown:** `origin/main` does steps 1, 3 and 4 for a guest's interactions as
fire-and-echo, chosen by entity type and wiring, not by mission (`RequestAction`,
`Coop_ActionRequest`). It has no request id and no answer, covers a list of
twelve pin names, and judges duplicates by time windows. Its one guard against a
double press is to drop a request whose effects already read true. Steps 2 and 5
are new.

**Not acts:** a pickup. The item is in the inventory before the script hears of
it, so there is nothing to hold. The item channel carries the fact, and applying
it fires the spawner's `OnPickup` in the receiving game, as today.

**Open.** At which output to hold an interaction: the native action's (every prop
then animates a round trip late) or the wrapper's (its inner toggles have run by
then). And whether a guest's act fired on the host reaches things meant for one
47 only, such as a camera or a teleport. E29 runs both on Dartmoor's props.

## State

**Decided.** The host sends every change of every shared key. The guest applies
it, and keeps a copy of the host's table.

- **The catalogue** is a scan of each brick's wiring: every value and state a
  condition reads or a setter writes, including those inside template instances.
  After the scan both games exchange a digest per brick. A brick whose digest
  differs is not synced, and is named in the log.
- **Bools and states first.** **Shown (E22):** an int and a float value with a
  `SetValue` input took an absolute value, held it, and sent `OnValue` on each
  write, so they can be captured and applied like bools. The plain counter type
  (`ZValueInt`, such as "Clues found") has no pins at all: its field can be
  written and holds, but nothing announces a change, so it is found by polling
  only. Not checked: vectors, colours, and the rate of each type. **Shown
  (scratch):** three float values fed by a sorter, a music mixer and a level
  meter sent about 21,000 outputs in one run, so floats need a rate limit or
  the local class before they are sent.
- **Shared and local keys.** A key is **local**, not sent and not compared, when
  everything that writes it or everything that reads it is a game's own
  presentation: audio, music, a level meter, the camera. The class is worked out
  from the brick's wiring by native type, not per mission, and is part of the
  digest. Everything else is shared, including a key a per-player sensor writes
  and the script reads. **Shown (scratch):** in the E14 run 12 keys had only
  presentation or sensor natives at the root of their changes, about half of all
  bool and state changes; none is read by a story scene or a prompt. The wiring
  and the run-time root can disagree: the wind flag roots at an audio event in
  the trace and at a random timer in the wiring.
- **Capture on the host** is at the output a key sends when it changes, with the
  per-frame poll that E14 used as the backstop.
- **What is sent** is the value, never an operation. Each change carries the
  host's sequence number. Numbers are contiguous; a gap means resync.
- **Applying in the guest:** read the key; if it already has that value, do
  nothing; otherwise signal its native absolute input inside the apply scope, and
  read back.

**The guest's own writes.** Its wiring still runs whatever is not a held scene
or a held act: timers, triggers on NPCs, death wiring, routines. Those writes are
predictions. Nothing sends them. The host's wiring runs the same and its value
arrives.

**Repair.** The guest compares its live values with its copy of the host's table.
It needs no fetch.

- The guest numbers every reliable message it sends: asks, requests, outputs,
  presence, and its item, kill and door events. The host sends a **mark** every
  fixed number of its frames: its sequence number, and the last guest message it
  has applied. That interval is a clock. It damps repair and decides nothing
  else.
- A key that differs from the host's copy is repaired only if it differs at two
  marks in a row and the host had applied everything the guest sent before the
  first. So a correct prediction that is merely ahead of the host is left alone.
- A game does not repair a key inside a scene it is asking for or running; those
  are compared after the release. A Talk To's activation is such a key: the press
  sets it only in the game that runs the scene.
- A repair applies the host's value once. It never reverts and re-applies, never
  uses a relative input, never writes a computed condition or a scene's fields.
- **Contested keys.** A key that still differs after three repairs is contested:
  left alone, listed in the F2 window with what last wrote it, and left out of the
  pass criteria. Holding whatever rewrites it was considered and dropped: holding
  the outputs of an act or of a derived value stops everything wired under it.
  It can come back for timers once shadow mode has named some. **Shown
  (scratch):** 320 writing inputs game-wide have a random timer among their
  causes; Dartmoor's 20 are ambience plus three flags.

**Open.** A wrong prediction's side effects stay: a line of narration, an
objective event. Shadow mode counts how often; E31 measures what one costs.

## Presence

A per-player fact is one a game knows about its own player: in a volume, in a
disguise, looking at something, within a distance.

**Decided.**

- **Its answer is never altered.** A scene that reads it sees its own game's
  player only. That is what makes the scene rule work.
- **Its outputs are merged.** Where a sensor is wired to something, "someone is in
  the room" should hold for either player. Each game publishes its own bit when
  its sensor's output fires. The host signals the sensor's output on its own copy
  when the guest's bit rises and its own is not already true, and a "left"
  output is held in either game while the other player's bit is still true.
- A sensor wired one way only, which sets and never clears, needs no merge: the
  first player's edge is the edge.

**Shown:** both branches merge today, but at the answer: the hooked getter replies
"partner or own" to whoever asks, which also changes what a scene sees, and main
binds the enable conditions of every Talk To and every scene about 47 that way.
The mod binds five kinds of condition on protocol 50 and four on main, and pushes
a merged edge only for one shape, a volume wired straight to a value's inputs. Of
the 1,013 inputs area triggers cause game-wide, 428 have that shape, 281 are
volumes of another shape, and 304 are look-at, distance or mixed (scratch). Of
211 bool keys a look-at or distance sensor writes, 91 are wired both ways and 115
one way (scratch).

**Known limit.** Something that reads a per-player fact by reference and not by
wire, and writes shared state from it, is not merged this way. Shadow mode lists
the keys that leaves different.

**Shown (E21):** signalling a sensor's output by hand works. A look-at trigger's
`Activated` and `Deactivated` set and cleared the value wired to them, and a
volume trigger's `OnTrue` set "Investigator arrived" and the condition reading
it, with no push: a write through a native input notifies its listeners itself.
The sensor's own answer did not change. Only an answer changed behind the
engine's back, by a hook or a field write, needs the one push described under
"The scene table".

## NPCs

**Decided.** One game drives each NPC, chosen by a pure policy function. **The
game that runs an NPC's story scene drives it.**

- The policy gets one story input, `sceneOwner(npc)`: the game running a story
  scene with that NPC, from grant to release. Rank: contact, guest chase,
  `sceneOwner`, investigation, hold, `talkTarget`, proximity. `talkTarget` stays
  until E28 shows a prompt is offered on a puppet.
- It replaces the story inputs on both branches: `hostTalk`, `clientTalk`,
  `hostScene`, `clientScene` and the guest's story claims on both; `directed`
  and the interim `m_SceneEpisodes` rule on protocol 50;
  `StoryTalkOwner` on main.
- The hold time after a handover restarts when a scene ends, so two scenes in a
  row do not bounce the NPC.
- `origin/main` already fences the NPC stream by `authority`. Protocol 50 adds a
  handshake before a handover and a stability gate before a puppet resumes.
  Whether to port those is decided by a paired baseline.

Because a scene runs in the game it is about, an NPC in a scene the guest set
off is usually driven by the guest already. Puppets in the guest's game are the
casts of scenes the host runs: those that read only shared state.

**Open: does a scene wait for its cast?** If the other game drives an NPC when a
scene needs it, the scene would start on a puppet and the NPC arrive a moment
later. Protocol 50 runs a guest's Talk To on an NPC the host drives, in play, and
E13 saw one start, speak and end. Whether an NPC takes up a scene's movement
after a handover is E27; how long a handover takes is E7.

**The routine in the other game.** A story scene displaces its NPC's routine in
the game that runs it (E4). **Shown (E30):** in the game that does not drive an
NPC, that NPC's routine scene keeps running. With five NPCs handed to the bot,
all five routines were running in the host's game while their NPCs were puppets
there. Telling each routine's controller that it is disabled stopped it, and
telling it the truth again started it. **Shown (scratch):** 27 of 27 Dartmoor
NPCs in a story scene are also cast by a routine.

**Decided.** The game that does not run an NPC's story scene tells that NPC's
routine controllers they are disabled while the scene runs elsewhere, and tells
them the truth when it ends. That is what the engine does by itself in the game
that runs the scene. It keeps the routine's acts and lines from running next to
the scene's. It is not a fix for drift (below).

**NPC drift: what the experiments say.** The hypothesis was that a placed puppet
is moved by its own game's copy of its routine. It is **not supported**.

- On protocol 50 no puppet was out of place in any of 22 sync checks, routine
  running or stopped (E30).
- On a main-based build with the probe (`probe-on-main`) puppets were out
  of place 13 times in one session, by 1.5 to 27.8 m, and every time in the half
  minute after a hand-over (E30b). Once settled, none moved again in the minutes
  watched.
- Switching the routines off just before the hand-over changed nothing: 6
  findings in 12 checks with the routines running, 6 in 12 with them told
  disabled. Both were the same two guards, who patrol together. Three rounds
  each; a small sample.

- What writes the body is its motion component (E30d). In all 63 readings the
  body, just before the next placement, was exactly at the component's output
  position, and that position kept advancing along the NPC's walk, up to 34 m
  from where the partner had it.
- Writing the placed position into the component's input and output on every
  placement, which is what protocol 50's motion alignment does, did not stop it:
  the two patrol guards walked 31.7 and 34.4 m with it on, 12.7 and 15.7 m with
  it off (one round each; the difference is how long they walked, not the
  switch).
- The sync check under-reports this. In one round the body was up to 15.7 m off
  in half of all frames and three sync checks named nobody. So "no puppet out
  of place in 22 checks" on protocol 50 (E30) is weaker evidence than it was
  taken for.

**Shown: the walk is the NPC's movement order (E35).** What the AI tells an NPC
to do next (walk a path, stand) is an order object held by its motion component.
The game's motion loop advances the current order every frame, and that is what
writes the walking position. Skipping a puppet's AI stops new orders being
thought up; the order already running carries on until it is done.

**The rule: a puppet has no source of motion of its own.** Two ways to get
there were tried on a main-based build (E35):

- *Ending the order* with the game's own two functions kept every puppet where
  it was placed, but the two patrol guards then stood still for over eight
  minutes with their AI back on, and restarting their routine did not move
  them. Not usable as it is.
- *Holding the order*: the motion loop's order update is not run for a puppet,
  so the order stays as it is. In 18 hand-overs no puppet was moved more than
  0.18 m, against up to 11.6 m without it, and the guards walked their patrol
  on after every hand-back.
- *Resuming the held order at the hand-back* puts the NPC back where it was
  held, in one frame, however far the partner's game moved it meanwhile: 6 to
  22 m in E36 and E37. The order keeps its own idea of where the NPC is;
  writing the position into the motion component does not change it.
- *Ending the held order at the hand-back*, on the NPC's first order update
  with its AI thinking again, leaves it where it is: its AI gives it a standing
  order at once and a walking order about 15 s later (E37). Unlike ending an
  order on a puppet, nothing got stuck.

Holding is the same idea the mod already applies to a puppet's AI, one level
down, and it is the lever this design takes: **while an NPC is a puppet, its AI
does not think and its order does not advance; when it is handed back, the
held order is ended and its AI orders afresh from where it is.** It probably
also covers a scene's acts on a puppet, which reach the body as orders too
(E36 round 6, not conclusive).

**Protocol 50 does not end the walk either (E34).** Its own log of the E30
session has the reading: the same patrol guard, handed to the bot, was found
further from its placement every half second, from 0.1 m to 21.2 m in 13 s, a
steady 1.6 m/s. Protocol 50 puts the body back a second time each frame
(`CheckNpcMotion`), and both sync checks in those seconds named nobody. So what
protocol 50 changes is how often the body is put back, which is what hides the
walk from the check; the NPC's movement goes on in both builds. Whether the
body is drawn in the right place, and what the game's own systems see of it
between the two placements, was not measured.

So neither branch had the fix; the order hold above, with the held order
ended at the hand-back, is it, and it is in main. With it, putting the body
back twice a frame should have nothing left to correct, which decides whether
protocol 50's puppet motion work is still needed.

## Presentation

- **A line** of a story scene is an event from the game running it, keyed
  `(line, speaker, scene revision, run)`. The other game plays it on the puppet
  as audio, subtitle and lip-sync only; its output pins are swallowed in the
  output hook. Repeats are dropped by key, not by time.
- **A routine's lines** keep today's behaviour until it is decided whether a
  puppet's routine is switched off in the game that does not drive it.
- **Narration and cues wired to state or to an output** are not sent. They play
  when the output is signalled or the state applied, once.
- Of the nine timing constants in `WorldScript.cpp`, the six voice ones go with
  keyed lines and the three duplicate and echo windows with the apply scope.

**The apply scope.** In the guest, everything the mod itself signals (an applied
value, a received output, an accepted act) runs inside a scope the output hook
sees, so nothing in it is held again as a new act. On the host there is no such
suppression: whatever a guest's output or act changes is captured and sent like
any other change. This replaces `ReplayScope` and its 1000 ms echo window.

## Protocol

Everything except the NPC stream travels on the one existing reliable ordered
stream, so both games see grants, outputs, state and releases in one order.
Every message carries the epoch.

| Message | Direction | Fields |
|---|---|---|
| CatalogueDigest | both | Per brick: id, digest |
| Snapshot | host to guest | Base sequence; every `(key, value)`; scene table; presence bits; the last output it includes; in paced chunks |
| State | host to guest | Sequence, key, value |
| Mark | host to guest | Sequence, last guest message applied |
| Output | runner to the other | Sender's sequence, scene or act key, pin, value; scene revision |
| Request, Answer | guest to host, and back | Request sequence, key, pin, value, applied; accept or reject |
| SceneAsk, SceneWithdraw | guest to host | Scene key; the values of the shared keys its conditions read; whether its conditions went false since its last run |
| SceneGrant, SceneEnd | host to guest, sequenced | Scene key, revision, runner |
| SceneRelease | runner to host, then sequenced | Scene key, revision |
| Presence | both | Key, player, value |
| Line | runner to the other | Line key, speaker, revision, run, start or stop |
| ResyncRequest | guest to host | Last applied, reason |
| NPC stream | driver to the other | Authority, transform, pose. Unreliable |

Invariants for the property tests in core:

- I1. Only the host numbers state. Its numbers are contiguous per epoch. Each
  game numbers its own messages.
- I2. In an epoch every request gets exactly one answer, the same if repeated,
  or is dropped together with its held output at a resync.
- I3. An accepted act's output is signalled once in each game.
- I4. A story scene runs in at most one game at a time, and at most once per
  rising edge of its conditions in a mission run.
- I5. An NPC's story scenes run in one game at a time.
- I6. An output or line under an old revision is refused.
- I7. A release is committed after every output of its scene.
- I8. A value the guest applied is never sent or asked as something new.
- I9. Every queue is bounded; exceeding a bound causes a resync or a disconnect,
  never a silent drop.
- I10. Once play stops, every shared key that is not contested is equal within
  two marks.

## When things go wrong

| Event | What happens |
|---|---|
| Sync start: first join, a guest loading into a running mission, reconnect | New epoch. The guest's game holds from load. Catalogue digest, snapshot with the scene table, then the stream. After the snapshot the guest sends its presence bits and its asks. Old grants are void; unanswered requests are dropped. |
| A sequence gap, a full queue, a stalled peer, both still connected | Resync in the same epoch: a snapshot. Grants stay. |
| The guest is lost while it runs a scene | The scene counts as not run. The host lets it go if its own conditions hold. |
| The host is lost | Story sync ends and holds stay, and the game says so (see the open decision). |
| A request gets no answer while connected | It is dropped after a resync, and the held output with it. |
| A hook cannot be installed or validated | Story sync is off for the session, and says so. |

## Known gaps

Stated here so they are not found later as surprises.

- **The wrong 47 may speak** in a scene that binds 47 and reads only shared state
  (up to 78 placed scenes game-wide).
- **Writes by acts inside a routine.** The narrow story rule leaves 1,167 scenes
  as routines although something inside them writes state; on Dartmoor five are
  reactions and three relative inputs sit in them. Both games run them and the
  host's value wins. Where the guest drives the NPC and the host's copy
  does not complete the act on a puppet, that write is lost (E27).
- **Counters of the plain kind** announce nothing when they change (E22), so they
  are only compared by polling. Until that is built they come out right only
  where an output or act that both games' wiring ran produced them.
- **Free-running and random timers** fire in both games on their own clocks. The
  contested-key rule is the answer for now.
- **Kills, bodies, items and doors** keep their own channels. Their consequences
  in the script happen in each game when the fact is applied through the engine's
  own path. One path is known not to: an NPC knocked out in one game and killed
  in the other is marked dead without the engine's kill.
- Cutscenes, more than two players and save games are out of scope.

## What each branch contributes

Base is `origin/main`. The story code on both branches is replaced, not merged;
they conflict in 18 files (2026-12-20).

| Piece | From | Fate |
|---|---|---|
| Holding a guest's act and firing it on the host (`RequestAction`, `Coop_ActionRequest`) | main | Kept as the model for acts; gains a request id, an answer and the "changed since" check; loses its pin-name list |
| Sending a fired output to the partner (`Coop_Pin`) | both | Becomes `Output`, for acts and scenes; its replay of state inputs goes |
| Firing a guest's Talk To end on the host | main | Generalised to every boundary output, both ways |
| Talk To grant with a revision | main | Becomes the scene table |
| Presence bits (`Coop_Presence`, `MissionPresence`) | both | The bits are kept; the merge moves from a condition's answer to its outputs; main's 5 s resend goes |
| The `authority` fence on the NPC stream | main | Kept |
| Pure policy function and its tests; handshake; stability gate | protocol 50 | Policy function kept; the rest if the baseline supports it |
| A puppet's pose pinned every frame; motion-component alignment | protocol 50 | Not the fix: the puppet keeps walking and is put back twice a frame (E30d, E34). Dropped if the order hold (E35) leaves it nothing to correct in a paired run |
| A puppet's movement order is not advanced, and is ended at the hand-back | main (pull request 13 and its follow-up) | Merged: the fix for drift after a hand-over (E35) without a jump at the hand-back (E36, E37), shown solo |
| Wiring catalogue | protocol 50 | Kept, widened |
| Tools, probe, scene hold, cause trace, story scenario | protocol 50 | Ported to main first; the census tools are there |
| `Coop_StoryState`, `Coop_Gate`, `Coop_Talk`, `Coop_TalkRequest`, `Coop_TalkState`, `StoryAuthority.h` | one each | Replaced; `Coop_Gate`, `Coop_Talk` and `StoryAuthority.h` are never ported |
| Per-prompt bookkeeping (`once`, `consumed`, destination inference, cast reservation) | both | Deleted: a prompt is a view of state and lifecycle |
| Per-mission ids in `MissionGraph.h` and `SdkWorld.cpp` | both | Removed one at a time at the end, each against a check |

## Build order

Two rules order it. Nothing stops a game's wiring before something carries what
that wiring did. And the riskiest bets are tested before anything is built on
them.

| Step | What | Check |
|---|---|---|
| 0 | Tools, probe and story scenario onto main (begun: the census tools, the probe, the scene hold, the NPC trace and the session tool are on main; the story scenario is next). The scene hold found by its code bytes and installable from load. The remaining solo experiments. A test bot that can host. | Each experiment written up with its sample |
| 0b | **The first paired session, whenever a second player is there:** the baseline run, and E5 on protocol 50 with the guest probe-holding one host-run escort scene. No new code. | Both players' recordings and logs |
| 1 | **Shadow.** The widened catalogue; the host sends its values; the guest compares and applies nothing. | Solo with the bot as host: every key reported equal, different or not received. Paired: which keys differ, which would be contested, which look local. |
| 2 | Core: the scene table, outputs, requests and answers, the policy input. Not used by the plugin yet. | The invariants over many seeds with loss, delay and cuts |
| 3 | **The switch.** Holds from load; ask, grant and release; outputs both ways; state applied; lifecycle pushed; keyed lines; `sceneOwner`. Under the switch main's own story channels are off: `Coop_StoryState`, `Coop_TalkRequest`, `Coop_TalkState`, the Talk To end command, story lines on `Coop_Voice`, `Coop_Pin`'s replay of state inputs, and the presence bindings on scene conditions. Main's act path stays, with its echo queued ahead of the state. | Solo: a scripted trace with the bot as host and as guest; no scene run twice. Paired: no repeated line; a prompt either player used leaves both screens; stages change together. |
| 4 | Acts with a request id and an answer; presence merged at outputs; repair and contested keys on. | Solo: a request trace, exactly once. Paired: no key differs once play stops. |
| 5 | Delete what was replaced. Then per-mission ids, one at a time. | All tests; each removed id against a paired check |

Steps 0 to 2 change no sync behaviour. Steps 3 and 4 each have an ini switch
that both games must have on; off is main's behaviour. Applying state and holding
scenes go on together, because applying the host's values while the guest still
runs every scene steps relative writes twice: 23 of Dartmoor's 37 relative
inputs fire only inside story scenes (scratch). Until step 4 turns repair on, a
key that diverges in the guest stays so until the host next changes it.

**Tests.** Core scenarios run over many seeds with the failing seed printed and
the invariants checked after every step. `FakeWorld` gets a fake script so both
fakes fire the same wiring. The plugin's catalogue is dumped through the test
channel and compared with `mission-census.py` for the same brick.

## Experiments

Done, with results and conditions in the by-cause document: E0 to E4, E6, E8 to
E14. Done for this design: E16, E17, E21, E22, E30, E30b, E30d, E34 and E35, below.

### E16 and E21 (run 2026-12-20)

Solo on Dartmoor, no bot, with the probe: `20261220-002712-session` (E21, and a
first E16 attempt that failed) and `20261220-003300-session` (E16).

**E16: letting a held scene go by replay.**

| Scene | Its condition | Held | Let go by replay |
|---|---|---|---|
| "React to bell" | A value, through a condition wrapper | Stayed stopped with the value true | Started within a second; stopped when the value went false |
| "React to bell", second copy | The same, set true and then false while held | Stayed stopped | **Did not start.** Afterwards it started and stopped normally from its value |
| "Ready to take photo" | A state, read directly | Stayed stopped with the state current | Started within a second; stopped when the state machine was put back |
| The butler's "Introduce yourself" Talk To | Its activation | Stayed stopped after the press was signalled | Started within a second, ran 14 s and ended by itself |

- The first attempt replayed the saved arguments as they were, and nothing
  started. The first argument is the address of a temporary on the caller's
  stack holding a reference to the condition (entity, interface, a small
  number). Replaying a copy of that worked on every case.
- Each held controller had one call kept: the scene's own enable or start
  operation is what tells it, whatever the scene's conditions are made of.
- Not run: a scene held from mission load; a scene with several roles; a second
  mission. Scenes with no condition list were only looked at: three of them had
  both controller flags true at rest and two were running, so they are never
  told anything a hold could withhold. Holding those needs something else.

**E21: giving a game an answer it did not compute.**

| What | Result |
|---|---|
| A scene as a condition ("React to Investigator 47", read by the butler's busy condition) | Its getter is a one-byte field read: the answer is `m_bIsRunning`. The mod's hook does not fit that shape, and is not needed. Writing the field to 1 changed nothing by itself in two seconds. One `ForceUpdateValue` on the operation inside the reading wrapper made "Butler talking" true, and the Talk To's "can talk and start and not busy", two levels up inside the template, went false with no further push. Undone the same way. |
| "Ended for good" (`ZDramaStateCondition` in the Talk To) | It listens to the scene and caches its answer in `m_bValue`. Writing that changed its answer and the inverted condition above it. The push went to the wrong operation in this run, so the prompt level was not seen to follow; E3 showed that chain with the hook. |
| A disguise condition (`ZHeroKeywordCondition`) | The hook fits. Forced true, and after one push "47 is Investigator" was true. |
| A look-at trigger's output | `Activated` set the value wired to it, `Deactivated` cleared it. Its own answer, a field read, stayed false. |
| A volume trigger's output | `OnTrue` set "Investigator arrived"; the condition reading that value followed with no push. |
| A listener-distance sensor | Not a condition at all: it only sends outputs. |

- Getters come in two shapes: a field read (a scene, a drama-state condition, a
  look-at trigger) and a computed one shared by operations, keyword conditions
  and volume triggers.
- So the rule is: a write through a native input notifies whatever listens. An
  answer changed behind the engine's back needs one `ForceUpdateValue` on each
  operation that reads it directly, and no more.
- Not run: the same on a second mission; what writing `m_bIsRunning` on a held
  copy does to that copy's own controller over a whole scene's length.

### E17, E22 and E30 (run 2026-12-20)

Solo on Dartmoor with the probe, `20261220-004327-session`; E30 with the test bot
as the partner.

**E17: a held scene that should not run.**

| What was done to the held scene | Then told its condition is true |
|---|---|
| One-shot scene, `m_bIsTerminated` written to 1 | Enabled, but **did not start**. Started within a second when the field was cleared. |
| One-shot scene that never ran, `Done` signalled | No field changed. It started. |
| Repeatable scene that never ran, `Done` signalled | No field changed. In the first run it did not start; repeated with controls, it did. Unexplained. |

**E22: number values.**

| Type | Absolute write | Held for 6 s | Announces a write |
|---|---|---|---|
| `ZValueInt_Basic` | `SetValue` with an int | Yes | `OnValue`, each time |
| `ZValueFloat_Basic` | `SetValue` with a float | Yes | `OnValue`, each time |
| `ZValueInt` ("Clues found") | No input pin; its field can be written | Yes | Nothing |
| `ValueBool_Timeout` | `SetTrue` | Went false by itself after its 5 s interval | Yes |

Signalling `Increment` on the stepper named "Modify clues found" did not change
"Clues found" in this run; which value it writes was not followed up.

**E30: a puppet's own routine.** The player stood by an NPC, walked 50 m away,
and the bot took over the NPCs near that spot: two entrance guards in the first
run, three garden NPCs including a patrolling guard in the second.

| Question | Result |
|---|---|
| Does a puppet's routine scene keep running in the game that does not drive it? | **Yes**, all five. Their AI was being skipped and their poses pinned at the same time. |
| Can it be stopped and started from outside? | **Yes.** Told "disabled" through the controller's own method, each routine stopped; told "enabled", each was running again. These routines have no condition list. |
| Does the puppet drift with its routine running? | **Not on this build.** All 110 NPCs were in the same place in every one of 22 sync checks, routine running or stopped. So the drift hypothesis is neither confirmed nor refuted. |

The count of signals from the puppets' own entities fell from about 1,330 to 23
in 40 seconds when the entrance guards' routines were stopped, but was near zero
throughout for the garden NPCs, so it is not used as evidence.

### E30b (run 2026-12-20)

Solo on Dartmoor with the test bot, on `origin/main` plus the probe (branch
`probe-on-main`, protocol 47), `20261220-010503-session`. The player stood by a
walking NPC, walked 50 m away, and the bot took over six NPCs near that spot,
among them the two guards of "Garden Patrol 1" and "Garden Patrol 2".

| Step | Result |
|---|---|
| First hand-over, routines running | Four puppets were 4.7 to 11.0 m from where they had been placed, each within ten seconds of the hand-over. In the next 50 s none was out of place. |
| Routines told "disabled" 90 s after the hand-over, for 70 s | All six stopped. No puppet out of place in 7 checks. |
| Routines told the truth again, for 50 s | All six running. No puppet out of place in 5 checks. |
| Three more hand-overs with the routines running | 6 findings in 12 checks: the two patrol guards at 11.7, 27.8 and 2.7 m. |
| Three more hand-overs with the routines told "disabled" four seconds before | 6 findings in 12 checks: the same two guards at 6.4, 1.5 and 17.7 m. |

A sync check runs every ten seconds and only names a puppet that is more than a
metre off at that instant, so these counts are coarse. Whether the two guards
actually stopped walking in the host's game when their routines were told
"disabled" was not watched; their scenes read as not running.

### E30d (run 2026-12-20)

Solo on Dartmoor with the test bot, on `probe-on-main` (protocol 47) plus two
probe commands, `20261220-145349-session`. `probe motion puppets` lists every
puppet whose body the game had away from where the last placement put it, read
just before the next placement, with the input, output and cached positions of
its motion component (`ZActor::m_pAnimatedActor`, +0x1c0, +0x200, +0x240).
`probe motion seed 1` makes a placement also write the placed position into the
component's input and output, as protocol 50 does (commit `19bcd03`). The bot
took over the NPCs near two walking patrol guards six times, the switch
alternately off and on; the readings were taken every two to four seconds for
32 s after each hand-over.

| Reading | Switch off (main as it is) | Switch on |
|---|---|---|
| Readings with a puppet moved over 0.25 m | 23 | 40 |
| Body to the component's output position | 0.00 m in all | 0.00 m in all |
| Body to the component's cached position | 0.00 m in all | 0.00 m in all |
| Component's input position | at the placed position (within 1.2 m) | near the body, up to 34 m from the placed position |
| Largest distance from the placement, patrol guards | 15.7 and 12.7 m | 34.4 and 31.7 m |
| Placements of those puppets that found the body moved | 51% | 80% |
| Sync-check findings | 1 in 11 checks | 6 in 11 checks |

The placed position stayed fixed while the body's position advanced steadily
(one guard: 4.8 m from the placement, later 22.3 m, along one axis), so the body was walking,
not being pulled to a stale spot. With the switch on the component's input and
output were back on the walk by the next placement, so both are rewritten each
frame from somewhere this test did not read.

Limits: one session; the two guards walked in the first round only, so the
comparison of the switch rests on one hand-over each way for them; other NPCs
moved 1 to 18 m in single readings. Why half of the placements find the body
unmoved with the switch off was not looked into.

### E34 (read 2026-12-20 from the log of E30, no new run)

Protocol 50 already logs this reading at debug level: `motion | checkpoint`,
written by a second pass each frame (`CheckNpcMotion`) that measures how far a
puppet's body is from its placement before putting it back, at most every half
second per NPC. `20261220-004327-session`, the E30 run.

| Time | Event |
|---|---|
| 00:53:52.139 | Three NPCs handed to the bot, among them the patrol guard `a027f265a3140de0` |
| 00:53:52.2 to 00:54:05.3 | That guard's distance from its placement, each half second: 0.1, 0.9, 1.8, 2.6 ... 21.2 m. 27 lines, 0.81 m apart, 1.6 m/s; then 0.3 and 2.3 m. Every line: rows `18` before (the component's output and cached positions differ from the placement, its input does not), nothing left after the second placement. |
| 00:53:52.2 to 00:53:53.7 | A second NPC, `432defd747389fa2`: 0.1 to 2.5 m in four lines, then one at 0.1 m |
| 00:54:00.2 and 00:54:10.2 | Sync checks: every NPC "in the same place" |
| after 00:54:06.3 | No further line: nobody more than 0.1 m off again in that session |

The same picture as main in E30d: input at the placement, output and cached on
the walk. An older protocol 50 session shows a second source of motion: a
puppet with a story scene running on it was 15.6 and 16.3 m from its placement
at two readings 15 s apart (`20261218-234226-session`).

Limits: one hand-over of that guard on protocol 50. The line is rate-limited,
so it shows that the body was moved, not in how many frames.

### E35 (three runs, 2026-12-20)

Solo on Dartmoor with the test bot, on `probe-on-main` (protocol 47). The bot
took over the NPCs near two walking patrol guards again and again; the player
stood 50 m away.

**Which code writes a walking puppet's position** (`20261220-155712-session`).
`probe watch <npc>` arms a hardware write watch on the motion component's output
and input positions on every thread and lists each writing instruction with its
callers. Addresses are offsets in the 3.300.1 game.

| Writer | Thread | What it is |
|---|---|---|
| +0x3b6342, +0x3b6490 (input); +0x3b66cc, +0x3b66fa (output) | a job thread | The per-frame motion job. Seen for every NPC, moving or not. |
| +0x3e8b45, via +0x37fa19, +0x3b72dd, +0x3b6ca1, +0x43b741 | main | The current order's update, called from the motion loop. Seen only for the puppets that were walking; it wrote the walking position after the job had written the placed one. |
| +0x3b6b9b, via +0x43b791 | main | The ground-height correction. |

The component (`ZActor::m_pAnimatedActor`) holds the current order at +0x68 and
queued ones at +0x98 (count at +0xb0). `UpdateCurrentOrder` (+0x3b72b0) advances
the current order each frame and ends it when it is done; the game ends orders
with `ClearQueuedOrders` (+0x3b5830) and `StopCurrentOrder` (+0x3b5920). A
walking guard's order was of type +0x1ded318, a standing one's +0x1def798.

**Ending the order** (`20261220-160507-session`). `probe motion stop 1` calls
those two functions on a puppet whenever it has an order.

| | Order left alone | Order ended |
|---|---|---|
| Hand-overs of an NPC | 18 | 16 |
| Readings with a puppet moved over 0.25 m | 17, up to 26.6 m, each with an order | 0 |
| Sync-check findings | 5 | 0 |
| Orders ended | 0 | 12: 8 in the first round, 2 in each later one |

Afterwards, driven by the host again, both patrol guards stood on one spot to
the centimetre for over eight minutes. Telling their routine scenes "disabled"
and then the truth again restarted the scenes and did not move them.

**Holding the order** (`20261220-162804-session`). `probe motion hold 1` detours
`UpdateCurrentOrder` so that it returns at once for a puppet.

| | Order left alone | Order held |
|---|---|---|
| Hand-overs of an NPC | 14 | 18 |
| Readings with a puppet moved over 0.25 m | 6, up to 11.6 m | 0 |
| Furthest a puppet was moved between two placements | 11.6 m | 0.18 m |
| Sync-check findings | 1 | 0 |
| Order updates held | 0 | about 1,000 to 2,000 per reading |

Before each of the six hand-overs both guards had an order and stood somewhere
else along their patrol than the time before. In the two minutes after the last
hand-back they walked the whole patrol, about 50 m each way, with walking and
standing orders in turn.

**Built in** (`20261220-165225-session`, merged as pull request 13). The mod installs the
hold at startup with its other patches, for every puppet; the start log
says whether it was found, the perf line counts held updates, and the test
command `orderhold off` switches it off. Measured through the probe build with
the fix merged in, every hand-over made while a guard was walking:

| | Hold switched off | Hold on (the default) |
|---|---|---|
| Hand-overs of an NPC | 12 | 16 |
| Readings with a puppet moved over 0.25 m | 67, up to 50.3 m | 1, of 0.39 m |
| Sync-check findings | 11, up to 38.8 m | 0 |

Afterwards the guards walked their patrol on. One further reading of 3.4 m with
the hold on was a puppet left over from the round before, moved while the hold
was still switched off.

Limits: one session each, the same two guards, one game. The bot holds an NPC
where it took it over, so every held order went on from the spot where it had
stopped; a real partner hands an NPC back somewhere else, which is E36 below.
Why ending an order left the guards standing was not looked into; E37 suggests
it is because their AI was not thinking when it happened. The watch and the detour rest on byte
patterns of one game build; where a pattern is not found the hold reports that
and stays off. The pattern was checked against the 3.300.1 game only; the build
for the older game compiles, but whether the pattern is found there is not
known.

### E36 (run 2026-12-20)

Solo on Dartmoor with the test bot, on `probe-on-main` with the order hold as
merged, `20261220-191033-session`. The bot took over the NPCs around the two
patrol guards while one was walking, then walked them elsewhere before handing
them back: back along the way the host had shown them walking (`npcrewind`),
or a few metres in a straight line (`npcshift`). From just before the
hand-back the host recorded both guards' order and position every frame
(`npctrace`, the motion component's output position, which E30d found equal to
the body).

| Round | Bot moved the guards | Hold | Jump in the hand-back frame |
|---|---|---|---|
| 1 | 6.6 / 6.5 m back along the route | on | 6.54 / 6.62 m |
| 2 | 25 m walked back along the route | off | 0.03 m; the order had dragged them while held |
| 3 | 6 m straight | on | 6.03 / 6.02 m |
| 4 | 6 m straight | off | 0.01 m; dragged while held |
| 5 | 11.4 / 7.4 m back along the route | on | 11.43 / 7.44 m |
| 6 | not moved; patrol scene restarted while puppets | on | 0.01 m; 0 m moved while held after the restart |

Each jump equals how far the bot had moved the guard, and lands where its order
was held. After it every guard walked on at 1.6 m/s; nothing got stuck. Round 6
does not show that the restart gave the puppets new orders.

### E37 (run 2026-12-20)

The same setup, the hold on in every round, `20261220-201917-session`: the
merged behaviour against two ways of starting the order from where the NPC is.

| Variant | Rounds | Jump in the hand-back frame | Afterwards |
|---|---|---|---|
| As merged | 1 | 6.08 / 6.10 m | walked on at once |
| Seed: every placement also writes the position into the motion component | 2 | 21.78 / 13.76 m and 6.02 / 6.01 m | walked on at once |
| End the held order at the first update after the hand-back | 2 | 0.00 to 0.01 m | a standing order at once; walking again after 14.3 to 15.2 s |

In the two minutes after the last round both guards walked their whole patrol
twice. The order object's first 0x300 bytes hold no three floats near the held
or the current position, so where the order keeps its idea of the position was
not found.

**Built in** (`20261220-211053-session`). The hold records which order it held
and ends exactly that one, with the game's own `ClearQueuedOrders` and
`StopCurrentOrder`, on the NPC's first order update after the hand-back; an
order the game gave it since is left alone, and the record is cleared at every
scene change. Without the two functions the hold stays off. The perf line
counts the orders ended, and the test command `orderhold keep` lets held orders
go on, for comparisons. Measured through the probe build with it merged in:

| | Built in (3 rounds) | `orderhold keep` (1 round) |
|---|---|---|
| Jump in the hand-back frame | 0.00 to 0.01 m, six hand-backs | 13.41 / 11.54 m |
| Standing before walking on | 14.3 to 15.8 s | none |

Limits: three sessions, the same two guards, one kind of order (a patrol walk),
one game build. Why the pause is about 15 s is open (E39).

### E38 (two runs, 2026-12-20)

Solo on Dartmoor with the test bot, on `probe-on-main`. The chauffeur's two
story scenes, "Lawrence looking for keys at chapel" and "Search for keys by
greenhouse", are started by setting the state machine "Patricks keys" to Chapel
or Greenhouse (`SetTrue` on the state). Each walks him 70 to 200 m, has him
search, and runs once per mission.

**An NPC handed back mid-scene** (`20261220-214438-session` and
`20261220-221036-session`). With held orders ended at the hand-back, the bot
took him a few metres into the walk, held him 10 to 12 s and handed him back.
He stood about 16 s, then walked on to the same spot as without a hand-over
(0.4 m apart), and the greenhouse scene ran to its end 315 s after it started.
For comparison, the chapel scene with no hand-over ran 256 s, about 110 s of
them searching.

**Main handed a story NPC to the client at the start of its scene**
(`20261220-214438-session`): 0.15 to 0.4 s after the state was set, in all
three runs that started the scene, with the bot 400 m away, and back about 8 s
later. The host compared its own scene flag, as it stood at that moment, with
the client's claim, which holds for up to 3 s. Between the routine ending and
the story scene starting, the host's flag was down for a moment and the
client's claim (here the bot repeating the host's own flag) won. The same
happens when the host's copy of a scene ends before the client's. With held
orders ended at the hand-back, each such bounce made him stand about 16 s, and
he set off about 24 s late.

**Fixed** (`20261220-221036-session`). The host now remembers which games'
copies of an NPC's scenes have run since either started, until neither has
one: a claim from one side alone decides who drives only while the other
game's copy has not run (`Session_StoryNpcStaysWhenTheHostIsBetweenTwoScenes`,
`Session_StoryNpcStaysWhenTheClientsCopyEndsLater`). In the check run neither
scene start moved him; the only hand-overs were the bot's own.

Limits: two runs, one NPC, two scenes. The client's claims were the bot
repeating the host's flags, not a second game running its own copy.

| # | Question | Decides | Needs |
|---|---|---|---|
| E39 | Why does a handed-back NPC stand about 15 s before walking on, and can it go on at once? | How long the pause is | Solo |
| E16b | Hold a scene from mission load, and a scene with several roles; what does the cast's routine do while its story scene is held and run elsewhere? How is a scene with no condition list kept from starting? | The scene lever, completed | Solo, part with the bot |
| E18 | A running scene whose NPC is taken, knocked out or killed, or whose enable condition is told false: does it end, and which outputs fire? | Ending a grant | Solo |
| E19 | With its controller held, does a press run anything else off the activation? Does clearing the activation cancel it? | The press as an ask | Solo |
| E20 | Does a replayed line with its output pins swallowed play to its end and leave every key unchanged? | Keyed lines | Solo |
| E24 | E13 again at rest, on a chosen NPC, with a control run on a driven NPC. | What a scene does on a puppet | Solo, with the bot |
| E27 | A scene started on a puppet, then the NPC handed over: does it take up the scene's movement? Does an act with movement complete on a puppet? | Whether a scene waits for its cast | Solo, with the bot |
| E28 | Is a prompt offered on a puppet? | Whether `talkTarget` can go | Solo, with the bot |
| E29 | A held output fired later, at the native action and at the wrapper: does it write what the original would have? Does a guest's act fired on the host reach things meant for one 47? | Acts | Solo |
| E31 | Write a wrong value, then repair it: which lines and events does that cost? | Whether predictions are harmless | Solo |
| E32 | Does an unset stand-in resolve to the game's own 47? Who speaks in a conversation that names a stand-in outside a scene about 47 (217 stand-ins, scratch)? | Scenes about 47 | Solo |
| E33 | Does signalling an inner member's output on a held scene's copy disturb the held scene? | Boundary outputs inside a scene | Solo |
| E5 | Does a puppet look right to the other player through an escort? | The cost of host-run scenes | Two players |
| E7 | How long does a handover take when a scene needs an NPC? | Whether a scene waits for its cast | Two players |

No longer needed: E15, E23, E25 and E26 of the by-cause document.

## Open decisions for the two of us

1. **When both games ask for a scene: the host, or the game already driving its
   NPCs?** Recommended: the host for the first build.
2. **Both players talking to different NPCs at once?** The Talk To template sets
   an "any Talk To playing" value from the scene's lifecycle, and that value is
   shared state. So as the rules stand one Talk To runs at a time across both
   games, as the game was authored. Allowing two means classing that value
   local. Recommended: one at a time for the first build.
3. **Does a scene wait for its cast to arrive?** Recommended: decide after E27;
   until then keep protocol 50's behaviour for Talk To.
4. **After the host is lost: holds stay, or let go?** Recommended: let go under
   the rules E17 supports, after one solo run of the whole procedure.
5. **Port protocol 50's NPC handshake and stability gate?** Its puppet motion
   work is not the fix for drift (E30d, E34); the order hold is (E35), and a
   paired run decides whether anything of that work is still needed beside it.
   The handshake and the gate are decided by a paired baseline.

## What changed from the by-cause design

| Then | Now | Why |
|---|---|---|
| Each write has an owner by its cause | No write has an owner | Needed a way to drop the other game's write; E14: there is none |
| Scenes leased by a ranked grant rule; holds follow leases | A scene runs where its conditions hold; both ask, the host | One rule, no knowledge of the scene's kind |
| Per-player bits sent to the host to place scenes | Each game answers its own scene conditions | Works for conditions the mod cannot send |
| State after-images as the only thing sent | Outputs sent, state as the reference | Carries consequences that are not state |
| Classes A, A', B, C | Shared and local; bools and states first | Relative and derived writes come out of each game's own wiring |
| Ten stages with capability bits | Five steps with two switches | A prototype needs less |

Other models considered and why not: deterministic lockstep (the engine is not
deterministic and we do not control its loop); the guest as a viewer with every
scene and NPC on the host (scenes about the guest's 47 must run there, and NPCs
do not perceive the partner's stand-in); outputs both ways with no state stream
(nothing would correct timers, or bring a late guest up to date); state only
with no holds (relative writes would step twice, and a used prompt could not
hide, because lifecycle cannot be written).

## How far this has been checked

Two rounds of review by independent agents, each checked against the code on
both branches and the game's data, with no game run. The first found the draft
unsound in nine places and led to the scene rule and to outputs travelling both
ways. The second confirmed the model and found thirteen faults in the rules,
which are fixed above; those fixes have not been reviewed again. Neither of us
has reviewed it. The rules for priority across games, for presence merged at
outputs and for repair are the newest and the least tested by argument.

