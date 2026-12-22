# Mission and NPC sync: specification

This is the target. Main's sync is replaced one part at a time; the parts have names,
used throughout this document and in the code:

| Part | Switch (both games, off by default) | Replaces in main | State on `tooling/scene-hold-load`, 2026-12-22 |
|---|---|---|---|
| **Shadow mode** | `[sync] shadow`, the guest's alone | nothing: it compares | Done. Run with the test bot; never between two games |
| **Value sync** (4.6) | `[sync] full` | `Coop_StoryState`, for the values in its catalogue (192 of the 779 main shares in Dartmoor); the others stay on it | Built. Checked on one PC up to protocol 53; the guest's offers (54) in core only |
| **Answered actions** (4.5) | `[sync] acts`, with `full` | `RequestAction`, `Coop_ActionRequest` | Built, checked on one PC |
| **Scenes** (4.2 to 4.4, 4.7, 4.8) | to come | `StorySync`, the story part of `Coop_Pin`, the story inputs of NPC driving | In core, tested and not connected: the scene table and the NPC policy. The rest is not built |
| **Lines** (4.9), then the per-mission ids | to come | story lines on `Coop_Voice`, the ids in `MissionGraph.h` and `SdkWorld.cpp` | Not started |

**What waits for what.** Value sync and answered actions are switched on for players
after a run between two real games ([paired-session.md](paired-session.md)). The
scenes part is not built before the same session has answered E5 (section 11).
Nothing here has run between two games yet; main's earlier story sync has
(protocols 45 and 47).

**In main already:** a puppet's movement order is held and ended at the hand-back
(pull requests 13 and 16); a story NPC keeps its driver between two scenes (17, an
interim rule the scenes part replaces); the experiment tooling (18); the mission scan
keeps a template's wiring when the game leaves some members out (19); a mission story
moves on when the partner's disguise or place completes a step (20).

The evidence is in [sync-evidence.md](sync-evidence.md), cited as E-numbers; numbers
without a write-up there are open checks, defined in section 11. The earlier design
and its census tables are in [sync-design-by-cause.md](sync-design-by-cause.md).

## 1. Goal

Both players see one mission: a story stage changes once and in both games, a
prompt one player used leaves both screens, a line plays once, an NPC is in one
place. The fix is general: no per-mission or per-prompt code.

Not in scope: cutscenes, more than two players, save games.

### 1.1 The game's script, in the terms this document uses

HITMAN 3's missions are made of **bricks**: data files that place entities and
wire them together. A brick's **blueprint** lists its members; when it loads,
its **factory** builds them as live entities. Entities talk through **pins**: an
**output pin** fires and the engine calls the **input pins** wired to it,
synchronously, in the same call. Entities also have **properties** (fields).

- **Values and states.** A value entity (`ValueBool_Basic`, int and float
  values) holds a value and has input pins to set it (`SetTrue`, `SetValue`)
  and output pins that fire when it changes. A **state machine** holds one
  current state among several; each state has `SetTrue` to make it current.
  These are the mission's **state**.
- **Conditions.** An `IBoolCondition` answers true or false from other entities
  (a value, a state, an operator over other conditions, a sensor). Things that
  depend on a condition register as its **listeners** and are told when its
  answer changes; they do not ask again.
- **Sensors** answer per player: a volume trigger (is 47 in this area), a
  disguise check, a look-at or distance trigger.
- **Scenes.** A scene (`ZDramaSituation`) is a small screenplay: roles cast with
  NPCs (and optionally 47, `m_rHeroRole`), acts and lines, and output pins such
  as `OnDone`. Its **controller** (`ZDramaController`) listens to the scene's
  enable and start conditions and starts or stops it. Many scenes are routines
  (a guard's patrol, staff idling); some move the story.
- **Talk To** is an engine template around a scene: a prompt on an NPC that,
  when pressed, sets an activation and lets the scene run. Inside it a
  `ZDramaStateCondition` caches whether the scene has ended for good.
- A condition operation's `ForceUpdateValue` input makes it evaluate again and
  tell its listeners; the mod uses it after writing a field the condition reads.
- A **scene clear** is the game tearing a mission's entities down, at unload or
  restart.
- **NPCs** are actors with an AI that thinks each frame and issues **movement
  orders** (walk a path, stand) to their motion component, which moves the body.

### 1.2 The mod today

Two players each run the full game. One **hosts**; the other is the **guest**.
The mod has two parts:

- **core** (`core/`): game-independent C++: the connection, the reliable and
  unreliable streams, messages (`Protocol.h`), and the session logic
  (`Session`), which decides, for example, who drives each NPC. It talks to the
  game only through the `IGameWorld` interface (`Session.h`), so it is tested
  against a fake world (`core/tests/FakeWorld.h`) with simulated networks.
- **plugin** (`plugin/Src/`): the game side, on the ZHMModSDK. `SdkWorld`
  implements `IGameWorld`; detours on the game's functions watch pins
  (`WorldScript`), conditions (`MissionPresence`) and movement (`ActorMotion`).

NPC sync today: each NPC is driven by one game; in the other it is a
**puppet**, placed every frame from the driver's stream, its AI skipped and its
movement order held. Which game drives an NPC is decided on the host by rank:
**contact** (a player fighting, choking or subduing it), the NPC **chasing** the
guest's 47, an **investigation** it is on, then **proximity**; after a
hand-over an NPC stays with its new driver for 8 s. Mission sync today: both games run the whole script; main
sends mission values as they change, read every 0.1 s, and all of them every 5 s (`Coop_StoryState`), fires a guest's
interactions on the host (`Coop_ActionRequest`), grants Talk To conversations
(`StorySync`), and merges presence at condition answers (`MissionPresence`).
The symptoms that remain come from both games running the same scenes
(section 2). A test channel (`test_control` in `HitmanCoop.ini`) lets scripts
drive the mod; the tools are described in `BUILDING.md`. F2 opens the mod's
in-game status window.

## 2. The model

**Each cause runs in one game. What it signals reaches both games' wiring once.
The host's state is the reference.**

| Thing | Runs in | Why |
|---|---|---|
| A story scene | The game where its conditions hold, granted by the host: the host when both hold it from the host's own play, the guest when only the guest's does or the guest's act or presence set it off on the host | A scene about one player (their 47, their disguise, an NPC seeing them) is only true in that player's game |
| A player's act (an interaction, a Talk To press) | That player's game, granted by the host | It is the only game with that 47 |
| An NPC's mind and body | The game driving it | The NPC reacts to the player near it |
| Shared state (values and states) | Both games' wiring computes it; the host's copy is the reference | One of the two has to be |

What travels:

| What | Direction | Form |
|---|---|---|
| Outputs (what a scene or act signals to the rest of the script) | From the game that ran it | The output pin, in order, once |
| Asks and grants | Guest to host and back | Request and answer |
| State | Host to guest; from the guest, what only its game changed | Every change of every shared key, in order; an offer the host takes or not (4.6) |
| Presence | Both ways | One bit per sensor and player |
| Scene lifecycle (granted, running, done, ended for good) | From the host, and from the runner | Sequenced messages |
| Lines | From the runner | Keyed events |
| NPC stream | From the driver | Unreliable, fenced by `authority` (as today) |

The receiving game never also runs the scene or the act. Its wiring gets the
scene's outputs, so it derives the same consequences itself; the state stream
then finds nearly everything equal and corrects the rest.

**Engineering principles** the rest follows:

- **One writer per decision.** The host decides who runs what and owns the
  reference state; games never negotiate peer to peer.
- **One unbroken stream per run.** Everything reliable goes over one ordered
  stream, so nothing is lost, repeated or out of order within a sync run, and no
  message needs a rule for that. Whatever breaks the stream ends the run; the
  next begins with every value again.
- **Level-triggered asks, fenced grants.** A game states what it currently
  wants; a grant carries a revision, and anything under a stale revision is
  refused.
- **Decisions are pure functions in core**, tested with property tests over
  many seeds with loss, delay and disconnects; the plugin only observes and
  acts.
- **Data-driven, never per mission.** Everything is derived from the bricks'
  wiring by native type: story scenes, keys, casts, sensors.
- **Dark launch.** A shadow mode compares before anything is applied, and the
  behaviour change sits behind a switch both games must have on.
- **Bounded and fail-safe.** Every queue is bounded; a hook that cannot be
  installed turns story sync off rather than half on; the game says so.
- **Observable.** Every decision is counted and logged so acceptance checks
  read numbers, not impressions (section 4.11).

## 3. Terms

- **Story scene**: a placed scene (`ZDramaSituation`) that writes shared state
  through its own outputs, binds 47 (`m_rHeroRole`), or sits in a Talk To.
  Every other scene is a **routine**. (172 of Dartmoor's 474 scenes are story
  scenes; 3,069 of the game's 15,136.)
- **Runner**: the game a story scene is granted to.
- **Hold, let go**: a game's own copy of a scene is held (its controller is not
  told its conditions) or let go. Not to be confused with **SceneRelease**, the
  runner's report that a run has ended.
- **Boundary output**: an output of a story scene, or of a member inside it with
  a wire leading out of the scene. Known from the brick.
- **Act**: a discrete thing a player does that the script hears of, at an
  output pin (an interaction, a Talk To press). A pickup is not an act.
- **Shared key**: a value or state the script reads or writes. **Local key**:
  one whose every writer or every reader is the game's own presentation (audio,
  music, camera, level meters). Classified by native type, not by mission.
