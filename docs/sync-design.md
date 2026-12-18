# Mission and NPC sync: target design

Status: proposal, 2026-12-18. Nothing here is implemented. The solo
experiments it rests on have been run on Dartmoor (see "Experiments") and
support it. The two that need a second player are open. It says what both branches should converge on and in what order.

Audience: the two of us. It assumes you know both branches: `origin/main` at
protocol 47 and `worktree/story-npc-authority` at protocol 50.

## Why a design and not another fix

Both branches have a Talk To handshake that passes solo runs against the test
bot, and both still show the same bug classes in real play: a prompt one player used stays on offer for the other, lines play
twice, story stages change seconds apart. Each of us fixed those per symptom.
Both branches now carry per-mission entity ids (`plugin/Src/MissionGraph.h`:
Dartmoor butler stages, "butler consulted", Dubai terminals, Ingram's photo;
more in `SdkWorld.cpp`) and ten or more tuned time constants each in the
story code alone.

For mission state the cause is the same each time: **both games run the whole
mission script, and the mod repairs the difference afterwards.** Most state
has two writers. This design gives each write one origin and one order, and
replicates causes and facts instead of symptoms. NPC drift has a second cause
this design does not remove (something native moves a placed puppet); see
"Out of scope".

## What the game's data says

`tools/prompt-coverage.py` reads an installed game and follows every Talk To
prompt's authored conditions down to what they read. Over all 183 prompts in
32 mission bricks:

| A prompt's conditions read | Offer conditions | With the actor's busy conditions |
|---|---|---|
| Shared values and states only | 8 | 7 |
| Shared state plus 47's own disguise, items or place | 75 | 44 |
| Also scenes running, NPC state or lines playing | 98 | 131 |
| Nothing authored | 2 | 1 |

- A prompt is a **view** the game computes from mission state, running scenes,
  NPC state and the local player. 60 of 183 are authored one-shot; the rest
  come back unless authored state moved.
- 127 of 168 busy inputs are "another scene is running".
- The Talk To template adds conditions of its own to every prompt: actor
  alive, not poisoned, calm, no threat seen; 47 in talking range; no other
  Talk To playing (one token per mission); not ended for good; and its own
  `Activated` latch.
- 22 prompts set what another prompt also sets, and 6 read exactly the same
  offer inputs as another prompt on the same actor. On Dartmoor three butler
  prompts ("Ask butler to see crime scene", "Introduce yourself to butler",
  "Ask butler to start investigation") set the same state. The first two read
  the same five offer inputs; a manual dump of the brick shows them one
  inverted condition apart, which the tool itself does not read.
- Both branches mostly replicate **computed** conditions. Of the mission
  values protocol 47 watches in the Dartmoor brick, 120 of 133 are
  `EnableConditions` wrappers; of protocol 50's value gates, 128 of 150. A
  wrapper holds the result of a calculation the receiving game also runs.
  Protocol 50 found a writable input for 22 of its 150 value gates, and an
  earlier paired run logged 1,494 of 1,504 corrections failing for want of
  one.

Limits of this evidence:

- The prompt figures cover what **Talk To prompts** read: 302 shared inputs
  game-wide. The whole-brick census (`tools/mission-census.py`) covers all
  values, states and scenes of every brick, and is quoted where it is used.
- The tool does not read state inside template instances, and/or/invert
  structure, or links across bricks.
- "Has a writer" means something authored sets it, not that the mod can
  signal a pin on it. "Set only by 47" (16 of 302) is an estimate from type
  names.

Seen in solo runs with the test bot (`tools/gametest`, scenario `story`): a
single sample per build, and no evidence about two real games. The Talk To
trigger scene ended 0.4 to 0.8 s after the press. The spoken lines and the escort start when it ends. Protocol 47's grant
is over at that point; protocol 49 and 50 keep the NPC "directed" for a few
seconds more when the outcome moved a story state, which is the case for 9 of
Dartmoor's 34 prompts.

## Principles

1. **One origin per write, one order for all.** Every change to shared state
   originates in exactly one game: the one that owns its cause. The host puts
   all changes in one order and both games apply that order.
2. **Replicate sources, derive the rest locally.** Send authored values and
   states. Never send what the game computes from them: prompts, computed
   conditions, objective text.
