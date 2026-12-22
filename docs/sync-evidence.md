# Mission and NPC sync: evidence

The findings and experiment write-ups that `docs/sync-design.md` rests on. The
specification cites them by number; this file is where their conditions,
samples and limits are. Earlier experiments (E0 to E14) and the census tables
are in `docs/sync-design-by-cause.md`.

Kinds: **Shown** (seen in an experiment, or read from the game's data or code),
**Inferred** (follows from what is shown), **Open**. Figures marked "scratch"
were counted with throwaway scripts over the census functions. Every experiment
is solo unless it says otherwise; nothing about two real games has been
observed.

## Findings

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

## NPC drift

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
repeating the host's flags, not a second game running its own copy. The flag was
not down "for a moment" either: main does not count these two scenes as story
scenes at all (E27).

### E16b (two runs, 2026-12-20)

Solo on Dartmoor, on main with the scene hold installed at startup
(`20261220-230031-session`, `20261220-231956-session`). The scene controllers' method
(`ZDramaController`'s `IBoolConditionListener` slot 5, 3.300.1 +0x40f8f0) is
found by its code and the one table entry that points to it
(`SceneHoldCode.h`), and routed through the hold when the mod starts, with the
test channel configured. `scenehold all on` holds every controller from its
first notification. The mission was loaded once as a control, then restarted
with everything held.

| | Running scenes (of 474 placed) | Notes |
|---|---|---|
| Control, 30 and 60 s in | 109 / 109, 110 / 110 | |
| Everything held, 30 s after the reload | 2, 2 | 193 and 192 controllers held; both patrol guards stood, with no movement order |
| One patrol let go by replay | 3, 3 | "Garden Patrol 1", which has no condition list, started; its guard walked 5.9 and 5.6 m in 10 s, the other patrol's stayed |
| Everything let go | 110 after 30 s, both runs | 195 controllers released; 101 and 103 scenes in both this and the control, 7 or 8 different each way |

The scenes that differ from the control are nearly the same in both runs: an
ambient variant instead of another ("Staff idle" for "Staff flirting", "Elaines
secondary loop" for her "primary loop") and Alexa in another room ("Go to
office" for "Go to private room"). The control was sampled 60 s into the
mission and the released ones about 95 s in, so mission time or the order in
which everything is let go at once may be the cause; the runs do not tell
which. Two scenes ran although everything was held, Alexa's
"Go to entrance" and a "Pose": most likely their conditions were already true
when their controllers came alive, so they started without a notification to
withhold. Holding notifications therefore does not cover a scene whose
conditions hold at activation (E16c). New controllers that appear later are
held too while holding everything is on; `scenehold all off` stops that but
leaves the held ones held until `scenehold release`.

The teardown of a scene is let through: from the mod's scene clear until the
game has deleted the scene's entities nothing is held, and what was held is
forgotten then, so nothing of the old scene is replayed into the next one.
Clearing later, in the first frame after the clear, came too late: the
restarted mission's controllers had been told already, and with their first
calls forgotten only 6 scenes ran after letting go (a run in between,
`20261220-231326-session`).

Limits: two runs, one mission, solo.

### E16c (run 2026-12-20)

Solo on Dartmoor (`20261220-233333-session`), on a build that also detoured the
scene controllers' decision (`ZDramaController`, 3.300.1 +0x40f6c0; the build
is kept on the local branch `experiment/e16c-decision-hold`). The game's code
shows two ways a controller's cached enable and start flags (+0x61, +0x60) are
set: the listener method after a notification, and the controller's
activation (+0x40f9a0), which reads both conditions directly; the setters of
its condition properties (+0x40f750, +0x40f820) also read the current value.
Both the listener method and the activation end in the decision, which pushes
the flags to each scene the controller owns: it walks the controller's
`m_aDramas` (+0x28), calls each scene's enable setter with the +0x61 flag and
writes the +0x60 flag into the scene at +0x168.

Holding every controller's decision from a restart (201 held) kept nothing
from starting: 110 scenes ran 30 s in, as in the control, and the patrol guards
walked. So a scene does not wait for the controller's push; it most likely
reads the controller's flags itself, which fits E16b, where withholding the
notifications kept the flags unset. **Refuted:** the decision is not a lever.
The notification hold stays; the two scenes in E16b that start without a
notification are left to the fallback in the specification.

With nothing actually held, the released run and the control, sampled at the
same mission time (120 s), shared 107 of 110 scenes: two loads differ by two
or three scenes by themselves. The seven or eight that differed after an E16b
release are more than that; mission time and the replay both remain possible
causes.

### The catalogue and C6 (runs 2026-12-21, Dartmoor)

**What a mission holds.** `catalogue types` in Freeform Training and Dartmoor
named the types that keep a value of their own, and their fields (now
`CatalogueRules.h`). Dartmoor's loaded scene places 171,301 of them in 15
bricks, nearly all inside one brick of 1.2 million entities.

**Stable keys.** Dumped after a load, after a restart, and after a fresh load
from the menu: the same 171,301 keys with the same kinds and types, and the
same 15 brick digests each time. Two scene parts share a resource id, so bricks
are named by their key.

**How few change.** Between two dumps 8 seconds apart, with the player
standing, 196 of the 171,301 changed, 164 of them inside templates placed more
than 50 times.

**What sits where.** Each value's chain of enclosing templates, named offline
from the game's data, shows the bulk belongs to things: a sniper rifle's model
(13,152), doors, bushes, lamps, windows, chandeliers, vehicles, NPCs
(`npcactor`, 8,701), story scenes, roles, NPC acts, sensors, music and HUD
systems. The values Dartmoor's story reads or sets were listed offline from
the mission brick (`tools/prompt-coverage.py` and `tools/mission-census.py`:
Talk To conditions, the conditions story scenes wait for, what prompts and
scenes set; 491 members) and matched to run-time keys, including through the
small templates they are (a member's parent key is recovered from its key):
807 values, every one directly in the brick or inside a value template placed
there.

| Rule | Kept | Story values kept |
|---|---|---|
| Every holder | 171,301 | 807 of 807 |
| Nothing enclosing it is a thing in the world (only plain entities and values on the way) | 28,299 | 807 |
| Directly in a brick, or inside value templates only | 1,785 | 807 |

The second rule keeps NPC templates, scenes, roles and music systems, which are
rooted in plain entities. The third is the census's own line: the engine's
value templates (`State`, `ValueBool_Basic`, `ValueBool_Timeout`,
`ValueInt_StepCount`...) hold mission state, and whatever any other template
holds belongs to that thing.

**In the game.** Built into the catalogue, the rule gave the same 1,785 keys as
the offline analysis, none missing and none extra, all 807 story values among
them, in 7 ms. With it, shadow mode's snapshot reached the bot in under a
second, then 3 to 5 changes a second, and the mod's frame time stayed at its
usual 0.30 ms.

**Every mission, offline.** `tools/mission-census.py --all --catalogue` mirrors
the rule and lists the values each brick's story reads or sets (the conditions
of its scenes and Talk Tos, followed through getters and operations, and what
their outputs set): the catalogue keeps 5,086 of 5,432. Left out: 110 or so
that work a value out (`_evaluation`, `_operation`, `_comparator`, `_set`,
`_proxy`, `_changed`...), left out by design; 232 state-control proxies in 26
bricks, through which a scene's end moves an NPC's routine or brain state
machine ("Alexa's loop", "Patrick's keys", "Undertaker's burial brain"); and 5
that belong to a thing or a helper (a door, a music station). The check found
one gap in the rule, `State_Default`, now kept.

**Not shown.** The game run is one mission; the offline check reads each brick
alone (references into other bricks are not followed). Whether two real games
agree on the kept values, and whether any value left out matters, is the paired
shadow run's to show. The list of story values holds what scenes and Talk Tos
read or set, not what mission stories read. The 1,785 keys counted 334 entities
twice and included floats; see the apply test's corrections.


### The apply test (run 2026-12-21, Dartmoor)

Solo, `20261221-044349-session`. The player played the start of the story for
438 s while the game recorded its mission state (`missionrec`: 6,647 values,
1,785 at the start and 4,862 changes). A fresh load of Dartmoor then joined the
test bot, which replayed the recording as the host with mission sync's switch on
in both (`[sync] full`, and the mod's apply). The
player stood still and watched. No scene is held yet.

| What | Result |
|---|---|
| The catalogue across the two loads | All 15 bricks' digests equal: every key matched. |
| At the snapshot | 47 values applied: what had moved since the fresh load. |
| Over the replay | 5,525 values applied for 4,862 recorded changes, 889 of them repairs. |
| How (40 s after its end, 5,688 applied) | `SetTrue`/`SetFalse` 1,935 (`ZValueBoolBasic`, `ZHM5ValueEntity_bool`); `SetValue` 1,656 (`ZValueFloat_Basic`, `ZValueInt_Basic`); `SetCurrent` 75; the field 2,018 (`ZValueFloat` 1,984, `ZValueInt` 24, `ZHM5ValueEntity_int32` 12, `ZValueBool` 2). A state told it is not current needs nothing (75). No error, no crash. |
| At the end | 1,777 of 1,785 reported equal (see the corrections); 8 different, 0 to 10 while it ran, up to 6 contested. |
| The 8 | Six floats: one fed by an `AudioLevelMeterEntity` (`Output` to `SetValue`), two `ValueFloat`s, 47's X and Y; each counted twice. Two states of one machine, "Office" and "Private room": the target's routine. |
| Seen in the game | Story scenes ran in the guest's game as the values arrived: 47 talked to the butler, evidence was picked up and its lines played. Expected while no scene is held. |
| The mission story | Not tracked in the guest's game. Tracked by hand, it showed its first step ("follow the detective", the marker at his spawn) while the recording had gone much further. The values inside the mission story templates (`Opportunity` 39, `OpportunityStep` 120) are not in the catalogue at all: C6 leaves them out, so nothing of the story was sent. See C7 below. |

So applying through native inputs works in the game; convergence was not shown.

**Corrections (2026-12-22, after an independent review of this file against the
data).** The first write-up of this test and of C7 drew conclusions the data do
not carry. What the data show:

- **Two of the eight were shared state, not local.** "Office" and "Private room"
  are states of "Primary loop", the state machine of the target's routine
  (Alexa: Hallway, Zacharys bedroom, Lawyers room, Office, Private room,
  Bedroom). A story scene sets Office, and getters on both enable her scenes. The
  host's recording had her in the office, the guest's own scenes moved her on.
  This is what holding scenes (4.2) is for; no state repair can hold a machine
  that a running scene advances.
- **Four of the six floats are 47's X and Y**, written into the other game's
  fields; one pair is the audio level. The six made 2,032 of the 4,862 recorded
  changes: "at scale" overstates the mission's own traffic.
- **Repair did not settle.** With the host silent after the replay, repairs went
  from 889 to 1,405 in the next six minutes. One equal checkpoint counted as
  settled, so a value the guest's logic took back a second later was repaired
  without end, firing its wiring each time.
- **A refused value was recorded as done.** Every state told "not current" (75)
  was reported equal whatever the game held. "1,777 equal" is therefore an upper
  bound.
- **"Lawyers room" was not in the catalogue:** a `StateConditional`, no value
  template. 11 such states in other missions' machines too.
- Main's shoe-print flag, one player's own, was in the catalogue.

**What changed after it (2026-12-22).** The guest says what it holds after every
apply, whatever became of it, and reads again after the applied values' wiring.
A key's repairs are forgotten only once it has stayed equal for 20 checkpoints
(10 s). The mod reads before it signals. A state machine is one key, the index
of its current state. An entity is one key, not two (placement and member).
Floats are left out: over all 565 bricks one of 5,432 story values is a float; no
condition refers to it, but it times a scene's cooldown, whose bool is a key.
Values the mission scan marks as one player's own are left out, where a player
sits among them. A new value of the host's starts a key's repairs afresh. The exhaustive model has a game that ignores applies, and checks that
repairs are bounded and that what the guest reports is what its game holds.
Every mission, offline: 5,085 of 5,432 story values kept. **Not yet run in the
game**; recordings made before have other keys and no longer replay.

**C7, offline (game data and main's code).** Dartmoor has 3 mission stories with
24 steps (`OpportunityStep` inside variants for an actor, a place, an area or a
disguise), 25 failures, and reveals and bypasses, all in one brick.

- **A story is a chain of conditions.** A step's `Completed` is its completion
  conditions met, or permanently completed (marked permanent, 3 of the 24, and
  `Has been completed`). 21 of the 24 steps take `Unlocked` from another step's
  exposed `Completed`, the 3 first ones from the story. The intel entity reads
  the result as its availability condition, "Unlocked and not completed".
- The completion conditions mix shared state ("47 meeting Alexa in office"), NPC
  state ("Investigator not conscious") and the player's own situation ("47 is
  Investigator", "47 has fuse cell", "Intel menu open").
- **Main already gives every step's conditions both players' answers**
  (`SdkWorld.cpp`, `c_OpportunityStep`: each `Completed` condition is followed
  with presence shared): volumes, disguises, delayed volumes and gates; not items
  or menus, and not behind an inverted condition. It changes the answer but tells
  no listener, except for a volume wired to a value and for where a player sits;
  E21 found that such a change needs a `ForceUpdateValue`. It changes it for every
  reader: steps and scenes share some of these conditions. Whether the partner's objective moves is not tested.
- A story counts as unlocked if it was "Fully revealed" in the player's profile
  before (a persistent bool). In these runs the detective story's first step was
  active only because of that: two profiles can start with different chains.

**C7 in the game (run 2026-12-22, Dartmoor, solo, `20261222-011122-session`).**
Settles nothing about main:

| What was done | Result |
|---|---|
| `m_bFinishedStage` of the active step's intel entity set to 1 | Accepted; the objective stayed. |
| In the same load, that flag still set: `SetTrue` on the step's `Has been completed` | The flag rose, the objective stayed. Confounded by the first change; "Permanently completed", "Completed" and the availability condition were not read, so where the chain stopped is not known. |
| The player completed the step for real (fresh load) | The objective changed. Seven minutes of play lie between the two dumps: 953 holders changed, five steps completed, and which condition completed the first is not known. The `Disabled` state that rose is the same story's reveal prompt, not another story being switched off. |

**C7 answered for a disguise (run 2026-12-22, `20261222-030755-session`).** The
bot, as the partner, sent main's own presence bits for "47 is Investigator" and
the next step's disguise condition; the player stood still in his suit.

| Moment | The step's answers | The objective on screen |
|---|---|---|
| Before | condition false, step active | Follow the private investigator |
| The partner has the disguise | the condition answers true, "Completion conditions met" still false | unchanged |
| One `ForceUpdateValue` on "Completion conditions met" | met, completed, permanently completed; next step active | Disguise yourself as the private investigator |
| The same on the next step | met, completed | Report to the guards |
| The partner takes it off, both told again | the first stays (permanent), the second is open again | Disguise yourself as the private investigator |

So main's merge has the right answer and nobody is told of it. With the step's
own condition told to look again, the game does the rest: stage, objective, the
next step, and going back. Not run: a step that needs an area, one behind other
conditions, and a second real game.

### The scene part's engine questions (run 2026-12-22, same session)

One scene each, everything signalled by the probe, the player standing at the
start.

**E18: a running story scene told its enable condition is false.** The
chauffeur's "Lawrence looking for keys at chapel", 22 s into its run.

- It stopped within 0.3 s. `OnDone` did not fire: the state machine it moves on
  stayed at Chapel. His routine scene was running again within 6 s.
- Told true, it ran again within 0.3 s and the routine stopped; told false, it
  stopped again.
- After such a stop its life cycle is neither Playing nor Stopped, so by
  elimination Paused. Whether it goes on or starts over when told true was not
  seen: he had only walked 2 m. An NPC taken or knocked out was not tried.

**E33: outputs signalled on a held copy.**

- "React to bell", held with its condition true: signalling its `OnDone` ran the
  wire (the bell's value went false) and left the scene as it was. Let go, it did
  not start, its condition being false; afterwards it started and stopped
  normally.
- The butler's "Introduce yourself", its inner scene held and its prompt pressed:
  signalling the inner scene's `OnDone` cleared the press, fired the Talk To's own
  `OnDone` and moved the butler on to escorting. The inner scene did not run, nor
  when let go. In Dartmoor's brick no role's output is wired out of a scene, so
  that kind was not run.

**E19: a press while held.** `Activated` signalled as the prompt does: the inner
scene stayed stopped, and of the 829 keys recorded only ambient ones changed in
the 6 s after. The button itself was not pressed.

**E21b: the life cycle written on the held copy.** `m_bIsRunning` stayed 1 for the
32 s it was left, and the Talk To's "Playing" followed by itself. "Any Talk To
playing" did not: "Playing" announces it by an event from its own `OnValue`, and it
has no `ForceUpdateValue`. The prompt's condition does not depend on this scene.
So another Talk To would not know this one is playing. The mirror has to signal
that output as well (not tried).

Two and a half minutes into the session the butler and several others moved on to
"Investigator arriving". The same states changed together in the player's own run
(2026-12-21); what set it off here is not known.

**A fault found in the mod.** The catalogue found none of Dartmoor's 27 state
machines: the entity a machine's list names is not one whose members can be
walked. It holds the state's own interface beside it, which is used now: all 27 are
found (next section).

### The state stream and acts in the game (runs 2026-12-22, unattended)

Dartmoor loaded by `session.py enter dartmoor`; nobody played. The game was the
host in some runs and the guest of the test bot in others.

**The wiring main's scan did not see.** The scan keeps each template's wiring and
matches it to the running game by member id. The game keeps the slot of a member
it does not load and answers `ffffffffffffffff` for it; the scan took that for
another template and dropped all of its wiring. Seven templates in Dartmoor, one
of them the mission's own main brick (1,715 empty slots among 44,348 members).
This was in main too, until pull request 19. With empty slots treated as empty:

| | before | after |
|---|---|---|
| templates dropped | 7 | 0 |
| outcome targets | 459 | 620 |
| values main shares | 641 | 779 |

Main's own way of sharing sends about 40 story messages in 30 s at rest with it,
and the same 30 s after the story was driven, so the added values do not repeat
each other. The mod's frame time stayed at 0.30 ms.

**A guest given the host's story.** The story was driven by script in one mission
(12 changes of the butler's, chauffeur's and investigation's machines) and
recorded, the mission restarted, and the recording replayed by the bot as host.

| run | keys | equal at the end | given up on | repairs |
|---|---|---|---|---|
| as first built | 733 | 732 | 0 | 36 |
| values only one's own player, sound or camera writes left out | 705 | 705 | 0 | 18 |
| with the main brick's wiring | 691 | 691 | 0 | 7 |

The run of 2026-12-21 (before the fixes to the stream) had left 8 wrong and never
stopped repairing. The machines ended where the recording had put them. Each
line is one run, and the recordings differ slightly.

- What was repaired most in the first run was wind in the foliage, "47 is in
  sight" and the like: values a sensor of one's own player, a sound or a camera
  writes. The rule that leaves them out goes by the engine's type of the writers
  (`CatalogueRules::IsLocalWriter`). Over every mission none of these types is the
  only writer of a value a scene or a Talk To reads or sets, and the rule keeps
  the same 5,085 of 5,432.
- What still repairs is what each game's own copies of the scenes change: a guard
  patrol's "Entrance / Middle / Garden" machine is moved by the guard's acts. That
  ends when scenes run in one game (4.3).
- 192 of the 779 values main shares are taken over. The others sit inside things
  (doors, switches, traps, an NPC's one-liners) or are conditions put together from
  others; they stay with main's channels.

**Acts.** One real interaction of Dartmoor's 125 that write mission values, its
`Completed` signalled by the test channel, not by a button.

| who acts | host | result |
|---|---|---|
| the bot, as guest | the game | performed, accepted |
| the bot again, the same act | the game | performed, accepted |
| the bot, a key that does not exist | the game | refused |
| the game, as guest | the bot, told to accept | accepted, no notice |
| the game, as guest | the bot, told to refuse | refused: "That didn't take: your partner's game had already moved on." |

**State machines set from outside.** `catalogue apply` on the chauffeur's machine:
the value it has gives "already", another "applied", one that does not exist
"refused". Setting it starts and stops his scene.

**Mission stories with the fix.** With only the partner's disguise bits sent by
the bot, the objective went from "Follow the private investigator" to "Report to
the guards", and back when they were taken off. Nothing was pushed by hand. Seven
conditions of the 1,961 with presence are read by story steps. An area step was not
shown: its condition also needs Alexa in the office.

**E18, further.** Stopped after 15 m of his walk, the chauffeur went to a routine
spot; told true again, he walked on to the chapel at once. That looks like going
on, not starting over; it is one run. Knocked out in the scene, it stopped at once
without `OnDone`, and ran again about 10 s later, after he had got up.

**E21b, answered.** Signalling "Playing"'s own `OnValue` output with 1 and 0 makes
"any Talk To playing" follow. The mirror writes the life cycle and signals that
output.

**C9, answered: story scenes do not exclude each other.** The start and enable
conditions of story-layer scenes were forced, one scene after the other. Of 26
tried, 10 started within 0.4 s. Why the others did not was not looked into (perhaps
the people they call are not there at the start of the mission). Of the ten, six were paired. In all
eleven pairs that could be tried (none shares an NPC), the second started while the
first ran, and both kept running. Of 40 ambient-layer scenes none started this
way, so what the ambient layer does was not seen.

**E16d, three scenes with two roles.** Held after the load, then wanted for 12 s:
none ran. Let go, each ran at once.

| Scene | Held and wanted | Let go | The cast's routine scenes |
|---|---|---|---|
| Bodyguard and staff flirting | 0 of 16 readings | running at the first reading | both went on while held, stopped at the start, came back after it |
| Bodyguard and staff interrupted | 0 of 16 | running at the first reading | the same two, back after it; a third scene that ended with them did not return in 25 s |
| Rosie and her friend about Patrick | 0 of 16 | running at the first reading | two came back, two did not in 25 s |

This is a hold set after the load. A hold from the load itself was shown for every
scene at once (E16b), not for one of these.

**C4 and C5, offline over all 565 mission bricks.** Scenes whose cast the data does
not name fully: 2,066 of 15,085. In the 27 bricks with 100 scenes or more the median
is 7 %; the highest are 56 % (`00d7dd7e8b8e3723`), 50 % (`0056406088754691`), 30 %
and 22 %. Those run on the host whoever asks (4.3). Scenes started by a wire into
`Start` from another scene, instead of by their conditions: 7, in 5 bricks, none in
Dartmoor. Far more common is one scene ending another for good: 956 wires
from a scene to another's `Done` or `Reset`, 862 of them from its `OnStart` or `OnDone`. The mirror covers those: a scene's
outputs are signalled on the held copy too, and a held scene marked `Done` does not
start when let go (E17).

**C7, the fix changed after a review and run again (2026-12-22, two loads).** The
bot's disguise completed both steps by itself. With the bot gone, the second step
(not permanent) stayed completed; told on every change, as the first version did,
it would have reopened. In a fresh load, the bot taking the disguise off reopened
it, as in single player. Not run: a step that wants the opposite.

**C7, from one accepted answer straight to the other (2026-12-22, Miami).** Of 617
steps in all missions one takes several disguises, and Miami's own mission does not
load it. "Search Landing" there holds on either of two conditions of the same kind.
The bot changed from one to the other four times, the end of the old one sent first,
both in one go. A build with one more log line showed what each step saw whenever it
was told: "Search Landing" was met every time, at the rise and at the fall; steps
that read only the ended condition went false. With both gone it was open again.

**The new sync in a second mission (2026-12-22, Miami, the game as guest).** 1481
keys in 17 bricks, 24 state machines, none unreadable. 80 values picked at random
were set for a recording (four would not move), the mission was restarted, and the
bot replayed the recording as the host. 77 of the 80 were equal and stable after it,
among them every bool; the other three are positions read as numbers. Of all 1481,
about 8 differed at any time and 16 had been given up on, 1 value was refused. All
that were named are timers' toggles, one background conversation and such position
numbers; none is a story's. Part of this is the test: a recording stands still once
it has ended, the live clocks do not. The mod took 0.45 ms a frame. Not played by
hand, and one mission more, not all.

**Leaving and rejoining with the new sync on (2026-12-22, the game as guest).**
Joined, mission sync kept 192 of the 779 values main shares, and main left those
alone. After leaving, 0, with all 779 unchanged; joined again without a reload, 192;
after the host quit, 0. So main's sharing takes over again when a session ends.

**Protocol 52 in the game (2026-12-22, Dartmoor, unattended, the test bot as the other
player).** The same 15 bricks, digests and 691 keys (27 state machines, none left out)
after a restart. 36 values were set and recorded, the mission restarted, and the bot
replayed the recording as the host over 27 s:

| | equal at the end | refused | given up on | repairs |
|---|---|---|---|---|
| Replayed to a guest in a fresh mission | 691 of 691 | 0 | 0 | 9 |
| The guest left and joined again | 691 | 0 | 0 | 3 |
| The host restarted the mission | 691 | 0 | 0 | 10 |

Repairs go on at about one in two seconds while a value stands still on the bot and the
live game's own scenes move it ("Investigation", two unnamed machines); that ends when
scenes run in one game. Acts, each once: the bot refused one of the game's, and the log
gave the reason; it accepted one. As the host, the game did an act of the bot's, refused
an unknown one and one whose every effect was true already, and answered a milestone
with done both times, the second when it had been reached. An act whose effect does not
stay true runs again when repeated (sync-design.md, section 9). The mod took 0.30 to
0.33 ms a frame. No error or warning in the log. Not run: two real games, and an item on
its way (tested in core only).

**E27: a scene started while the other game drives its NPC (run 2026-12-22).** The
chauffeur's walk to the chapel was started in the host's game with 47 162 m away
and the bot standing next to him, so he went to the bot 1.3 to 1.8 s after the
start and stood there. The bot then walked off and he came back by main's rules.

| | Drives him | Scene running | He walks |
|---|---|---|---|
| Control, never handed over | host | from 0.8 s | from 5.4 s |
| Handed over at 2.2 s, back at 10.3 s | client for 8 s | from 0.7 s, all 118 readings | 2.3 s after he is back |
| Handed over at 2.3 s, back at 18.8 s | client for 16.5 s | from 0.8 s, all 118 readings | 1.4 s after he is back |
| Handed over at 2.2 s, not given back (5 runs) | client | all readings, up to 90 s | not at all |

So a scene on a puppet waits without giving up and goes on by itself once its game
drives the NPC again. Nothing in the engine ends the wait. D3's bound is safe: a
copy let go a second before its cast arrives loses nothing. One NPC, one scene.

**Main overlooks most story scenes.** He was handed over in mid-scene because main
counts a scene only if it is on the story layer, bound to 47 or marked as ending
for good. In Dartmoor's main brick (440 scenes) that is 43 of the 138 that write
shared state or bind 47, and 20 that do neither. Among the other 95: "Escort 47 or
NPC to mansion", "Address investigator", "Instruct Investigator 47 to enter", "Go to
private room". For those, where the players stand decides who drives, in the middle
of the scene; if the other game's copy is not running, the story waits. The scene
table replaces that rule with the runner of any story scene (4.8). Main is left as
it is until then: counting them there would pin 95 more scenes' NPCs by a rule that
two real games have not been seen with.

**Known limit of acts, from main.** The host skips an action when everything it sets
is already true there. With acts the guest is told so ("That didn't take"), and what
else the action does (a sound, a door) does not happen in either game. Main skips it
without a word. (Since protocol 53 it is its own answer, told as "That was already done".)

**After a review of the branch (protocol 53, 2026-12-22, core and plugin tests only, not run in
the game).** Each was shown by a failing test first, except the last two, which are the
plugin's:
- a value the guest's game kept from being set for a few seconds stayed wrong for the rest
  of the run; contested keys are now tried again, ever more rarely;
- a kill the host's game had not carried out yet was said to be applied, and the guest's own
  value was taken back and set again (a takedown's too, whose outcome comes with its end);
- the host's value replaced a change of the guest's that it had not read yet;
- the values taken over from main were read every 0.5 s, main reads them every 0.1 s;
- F2 said "on" with every part of the mission left out, and `acts` without `full` said nothing;
- the host kept any number of requests and digest parts;
- an input the game threw out was followed by the next way to set the value, over wiring that
  may have run in part;
- a milestone the host was too busy for was never asked for again.

**Protocol 54: what only the guest's game changed (2026-12-22).** A second review ran the stream's two sides against each other with one value both
games' copies of a scene set, 200 starting points each, no other messages:

| The guest's copy is ahead by | Taken back before | With offers |
|---|---|---|
| 0.6 s | 30 % | 0 % |
| 1 s and more | 100 %, after 0.75 s on average | 0 % |

Main's full set every 5 s would hit such a value in about 19 % of cases at 1 s and 59 % at 3 s (worked
out, not run). The same review found that a kill of someone already knocked out was taken back in 30 of 30
runs, as it is told a second later than it is noted, and that 50 persistent bools in 25 bricks, read or set by no scene or Talk To, would have
been written into the guest's game. All three are fixed, each with a test that failed before.

The first version of the offers had a fault of its own, found by a review of it: a number both games count up
once each ended one too high in both, in 20 of 20 runs at every distance from 0.1 to 60 s, as the guest's
own step on top of the host's looked like news. The same for a machine told "next state". It also set a guest
back that was ahead in a scene of several short stages. Hence the two things that are never offered, and that a
change has to come to rest (sync-design.md, 4.6). A second review ran 2,400 random missions of two games: both
ended equal in every one. It found that half of the stepped machines are told through a proxy, which the first
count had missed (the property has no known name), and that after a reconnect a guest's copy a few seconds
behind could set the host back. Both are fixed.

In the game (three sessions, Dartmoor, unattended, the test bot as the other player with the game's own mission
recorded and given to it, so that it is a guest or host with values of its own):

| What | Result |
|---|---|
| The catalogue | 651 keys, 27 state machines, 71 keys stepped from what they hold: 58 numbers, 13 flags and machines. Of the machines 6 are stepped through a proxy in the mission's main brick, which reads as the game's data says |
| Against protocol 52's 691 keys | 40 fewer, every one a persistent bool: 38 sit in a brick every mission may load and that holds no scene, so the count over mission bricks above had missed them |
| Only the guest finds the chemistry set (`Chemistry set investigated`) | The host takes it, and its own wiring counts the clue once: 0 to 1 |
| A number only the guest counted; a flag the host's game had just moved; a change in the first seconds of a run | Not offered, and put back to the host's |
| A machine told "next state" through a proxy (`Patricks keys`) | The game does not offer it; as the host it does not take it from a bot that does |
| A machine set directly (`Photoshoot`), from the game as the guest | Offered and taken |
| A host that refuses | The guest's value is put back |
| All traffic lost for 14 s, reconnected | 651 of 651 equal |
| The mod's time per frame | 0.33 to 0.36 ms with the sync running, 0.35 to 0.36 ms in the same mission without a partner |

651 of 651 were equal at the end of every part, none contested, no error in the log. Beside a host that stands
still, the game offered about a dozen changes of its own in the first two minutes: timers, music, someone on the phone, three
unnamed machines. A live host moves most of those by itself. Not run: two real games, a kill or an item told
late, a scene the guest's copy ends first. What two real games make of offers is open: how many there are, and
whether one leads the host's story astray. The host's log names each.

### The session's route, played once alone (2026-12-22, with the test bot as the guest)

**NPCs under the floor, found and fixed.** Guards and staff stood below the manor's
floor. A game that stops listing an NPC it runs tells the other game so; that game
cleared the NPC's record, whose position was then the map's origin, and placed the
NPC there on every frame until its next look at who runs what (up to 0.5 s). Its own
AI went on from there. Reproduced with the same build: of 12 NPCs given to a bot that
had none, all 12 jumped to (0, 0, 0) in one frame, among them the butler and both
guards at the main entrance; at the end 4 still stood there and 4 were in the
basement at -4.5 m. Dropping 3 more moved those too. With the fix: 15 such releases,
no jump, nobody lower than before.

- **The sync check cannot see it.** At the hand-back the wrong place becomes the
  shared one, so both games agree: "111 in the same place".
- **When two real games meet it.** Only when an NPC leaves one game's list and not
  the other's. In Dartmoor the list never changed in 48 logs, and four sessions of
  two real games show no case; the bot caused it here, by saying it stood at the
  origin before it stood anywhere (fixed too). In Miami NPCs come and go all the time.
- **Since when.** On main since 2026-12-08; not in 0.15.0.

**Weapons dropped from the loadout ended up in the wrong place, found and fixed.** The
mod took an item's place from its root entity. For a loadout item that is not where its
model is: the host's dropped pistol was told at (0, 0, 0) and 4 s later as at rest
there. The other way round, the copy of a pistol the partner drops had its root where
it was put and its model 85 m below it, in three of three drops. Of the 153 items
lying in the level, none had the two more than 0.5 m apart. An item's place is now its
model's, and its root is moved so that the model lands there. Checked in the game: the
partner's pistol lies where it was dropped, is seen and can be picked up; 47's own was
told all the way down to (98.13, -127.74, 1.11), where its model lay, with its root
still at the origin.

**The rest of the run.** No warning or error, no hand-over after the first seconds,
and everything was back after the restart. The game stopped for 0.8 s when the
partner's stand-in was made for the first time; earlier sessions had 0.65 to 1.4 s.

## What the core checks cover

Each check runs two simulated games against the module and explores every order of
their events to a fixed depth, breadth first, as a model checker would. From every state
it also stops play, lets the messages arrive, and looks for anything left stuck.
`COOP_MODEL_DEPTH=1` in the environment goes one step deeper than the test suite. Each
rule named below was broken on purpose, and a test failed.

**`SceneTable`** (`TestSceneTableModel.cpp`; about 440,000 states in the suite). Two games
with their own conditions and scene copies, one ordered stream each way, leases,
reconnects, a guest gone for good, contact, escapes and `Start` wires. It checks I4, I5
and rule 5. Causes are counted from the players' deeds as the host observes them, and
runs from the reports the host commits, not from the table's own bookkeeping. Rule 2's
preference for the guest is about placement, not safety: unit tests only.
It found seven defects, all fixed:
- a lost grant, or a lapse crossing a `SceneEnd`, left a record stuck;
- a run that finished as it was ended ran again;
- a guest's ask cleared while it was away, and a follow-on's late start, each ran a
  scene twice;
- a scene whose two NPCs were in scenes of different games was granted anyway (only
  once a scenario had a scene with two NPCs: a review pointed out that none did).

It also showed the one-message race that no design on two machines can order
(sync-design.md, section 9).

**`StateStream`** (`TestStateStreamModel.cpp`; about 1.2 million states). The host's game
changing keys by its own deeds and by taking or refusing the guest's outputs and offers; the guest's
by its own outputs with their wiring, its own logic, deeds it tells of only later, and what it applies; snapshots that start
at any time and go out in parts; a game that ignores what is applied. It checks that no
host value replaces a local change while a guest message that can change state is
unapplied, that an own change the host took is never rolled back, that no key is contested
without repeated predictions, and that every other key is equal soon after play stops (I10), and that a change of the guest's own logic that has come to rest is not
taken back before the host was asked, unless the host has moved lately or the key was given up. It found that waiting per key for the guest's own messages lets the
wiring of a later output, or a rewrite of the same value, be rolled back early, and that a
change undone at once has to count as one; the rule in 4.6 waits for every guest message. With offers it found three more: a value of the host's from
before an offer replaced what was offered; a change undone and done again took the answer to the first
time for its own; and one that had gone on since its offer was taken back with it. What it leaves out: a
guest that never stops sending (each of its messages puts off offers and repairs), a host that applies a
message in more than one step, and values that both games step from what they hold (`TestMissionSync.cpp`). `MissionSync` sends
through the same `StateHost` the check drives.

**`MissionSync`** ties it to the messages and carries the acts. Two of them, joined by
queues, go through 1,500 random orders of acts, a host that is busy or cannot do them,
messages on their way, and runs that end or start over on either side: every one of
about 17,000 acts ends with exactly one verdict, one that says "done" ran on the host
once and before it runs at the guest, and a refused one ran nowhere (I2, I3, I9). Through
real sessions over a simulated network it also runs 12 seeds with 20 % loss, reordering
and a two-second cut while both games change values: every key ends equal, none
contested, and nothing is applied that no change called for. A kill the host cannot carry
out yet goes through real sessions too.

## What changed from the by-cause design

| Then | Now | Why |
|---|---|---|
| Each write has an owner by its cause | No write has an owner | Needed a way to drop the other game's write; E14: there is none |
| Scenes leased by a ranked grant rule; holds follow leases | A scene runs where its conditions hold; both ask, the host | One rule, no knowledge of the scene's kind |
| Per-player bits sent to the host to place scenes | Each game answers its own scene conditions | Works for conditions the mod cannot send |
| State after-images as the only thing sent | Outputs sent, state as the reference | Carries consequences that are not state |
| Classes A, A', B, C | Shared and local; bools and states first | Relative and derived writes come out of each game's own wiring |
| Ten stages with capability bits | Main's mechanisms replaced one at a time, a switch for each | A prototype needs less |

Other models considered and why not: deterministic lockstep (the engine is not
deterministic and we do not control its loop); the guest as a viewer with every
scene and NPC on the host (scenes about the guest's 47 must run there, and NPCs
do not perceive the partner's stand-in); outputs both ways with no state stream
(nothing would correct timers, or bring a late guest up to date); state only
with no holds (relative writes would step twice, and a used prompt could not
hide, because lifecycle cannot be written).

## How far this has been checked

Two rounds of review by independent agents went into the draft before the
specification, each checked against the code on both branches and the game's data. The
first found the draft unsound in nine places and led to the scene rule and to outputs
travelling both ways. The second confirmed the model and found thirteen faults in the
rules, all fixed. The specification itself had four more rounds (sync-design.md, section
13). Neither of us has reviewed either. The rules for priority across games and for
presence merged at outputs are the least tested: they are not built.