- **Entity-internal key**: a value or state inside a placed template of an NPC,
  an item or a prop, worked out by whichever game drives that entity (an NPC's
  AI state, a prop's own timers). Not mission state: NPC driving and the
  entity's own channel cover it, and syncing it would fight the driver. The
  rule (C6, `CatalogueRules::IsValueTemplate`): a state holder is mission state
  if it sits directly in a brick, or inside nothing but value templates placed
  there (`State`, `ValueBool_Basic`, `ValueBool_Timeout`, `ValueInt_StepCount`
  and the like, told by the template's root name; templates that work a value
  out are derived). A **state machine** is one key, the index of its current
  state, and a value the mission scan finds to be one player's own (a hero or
  camera sequence's, the shoe prints, where 47 sits) is no key. Floats are none:
  no condition of a scene or Talk To in any mission refers to one (one drives a
  scene's cooldown through a comparator; the cooldown's bool is a key). Anything
  inside an NPC, an act, a role, a story scene or
  Talk To, a prop, a sensor, or a music or HUD system belongs to that thing. Over
  every mission this keeps 5,085 of the 5,432 values stories read or set
  (sync-evidence.md, C6 and the apply test's corrections).
- **Presence fact**: something a game knows about its own player: in a volume,
  in a disguise, looking at something, within a distance.
- **Key**: how both games name the same entity: the brick's resource id and the
  member path inside it, as main's `SceneKeys.h` builds them.
- **Order**: everything reliable goes over one ordered stream, so what the host
  sends (state, grants, ends, committed releases, its outputs, answers) has one
  order without numbers. The guest's messages that can change a mission
  (`ChangesMission`: script events, items, bodies, who is down, acts) are counted by
  the connection, the same at both ends; the host says how many it has applied.
- **Apply scope**: what runs while the mod itself signals something in a game
  (an applied value, a received output, an accepted act, a merged presence
  output). It carries the origin of what is being applied: the host or the
  guest.
- **Origin** of a game's ask becoming true: the player whose deed raised it.
  The game's own, unless it rose inside an apply scope, in which case it is that
  scope's origin.
- **Sync run**: from a guest's sync start (join, loading into a running
  mission, reconnect) to its end. Main's own epoch counts mission loads; it is
  unchanged. The host's scene table lives for the mission run, across sync runs.
- **Revision**: a scene grant's number, the fencing token for everything sent
  under it. **Lease**: how long a grant stays valid without its runner (section 7).

## 4. Components

### 4.1 Catalogue

- **Story or routine** is decided per placed scene from the brick's blueprint
  when its factory is built (main's `OnBlueprint` detour), before any of its
  entities exist, by the rule in section 3. At a controller's first
  notification the hold looks up its scene: the controller's first scene in
  `m_aDramas` (+0x28, E16c) and that scene's member id.
- The full catalogue is scanned once the mission is up (`SdkWorld`'s mission
  scan and `MissionGraph` walk): every story scene with its controller,
  boundary outputs, cast roles and hero role; every shared and local key; every
  presence sensor. It is checked against `tools/mission-census.py` for the same
  brick.
- Both games exchange a digest per brick (section 5). A brick whose digest differs is
  not synced: its story scenes are let go in both games, which run them as today,
  both logs name the brick, and F2 says how many are left out.
- **State holders** (`CatalogueRules.h`): `ZValueBoolBasic`, `ZValueBool`,
  and `ZHM5ValueEntity_bool` (field `m_bValue`, `m_Value`; not `ZPersistentBool`: what a
  profile keeps between playthroughs is its player's own. No scene or Talk To reads or sets one; whether a
  mission story starts unlocked does, per player, C7),
  `ZValueInt_Basic`, `ZValueInt` and `ZHM5ValueEntity_int32` (`m_nValue`,
  `m_Value`), `ZStateControllerEntity` (which of `m_States` is current), and a
  `ZStateEntity` in no machine (`m_bIsCurrent`). A machine is synced whole or not
  at all. Every other value type works one out or passes one on; floats are left
  out (section 3). Found in Freeform Training and Dartmoor
  with `catalogue types`.
- **Measured in Dartmoor:** 171,301 state holders in 15 bricks; the same keys,
  kinds, types and digests after a restart and after a fresh load from the menu.
  Bricks are named by their key, not their resource id: two scene parts can
  share one.
- **The catalogue holds mission state only** (section 3, C6): the walk descends
  into value templates and nowhere else. Which templates are value templates is
  recorded when their blueprints load. It waits for the mission scan, which knows
  each player's own values. An entity is one key, under its placement.

### 4.2 Scene hold

Every story scene is held in both games from its controller's first
notification, and stays held except while its game is the runner.

- The controllers' listener method (`ZDramaController`, `IBoolConditionListener`
  slot 5) is found by its code and the one table entry that holds it, and
  routed through `SceneHold` at startup (E16b; `SceneHoldCode.h`). In
  production it is installed for every session.
- A held controller's notifications are withheld, the latest value per
  condition kept. A controller whose scene is not yet classified (section 4.1)
  is held and let go at the scan if it is a routine.
- **Letting go** tells the controller the current value of its enable and start
  conditions, read from the conditions themselves (the `tell` the probe uses,
  E30). Replaying the kept calls is the shown alternative (E16, E16b).
- **The runner** lets its copy go at the grant, and holds it again once its run
  has ended and the scene has stopped (a hold placed on a running scene misses
  its stop, E12). Every other game keeps its copy held.
- A scene's teardown is let through: nothing is held from the mod's scene clear
  until the game has deleted the scene's entities, and what was held is
  forgotten then (E16b).
- **Escape.** A held scene can start without a notification when its
  conditions already hold as its controller comes alive (2 of 109 on Dartmoor,
  E16b; holding the controller's decision does not prevent it, E16c). Each game
  checks its held story scenes' `m_bIsRunning` once a second, and once more
  right before it first writes a copy's lifecycle (4.3); copies whose lifecycle
  it writes itself are skipped after that. A start hook instead of the field is
  check C3.
  - A game that finds an escape reports it to the host and keeps the copy's
    outputs queued, not signalled, until the host has decided.
  - The host decides once per escape, by the first rule that applies:
    1. the scene's `Start` pin is wired from a story scene whose record is
       Running or Ending under the revision the reporting game last knew of
       it: that scene's runner (a follow-on; check C5). The report names those
       revisions, so a start that reaches the other game late is not adopted
       under a later run of its source;
    2. the record is Idle and its copy escaped in a game the grant rule, with
       rules 4 and 5, would pick: that game;
    3. otherwise no game.
  - A chosen game becomes the runner: the record goes to Running (`SceneGrant`
    as if granted, the edge used) and the copy's queued outputs are sent. In
    every other game the copy is stopped by telling its controller its enable
    condition is false (E18 checks that this ends a story scene), its queued
    outputs are dropped, and what it wrote is a prediction the state stream
    corrects. In the guest's game that has to be said to the stream, or the guest offers it as its own (4.6).
- **A scene that ran elsewhere.** One authored to end for good gets
  `m_bIsTerminated` written on the held copy, which then does not start when
  let go (E17). A repeatable one stays held.
- If the method is not found, or its entry cannot be written, story sync is off
  for the session and the game says so.

### 4.3 Scene table (host)

One record per story scene per mission run, owned by the host in core; the
guest keeps a copy from the sequenced stream. When a scene runs is decided only
on the host, from two levels, so no edge is ever compared across the two
games.

**Asks are levels.** A game's ask for a held scene is true while the scene's
enable and start conditions are true in that game, read from the conditions
themselves as letting go reads them (a scene with no condition list counts as
true). Each game reports its ask when it changes, with the origin of a rise.

- **H**, the host's ask, comes from the host's own copy.
- **G**, the guest's ask. The guest sends the values of the shared keys the
  scene's conditions read with its rise, and again whenever they change while
  it asks. G **becomes true** on the host the first time those values equal the
  host's (floats within their rate-limit tolerance), so a guest asking on a
  prediction the host does not share is not counted. From then on only the
  guest's withdraw makes G false; later changes of the host's values do not.
  While the guest is absent (from the host's lease running out, section 7,
  until its next sync start) G keeps its last value but is never granted to:
  a lost connection is not a withdraw, and a reconnect is not a rise. G ends
  when the guest withdraws after coming back, or when it is gone for good.

**A scene runs once per rise of `H or G`**, as the host sees it:

- When `H or G` rises, the record's **edge** is set pending. Whenever `H or G`
  is false, a pending edge is dropped, as the engine would drop a start whose
  conditions went false; nothing is granted while neither game asks.
- A pending edge is used up only by a run that **started**. A grant that lapses
  before its copy started, or a run the host ends (below), leaves it pending,
  and the scene is granted again by the same rule.
- A run that ended by itself uses its edge: the scene runs again only after
  `H or G` falls and rises again. A guest whose ask becomes true by applying the
  host's state therefore raises nothing while `H` is true, and a guest joining
  a running mission raises nothing for a scene the host has run.

**Who runs it (the grant rule).** The host applies it once per tick, after
collecting both games' asks and its own state changes; a rise of G alone waits
one tick, so an H that rises in the same or next tick wins. For a pending edge:

1. If only **G** is true, the guest runs it.
2. If **H** rose with origin guest (inside an apply scope of the guest's act or
   presence), the guest runs it if G is true within 1 s; otherwise the host.
3. Otherwise the host runs it (decision D1). So a scene about one player runs in
   that player's game, and a scene that shared state alone sets off runs on the
   host.
4. **One game per NPC.** While a story scene is Granted, Running or Ending,
   another story scene that needs one of its NPCs is granted only to the same
   game, and only while that game asks; otherwise it waits. Where its NPCs are
   in scenes of both games, it waits until one of those is done. Nothing is
   preempted. A scene is not granted at all while one of its cast is in contact
   with, or chasing, the other game's player; it waits. A scene whose cast
   cannot be known from the brick (below) runs only on the host, where the
   engine arbitrates between the host's scenes as it always did.
5. **One Talk To at a time** across both games (decision D2): a scene in a Talk
   To is not granted while another Talk To's record is Granted, Running or
   Ending. Talk To is an engine template, not a mission.

An ask that rises after the apply scope has closed (a delayed trigger, a
timeout) keeps the scope's origin only as check C2 provides.

**Cast.** A scene's cast is taken from the catalogue: each role's NPC is placed
in the brick, or comes from a provider that can bring only one NPC (in
Dartmoor 434 of 474 scenes; E9). Roles a provider fills from several NPCs, or
that cannot be resolved from the brick, make the cast unknown, and rule 4 puts
such a scene on the host.

**Lifecycle** is answered from the table in the game that is not the runner:
from the grant, it writes `m_bIsRunning` on its held copy and signals
`ForceUpdateValue` on each operation that reads the scene directly; at the end,
or when a grant lapses, it writes it back. "Ended for good" is written into the
`ZDramaStateCondition`'s value the same way. Shown on one scene and one prompt
(E21); over a whole run on a held copy it is check E21b. The runner's own copy
is left to the engine. The game that last ran a scene keeps reporting its
lifecycle after the run, by polling its own copy, because a wired `Reset`
passes no hook. Pins wired into a held copy arrive in both games, from wiring
both run or from a boundary output sent (4.4), and act on it natively. A `Start`
pin starts a scene past its controller, so in the game that does not run the
source scene it is an escape, stopped as in 4.2.

Record states and transitions:

| From | Event | To | Action |
|---|---|---|---|
| Idle, edge pending | the grant rule picks a runner | Granted(runner, rev+1) | `SceneGrant` sequenced; the other game mirrors "running" |
| Idle | an escape found in a game that should run it (4.2) | Running(that game, rev+1) | `SceneGrant` sequenced as if granted; the edge is used |
| Granted | the runner's copy starts (after D3's wait) | Running | `SceneLifecycle(running)` from the runner; the edge is used |
| Granted | the runner reports its copy has not started 2 s after it was let go, or it withdraws | Idle, edge still pending if `H or G` | the runner holds its copy again; `SceneEnd`; the other game writes its mirror back. The edge stays pending but is granted again only after something that could let the copy start has changed (a cast NPC's driver, life, consciousness, contact, chase or investigation, or the asks) or 30 s have passed; repeated lapses are logged |
| Granted, Running, Ending | `SceneRelease(rev, done)`: the copy stopped by itself, also when a `SceneEnd` was on its way | Idle (ended for good if authored so) | the host commits the outputs, then the release; lifecycle "done"; the run counts |
| Granted, Running | a cast NPC leaves the runner (contact, chase, knock-out, death) | Ending(rev) | `SceneEnd(rev)` sequenced; the runner tells its controller enable false (E18), waits for the scene to stop, then sends `SceneRelease(rev, stopped)` |
| Ending | `SceneRelease(rev, stopped)` | Idle, interrupted, edge pending again | committed outputs kept for the next run's swallowing |
| Granted, Running | `SceneRelease(rev, lease lost)`: the runner's lease ran out on its side (section 7) | Idle, interrupted, edge pending again | as for Ending |
| Running, Ending | the runner reports its copy did not start or is not running (an adopted escape it no longer has, a lapse crossing a `SceneEnd`) | Idle, interrupted, edge pending again | as for Ending |
| Granted, Running, Ending | the host's lease on the runner runs out | Idle, interrupted if it started, edge pending again | section 7 |

The runner answers every `SceneEnd` with a `SceneRelease`, also when its copy
is already held (the grant never reached it, or the copy lapsed or finished
first); the host ignores a release under a revision that is no longer current.
A rise of `H or G` during a run is a new edge: the scene runs once more after
it.

**Interrupted runs.** A run the host ended does not count: its edge is pending
again, and it is granted again by the same rule once the asks allow it (the
contact or chase over). Outputs the interrupted run had committed are swallowed
when the next run signals them again, in both games (check E18b), so their
consequences do not repeat.

### 4.4 Outputs

While a scene runs, each boundary output it signals is queued in the output-pin
hook before the game's function runs, and sent with the sender's sequence
number and the scene's revision. The other game signals the same output on its
held copy; the engine delivers it to whatever is wired. Any output a held copy
sends that the mod did not signal is swallowed.

- The host accepts a runner's outputs under a revision until it has committed
  that revision's `SceneRelease`, even after it sent `SceneEnd`: the runner's
  own wiring has already run them. Outputs, values and releases under a
  revision the host has committed, or whose lease ran out on the host, are
  refused (I6). The host still acknowledges their message numbers, so the
  stream and repair correct what they changed in the guest's game (4.6).
- An inner member's output with a wire out of the scene is sent the same way.
  If signalling it on a held copy disturbs that copy (E33), the key the wire
  writes is sent as a value under the grant instead (`RunnerValue`).
- In the receiving game, everything the mod signals runs inside the apply scope,
  which the output hook sees, so nothing is held or sent again. This replaces
  `ReplayScope` and its 1000 ms echo window.
- Generalises main's `Coop_Pin` and its firing of a guest's Talk To end on the
  host, to every boundary output in both directions.

### 4.5 Acts

1. The guest's output-pin hook holds the act's output and sends
   `Request{id, key, pin, value}`.
2. The host performs requests in order, if its game can: the key is known there. An act
   whose every effect is so there already (the host's player was first, or its game reached
   the same milestone) is answered that way and runs in neither game. Meant, and not built: the entity's own enabling condition (the
   interaction's, or the Talk To prompt's) still holds; where to ask it is part of
   check E29. An act its game cannot perform yet (another one is still running)
   waits up to 10 s, and the ones behind it wait too. The host answers every request
   once: done, so already, impossible or busy. The guest has at most 8 requests without an
   answer (I9); an act beyond that is not asked, and the host keeps no more than that.
3. On accept the host signals the output on its copy inside an apply scope whose
   origin is the guest, so a scene it sets off is the guest's (4.3 rule 2). The
   guest signals its held output inside its own apply scope. Each wiring runs
   once.
4. On any other verdict (impossible, busy, too many waiting, or the run ended first)
   the guest drops the act; nothing ran. The player is told which, every time, and an act
   that waits longer than 1.5 s says so. "So already" is no failure and is told as such. A
   milestone is never held, so its player is told nothing: one the host refused counts as
   not reached and can be asked for again; one it could not take yet (busy, too many, the
   run ended) is asked for again after 5 s, also where its value has been put back to the
   host's meanwhile: done there, it comes back with the host's values. A player who
   leaves the mission is told nothing.
5. The host's own act is not asked: its output is sent to the guest ahead of the
   state it causes, and the guest signals it.
Generalises main's `RequestAction` / `Coop_ActionRequest`, which has no request
id, no answer and a list of twelve pin names. Built (`MissionSync`) behind `[sync] acts`
with `[sync] full`: rules 1 to 4, for the interactions main already holds at
the guest. The host's own acts (rule 5) still travel main's way. Where to hold an interaction (the
native action's output or its wrapper's) is check E29.

### 4.6 State stream

- **Capture (host):** at the output a key sends when it changes, with a
  per-frame poll as the backstop (E14). Bools, state machines (an index) and int
  values with a `SetValue` input (E22). Plain counters (`ZValueInt`, no pins) by
  polling, and written by their field on the guest (E22). Today `MissionSync`
  only polls, every 0.1 s as main's sharing does: a value that changes and returns in
  between is not sent.
- **Send:** values, never operations: what changed since the last message, with how
  many of the guest's messages the host had applied when it read them. A run begins with every value (the snapshot), as fast as the connection
  takes it; what changes meanwhile goes after its last part, so no older value
  follows a newer one.
- **Apply (guest):** if the key already has that value, nothing; otherwise
  signal its native absolute input (or write the field; a machine through its
  state's `SetCurrent`) inside the apply scope, origin the host, and read back.
  What the game holds then is believed, whether it took the value or not, and so
  is what the value's wiring changed. A key this game has left alone takes the host's
  value at once. A key that changed here (the output of an act or a scene, a timer, an
  NPC trigger, the wiring of any of them) takes a host value only once the host has
  applied every message the guest had sent that can change a mission, since any of them
  may be its cause or
  change it again on the host; so does one that still differs from an earlier change.
  A change undone at once is still a change. A host value that arrived meanwhile is
  applied as soon as the host has caught up, unless the key waits for an offer (below).
  Applied means carried out: while the host's game is still working on one (an
  item or a body the guest put down has no place there yet, someone the guest killed has not been activated
  there), it does not say so, for at most 10 s. What the guest has noticed and will only tell later
  (a takedown until it lets go, a death until it is sure of it) counts as not applied either,
  since its script can note the death before that. The guest reads its own values before it
  takes the host's, so a change it had not seen yet counts too. This is client-side
  prediction. Waiting per key instead
  is not possible: the guest does not know which keys the host's wiring will
  change for a message.
- **Offer (guest):** what the guest's own game changed and no message told of (its copy of a
  scene is ahead, an act of an NPC it drives, something only its 47 saw or holds) stays until it has
  come to rest for six checkpoints (3 s), in which the host's game can come to it by itself. If the
  host has not, the guest offers the value, with the host's as the base. The host takes it if it
  still holds the base, through the value's own input, so its wiring runs
  there as it did here; otherwise its own value stands. There is no answer: an offer is one of
  the messages that can change a mission, so the host's values and the next checkpoint say
  what became of it. Never offered, so that the host's value stands after the moment, are:
  - a key the host's game has moved by itself in the last 30 s, and every key in the first 30 s of a run:
    both games may be doing the same thing, this one a little behind, and the story must neither go
    back nor take the same step twice;
  - a key something steps from what it holds: every plain number, and a flag or machine with a wire to
    `Toggle`, `NextState` or `PreviousState`, also through the proxy that stands for it (77 flags and 109
    machines over every mission, 52 of these only through a proxy). Each game takes that step
    itself. If a flag that is offered steps it, the host's wiring does so once the flag is taken, so what is
    stepped waits until nothing else is on offer, for at most 10 s;
  - a key that never comes to rest for 10 s while the host's does not move.

  What applying the host's values changed here, by their wiring, is no change of the guest's own: the
  host has done that itself (I8). It is repaired at once, and so is a key the host did not take; after
  three repairs that did not hold it is contested (below), and offered no more until it has settled.