3. **Run each story scene once.** A scene that writes mission state or
   involves a player executes in one game: the one driving its cast. The other
   game does not run it and receives its effects as state, voice and NPC
   motion. Routines, which write nothing, are not covered: see "Scenes".
4. **Ownership moves only with a fencing token.** A change of owner has a
   revision and an epoch. A message from a former owner is recognisable and
   dropped.
5. **Per-player stays per-player.** Disguise, items and position differ
   between two players on purpose. They are never replicated as mission state.
6. **Agreement is observable.** Both games can tell at runtime whether they
   agree, on which keys they do not, and whether both know the same keys.
7. **Fail open.** When the session ends or an owner disappears, each game
   goes back to running the mission on its own. No scene stays suppressed.
8. **No per-mission knowledge.** Anything keyed to one mission, NPC or prompt
   is a declared exception with a written reason and a test.

These are the usual rules of authority-based replication: single-writer
ownership, state over events where state is idempotent, ordered commands with
idempotency keys where it is not, fencing tokens on ownership, and hash
comparison to detect drift. Naming the pattern is not evidence that this
engine lets us apply it; the experiments are.

## Who originates a write

The first draft said "the host is the only writer". That cannot hold when a
guest runs a scene, and scenes are the largest source of writes: of about 320
links into setters in the Dartmoor brick, 154 come from scenes and 3 from item
pickups. The rule is by cause:

| Cause | Origin of its writes |
|---|---|
| A scene | The game that holds the scene |
| Something a player does (pickup, scan, interaction) | That player's game |
| An NPC's act or arrival | The game driving that NPC |
| A timer or a random choice | The host |
| Other state changing (a poll, another value's output) | Nobody: each game derives it |
| Anything else | The host |

The same setter also fires in the other game, because that game still runs its
copy of the wiring. That duplicate is **dropped**, not proposed. Telling the
two apart is why ownership of scenes and NPCs has to exist before guest writes
can be accepted.

The hook that sees a write sees only the entity and the pin, not who signalled
it. The wiring can answer that ahead of time, for most inputs.
`tools/mission-census.py` follows every writing input (a value or setter, and
a pin) back to what starts the signal, over every brick in the game that
places a scene: 310 bricks, 17,105 values, 1,617 states, 23,643 writing
inputs.

| Cause of a writing input | Whole game | Dartmoor |
|---|---|---|
| A scene | 3,667 | 189 |
| An NPC's life or death | 3,400 | 27 |
| Other state changing | 3,127 | 43 |
| An NPC's act or a line | 2,068 | 96 |
| A timer | 1,733 | 24 |
| The player | 1,077 | 88 |
| An area trigger | 1,005 | 38 |
| A prop | 836 | 19 |
| A cutscene | 713 | 8 |
| A mission event | 497 | 20 |
| **One kind of cause** | **18,123 (76.7%)** | **552 (86.8%)** |
| Several kinds | 1,946 (8.2%) | 46 |
| One known kind and something not sorted | 867 (3.7%) | 13 |
| Not sorted | 2,536 (10.7%) | 25 |
| An exposed pin with nothing wired in its brick | 171 (0.7%) | 0 |

- About three inputs in four can be labelled with their cause when a brick
  is scanned. Per brick the share runs from 54% to 100%, median 79%.
- The other quarter needs a default: an input with no single known cause is
  treated as the host's. That is safe (one origin) and loses a guest's own
  action where the guest was the real cause.
- "One kind" is not always one owner: 643 of the 3,667 scene-caused inputs
  can be signalled by more than one scene.
- Deaths are the largest outside cause, and mostly one template: four flags
  per target, set when it dies, wakes or is knocked out.
- The labels come from type names. Two hand checks of 65 sampled inputs
  agreed with the tool on 85% and 88%. The tool went through three versions
  before that, each correcting the one before: read these as estimates.

**Derived state is not replicated.** Beside the values and states, bricks
hold 35,436 entities that only work a value out from others or pass one on;
those are never state. Of the real values and states, 9% are written only by
other state changing. A write to one of them in either game is that game's own
correct derivation: it is neither dropped nor proposed. Some of them are
latches, which only come out the same in both games if every change of their
inputs arrives, in order. Sending periodic snapshots of the sources would lose
edges, so each change is delivered in order.

Every accepted write goes through the host, which assigns it a sequence number
and sends it to both. An origin's write carries `(origin, sequence)` so the
host can drop a repeat, and the version it was made against so a late write
cannot undo a newer one. The host checks each against the catalogue: a guest
may only write keys the scan found, from a cause it owns.

## State classes

Each synced fact belongs to exactly one class, decided when the mission's
wiring is scanned. An entity that fits none is reported by name and type; it
is not handled by a fallback.

| Class | What | Origin | On the wire | Repair |
|---|---|---|---|---|
| A. Register | A value or state with an absolute setter: `ValueBool_Basic`, a state machine's current state | By cause | Value with a version | Hash mismatch, then the differing keys |
| B. Operation | A change with no absolute form: increment, next state, toggle, a pulse | By cause | Ordered command `(origin, sequence)`, applied once | Resent until acknowledged, never until "visible" |
| C. Timed or random | `ValueBool_Timeout`, delays, timers, random picks | Host | The host's result, as class A or B | As A or B |
| A'. Derived | A value or state only other state writes | Nobody | Not sent: both games compute it | Follows from its inputs |
| D. Scene | A `DramaSituation`: its owner and lifecycle | Scene owner | Ownership `{key, revision, epoch, owner}`; lifecycle as class A | Ownership table in the snapshot |
| E. Per-player | Disguise, items, position | Each player | Not sent | None |
| F. NPC | Transform, pose, act, alive, alert | NPC driver | Unreliable stream fenced by generation | Stream refresh |

Voice lines and UI cues are events that follow the scene's owner. Class B
exists because Dartmoor alone wires 25 increments, 22 `NextState` and 9
toggles, plus 48 timed pulses; resending those until the state "shows it"
applies them twice.

Already owned by other parts of the mod, and outside this design: item
pickups and held items, doors, kills and bodies, the mission's objective and
challenge events. Sequences and cutscenes are not covered and need their own
look.

## Mechanisms

### 1. Authored state (classes A, B, C)

- Replicate **leaf** entities and state machines. Do not replicate anything
  that reads other values.
- The scan is the wiring catalogue from the protocol 50 branch, widened to
  every value and state in the brick that a condition reads or a setter
  writes, including those inside template instances.
- Applying a change in the other game uses the entity's native input and is
  followed by a read-back. A pin that "exists" is not proof it took effect.
- A setter firing in a game that does not own the cause is swallowed. Both
  branches can swallow a pin in the detour (`HitmanCoop.cpp`), and protocol 47
  does it for one narrow case: `SetFalse` on an occupancy value the partner
  still holds true (`MissionPresence::LocalWrite`). Doing it for every setter,
  decided by cause, is new and unproven.
- Native writes that pass no pin (a timer firing, a state controller) are why
  both branches poll today. They fall under class C, or under the scene that
  drives them.
- If the input-pin hook is unavailable in a game build, interception is
  impossible. The session then falls back to host-originates-everything and
  says so in the log and the F2 window.

### 2. Scenes (class D)

What scenes look like, from the data (14,953 scenes in the game, 440 of them
in Dartmoor) and a running game:

- **Story scenes and routines are different sets.** 18.6% of all scenes write
  mission state through their outputs (30.5% on Dartmoor). On Dartmoor about
  110 scenes run while nothing happens, and 3 of those write state. An NPC's
  everyday behaviour is a routine scene.
- **Five scenes in six have one participant.** 83.5% of scenes with roles
  have one role (78.4% on Dartmoor); the rest have several, and those are
  several NPCs: no sampled scene had the player as a role. "Talk to Butler"
  has the butler and Alexa.
- **The wiring names the NPC for about half the roles.** 56% bind an NPC
  placed in the brick; the others go through a provider that brings an NPC to
  a waypoint, where only the role's name says who it is.
- **A scene runs whether or not its NPC is driven here** (E13): with an NPC
  handed to the bot, its Talk To scene still started in the host's game,
  spoke, ended, and wrote state. This is the double execution, observed.

What follows:

- **A one-participant scene's owner is the driver of its NPC.** No second
  kind of ownership is needed there: the NPC driver's generation is the
  scene's fencing token.
- **A scene with several participants needs all of them in one game.** That
  is one scene in six, so it is a case of its own and not an exception: the
  host grants the scene to one game and that game's demand moves every NPC
  in its cast there before the scene starts. Until they are all there the
  scene is held.
- A Talk To has to run in the presser's game, because its other role is that
  player's 47. So a press demands the NPC, and the scene starts when the
  handover is done.
- **Routines are left as they are.** They write nothing, so both games
  running them does no harm to state. What an NPC does after a handover is
  still its new driver's copy of the routine, with the drift that has today.
  Holding routines in the non-driver was considered and not tried: nothing
  moves scene progress to the other game, so a released routine would start
  over.
- The key that scenes contend for is their **cast**, plus the exclusivity the
  game itself authored. Talk To has one token per mission, so one Talk To
  plays at a time across both games, as the template intends.
- Two prompts for one action need no handling of their own. Wanting the same
  actor keeps them from running at once. The sibling disappearing afterwards
  comes from the state both read (mechanism 1), not from ownership.
- The lines and the escort after a Talk To are scenes on the same NPC, so
  they run where that NPC is driven. No separate follow-on rule is needed.
- The non-owner must not run the scene. Only Talk To has an activation to
  swallow. Every other scene starts from enable and start conditions the
  engine polls: of Dartmoor's 440 scenes, 401 have no incoming pin at all. So
  suppression means keeping the scene's controller from starting it in the
  non-owner. Experiments E2 and E11 found the lever: withholding the
  notification the controller gets when a condition changes. Forcing the
  conditions themselves does not work, because the controller is told their
  value and never asks.
- The follow-on rule needs a scene's cast before it starts. The live role is
  unset until the scene casts it, so the cast comes from the catalogue: the
  role's authored provider names the NPC (experiment E9).
- An NPC's routine is itself a scene, and the engine already lets a
  higher-priority scene displace it and resumes it afterwards (experiment
  E4). "Back in its routine" is that scene running again.
- The scene's lifecycle (running, done, ended for good) is class A state from
  its owner. The game's own busy, "any Talk To playing" and "not terminated"
  conditions read it, so prompts hide and return through the game's wiring.
  Lifecycle cannot be written in the non-owner (E3), so this goes through
  the getter hook on the conditions that read it. That is the mod deriving a
  condition locally from the replicated lifecycle, not a computed value sent
  over the wire, so principle 2 still holds.
- **Release.** The owner sends release with the sequence number of its last
  write. Neither game treats the scene as over before it has applied that
  write. Without this a guest sees its scene done and the state unchanged for
  a round trip, and is offered the prompt again.
- This replaces per-prompt bookkeeping in both branches: `once`,
  `SetConsumed` and the consumed-sibling loop (protocol 47); `consumed`,
  `consumedFor`, destination inference and cast reservation (protocol 50).

### 3. NPC driver (class F)

- Keep the protocol 50 mechanism: one driver per NPC, a pure policy function
  (`ChooseNpcOwner`), generation fencing, the Offer/Ready/Commit/Refused
  handshake and the stability gate before a puppet resumes. It has passed the
  solo bot scenarios only. The paired baseline decides whether it is ported.
- Scenes give it one input: a scene's owner **demands** its cast. The policy
  treats that like contact or chase. It reads nothing else from story state,
  which removes the cycle in the protocol 50 working tree.
- **Open decision: may a scene start before its cast has been handed over?**
  A puppet's AI is skipped, so a scene running on a puppet has two authorities
  over one NPC. Protocol 47 hands over instantly without a handshake;
  protocol 50 refuses the grant until the cast is ready. Proposed: the scene
  waits for the handover with a short deadline and is refused visibly if it
  passes. One bot run showed a grant in 0.01 s when the host already drove
  the NPC. Experiment E7 measures the real wait.

### 4. Agreement that can be seen

- After the scan, both games exchange a hash of the keys they found. A key
  one side lacks is logged by name. Today such keys are counted but never
  named or compared.
- The host sends one hash over all class A state, tagged with the sequence
  number it reflects. On a mismatch the guest asks for the keys and values.
  One flat hash is enough at this size.
- Story messages are not dropped by the receive rate gate. A flooding peer is
  disconnected.
- "In sync / differs on N keys" is shown in the F2 window and in the test
  channel's status, so a test can assert it.

### 5. When things go wrong

| Event | What happens |
|---|---|
| A scene's owner disconnects or crashes | The epoch's ownership table is void and the remaining game stops suppressing: scenes not yet started run natively. A scene the lost owner was in the middle of is the hard case. If it can be picked up (E8) it continues; if not, its unfinished effects are lost and the player may have to trigger it again. |
| The host revokes a scene | The owner stops originating writes for it. Whether the other game can pick up a scene it suppressed is experiment E8; if not, revoke is only safe before the scene starts. |
| Mission restart or reload | New epoch. Ownership, sequence numbers and pending commands of the old epoch are dropped, as `Session` already does for events. |
| The host refuses a guest's write | For class A the guest is told the key's current value and applies it. A refused class B command that already ran locally has no undo: the guest takes the host's absolute value where one can be read, otherwise the key is reported as different. Refusals are logged; a correct guest only gets them for keys the host does not know. |
| The guest was already different | The hash differs and the guest takes the host's values. For class B state the guest takes the host's absolute value where one can be read; where not, that key is reported as not repairable. |
| Two scenes want overlapping casts | The host grants in request order. The loser is refused and its prompt stays as the game left it. Ownership has no timeout, so nothing can be held by a game that is gone: see the first row. |

## Where the code goes

- **Core** (`core/`, tested with `SimNetwork` and `FakeWorld`): ownership
  tables, ordered writes and commands, hashes, the NPC driver, direction and
  catalogue checks. Story payloads stop being opaque strings to core.
- **Plugin**: three adapters, each its own file, none holding policy.
  - *Catalogue*: scans a brick into keyed entities with their class.
  - *Script adapter*: reads and writes values and states, swallows setter
    inputs, holds scene start conditions, reads scene lifecycle.
  - *Actor adapter*: puppets, placement, stability.
- `SdkWorld.cpp` wires them and keeps nothing else. Today it holds both story
  implementations as lambdas; the branches conflict in 14 files.
- Core gets property tests over the simulated network with loss, delay and
  disconnects: never two owners of one key in one epoch; no accepted write
  lost; no command applied twice; both sides equal once messages stop.

## Order of work

Base is `origin/main`; a textual merge of the branches is not viable. Each
stage ships alone and has a gate.

| Stage | What | Gate |
|---|---|---|
| 0 | Protocol 51 reserved. One log vocabulary. Test-channel verbs to read a value by key and signal a mission pin. `tools/save-run.ps1` on every paired run. | Experiments E0 to E3 and E6 run solo and written up. A paired baseline per build on `docs/baseline-run.md` when two players are available. |
| 1 | Split `SdkWorld.cpp` into the three adapters, no behaviour change. | All tests unchanged; `gametest` smoke, npc, restart, story. |
| 2 | Key hash at scan. Keys one side lacks are named. | A paired run lists the keys the two games do not share. |
| 3 | NPC driver from protocol 50 onto main, if the baseline supports it, with the scene demand as its only story input. | Its core tests; bot scenarios; paired drift no worse than baseline. |
| 4 | Class A in **shadow**: scan leaves, send them, compare with a state hash, apply nothing. | A paired run reports which keys differ, and when. |
| 5 | Scene ownership by cast with the follow-on rule and acknowledged release; lifecycle as state. The non-owner does not run the scene, so its setters do not fire; the owner's writes still travel by today's replication. Per-prompt bookkeeping deleted. | A prompt used by either player leaves both screens; no repeated line on the paired run. |
| 6 | Class A and C applied host to guest; then class B; then writes from guest-owned causes. Computed-gate replication and the correction loop deleted. Both 5 s resends deleted. | `prompt-coverage.py --watched` shows every shared input sent; hash clean across reconnect and restart. |
| 7 | Per-mission tables in `MissionGraph.h` and `SdkWorld.cpp` removed one entry at a time, each against its paired check. | Each remaining entry has a written reason. Some may stay: a value only a player's act sets cannot always be found from the brick. |

Stages 0, 1, 2 and 4 change no sync behaviour, and their code can be written
and unit-tested alone. The gates of 2 and 4 need a paired run, as does stage
0's baseline. Stage 5 comes before stage 6 because a write can only be
attributed to a cause once scenes have owners.

## Experiments

Run solo on Dartmoor on 2026-12-18 with the test channel's `probe` command
(`plugin/Src/SdkWorld.cpp`, `ProbeTest`) from a game kept open by
`tools/gametest/session.py`. An entity is addressed as the game's data names
it, `<blueprint>:<member>[/<member>...]`, the ids `prompt-coverage.py` reads.
One mission, one session each, no second game: these show what the engine
allows, not how two games behave.

| # | Question | Result |
|---|---|---|
| E0 | For every prompt input: is there a native input, does a read-back match, does it still match five seconds later? | **Yes, 56 of 56.** Every `ValueBool_Basic` has `SetTrue`, `SetFalse`, `SetValue` and `Toggle` of its own; every state takes `SetTrue`. All 42 values and 14 states changed, held and were put back. |
| E1 | Does writing a value or entering a state replay effects? | **Some, as wired.** Six "picked up" clue values played the game's narration. No objective or story-stage event fired. Voice lines stayed within the ambient rate and cannot be attributed. |
| E2 | Can a scene's start be held off? | **Yes, by one of the two levers tried.** See below. |
| E3 | Can a scene's lifecycle be written? | **No, but its conditions can be made to follow.** `m_bIsTerminated` accepts a write and the prompt's "terminated" condition ignores it. Forcing that condition through the getter hook and signalling `ForceUpdateValue` on the operations above it made "can talk" go false; releasing restored it. |
| E6 | Can a state be set directly, including back to an earlier one? | **Yes, 14 of 14**, and each state machine returned to its original state. States have no `SetCurrent` input: `SetTrue` on the state is the writer. |
| E8 | Can a held scene be let go? | **Yes.** Released, the held scene started and ran to its end. |
| E4 | Is there a general signal that an NPC is back in its routine? | **Yes: its routine is a scene too.** 89 of Dartmoor's 474 scenes run at rest. The butler's Talk To scene stopped his routine scene 0.5 s after it started and that scene resumed when the Talk To ended 13 s later. "Which running scene has this NPC in its cast" answers it. |
| E9 | Can a scene's cast be known before it starts? | **From the data, not from the live scene.** A role's actor is unset until the scene casts it. Its provider is authored: 271 of 440 scenes name an NPC directly, 165 through a provider whose waypoint acts belong to one NPC, 4 have no roles. All 34 Talk To prompts name their NPC directly. |
| E10 | Does a hold on the cached flag survive the scene's start condition announcing itself again? | **No.** The announcement overwrites the flag and the scene starts at once. Forcing the start condition's own answer does not help: the controller is handed the freshly computed value. |
| E11 | Can the controller's notification be intercepted, so a hold stays held? | **Yes.** With one controller's notifications withheld, its scene stayed stopped through activation and through both conditions announcing themselves again, on the butler's Talk To and on "React to bell". Let go and told again, each started. |

**Holding a scene (E2).** A `DramaSituation` is started by its
`ZDramaController`, which is *told* its enable and start conditions by
notification and caches them in `m_bIsEnabledCondValid` and
`m_bIsStartCondValid`.

- Forcing the enable condition's getter to answer false: **no effect.** The
  controller never asks; the scene started.
- Clearing the controller's `m_bIsStartCondValid`: **holds.** With the enable
  condition true, the scene stayed stopped for as long as watched (14 s on the
  butler's "Introduce yourself", 10 s on an ordinary "React to bell").
- Release is setting the flag back and signalling `ForceUpdateValue` on the
  scene's start-conditions operation. Setting the flag alone does nothing.
- A control instance of "React to bell" without the hold started within two
  seconds of its enable value going true. A running scene stopped when that
  value went false again.

- A hold on the cached flag is only as stable as the scene's start condition
  is quiet (E10): an announcement overwrites it.
- **The dependable hold is at the notification (E11).** The controller's
  `IBoolConditionListener` interface has one method of its own, slot 5 of its
  table, called as (listener, condition, value). `plugin/Src/SceneHold.cpp`
  routes that method through a hook for the whole controller class and
  returns early for held controllers. A held controller never learns that a
  condition changed, so it neither starts nor stops its scene. Letting go
  needs the conditions announced again (`ForceUpdateValue` on the scene's
  enable and start operations) so it catches up.
- Other controllers kept being told while one was held, and the game ran on
  through both sessions.
- A running scene is not stopped by its `Reset` input. It stops when its
  enable condition goes false, which for a Talk To is its `Activated` latch.

What this does not show: anything about a second game.

Corrections the experiments force on the text above:

- "Protocol 50 found a writable input for 22 of its 150 value gates" was about
  computed wrappers. The leaf values all have native inputs.
- Protocol 50's gate writer tries `SetCurrent` on a state first. No story
  state in the sweep has that input, so that tier never fires.

Still open:

| # | Question | If the answer is no | Solo? |
|---|---|---|---|
| E5 | Does a puppet NPC look right for the non-owner through an escort, from stream and pose alone? | The non-owner plays the scene for show and its writes are dropped by cause | No |
| E7 | How long does a scene wait for its cast's handover in practice? | Start before handover and accept two authorities for that window | No |

Two more checks, run after the census above:

| # | Question | Result |
|---|---|---|
| E12 | Does a held controller miss a stop? | **Yes.** A running scene whose enable condition was withdrawn while held stayed flagged as running for the 20 s watched, past its natural end, and stopped once let go and told again. So a hold is applied before a scene starts, never to a running one, and letting go always announces the conditions again. |
| E13 | Does a scene still run on an NPC that is driven elsewhere? | **Yes.** With one NPC handed to the bot, triggering its Talk To in the host's game started the scene, played a line, fired `OnDone` after 3 s and changed mission state. |

Conditions of the E13 run: the mission was not at rest. The player had
knocked out the detective and wore his disguise, and the NPC the scene ran on
was one the host had handed to the bot by itself (the bug below), not one
picked for the test. One scene, one run.

Not run: holding a routine and watching its NPC. The design no longer holds
routines, so the answer would not change it.

**A bug seen on the way.** In the protocol 50 working tree the host handed an
NPC standing next to its own player to the bot, with reason `scene` and the
log line "claimed by the client's story (scene)". The bot has no scenes and
makes no such claim of its own: it mirrors the host's NPC list, flags
included, and so sent the host's own scene back as a client claim. The cause
is general, though. Both games run each story scene on their own clock, the
host read a claim from only one side as "that side should drive", and the copy
that ended later therefore pulled the NPC over for its last seconds. Fixed in
`Session::UpdateSharedNpcs`: once both games' copies of a scene have run, a
claim left over from one of them keeps the NPC where it is. Covered by two
core tests. In a game with the bot far away: the unfixed build handed three
NPCs to the bot for a scene in four minutes; the fixed build none in six, with
15 scene claims arriving and the butler's scene triggered three times. One
run each, and the bot's claims are an echo, not a second game's scenes.

**A clash caused by the test itself.** In the last session the probe forced
the butler's Talk To while the player stood in the foyer conversation with
him. From that instant one of 47's lines restarted 194 times in two minutes,
cut off after a syllable each time, until the mission moved on. Two scenes
wanted the same speakers and the engine did not arbitrate, because the forced
one had skipped the conditions that normally keep it out ("can talk", busy,
"no other Talk To playing"). Two things follow for the design. A scene is
only ever started by its own conditions in the game that runs it, never
forced from outside. And a scene's cast includes the player's own role: a
player is in one conversation at a time.

**Where this leaves the scene half.** A story scene can be kept from starting
in one game and let go again, by a lever that does not depend on what the
scene is: every scene has the same controller. For five scenes in six the
owner is simply the driver of the scene's one NPC; the sixth needs its whole
cast moved to one game first. What is shown is the mechanism, on two scenes,
in one game. Everything about two games is still open.

## Alternatives considered

- **Keep per-prompt tracking, fix the cases.** What both branches do. With
  busy conditions counted, 175 of 183 prompts depend on more than shared
  state, and prompts relate to each other through that state, which a
  per-prompt flag cannot express.
- **Host runs everything, guest views a stream.** Removes dual simulation.
  The guest's game cannot be reduced to a viewer through the hooks we have.
- **Deterministic lockstep.** The engine is not deterministic across machines
  and we do not control its simulation loop.
- **Replicate every pin event.** Protocol 46 and earlier. Events are not
  idempotent, and each game still runs its own copy of the consequence.

## Out of scope

- Whatever native code moves a placed puppet. Suppressing it at the source is
  research of its own.
- Late join in the middle of a scene, more than two players, save games. An
  ownership table and versioned state are what late join would need.
- Reworking kills, bodies and items. They work and stay as they are.