- **Repair (guest):** the host sends a **checkpoint** every 0.5 s: how many of the
  guest's messages it has applied, sent after that
  tick's values, so its acknowledgement covers everything applying those
  messages changed. A key that differs from the host's copy at two checkpoints
  in a row, and is not waiting for an offer or its outcome, is repaired once with the host's value, once the host has applied
  every guest message that can change state. With the scenes part (not built), keys
  written by the boundary outputs of a scene the guest is running are compared
  after its run; nothing else is exempt, so a wrong key behind an open ask is
  repaired too. A key still different after three repairs is **contested**: tried again
  only after 10 s, then 20, 40 and every 60 s, because most story values change once on
  the host and what kept the guest from taking one may be over. A new value of the host's
  starts afresh. The guest's log names it, F2 counts it. Its
  repairs are also forgotten once it has stayed equal for 20 checkpoints (10 s):
  equal
  once is not settled, the guest's own logic may take it back every second, and
  each repair fires the key's wiring.

### 4.7 Presence

A sensor's own answer is never altered: a scene reading it sees its own game's
player only, which is what keeps asks and origins right. Where a sensor's
**outputs** are wired to something, both games make them behave as one sensor
for "either player": each game publishes its own bit when its sensor's output
fires, and in each game the output hook applies:

| Own bit | Other's bit | Then |
|---|---|---|
| rises | false | the native "entered" passes |
| rises | true | the native "entered" is swallowed: "either" was already true |
| false | rises | the mod signals "entered" on its copy, origin the other player |
| falls | true | the native "left" is swallowed: "either" is still true |
| true | falls | nothing |
| false | falls | the mod signals "left" on its copy |
| falls | false | the native "left" passes |

A sensor wired one way only (sets and never clears) needs only the rising rows.
Signalling a sensor's output by hand works (E21). Replaces main's merge at the
answer (`MissionPresence` hooking the getter of every Talk To's and every hero
scene's enable condition). **Mission story steps should answer for
either player**, as main has it: a step is about the team, not about who runs a
scene. Main merges in the condition itself, so every reader sees it, and some
conditions are read by a step and a scene both ("47 wearing fight gear"
completes "Disguise as Quinn" and lets a guard step aside). Before scenes are
granted by their asks, the merge has to be the step's alone, or those conditions
listed (C7).

### 4.8 NPC driving

- One game drives each NPC, chosen by a pure policy function in core. Its one
  story input is **`sceneOwner(npc)`**: the runner of a story scene with that
  NPC, from grant to the end of the run. Rank: contact, guest chase,
  `sceneOwner`, investigation, hold, `talkTarget` (an NPC with a story Talk To
  prompt within 8 m of a player stays with that player's game), proximity.
  Done: `npcs::ChooseNpcOwner` (`core/include/coop/NpcPolicy.h`), tested rank
  by rank; the session gathers the facts and calls it. Until the scenes part its story
  input is worked out from main's signals (the Talk To grant, the two games'
  story talks, scene flags and claims, and the rule that a scene which has run
  in both games keeps its driver); then it is the scene table's runner, and the
  function does not change.
- Contact or a chase that takes a cast NPC from the runner ends the grant
  (4.3). Rule 4 does not grant the scene again while that contact or chase
  lasts, so this cannot loop.
- It replaces the story inputs on main: `StoryTalkOwner`, `NpcFlag_StoryScene`,
  the story claim kinds of `NpcClaim` (`NpcClaim_StoryScene`,
  `NpcClaim_StoryTalk`; `NpcClaim_Contact` stays), and the interim
  scene-episode rule.
- The hold time after a hand-over restarts when a scene ends.
- **In main:** a puppet's AI is skipped and its movement order is held; at the
  hand-back the held order is ended so its AI orders afresh (E35 to E38).
- The game that does not run an NPC's story scene stops that NPC's routines
  (telling their controllers they are disabled, E30) and holds them while the
  scene runs elsewhere, so their next notification does not restart them; it
  lets them go when the scene ends. The routine's acts and lines then do not run
  next to the scene.

### 4.9 Presentation

- A story scene's line is an event from its runner, keyed `(line, speaker,
  revision, run)`. The other game plays it on the puppet as audio, subtitle and
  lip-sync only, with its output pins swallowed (E20). Repeats are dropped by
  key, not by time.
- Narration and cues wired to state or to an output are not sent: they play when
  the output is signalled or the state applied.
- The six voice timing constants in `WorldScript.cpp` go with keyed lines; the
  three duplicate and echo windows go with the apply scope.

### 4.10 Core–plugin interface

Core decides; the plugin observes and acts. The interface `IMissionWorld`
(`core/include/coop/MissionWorld.h`, beside `IGameWorld`, implemented by `SdkWorld`)
carries everything; core polls it once per tick.

Built, for the value sync and the answered actions: `MissionCatalogue` (every key and
a digest per brick), `ReadMissionValues`, `ApplyMissionValue` (with what the game
holds afterwards), `MissionSyncTakes` (what main's channels leave alone), `TakeActs`
and `ResolveAct` (guest), `PerformAct` (host). The tables below are what the whole
design needs; names not in the header are plans.

| Plugin to core (collected each tick) | Meaning |
|---|---|
| `ListStoryScenes` | the catalogue's story scenes: key, cast or unknown, binds 47, in a Talk To, authored to end for good, the shared keys its conditions read, its boundary outputs |
| `ListKeys`, `BrickDigests` | shared and local keys; a digest per brick |
| `CollectSceneEvents` | per held scene: its ask became true or false (with the origin of a rise), the runner's copy started or stopped, an escape found |
| `CollectOutputs` | boundary outputs this game's runner copies signalled; acts held (guest) or fired (host); each with its key and pin |
| `CollectStateChanges` (host) | shared keys that changed, with their new value |
| `CollectPresence` | this game's sensor bits |
| `CollectLines` | lines started or stopped by this game's runner copies |

| Core to plugin (commands) | Meaning |
|---|---|
| `HoldScene(key)`, `LetGoScene(key)` | hold a scene's copy, or let it go by telling its conditions' current values |
| `StopScene(key)` | tell its controller enable is false |
| `MarkEnded(key)` | write `m_bIsTerminated` on a held copy |
| `MirrorLifecycle(key, state)` | write and push the lifecycle on a held copy |
| `SignalOutput(key, pin, value, origin)` | signal an output on this game's copy inside the apply scope |
| `ApplyValue(key, value) -> read back`, `ReadValue(key)` | apply a shared key inside the apply scope; read one for repair |
| `ReleaseAct(seq)`, `DropAct(seq)` | let a held act's output go, or drop it |
| `SwallowOutputs(key, pins)` | swallow these outputs of a run (an interrupted run's repeats) |
| `PlayLine(line, speaker, start)` | play or stop a line on a puppet, outputs swallowed |
| `SetRoutineDisabled(npc, disabled)` | stop and hold an NPC's routines, or let them go |
| `SetPartnerPresence(sensor, bit)` | the other player's bit, for the merge in 4.7 |

**Decision snapshot.** The plugin's hooks decide inside the game's call (hold
a notification, swallow an output, hold an act, the apply scope's origin), but
core runs once a tick. Core therefore publishes, each tick, an immutable
snapshot of those decisions (held scenes, outputs to swallow, the act policy,
the partner's presence bits) that the hooks read without waiting; what the
hooks saw is reported back in the next tick's collections.

**Test world.** `FakeWorld` gets a small script model: keys; conditions as
boolean expressions over keys and each player's presence facts; scenes with
conditions, a cast and outputs that set keys; acts that set keys; timers. Both
fakes run the same model, which is the oracle for I4 and I10. `SceneTable` is
also checked exhaustively: every interleaving of two peers' events up to a
fixed depth, as a model checker would, since two peers keep the state space
small. The events include message loss in either direction, stalls of either
game, lease expiry and reconnect, so the edge cases of section 7 are checked
mechanically, not only by reading.

What these checks cover today, and what they found, is in sync-evidence.md ("What the
core checks cover").

**Core modules,** each pure and unit-tested: `SceneTable` (records, asks, grant rule,
transitions), `StateStream` (the host's sending, the guest's applying, checkpoints,
repair), `Catalogue` (digests and which bricks
match), `NpcPolicy` (`ChooseNpcOwner`), and `MissionSync`, which owns a sync run: its
messages, what both games' switches allow, the guest's acts, and the modules above. It
drives the stream; the scene table and presence are not connected yet.

### 4.11 Observability

Each game counts, per mission and in the F2 window, and logs at Info: asks,
grants by rule, escapes, interrupted runs, outputs sent, received and
refused, requests accepted and rejected, state changes sent and applied,
repairs, contested keys (with what last wrote each), and digests that
differ. The test channel's status adds the same counters, so the acceptance
checks in section 11 read numbers. Built for the value sync and the acts: the guest's
log counts values every ten seconds and names each that stays different for 2 s, and
its end; the host's log says what became of each act and why, and of each value the guest offered; F2 says whether mission
sync is on, and if not, why.

## 5. Protocol

The protocol number (`kProtocolVersion`) is 47 in main and 54 on this branch; every
change of a message raises it, and games of different numbers do not connect, as today.
Everything except the NPC stream travels on the one reliable ordered stream.
Every message carries the mission's epoch. The messages are in `core/include/coop/Protocol.h`;
those marked * are not built.

**How a sync run begins.** The guest speaks first: the number of its run, what it has
switched on, and its catalogue's digests if that is anything. The host answers with the
same run number and its own switches, and its digests if there is something to sync.
Both now know what the run does. With nothing to do, neither game has read its mission.
The run number is the guest's because the guest is who comes and goes: a new number
within a mission makes the host start over with it, and an answer to a run the guest
has left is recognised.

| Message | Direction | Fields |
|---|---|---|
| CatalogueDigest | guest to host, then back | the guest's run, the sender's switches; per brick: id, digest |
| State | host to guest | (key, value) pairs, how many guest messages the host has applied; whether it is a part of the snapshot, or its last (with the scene table* and presence bits*) |
| Checkpoint | host to guest | how many guest messages the host has applied |
| Offer | guest to host | (key, value, base) triples: what only the guest's game changed (4.6) |
| Output* | runner to the other | scene or act key, pin, value; the revision for a scene, none for an act |
| Request / Answer | guest to host, and back | id, key, pin, value / id, the verdict: done, so already, impossible or busy |
| SceneAsk / SceneWithdraw* | guest to host | scene key; the origin of a rise; values of the keys its conditions read; for a withdraw, whether the grant lapsed |
| RunnerValue* | runner to the other | scene key, revision, key, value (4.4) |
| SceneGrant / SceneEnd* | host to guest | scene key, revision, runner |
| SceneLifecycle* | runner to host, then sequenced to the guest | scene key, revision, running, done or ended for good; also from polling after a run |
| SceneRelease* | runner to host, then sequenced | scene key, revision, why: done (stopped by itself), stopped (on a `SceneEnd`), lease lost |
| SceneEscape* | either game to host | scene key; for each scene wired to its `Start` pin, the revision the reporter last knew |
| Heartbeat* | guest to host | nothing; sent every 0.5 s and counted like the guest's others, for the leases (section 7) |
| Presence* | both | sensor key, player, value |
| Line* | runner to the other | line key, speaker, revision, run, start or stop |
| NPC stream | driver to the other | authority, transform, pose (unreliable, as today) |

## 6. Invariants

Property tests in core check these after every step, over many seeds with loss,
delay and cuts, with the failing seed printed.

- I1. Within a run nothing reliable is lost, repeated or out of order, and both games
  count the same guest messages.
- I2. Every act of the guest's ends once, with a verdict: the host's, or that it was
  not asked, or that the run ended first.
- I3. An accepted act's output is signalled once in each game, on the host first. One
  the host refused does not run in either.
- I4. A story scene runs in at most one game at a time, and at most once per
  rise of `H or G` on the host; a run the host interrupted is continued by the
  next run, whose repeated outputs are swallowed.
- I5. An NPC's story scenes run in one game at a time.
- I6. An output under a revision whose release the host has committed, or
  whose lease ran out, is refused; a line likewise.
- I7. A release is committed after every output of its run.
- I8. A value the guest applied is never sent or asked as something new.
- I9. Every queue is bounded; exceeding a bound ends the run or the connection, or is
  told to the player, never a silent drop.
- I10. Once play stops, every shared key that is not contested is equal within
  three checkpoints; one the guest's game changed alone has its moment first, and the round an offer takes, and a contested one at its next try, if the guest's game takes it.

## 7. Failure handling

| Event | What happens |
|---|---|
| Sync start (join, a guest loading into a running mission, reconnect) | A new sync run; sequences restart. The guest's game holds from load. On a reconnect the guest first sends the outputs it queued, numbered in the new run with their revisions; the host commits those it still accepts (4.4) and refuses the rest. Then the catalogue digest, the snapshot (applied under 4.6's acknowledgement rule) with the scene table, and the stream. Then the guest sends its presence bits and asks. The host's own grants stay; a grant to the guest stays only if its lease has not run out on either side. |
| The two games' sync switches differ | The part is off for the run, both players are told once and F2 says why; main's channel for it runs. |
| The reliable stream breaks, or its queue overflows | The connection ends, as today, and with it the run: acts without an answer end with that verdict, and main's channels take over. Reconnected, a new run begins. |
| Messages stop arriving, in either direction | Grants to the guest are **leases**, renewed by the guest's numbered messages, of which `Heartbeat` goes out every 0.5 s; the host's `Checkpoint` acknowledges them at least every 0.5 s. On the host a lease runs out 10 s after it last **received** a message from the guest. On the guest it runs out 8 s after it **sent** the last of its messages that the host has acknowledged (every `State` and `Checkpoint` names the last guest message applied). A message is received after it was sent, so the guest's lease runs out first whichever direction is lost and whichever game stalls; each side measures on its own monotonic clock. The guest checks its leases every frame before the game's scenes update, so a game coming out of a hitch stops its copy before it runs on. Holds stay meanwhile, and a runner copy queues its outputs (bounded). |
| The guest's lease runs out | It stops its copy (enable false, as for an escape), holds it again, keeps its queued outputs, and sends `SceneRelease(rev, lease lost)` after them; the record goes Idle with its edge pending (4.3), also when the host's lease never ran out. |
| The host's lease runs out | The run is interrupted if it started, and its edge is pending again; nothing is granted to the guest until its next sync start, and its asks keep their last value (4.3). A guest copy still running at its reconnect is stopped at the snapshot if the table no longer names it the runner. |
| The host is lost: the guest gives up reconnecting | Decision D4. |
| The guest is gone for good (the host stops waiting for it) | Its asks end on the host; scenes only it asked for are no longer owed. |
| A hook cannot be installed or validated | Story sync is off for the session, and the game says so. Main's NPC sync stays. |
| A held scene starts anyway (escape) | Section 4.2. |

## 8. Decisions

Each is decided for the first build, with what reverses it.

| # | Question | Decision | Why | Revisit if |
|---|---|---|---|---|
| D1 | Both games ask, and the host's rise is its own | The host runs the scene | Simplest tie-break; a guest act or presence that set it off makes it the guest's instead (4.3 rule 2) | Paired runs show many scenes the guest's player set off running on the host |
| D2 | Two Talk Tos at once in different games | One at a time across both games, enforced at the grant (4.3 rule 5) | The Talk To template's "any Talk To playing" value is shared state; the game was authored for one | Main allows two with different NPCs, so this takes something away: settle it before the scene part ships. If players find it limiting, that value is classed local |
| D3 | Does a granted scene wait for its cast | Yes, bounded: the runner lets its copy go once it drives every resolved NPC of the cast, or after 1.0 s | Starting on a puppet risks two authorities over one NPC for a moment; an unbounded wait risks a stuck story | E27: the scene waits by itself, so the bound is about looks only; E7 sets it |
| D4 | The host is lost | Holds stay, story sync ends, the game says so | Letting go risks re-running scenes that already ran | The let-go procedure (E17's two levers) passes a solo run with the bot as host |
| D5 | Port protocol 50's NPC hand-over handshake and stability gate | No | Main's `authority` fence and the order hold cover the drift that was found (E34 to E38) | A paired run shows hand-over glitches the order hold does not cover |
| D6 | Which mission story is tracked | One for both, as main does: either player's change, the last in the host's order. A choice like an act (4.5) that the host orders, applied in both games through the mission story template's own `SetTracked` input, never its inner flags | Tracking only drives guidance (marker, objective text, sounds, music, the "story completed" line); nothing in the story reads it, so this is about the players, not about consistency. One shared target steers both toward one story | Players want to follow different stories; then tracking is a local key |
| D7 | What becomes of a value only the guest's game changed | The guest offers it, and the host takes it unless its own has changed since (4.6; decided 2026-12-22). Until then nothing sent it, and it was taken back within a second | With both games running every scene, the guest's story was set back whenever it was ahead, in the only game that ran an NPC, and for what only its 47 found. One rule covers all three, without lists of what may be sent | Paired runs show the guest's game leading the host's story astray; then only values whose cause is the guest's (its player, an NPC it drives) are offered |

## 9. Known gaps

- **The wrong 47 may speak** in a scene that binds 47 and whose rise came from
  shared state alone: it runs on the host, so the host's 47 speaks even when the
  guest's earlier deed set the state (78 placed scenes game-wide). State is
  right; the speaker may not be.
- **What the guest offers can be wrong.** The host cannot tell what caused a change:
  - A guest's copy of a scene that ends more than 30 s after the host's (a guest that joined late, an NPC that
    was elsewhere) can set a value the host has long left, and it is offered as news. A repair can start such
    a copy too: a flag of the guest's put back to the host's starts what waits for it, minutes after the
    host's game did.
  - A guest's copy ahead by more than one stage of a scene, and by more than 3 s, can give the host a later
    stage; the host's own scene then sets the earlier one again before it catches up.
  - A value both players' senses write (each has looked at it, each wears it) follows the last change, so
    one player's "no longer" clears it for both. The presence part (4.7) merges those properly.
  - Within one message delay a value can go away from the base and back; the offer is then taken as if nothing had been.
  - A machine told "next state" by something outside its brick does not show as stepped, and can move
    twice on the host where the guest is more than 3 s ahead or 30 s behind.
  - A connection lost between a guest's change and its end (it stepped into an area, the host took that, and it
    left while away) leaves the first half in both games until something writes the value again.
- **A key both games keep moving** by themselves every few seconds stays as each has it, and is not named in the
  log. A stepped one is put right after 10 s.
- **What only the guest's game counted** is lost, unless a flag that counts it is offered: a number is the host's.
- **An NPC's machine right after a hand-over.** Where the host's game moved it in the last 30 s, the guest's steps
  are set back after 3 to 10 s, until 30 s have passed. One that is stepped is always set back.
- **Writes by acts inside routines** (without `[sync] full`; with it they are offered, 4.6): both games run them and the host's value
  wins; where the guest drives the NPC and the host's copy does not complete the
  act on a puppet, the write is lost (check E24).
- **Plain counters** announce nothing (E22): compared by polling only.
- **Free-running and random timers** fire in both games on their own clocks;
  contested keys are the answer for now. So do numbers worked out from where
  something is at the moment. In Miami those were all that kept differing: smoke,
  a mechanic's idle, a background talk, "NoMovementOnX" (sync-evidence.md).
- **Kills, bodies, items and doors** keep their own channels. An NPC knocked out
  in one game and killed in the other is marked dead without the engine's kill.
- **Escaped scenes** run briefly in the guest before they are stopped; what they
  wrote is corrected (4.2), a line they started is not.
- **A wrong prediction's side effects stay**: a line of narration, an objective
  event (check E31).
- **A snapshot at a late join** applies values through their inputs, so
  narration wired to them plays once (E1).
- **A scene the guest was running when it lost the connection** is interrupted
  and runs again later; whatever the guest's copy did after the loss stays in
  its game until repaired.
- **A scene with an unknown cast runs on the host** even when the guest's player
  set it off (4.3 rule 4).
- **Two players at one interaction.** The host performs a guest's act without asking
  whether the interaction is still usable there (4.5, rule 2). Both pressing at once
  is caught: what it sets is so already, or the host's game has just done the same, and the
  guest is told that. If the host's player finished the
  same one-time interaction a moment earlier and the script has moved on since, the
  act sets its state again. Main has the same gap.
- **An act the host accepted whose answer never arrived** before a new sync run
  ran on the host only; the guest drops its held act with a notice.
- **A scene started through a `Start` wire** starts briefly in the game that
  does not run its source before it is stopped (C5).
- **Two deeds within one message delay.** When one player's conditions end and
  the other's begin within one message delay, the host cannot tell which came
  first: a guest's ask that arrives just after the host's fell is a new rise,
  and the scene may run twice; a guest's withdraw that arrives just after the
  host's rise hides it, and the host's period gets no run of its own. The same
  holds for the whole time the guest is away. If paired runs show it, the
  host's own fall can take effect only once the guest has acknowledged it.
- **NPC routine state machines a story scene advances** (through a
  state-control proxy: "Alexa's loop", "Patrick's keys"; 232 in 26 bricks).
  A machine placed in the brick itself is a key now ("Primary loop"); whether
  every proxy's machine is one is not checked. Repair cannot hold a machine a
  running scene advances: that needs the scene held.
- **The figures are Dartmoor's.** Cast rates, escape counts and which pins are
  wired into scenes were measured there; check C4 measures every mission.
- **Mission stories follow only as far as main's presence takes them.** A story
  is a chain of conditions each game works out (sync-evidence.md, C7). Main
  answers a step's conditions for either player, except items, menus and what is
  behind an inverted condition. It tells no listener when such an answer changes:
  only a volume wired to a value, and where a player sits, are signalled. Telling
  the step's own condition is enough (sync-evidence.md), which main does since pull
  request 20: what came true is told before what ended, and a lost partner takes no
  completed step back. A story revealed in one player's profile starts unlocked for
  that player only. Check C7.
- **What replaces main's objectives, breadcrumbs, camera scans, ambient lines and
  narration is not said here.** Until it is, main's channels for them stay.

## 10. What changes in the code

Protocol 50's story code (`worktree/story-npc-authority`) is a reference, not merged.

| Today in main | Becomes |
|---|---|
| `StorySync` (Talk To grant with a revision), `Coop_TalkRequest`, `Coop_TalkState` | The scene table (core) and its messages |
| `Coop_StoryState` (mission values: changes as sampled, plus a full set every 5 s) | The state stream |
| `Coop_Pin` and its replay of state inputs; firing a guest's Talk To end | `Output`, for every boundary output, both ways |
| `RequestAction` / `Coop_ActionRequest` | Acts with request and answer |
| `ReplayScope` and its echo window | The apply scope |
| `MissionPresence` merge at the answer | For scenes: merge at the outputs. For mission story steps: either player's answer, kept from scenes' asks (4.7) |
| Story lines on `Coop_Voice` | Keyed lines |
| `StoryTalkOwner`, `NpcFlag_StoryScene`, `NpcClaim_StoryScene`, `NpcClaim_StoryTalk`, `m_SceneEpisodes` | `sceneOwner` in the policy function |
| `SceneHold` (test channel only) | Installed for every session; let go by telling current values |
| Per-mission ids in `MissionGraph.h` and `SdkWorld.cpp` | Removed one at a time at the end, each against a check |

Still to come in the plugin: story classification at blueprint load, the origin of an
ask's rise from the apply scope, the lifecycle mirror, the escape check.

## 11. Build plan

The parts are in the table at the top. Each is its own pull request, with an ini switch
both games must have on until it has proved itself; it turns off the one channel of main
it replaces, and the others keep running (decided 2026-12-22, instead of one switch for
everything).

| Part | Delivers | Accepted when |
|---|---|---|
| Shadow mode | The catalogue, its digests, the host's values compared at the guest | Solo (done, Dartmoor): the same keys and digests after a restart and a fresh load, no measurable frame cost. Paired: which keys differ, and for how long |
| Value sync | The state stream, applied and repaired, and what only the guest changed offered | Core: I8 and I10 over every order of events. Paired: no key differs once play stops, except free-running timers (section 9) |
| Answered actions | The guest's actions as requests, each answered once | Core: I2, I3, I9. Paired: both press the same thing, and both games end the same |
| **The paired session** | The numbers of main's sync today; E5, whether an NPC driven by the host looks right to the guest during an escort; E7, how long a hand-over takes when a scene needs an NPC | E5 decides whether host-run scenes are acceptable on the guest's screen (below) |
| Scenes | Only works as one piece: holds from load, asks with their origins, grant, letting go, outputs both ways, presence merged at outputs, lifecycle mirrored, `sceneOwner`, routine disabling, the escape check. The host bot runs the real `SceneTable`, with scripted host asks and a catalogue the game dumps | The checks below. Solo, scripted, the game as the bot's guest and as its host: a story scene runs in the game only under its own grant, once per grant; a scene granted to the bot stays held (counted per 4.11). Paired: a used prompt leaves both screens; stages change together |
| Lines, then ids | Keyed lines; then what was replaced is deleted, and the per-mission ids one by one | Paired: no repeated line. Each removed id against a paired check |

No bot can stand in for E5 or E7: they are about how a real second game looks
and how fast it hands NPCs over. The session, its kit and how to read its logs are
in [paired-session.md](paired-session.md).

**If E5 fails** (an NPC driven by the host looks wrong to the guest during an
escort), the grant rule changes before the scenes part is built: a story scene runs in the game
that drives its NPCs, and the policy function decides the driver. Everything
else here stands.

Open questions are checks inside the part that needs them, each with a
fallback that keeps the model. The scenes part's engine questions have first answers,
none against the model:

| Check | Part | Question | Fallback |
|---|---|---|---|
| C1 | Scenes | Classifying at blueprint load, and finding a controller's scene at its first notification | Hold every controller from load and let routines go at the scan (E16b); measure how much that changes the ambient scenes |
| C2 | Scenes | Do asks that rise after a guest-origin apply scope closed (delayed volumes, timeouts, a condition evaluated a frame later) keep that origin | A rise on a scene whose conditions read a key written inside a guest-origin apply scope in the last second counts as the guest's |
| C3 | Scenes | A hook on a scene's start, to find escapes without polling the field the mirror writes | The 1 s poll plus the check before the first mirror write (4.2) |
| C5 | Scenes | A story scene started through a `Start` wire from another story scene: adopted by the source's runner, stopped in the other game. Rare: over every mission 7 such wires in 5 bricks, none in Dartmoor (sync-evidence.md) | List such scenes and let their source's runner run both, holding the target until the source's grant |
| C6 | Value sync | A run-time rule that tells entity-internal keys from shared ones. Found (sync-evidence.md): a brick's own holders and those inside value templates only. Every mission, offline: it keeps 5,085 of the 5,432 values scenes and Talk Tos read or set; what it leaves out works a value out (by design), belongs to a thing (a door, a music station), or is a state-control proxy (232 in 26 bricks). Open: whether the paired run finds a key left out that two games disagree on and the story needs | Add the missing kind of template to the rule, not single keys |
| C7 | Main | Mission stories: a chain of conditions each game works out. Shown for a disguise: main's merge has the partner's answer, and one `ForceUpdateValue` on the step's own condition moves stage, objective and the next step, and back (sync-evidence.md). Built: a change of the partner's answer makes the steps that read it look again (`fix/story-steps-partner`). Open: a step for an area, or behind other conditions; items, menus, inverted conditions; a story revealed in one profile only; how many conditions steps share with scenes' asks (4.7) | Main's merge as it is |
| C10 | Value sync | A Steam and an Epic copy, or two game versions, name the same mission values: shown for NPC ids and lines (their members count by name where the export gives them new ids, `SceneKeys.h`), not for the catalogue. A difference shows at once, on F2 and in the log | Compare the keys of a brick whose digests differ, and leave out only those that differ |
| C8 | Value sync | Values that are one player's own: left out by main's mission scan (private prefabs, shoe prints), and floats altogether. Open: whether a shadow run between two games finds another kind | Add the missing kind to the scan, by what writes and reads it; never single keys |
| C9 | Scenes | Answered: a story scene's exclusion layer (`EL_STORY`) does not keep two scenes with different NPCs apart. Eleven of eleven pairs ran at the same time in one game (sync-evidence.md). Rule 4 (one game per NPC) is all a single player has, so nothing is added to the grant rule | None needed |
| C4 | Scenes | Unknown casts and escapes on every mission. Casts are counted (sync-evidence.md): in the 27 bricks with 100 scenes or more, a median of 7 % of the scenes have a role the data does not name; above 20 % in four. Open: escapes, which the scene hold counts in each mission as it is played | Missions with many unknown casts run more guest scenes on the host; listed per mission |
| E21b | Scenes | Shown, 1 Talk To: the written life cycle stays, what reads it by asking follows, and signalling "Playing"'s `OnValue` with the write makes "any Talk To playing" follow. Open: the other prompts following | Keep main's Talk To state message for prompts |
| E16d | Scenes | Shown, 3 scenes with two roles, held after the load: none starts while wanted, the cast's routines go on, and let go each runs at once with both; the routines come back for the two that take their cast from one | Disable every cast member's routine as section 4.8 |
| E18 | Scenes | Shown, 1 scene: told enable false, a running story scene stops within 0.3 s without its `OnDone`, and runs again when told true; mid-walk he went on rather than starting over (1 run); with its NPC knocked out it stops without `OnDone` and runs again once they are up. Open: its NPC taken over by the other game | The runner keeps the scene to its end; the NPC's other driver waits |
| E18b | Scenes | Swallowing an interrupted run's committed outputs when the next run signals them again, in the runner's game too | Let an interrupted run count when it had committed outputs, and list the scenes that then stall |
| E19 | Scenes | Shown, 1 Talk To, the press signalled: nothing else runs. Open: the button itself | Hold the press's output, as both branches do today |
| E20 | Lines | A line played with outputs swallowed plays and changes no key | Keep today's voice channel for story lines |
| E24 | Scenes | A story scene shown on a puppet by outputs alone | D3's wait without a time limit |
| E27 | Scenes | Shown for one scene: started while the other game drives its NPC, it waits (up to 90 s seen) and goes on 1.4 to 2.3 s after he is back. No bound needed for safety | - |
| E28 | Scenes | Is a prompt offered on a puppet | Keep `talkTarget` in the policy |
| E32 | Scenes | Does a scene about 47 resolve to the right 47 in its runner | List the scenes where it does not as the wrong-47 gap (section 9); state stays right |
| E33 | Scenes | Shown, 1 scene and 1 Talk To: signalled on a held copy, `OnDone` runs its wires and leaves the copy as it was. Open: another member's output (none in Dartmoor's brick) | Send the key it writes as a value under the grant |
| E29 | Answered actions | Where to hold an interaction; where to ask whether it is still usable (its `m_rUsableCondition`?); does an act fired on the host reach things meant for one 47 | Hold at the native action's output |
| Letting go | Scenes | Telling current values starts a held scene as replay does | Replay the kept calls (E16, E16b) |
| E31 | Value sync | What a wrong value costs when repaired | Repair only keys a scene condition or a prompt reads |
| E39 | Scenes | Why a handed-back NPC stands about 15 s | None needed: it is cosmetic |

## 12. What a review should check

- That the grant rule (4.3), with the two levels decided on the host and the
  origin of a rise, places every kind of scene in one game and runs it once per
  rise, under loss, stalls and reconnect.
- That D1 to D7 are acceptable, and the escape handling (4.2) for scenes that
  start without a notification.
- That nothing in sections 4 to 7 needs per-mission knowledge.
- That the build plan's gate and fallbacks cover what is not yet shown. E5 is
  the one paired result the scenes part waits for; it would change where scenes run, not
  the rest of the model.

## 13. Readiness

**Decided:** the model (section 2), every component's rules (4.1 to 4.11), the
protocol (5), the invariants (6), failure handling (7) and the interface between
core and plugin (4.10). D1 to D7 are made with their reasons; a review can
overturn any of them without changing the model.

**Built and waiting** are in the table at the top. The checks one PC can make on the
value sync and the answered actions are made up to protocol 53 (sync-evidence.md); a run with the
bot is still to do for the guest's offers. Each open check in
section 11 has a fallback that keeps the model; only E5 can change where scenes run.

**How it was checked:** four rounds of outside review against the code and the
evidence, and a re-check of the last fix that found nothing new. Each round's
breaks are fixed: the scene table's levels counted on the
host, the guest's ask accepted once, leases that the guest always gives up
first, and the interrupted release. What reading cannot settle, interleavings of
loss, stalls, leases and reconnect, the exhaustive checks cover in code (4.10).
What they found is in sync-evidence.md.
