# Mission and NPC sync: the by-cause design (kept for reference)

**Superseded on 2026-12-19 by `docs/sync-design.md`**, which is host-authoritative.
This is the design as it stood before that rewrite (on
`worktree/story-npc-authority`, `docs/sync-design.md` at commit `bc806ee`): every write gets its origin
from its cause, and scenes are leased to whichever game the grant rule picks. It
was set aside because it needs a way to drop the other game's copy of a write,
and experiment E14 showed the input-pin hook cannot do that. Its evidence,
experiments and review response are still valid and are referred to from the new
document.

Audience: the two of us. It assumes you know both branches: `origin/main` at
protocol 47 and `worktree/story-npc-authority` at protocol 50. It was written on
the second; the plugin files, `tools/cause-trace.py` and `tools/gametest/session.py`
it links to are there, not on main.

How to read the evidence. A figure about the game's data comes from
`tools/mission-census.py` or `tools/prompt-coverage.py` at the commit this file is
in, and can be regenerated. A figure from a run names its results folder under
`tools/gametest/results/`, or says that the run was not saved. Every experiment
is solo, on Dartmoor, against the test bot: it shows what the engine allows, not
how two games behave. Nothing about two real games has been observed.

## Why a design and not another fix

Both branches have a Talk To handshake that passes solo runs against the test
bot, and both still show the same bug classes in real play: a prompt one player
used stays on offer for the other, lines play twice, story stages change seconds
apart. Each of us fixed those per symptom. Both branches now carry per-mission
entity ids (`plugin/Src/MissionGraph.h`: Dartmoor butler stages, "butler
consulted", Dubai terminals, Ingram's photo; more in `SdkWorld.cpp`) and about
nine tuned time constants each in the story code alone.

For mission state the cause is the same each time: **both games run the whole
mission script, and the mod repairs the difference afterwards.** Most state has
two writers. This design gives each write one origin, puts all writes through one
sequencer, and replicates causes and facts instead of symptoms. NPC drift has a
second cause this design does not remove (something native moves a placed
puppet); see "Out of scope".

## What the game's data says

### Prompts

`tools/prompt-coverage.py` follows every Talk To prompt's authored conditions
down to what they read. Over all 183 prompts in 32 mission bricks:

| A prompt's conditions read | Offer conditions | With the actor's busy conditions |
|---|---|---|
| Shared values and states only | 8 | 7 |
| Shared state plus 47's own disguise, items or place | 75 | 44 |
| Also scenes running, NPC state or lines playing | 98 | 131 |
| Nothing authored | 2 | 1 |

- A prompt is a **view** the game computes from mission state, running scenes,
  NPC state and the local player. 60 of 183 are authored one-shot; the rest come
  back unless authored state moved.
- 127 of 168 busy inputs are "another scene is running".
- The Talk To template adds conditions of its own to every prompt: actor alive,
  not poisoned, calm, no threat seen; 47 in talking range; no other Talk To
  playing; not ended for good; and its own `Activated` latch.
- 22 prompts set what another prompt also sets, and 6 read exactly the same offer
  inputs as another prompt on the same actor. On Dartmoor three butler prompts
  set the same state; two of them read the same five offer inputs and differ by
  one inverted condition (seen in a manual dump; the tool does not read
  and/or/invert).
- Both branches mostly replicate **computed** conditions. Protocol 50 found a
  writer for 22 of its 150 Dartmoor value gates (`host mission gates: 221 (150
  value gates, 22 with writable inputs)`, `20261218-231927-session`). That the
  other 128 are `EnableConditions` wrappers, which hold the result of a
  calculation the receiving game also runs, is inferred from the brick, not
  logged. Every leaf value and state has a writable input (E0). The matching
  figure for protocol 47 (120 of 133) is from a run that was not saved. A paired protocol 47 run (`fc1ab6d`,
  recorded in `docs/story-sync.md`) logged 1,494 of 1,504 correction dispatches
  failing on 28 keys; its log does not say why.

### Writes and scenes

`tools/mission-census.py` reads every brick that places a scene or a Talk To: 312
bricks, 17,153 values, 1,621 states, 23,699 writing inputs (a value, state or
setter, and a pin), 15,136 scenes. It follows each writing input back along the
wires to what starts the signal.

| Cause of a writing input | Whole game | Dartmoor |
|---|---|---|
| A scene | 3,666 | 189 |
| An NPC's life or death | 3,402 | 27 |
| Other state changing | 3,156 | 43 |
| An NPC's act or a line | 2,067 | 96 |
| A timer or random pick | 1,761 | 27 |
| The player (interaction, Talk To, pickup) | 1,093 | 88 |
| An area trigger | 1,013 | 38 |
| A prop | 841 | 19 |
| A cutscene | 712 | 8 |
| A mission event | 497 | 20 |
| **One kind of cause** | **18,208 (76.8%)** | **555 (87.3%)** |
| Several kinds | 1,929 | 43 |
| One known kind and something not sorted | 866 | 13 |
| Not sorted | 2,522 | 25 |
| An exposed pin with nothing wired in its brick | 174 | 0 |

- 76.8% of writing inputs have one kind of cause. 63.5% have one kind that
  somebody owns; the rest of the 76.8% is state derived from other state, which
  nobody originates. Over the 50 bricks with 50 or more inputs the share runs from
  54% to 100%, median 79%.
- A kind is not an owner: 642 of the 3,666 scene-caused inputs can be signalled by
  more than one scene, and "the player" is two possible origins, one per player.
- Deaths are the second-largest cause after scenes, and mostly one template: four
  flags per target, set when it dies, wakes or is knocked out.
- Timers and delays are not causes. They defer a write that something else
  started: of 1,734 timer-only inputs in an earlier count, the timer is started by
  other state in 530, by a cause a guest can own in 260, and by nothing wired in
  606 (counted with a scratch script over the census functions, not a tool line).
- 35,462 further entities only work a value out from others or pass one on. They
  are never state.

Scenes (all figures as whole game, then Dartmoor):

| | Whole game | Dartmoor |
|---|---|---|
| Scenes: placed in a brick + inside a Talk To | 14,953 + 183 | 440 + 34 |
| Write state through their own outputs | 2,930 (19.4%) | 167 (35.2%) |
| One role / several roles / none | 12,623 / 2,462 / 51 | 376 / 94 / 4 |
| Bind 47 (`m_rHeroRole`) | 446 | 46 |
| Bind 47 and write state | 307 | 41 |
| Bind only 47, no NPC role | 34 | 4 |
| One role and 47 not bound | 12,231 (80.8%) | 335 (70.7%) |

- **A scene binds 47 through `m_rHeroRole`**, to a `ZHeroStandIn` of its own. Every
  Talk To does, and so do 263 placed scenes. Of the placed scenes that write
  state, 28% have several NPC roles (779 of 2,775; Dartmoor 28 of 134).
- Figures in this document that cross two of the tool's columns (this one, and
  the ones marked "scratch" below) were counted with throwaway scripts over the
  census functions. They are not tool output yet.
- **How a cast resolves from the brick.** Of 17,976 roles, 58.4% name an NPC placed
  in the brick, 26.7% reach one NPC through a provider, 1.2% one of several NPCs,
  and 13.7% are not resolved from the brick. On Dartmoor that leaves 32 of 474
  scenes with a role not resolved; in those the provider's waypoint act is played
  by the scene's own role, so whoever arrives is cast.
- **Lifecycle readers are few.** A scene is itself a condition: Dartmoor has 121
  references to a scene as a value, plus 2 `ZDramaStateCondition` (scratch; the
  game-wide list of types is not counted yet).
- **"At least" applies to the write figures.** The census stops at a conversation
  or act a scene dispatches, so writes made through them count under "an NPC's act
  or a line", not under the scene.
- Live, the probe counts the same 474 scenes on Dartmoor, 108 to 110 of them
  running with nothing happening (`20261218-231927-session`). An NPC's everyday
  behaviour is a scene.

### Limits of this evidence

- Cause labels come from type names. Two hand checks of 65 sampled inputs agreed
  with an earlier version of the tool on 85% and 88%; the samples were not kept.
  **No decision in this design rests on a label alone**; labels size the problem
  and cross-check the runtime mechanism (E14).
- The tools do not follow links across bricks (3,170 values and states, 16.9%,
  have no writer in their own brick; cross-brick event receivers are a large part
  of "not sorted") and read inside templates only for Talk To.
- Int counters: a `valueint` is stepped by a `valueint_stepcount` that references
  it. The census counts the stepper, not the int. A `statecontrolproxy` references
  its state machine through a property the reader does not read yet, so 238
  `NextState` inputs game-wide resolve to no target (scratch).
- Scene-like types the census does not count as scenes: `evergreen*drama`,
  `intermediatedrama`, `drama2escortsituation`.
- "Has a writer" means something authored sets it, not that the mod can signal a
  pin on it. That is what the experiments are for.

## Principles

1. **One origin per write, one sequencer.** Every change to shared state
   originates in exactly one game: the one where its cause fired, or the one that
   owns the cause when it fires in both. The host gives every accepted write a
   sequence number; each key converges to the host's latest value.
2. **Replicate sources, derive the rest locally.** Send authored values and
   states. Never send what the game computes from them: prompts, computed
   conditions, objective text.
3. **Run each story scene once.** A scene that writes mission state or involves a
   player runs in one game, under a lease the host grants. No mode runs a leased
   scene in the other game, not even for show. The one exception is a scene both
   games were already running when sync started; it has a rule of its own under
   "Scenes".
4. **Ownership moves only with a fencing token.** A lease has a revision and an
   epoch. A message under an old revision is recognisable and dropped.
5. **Per-player stays per-player.** Disguise, items and position are never written
   into the other player's game. Where the script asks "is 47 here", both games
   answer with the merge of both players (class P).
6. **Agreement is observable.** Both games can tell at runtime whether they agree,
   on which keys they do not, and whether both know the same keys.
7. **Fail open.** When the session ends or an owner disappears, each game goes
   back to running the mission on its own. No scene that has not run stays
   suppressed.
8. **No per-mission knowledge.** Anything keyed to one mission, NPC or prompt is a
   declared exception with a written reason and a test.
9. **No clock decides correctness.** Echoes are recognised by provenance and
   version, duplicates by key, liveness by renewal. A time constant may bound a
   wait; it may not decide whose write counts.

These are the usual rules of authority-based replication: one origin per write
under a single sequencer, state over events where state is idempotent, ordered
exactly-once commands where it is not, fencing tokens on ownership, and hash
comparison to detect drift. Naming the pattern is not evidence that this engine
lets us apply it; the experiments are.

## The consistency model

The first version claimed "one order for all". It does not deliver that, and
should not try: the origin's engine has already applied a write when the mod sees
it, so the origin and its peer see the same two writes in different orders.

What the design gives instead:

- **The host is the only sequencer.** Each key has a version: the host sequence
  number of its last write. A peer applies writes in host order. The origin
  applies its own write early and keeps it as *pending* until the host's commit
  names it.
- **Host arrival order decides between two origins.** There is no compare-and-set
  on registers: a refused write that already ran locally cannot be undone, and
  that is what created the "no undo" cases. A game that holds a pending write to a
  key skips the host's older write to it and takes the next one.
- **Relative writes travel as their result.** A toggle, `NextState` or
  `PreviousState` is sent as the value or state that became current (an
  after-image), which has an absolute input (E0, E6). That makes it class A.
- **Counters travel as deltas.** Increments commute, so they need exactly-once
  delivery by `(origin, origin sequence)`, not an order. An after-image would lose
  one of two concurrent increments.
- **Every write gets exactly one answer.** The host answers each write with a
  commit or a refusal that names `(origin, origin sequence)`, so a pending entry
  always clears. It refuses when the key is not in the synced catalogue, when the
  lease revision is not acceptable, or when the value is already current. A
  refusal carries the key's current version and value. Nothing is dropped
  silently.

How much of the state each rule covers (sized over the census functions with a
scratch script; to become a census line):

| Group of keys | Share | What it needs |
|---|---|---|
| Bools only ever set one way (`SetTrue`-only or `SetFalse`-only) | 55% of bools with an owned writer | Nothing: such writes commute and are idempotent |
| One source, under a lease, a driver or the host | most of the rest | Nothing: one origin at a time |
| Several sources and not one-way | about 16% of holders (Dartmoor 123 of 471) | Host arrival order |
| Written both by wiring from other state and by an owned cause | 8.1% | See "derived state" below |

**Derived state.** A value or state that only other state writes (about 9%) is not
sent: each game's wiring computes it. A holder with any owned writer is class A;
its derived writes still fire in each game and are neither swallowed nor sent.
Some derived holders are latches, which only agree if both games see the same
edges, and the origin of a write can miss an edge its peer saw. So derived
holders are in the hash and are repaired through their absolute input like any
other key. Stage 4's shadow mode counts how often both games write one contended
key within a round trip. If edges do diverge there, the fallback for that group
only is propose-and-wait: hold the cause, send it, run it in both games on the
host's copy.

**The hash.** One flat hash over all class A and derived keys; at this size
(Dartmoor 471 holders) buckets are not needed. The host sends it when its commit
stream goes quiet and after every fixed number of commits, with the sequence
number it reflects. The guest compares only when it has applied exactly that
sequence and has nothing pending; otherwise it skips the round, and reports it if
that goes on (a report, not a decision). On a mismatch it fetches the differing
keys. A class A key that differs is repaired at once: with nothing pending and
the same sequence applied, the difference is real. A derived key is not
sequenced and can lag its inputs, so it is repaired only if it still differs at a
later host sequence. A repair runs in the apply scope, is logged, and is
counted. Values are
hashed bitwise: an after-image is copied, not recomputed, so that is exact for
floats too. Derived floats and vectors are left out, with their count logged.

## Who originates a write

"The host is the only writer" cannot hold when a guest causes writes: on Dartmoor
a placed scene causes 189 of the 636 writing inputs and the player 88. The rule is
by cause, and the question that sorts causes is **where they fire**:

| Cause | Fires in | Origin of its writes |
|---|---|---|
| A leased scene; its lines and acts, whoever drives the speaker | One game (the other holds it) | The lease holder |
| A player's own action: interaction, pickup, operated prop | That player's game | That player's game |
| A player being somewhere or looking at something | Both, with different answers | Class P: each game sends its own bit, both merge |
| An NPC's act or arrival outside a leased scene | Both | The game driving that NPC |
| Other state changing | Both | Nobody: each game derives it |
| The consequence of a fact another channel replicates: NPC life, item, door, objective | Both, when that channel applies the fact | Nobody: each game derives it |
| A timer, delay or sequence | Wherever it was armed | Whatever armed it (inherited) |
| A free-running timer, a random pick outside an owned chain, a mission event | Both | The host |
| A cutscene or sequence | Not examined | Not covered yet: the per-class default below, until looked at (712 inputs game-wide) |
| No cause resolved | Unknown | Per class, below |

Where a cause fires in both games, the copy in the game that does not own it is
**dropped**, not proposed.

**No resolved cause.** The default depends on the class, because a wrong default
costs different things. A class A write with no resolved cause is applied where it
fired and sent; the host orders it and refuses a write whose value is already
current, so a duplicate is harmless and nothing is lost. A class B write with no
resolved cause originates at the host and is dropped in the guest, and each drop
is counted by key. Shadow mode reports per input whether it fired in one game or
in both, which is the ground truth for this table; the class B stage may not ship
with a class B key on a played mission whose cause is neither resolved nor
measured.

### Attribution at runtime

The pin hook's arguments name the entity and the pin, not who signalled. The first
version therefore labelled inputs ahead of time from the wiring. That is not good
enough to swallow a write on: labels are type-name heuristics, a kind is not an
owner, and the census cannot follow wires across bricks or into templates.

Proposed instead: a **dispatch stack**. E14 has now been run (see "Experiments")
and changes what follows in two ways. Wired inputs never reach the input-pin
hook, so the stack can only be built from outputs, and a write can only be seen
through the output its value or state sends when it changes. And for the same
reason **a wired write cannot be swallowed in the input hook**: see "What E14
leaves open". The mechanism as first proposed: The plugin already
hooks output-pin signals on both branches and already depends on wired inputs
running nested on the signalling thread (`BlocksReplay` under a `ReplayScope`).
The hook pushes `(entity, output pin)` around the original call. That has a
known cost: bracketing means our detour calls the original itself and returns a
value, and the SDK then skips detours registered after ours. When a writing
input fires, the walk outward decides:

1. An apply-scope frame: a replicated write is being applied. Pass, never send.
2. An output of a replicated holder: this is derivation. Pass in both games.
3. Otherwise the root of the chain names the cause: a scene's subtree, an NPC,
   the local hero.
4. A root with no owner uses the cause it inherited when it was armed: an entity
   reached under a known cause remembers it, and a signal it later sends from an
   empty stack carries it. That is how a timer's write belongs to what started it.
5. None of these: the per-class default.

Read "a writing input fires" above as "a value or state announces its change with
an output": that is the signal the hook does see, nested inside the output that
caused it. Step 4 (a timer inheriting what armed it) could not be measured,
because arming happens on an input.

The census stays as the key catalogue and as an offline cross-check of the stack.
What no pin hook can see are native writes that pass no pin; those keys are
polled and compared, as today, and listed by name.

**Provenance.** Every apply of a replicated fact (state, a repair, a kill, an
item, a line) runs in an **apply scope**, a root frame on the same stack. The
targeted input passes and is not sent again. What it triggers synchronously is
derivation and passes. A deferral armed inside the scope inherits the remote
origin, so its later write is dropped here and arrives from the origin. An echo
is recognised by `(key, version)`. This replaces `ReplayScope` plus the 1000 ms
`c_ReplayEchoMs` window, `c_DuplicateMs` and `DuplicateWindow`.

**The write record.** `{epoch, key, value or delta, origin, origin sequence,
cause {owner kind, owner key, lease revision}}`. The origin fills the cause from
the stack at the moment of the write, which also settles inputs several scenes
can signal. The host accepts a guest's write under the current revision of that
owner. It also accepts one under a revision that was released normally, until
that scene is granted again: a timer the scene armed can fire after the scene has
ended, and the other game never armed it. A write under a revoked or abandoned
revision is refused. A player's own action carries the player and the epoch; it
has no revision.

**Threads.** The decision is made inside a pin hook, on whichever thread signals.
Core publishes an immutable ownership snapshot, swapped through one atomic
pointer at a frame boundary. The hook takes no lock and makes no SDK call; it
captures the snapshot when a chain's root frame is pushed, so one chain is decided
under one revision, and it hands its decisions to a bounded queue drained on the
game thread. Ownership changes only at a frame boundary. In E14 every input the
hook saw was on the game's thread; outputs were not counted by thread, and that
count is still owed before off-thread signals are simply passed through.

**Where it lives.** The hook gathers facts (key, pin, class, the walk's result,
the snapshot). A pure function in core, `Decide(facts, snapshot, local player)`,
returns Originate, Drop, PassDerived or PassApply, and is tested by table.

## State classes

A class belongs to a writing pin; a key's rule follows from the pins that write
it. Classes are decided when the mission's wiring is scanned. An entity that fits
none is reported by name and type, not handled by a fallback.

| Class | What | Origin | On the wire | Repair |
|---|---|---|---|---|
| A. Register | A value or state with an absolute input; the result of a toggle or `NextState` | By cause | Value with a version. Encoded as bool, int32, float32, vector or colour, the origin's exact bits | Hash, then the differing keys |
| A'. Derived | A value or state only other state writes | Nobody | Not sent | In the hash; repaired like A |
| B. Operation | A counter step; a pulse with no state behind it | By cause | Delta or pulse with `(origin, origin sequence)`, applied exactly once | Counter: absolute value where one can be written (E22), else reported by name |
| C. Timed or random | A free-running timer, a random pick outside an owned chain | Host | The host's result, as A or B | As A or B |
| D. Scene | A story scene: its lease and lifecycle | Lease holder | Lease `{key, revision, epoch, owner, state}`; lifecycle as class A | Lease table in the snapshot |
| P. Presence | A condition about a player: in a volume, looking at, in range | Each player | A bit per `(key, player)`, versioned | Snapshot |
| E. Per-player | Disguise, items, position | Each player | Not sent | None |
| F. NPC | Transform, pose, act, alive, alert | NPC driver | Unreliable stream fenced by generation | Stream refresh |

Until E0 has been repeated for int and float leaves, non-bool keys are compared
in shadow and never applied. Dartmoor wires 25 increments, 2 decrements, 22
`NextState`, 9 toggles and 31 `ForceTimeout` pulses (scratch). With after-images
the 27 counter steps and the 31 pulses remain class B.

Class P is what both branches do today through `Coop_Presence`, kept and named.
It is required by principle 3: a scene that runs once, in one game, must still see
the other player in its trigger volume. The merge is computed locally from two
replicated bits, so principle 2 holds. 47's disguise leaves the merge unless the
catalogue shows it feeds shared state: it gates prompts that are per player.

Already owned by other parts of the mod, and not reworked here: item pickups and
held items, doors, kills and bodies, the mission's objective and challenge events.
Their consequences in mission wiring are covered by the cause table: nobody
originates them, each game derives them when the fact is applied inside the apply
scope, and the keys they write are hashed. That is what catches an applier that
bypasses the engine. One such path is visible in the code and not confirmed in
game: an NPC knocked out here and killed in the partner's game is marked dead
without the engine's kill, so its death wiring does not fire here. Stage 5's
paired gate checks it.

## Mechanisms

### 1. Authored state (classes A, B, C, P)

- Replicate **leaf** entities and state machines. Do not replicate anything that
  reads other values.
- The scan is the wiring catalogue from the protocol 50 branch, widened to every
  value and state in the brick that a condition reads or a setter writes,
  including those inside template instances. A catalogue entry is `(key, class,
  cause kind, value type, edge-exact)`; edge-exact marks a key that feeds a latch.
- **A key has exactly one transport.** Once the catalogue classes a key, no older
  channel watches it. Both branches already drop a key from `Coop_Pin` when
  another channel carries it; this makes that the rule.
- Applying a change uses the entity's native input, inside the apply scope, and is
  followed by a read-back. A pin that "exists" is not proof it took effect. A
  state is written by `SetCurrent` on its `ZStateEntity`, which the State template
  exposes as `SetTrue` on the instance; E6 signalled the instance.
- A setter firing in a game that does not own the cause is to be swallowed. **E14
  showed the input-pin hook cannot do that for wired writes**; how to is open (see
  "What E14 leaves open"). Both branches already swallow by cause in places. Protocol 47: a guest's action
  output is held and proposed to the host (`GateTalk`, `RequestAction`,
  `Coop_ActionRequest`), and `SetFalse` on an occupancy value the partner still
  holds true is dropped. Protocol 50: the Talk To press, replayed outputs, repeated
  partner lines. Doing it for every writing input, decided by one rule, is new;
  E15 tests it solo.
- Applying a write can replay what is wired to it: six "picked up" clue values
  played the game's narration (E1). That is wanted once, in the receiver, and is
  why a repair must not revert and re-apply.
- **Hooks are capabilities.** The input-pin hook and the scene-hold hook are each
  advertised per game. A stage's bit is on only if both games have the hooks that
  stage needs. Without them that stage is off for the session: each game runs
  that part of the mission on its own, and the log and F2 window say so. Within a
  stage there is no degraded mode; it would need its own tests and would still
  diverge on guest-caused writes.
- **Only what both games know is synced.** A key outside the synced set (mechanism
  5) is left alone in both games. Machine bricks are excluded, as they already
  are from scene comparison.

### 2. Scenes (class D)

A **story scene** is one that writes shared state, binds 47, or sits in a Talk To.
That is a criterion on the wiring, decided at the scan. Everything else is a
routine and is left to run in both games as today.

**Default: held.** When story sync starts, both games install the notification
hook and hold every story controller that is not running. Holds do not follow the
NPC driver, so a handover never swaps a hold and cannot re-run a scene. Solo play
installs nothing. A scene is held and can be leased only if its key, its cast's
keys and its lifecycle are in the synced set; any other scene runs natively in
both games and is named in the log.

**The lease.** The host keeps one record per story scene and epoch:
`{key, revision, owner, state}`.

| State | Meaning | Next |
|---|---|---|
| Idle | Nobody runs it; both games hold it | Requested, when a game's held controller has been told that enable and start are both true |
| Requested | The host is choosing among the games that currently request | Casting, on a grant. Idle, when every requester has withdrawn |
| Casting | Granted; its NPCs are being moved to the owner | Running, when they are there, the owner has replayed what it withheld, and its controller reads running. Idle, when the deadline passes (E7), the owner withdraws, or the replay starts nothing; no lifecycle is written, and a Talk To's `Activated` is cleared |
| Running | The scene runs in the owner, which renews the lease | Releasing, when the owner's controller ends. Abandoned, when renewals stop, the owner reports idle without a release, or the scene's entities unload |
| Releasing | The owner sent release with the sequence number of its last write | Handing on or Idle, once the host has committed that write and the release |
| Handing on | Released, but a story scene that reads what this one wrote is enabled and not yet started in the owner's game; the cast stays pinned | Idle, when that scene requests, when its enable condition is told false, or when contact or chase takes the NPC |
| Abandoned | The host is ending the lease | Idle, once the host has committed the lifecycle and unpinned the cast |

- A new epoch takes every lease to Idle.
- **A request is a standing fact, not a message that can be lost.** A held
  controller that would start requests for as long as that stays true, and
  withdraws when it stops being true. A requester whose cast is held by another
  lease is told so and stays a requester; the host looks again when that lease
  ends. Nothing needs a retry timer.
- **The revision is the fencing token.** Every write and line a scene causes
  carries it. The NPC driver's generation fences only the NPC stream. This makes
  scene ownership independent of which NPC handshake is in use.
- **Who is granted.** Only a game that currently requests. Among those, in this
  order: the one that originated the last write to a holder the scene's
  conditions read; the one driving the whole cast; the first to arrive at the
  host. The host's own game requests like any other.
- **The cast key** is the scene's NPC roles plus the hero of the owning player.
  Where the brick names the NPCs, they are pinned before the scene starts. Where
  it names several candidates, all are pinned. Where it names none (13.7% of
  roles), the cast is read when the scene casts and is pinned then; that is the
  one path where a scene starts before its cast is pinned. If an NPC it casts is
  already pinned by another lease, the later lease is the one that ends, through
  its enable condition, and it stays a request.
- **The cast is pinned to the owner** from Casting until the lease is Idle again:
  the driver policy gets one input, the lease owner, ranked below contact and
  chase and above everything else.
- **Contact, chase, a knock-out or a death still move or stop the NPC at once.**
  They never move the lease. The scene ends in its owner's game from the
  replicated NPC fact, or the host ends the lease and the owner's controller is
  told its enable condition is false. Both endings are unproven (E18).
- **After its scene ends, the owner holds its controller again** in the frame it
  reads not running, so the scene cannot restart there without a new lease.
- **Liveness.** The owner renews while its controller reads running, at the
  cadence protocol 50's claims already use. A hard maximum is a backstop only,
  derived from the longest authored scene, never tuned per mission.
- **The Talk To press** is a lease request. The press sets the template's
  `Activated` latch in the presser's game only. The held controller's notification
  becomes a request with the cast `{NPC, presser's hero}`. On grant the scene
  starts, and the template's own range and busy conditions are evaluated natively
  at that moment. On refusal or deadline the presser's game writes `Activated`
  false and discards what it withheld, so nothing can fire later (E19).
- **Follow-on scenes** are ordinary requests. The lines and the escort after a
  Talk To are placed scenes its outputs enable; they stay in the same game because
  the grant rule prefers the game that wrote what they read (92 of Dartmoor's 134
  state-writing placed scenes read a holder another scene or Talk To writes; scratch), and
  because the cast pin outlives Releasing while such a successor is enabled but
  not started in the owner's game (the Handing on state). No timed bridge
  replaces protocol 50's `directed` or `following`. Preferring the game that
  wrote what a scene reads needs the catalogue to follow links into templates and
  across bricks, which the tools do not do yet.
- **Two prompts for one action** need no handling of their own. Wanting the same
  cast keeps them from running at once. The sibling disappearing afterwards comes
  from the state both read (mechanism 1).

**Holding and letting go.** A `DramaSituation` is started by its
`ZDramaController`, which is told its conditions by notification and never asks
(E2, E10). Withholding that notification holds the scene, through its conditions
announcing themselves again (E11). A held controller also misses a stop (E12), so
a hold is only ever placed on a controller that is not running.

In the game that does not hold the lease, each story controller has a record:
the last value withheld per condition, and whether the scene **ran elsewhere**,
which means a release for it was committed in this epoch.

- **Letting go replays** the withheld `(listener, condition, value)` calls into
  the original method, on the game thread. The hook already sees them. That needs
  no knowledge of the scene's condition list and works for conditions that are not
  operations: 76 of Dartmoor's 134 state-writing placed scenes read a state or
  value directly (scratch). Unproven until E16.
- **Never before the owner's last write is applied.** Most state-writing scenes
  that are not one-shot write something their own conditions read (78 of 109 on
  Dartmoor, by a heuristic), so once the owner's writes are in, they are no longer
  startable.
- **A scene that ran elsewhere does not request again** until one of its
  conditions has been told false since the release. So its conditions simply
  still being true never starts it a second time. If it is authored one-shot it
  never requests again in this epoch.
- **When the owner is lost** before a release, the scene did not run elsewhere.
  "The owner's last write" becomes "everything received", and the scene is let go
  like any other.
- **When the session ends**, every hold is lifted by the same rules.
- **When a held controller's entity is deleted or its scene is cleared**, its
  record is dropped without a replay, and a lease on it is abandoned. The plugin
  already hooks both events.

Whether a scene that already ran in the other game can still run again under
these rules is the open question of the scene half (E17). The exposure is the 25
one-shot scenes and about 31 others on Dartmoor, not all 134 (scratch).

**Lifecycle.** A scene's running, done and ended-for-good are class A state from
its owner. They cannot be written in the other game (E3). The conditions that
read them there are answered from the replicated lifecycle by one getter hook
that looks its originals up by the object's vtable, so any number of condition
classes can be bound; each class is validated by its getter bytes at load. Today's
hook binds five fixed kinds, plus the test channel's, and is not that. A class that cannot be bound keeps
its native answer in the other game, is named in the log and F2 window, and the
host's refusal is the backstop (E21).

**Scenes that are running when sync starts.** A running controller cannot be
held (E12). At sync start each game reports which story controllers it is
running. A scene running in one game only gets a Running lease for that game,
and the other game holds it. A scene running in both is in a class of its own
for the rest of the epoch: both games keep running it for its motion, its writes
originate at the host and are dropped in the guest by cause. On Dartmoor about
110 scenes run at rest and at least 3 of them write state. This is a class by
criterion, not a per-mission exception. It depends on a way to drop the guest's
copy of a write, which E14 left open, and which scenes fall in it has to be read
from a saved run.

**Release.** The owner sends release with the sequence number of its last write.
Neither game treats the scene as over before it has applied that write. Without
this a guest sees its scene done and the state unchanged for a round trip, and is
offered the prompt again.

This replaces per-prompt bookkeeping in both branches (`once`, `SetConsumed` and
the consumed-sibling loop on protocol 47; `consumed`, `consumedFor`, destination
inference and cast reservation on protocol 50), and the story inputs of the NPC
driver policy.

**Every vtable hook** (pins, conditions, scene hold) follows one contract. The
method is found by a recorded code signature, checked at mission load, not by
slot number alone. The original pointer is never cleared while the slot can still
reach the hook; a failed restore leaves hook and original in place and passes
everything through. Holds are checked without a lock. `SceneHold.cpp` as it stands
is experiment code and does none of this.

### 3. NPC driver (class F)

- `origin/main` already fences the NPC stream by `authority`. What protocol 50
  adds is the Offer/Ready/Commit/Refused handshake, the stability gate before a
  puppet resumes, and a pure policy function (`ChooseNpcOwner`). Porting those is
  optional and decided by the paired baseline. Without them, scenes run on main's
  instant handover and only the wait for the cast (E7) is lost.
- The policy loses its six story inputs (`directed`, `hostTalk`, `clientTalk`,
  `hostScene`, `clientScene`, `talkTarget`) and gains one, set by core from the
  lease table: the lease owner. That removes the cycle in the protocol 50 tree.

### 4. Presentation: lines, narration, cues

- **Speech follows the scene, or else the speaker's driver.** A line a leased
  scene starts is an event from the lease holder, keyed `(line, speaker, lease
  revision, run)`, even while contact or chase has moved the speaker's driver. A
  line outside a lease is an event from the game driving the speaker, keyed by
  the driver's generation. Either is sent reliably and in order with that game's
  writes. The receiver plays it on the
  puppet as audio, subtitle and lip-sync only. Its output pins are swallowed
  there, and nothing chains from it. What the line sets arrives as state from its
  origin. Repeats are dropped by key. Today a replayed line dispatches its outputs
  into the local scene on both branches, which is a second writer (E20 checks the
  swallow).
- A line that a game's own copy of a routine starts on a puppet is swallowed.
- **Narration and cues wired to state are not sent.** They play natively when the
  write is applied, once.
- Presentation pins that are per player (camera, teleport) are muted in the apply
  scope.
- This removes seven of the nine timing constants in `WorldScript.cpp` and the
  1.5 s cue wait. The other two, the echo and duplicate windows, go with the
  apply scope.

### 5. Agreement that can be seen

- After the scan both games exchange, per brick, a digest over the sorted
  catalogue entries, with a catalogue schema version. For a brick that differs
  they exchange the entries, and both compute the same **synced set**: entries
  equal in every field. Everything else is "not synced, each game runs its own",
  named in the log and counted in the F2 window. The decision is per key, never
  per version string.
- The mod lets different game builds play together by default, and keys are a
  hash chain of brick and member ids that change per content build. So across
  builds most keys are simply disjoint. How many survive is unmeasured; until it
  is, story sync across builds is best effort.
- The state hash is as described under "The consistency model".
- Commit sequence numbers are contiguous per epoch. A receiver that sees a gap, or
  has to discard a commit anywhere, asks for a resync. That one check detects
  every drop path, present and future.
- "In sync / differs on N keys", resync count and last reason are shown in the F2
  window and in the test channel's status, so a test can assert them.

### 6. When things go wrong

| Event | What happens |
|---|---|
| Sync start: first join, a guest loading into a host already in the mission, reconnect after the peer was lost | One path. The host starts a new epoch: the leases and holds of the old one are void. Then catalogue digest, each game's running story scenes, snapshot (base sequence, all class A values, the host's last committed origin sequence per origin), then commits from there. The guest applies and sends nothing before the snapshot ends. Host values win. Of the guest's pending writes, those the host already committed are cleared; a later class A write from a player's own action is sent again against the new version; a pending counter step or a write under a lease is not sent again, and is counted. Scenes either game ran alone in the gap are not replayed. |
| A gap in sequence numbers, a queue over its bound, a stalled peer, while both games stay connected | Resync in the same epoch: a snapshot with the lease table. Leases and holds stay as they are. Never a silent drop, never an unbounded queue. |
| The owner of a running scene disconnects or crashes | The scene counts as not run. The remaining game lets it go under the normal rules and it runs from the start if its conditions still hold. Writes already applied from the partial run stand: absolute ones are idempotent; a counter step may apply twice, and is counted and logged. Continuing a scene from the middle is not supported: scenes have no seek input. |
| The host revokes a lease | Only before the scene starts. After that a lease ends by release or is abandoned. |
| A lease is abandoned (no renewal, or the cast was lost and the scene did not end) | The owner is told to end the scene, the cast is unpinned, the host commits the lifecycle, with a logged reason. |
| Mission restart or reload | New epoch. Today `Session` drops only epoch-tagged world events; untagged mission events (kills, challenges) are not fenced, so a kill from before a restart can apply after it. That gap is outside this design and listed here so it is not forgotten. |
| The host refuses a guest's write | The refusal carries the current value and the guest applies it in the apply scope. |
| The guest was already different | The hash differs twice in a row and the guest takes the host's value for those keys. |
| Two scenes want overlapping casts | The host grants one. The other stays a requester and is looked at again when the first lease ends. |
| A hook cannot be installed or validated | The stages that need it are off for the session. |

Delivery bounds, per class. A class A key that is not edge-exact keeps only its
latest value in the outbox. Edge-exact keys and class B are never coalesced and
sit in a bounded log per epoch. The transport already bounds its reliable window
and disconnects on overflow (`Connection.cpp`); state uses that policy. Today's
silent drops go: the receive rate gates on story messages, the 2,048-event cap on
snapshots, and the sender's 256-event queue that erases its oldest entry.

## Existing channels and their fate

Both branches already replicate mission state by several routes the first version
did not mention. Left in place next to the new mechanism they would be second
writers.

| Channel | Branch | Carries today | Class | Fate |
|---|---|---|---|---|
| `Coop_Pin` | both | Watched pins: player action outputs, pickup, scan, objective; replays of ProgressFlag, MissionValue, StoryState inputs; a join snapshot | A, B | Host-to-guest class A leaves it at stage 5. It stays the carrier of guest-caused writes until stage 7, then goes |
| `Coop_ActionRequest` | 47 | A guest's action outputs and flag rising edges, proposed to the host | B, guest cause | The working carrier for guest writes. Kept until stage 7, deleted at 8 |
| `Coop_Presence` | both | Per-player volume, delayed volume, hero keyword, one-input gate wrapper; on 50 also Talk To busy | P; D lifecycle | Kept as class P. Talk To busy moves to scene lifecycle at stage 6. Hero keyword leaves at 6 |
| `Coop_Voice` | both | Line or narration start, and speaker | Presentation | Becomes the keyed speech event at stage 6 |
| `Coop_Gate` | 50 | Host gate values, consumed prompts, talk results, every 5 s | A, computed, D | Values replaced at stage 5, prompt parts at 6; deleted at 8 |
| `Coop_Talk` | 50 | Talk request, grant, done | D | Becomes the scene lease in core at stage 6 |
| `Coop_TalkRequest`, `Coop_TalkState` | 47 | Press request; host phase and revision | D | Same |
| `Coop_StoryState` | 47 | Host snapshot of shared flags, mostly computed | A, computed | Replaced at stage 5; deleted at 8 |
| `Coop_Story` | both | The tracked story selection | UI | Kept |
| `Coop_QuestItem`, `Coop_BodyOutfit` | both | Quest pickups; body outfits | Items, bodies | Kept; their consequences are derived |
| `NpcDied`, `NpcKillRequest`, `NpcKnockedOut` | both | NPC life, host compare-and-set | F | Kept; their consequences are derived |
| `NpcOwners`, `NpcClaim` | both | Driver; story claims | F | Kept; claim kinds collapse to the lease owner at stage 6 |
| Toasts and lobby (`Coop_Kill`, `Challenge`, `Ping`, ...) | both | Kill feed, ready checks | Outside | Kept |

No state is resent periodically anywhere. Deleted with their channels: the host's
5 s full snapshots (`m_NextGateRefresh` on protocol 50, `m_NextStorySnapshot` on
protocol 47) and protocol 50's correction retry. Main's 5 s occupancy resend on
`Coop_Presence` goes too, replaced by versioned class P bits.

The one-transport rule is per direction while stages overlap. From stage 5 the
host's class A values reach the guest on the new stream. A guest's writes keep
travelling on `Coop_Pin` and `Coop_ActionRequest` until stage 7, and until then
a key those channels carry is compared but not repaired from the hash, so the
repair cannot undo a guest's action.

## Protocol

Everything except the NPC stream travels on the one existing reliable ordered
stream. Lease changes take a sequence number in the same stream as writes, so
both games see grant, write and release in one order; the release barrier depends
on that, which is why state does not get a channel of its own. The host's commit
naming `(origin, origin sequence)` is the acknowledgement; there is no separate
ack and no resend timer. Every message carries the epoch; one from another epoch
is discarded and counted.

| Message | Direction | Fields |
|---|---|---|
| CatalogueDigest | both | Schema version; per brick: id, entry count, digest |
| CatalogueEntries | both | Brick id, entries; only for bricks whose digest differs |
| SnapshotBegin, Chunk, End | host to guest | Base sequence; lease table; `(key, version, value)`; presence bits. Sent in paced chunks |
| Write | guest to host | The write record |
| Commit | host to guest | Sequence, key, version, value or delta, origin, origin sequence |
| Refuse | host to guest | Origin sequence, reason (not synced, revision, already current), current version and value |
| SceneRequest, SceneWithdraw | guest to host | Scene key, cast, request id |
| SceneGrant, SceneWait, SceneRevoke, SceneEnd | host to guest, sequenced | Scene key, revision, owner, request id. SceneWait tells a requester its cast is held; SceneRevoke acts on Casting; SceneEnd on Running and Abandoned |
| SceneRenew | owner to host | Scene key, revision, lifecycle |
| SceneRelease | owner to host, then committed | Scene key, revision, last origin sequence |
| Presence | both | Key, player, bit, version |
| Line | lease holder or driver to other | Line key, speaker, lease revision or generation, run, start or stop |
| StateDigest | host to guest | At sequence, hash |
| ResyncRequest | guest to host | Last applied, reason |
| NPC stream | driver to other | Generation, transform, pose. Unreliable |

Invariants. Each property test names the one it checks.

- I1. Commit sequence numbers are contiguous per epoch; otherwise resync.
- I2. The epoch changes on mission load, on a change of share mode and on every
  sync start. It voids leases and holds. A resync does not change it.
- I3. A write is committed only if its epoch is current, its lease revision is
  current or was released normally and not granted again, and its key is in the
  synced set; otherwise it is refused. Every write gets exactly one answer.
- I4. Leases change only through sequenced messages.
- I5. A release is committed only after the owner's last write.
- I6. Never two owners of one scene in one epoch.
- I7. A scene that has not run in this epoch and whose conditions hold in some
  game is eventually leased to exactly one game.
- I8. No hold outlives the loss of the owner.
- I9. A counter step is applied exactly once per game.
- I10. Every queue is bounded; exceeding a bound causes a resync or a disconnect,
  never a drop.
- I11. Once messages stop, the state hash matches on the synced set.
- I12. An applied write is never sent again as a new write, in the same call or
  on a later tick.
- I13. A key's version never goes backwards in either game.

## Where the code goes

- **Core** (`core/`, tested with `SimNetwork` and `FakeWorld`): the lease table,
  the commit stream, hashes, `Decide`, the NPC driver, catalogue comparison. Story
  payloads stop being opaque strings to core.
- **Plugin**: three adapters, each its own file, none holding policy.
  - *Catalogue*: scans a brick into keyed entries with class and owner subtree,
    from structure (template ids, parent chain, references), not type-name words.
  - *Script adapter*: reads and writes values and states, keeps the dispatch
    stack, holds scene controllers, reads scene lifecycle. It gathers facts and
    carries out decisions.
  - *Actor adapter*: puppets, placement, stability.
- `SdkWorld.cpp` wires them and keeps nothing else. Today it holds both story
  implementations as lambdas; the branches conflict in 15 files (14 code files and
  `docs/story-sync.md`).
- **Tests.** One `CheckInvariants` runs after every step of every core scenario.
  `FakeWorld` gets a fake script: keys with class and cause, scenes with cast and
  setters, both fakes firing the same wiring. Each scenario runs over many seeds
  in CI and a random seed nightly, with the failing seed printed and the fault
  schedule generated from it. The lease handshake is searched exhaustively for two
  games and two keys in the same harness. Today's 135 core tests build their two
  sessions with fixed seeds. A bot scenario covers the session with a hook
  missing: no story message is sent and no scene is held.
- **A scripted peer.** The test bot already runs a real `Session`. It gains typed
  verbs (request and release a lease, write a key, withhold an ack, drop the link,
  wait for an event) and a host mode, so the game can be tested as host and as
  guest without a second person. Without it, nothing about a held scene in a guest
  can be tested solo.
- **One catalogue, checked twice.** The plugin dumps its catalogue through the
  test channel and it is compared with `mission-census.py` for the same brick:
  keys and classes must be equal.

## Order of work

Base is `origin/main`; a textual merge of the branches is not viable. One rule
orders the stages: **a stage that stops a game from running wiring must name what
carries every write that wiring made.** The first version broke it: it stopped the
non-owner's scenes before anything carried a guest-owned scene's writes, and
`origin/main` drops a guest's write to a shared key unless it is a ProgressFlag
rising edge.

Each behaviour stage has a capability bit, off by default, advertised by both
games and combined with AND, shown in the F2 window. `origin/main` has only the
local ini key for this today; the negotiated half exists on protocol 50 as
`shareScripts`. Old and new paths live side by side behind the bit, and deleting
the old one is its own stage. Every build that changes the wire takes the next
protocol number; bits choose behaviour within a build. All bits off is main's
behaviour.

| Stage | What ships | Solo gate, evaluated by a script | Paired gate |
|---|---|---|---|
| 0 | The tools and their tests, the story scenario, `session.py` and the probe onto main in one commit that changes no behaviour. The tool gaps listed at the end. One event line written by core (below). The capability bitset. The seed runner. The scripted peer. Engine ids split from per-mission ids in `MissionGraph.h`, with a lint. | All tests; E0 and E11 re-run on the main-based build, exact; E15 to E24 and E26 run and written up | Two baseline runs per build |
| 1 | `SdkWorld.cpp` split into the three adapters. | The event lines of a scripted run before and after the split are equal as a multiset; frame time in the pin hooks within a stated budget | |
| 2 | Catalogue: scan, digest, synced set. | Digest equal over three loads; key set and classes equal the census for the brick; no setter input with an unknown target | The keys the two games do not share, by name |
| 3 | Lease table and commit stream in core, not yet used by the plugin. | Invariants over the seed runner | |
| 3b, optional | Protocol 50's NPC handshake, stability gate and policy. | Its core tests; bot scenarios | Drift within the baseline's band |
| 4 | Class A in shadow: leaves sent on the new stream, compared, nothing applied. The new stream has no rate gate or silent cap; the snapshot is paced. Counts writes per second per class, writes that fire in one game or in both, and contended keys written by both within a round trip. | Every key reported as received equal, received different or not received; not received is zero | Which keys differ, and when |
| 5 | Class A applied host to guest, with the apply scope. Needs no attribution. Guest-caused writes stay on today's channels. | Every catalogue key has an apply with a matching read-back, in both roles | No key differs two seconds after the last write. Kill a target in each game, and kill one the partner knocked out: the keys wired to deaths hash equal |
| 6 | Scene leases: holds, grant, release, lifecycle, lines of leased scenes. Runtime attribution. The owner originates everything its scenes cause, counter steps included. | A scripted lease trace; no scene run twice; fail-open; no counter step applied twice | No repeated line; a prompt used by either player leaves both screens; no key differs two seconds after the last write |
| 7 | Everything else a guest causes, on the new stream: player actions, NPC acts outside leases, timers and random picks (class C), the remaining class B. Outputs of replayed lines outside leases are swallowed from here on. | No counter step applied twice; hash clean across reconnect and restart | The same, in play |
| 8 | Deletions: computed-gate replication, the correction loop, per-prompt bookkeeping, the periodic snapshots, the timing constants, `Coop_Pin` and `Coop_ActionRequest`. | All tests | Two paired passes before this stage |
| 9 | Per-mission tables removed one entry at a time. | Each entry checked offline against the catalogue | One run per mission |

Stage 5 comes before scene leases because host-to-guest state needs no cause, and
it is what fixes "corrections that cannot be written" directly. Only writes a
guest originates need a cause. Stage 6 stops the other game's copy of a leased
scene, so it carries everything that scene writes itself; stage 7 does the same
for the wiring that stage stops. The shadow comparison of stage 4 stays on through
every later stage as the regression signal.

**Gates.** A gate is `tool, metric, threshold`, and a script returns pass or fail.
Three kinds of threshold only: exact (no repeated line, no counter step applied
twice, no key differing two seconds after the last write), set equality (catalogue
keys), and a band (drift within the baseline's range over at least two runs, plus
a stated margin). `analyze-story-run.py` gains `--json`, `--compare` and
`--coverage` for this; it has no comparison today.

**One log vocabulary** means one event line, written by core so both games and the
bot write it identically: `evt v=1 epoch= seq= key= class= cause= origin= rev=
decision=`, with the decisions originate, apply, readback-fail, swallow, refuse,
default-host, hold, let-go, lease-grant, lease-release, hash-ok, hash-diff. The
same names are counters in the test channel's status and the F2 window. Gates read
only these. The prose lines today's scorecard parses stay frozen until the last
comparison against protocol 47.

## Experiments

Run solo on Dartmoor on 2026-12-18 with the test channel's `probe` command
(`plugin/Src/SdkWorld.cpp`, `ProbeTest`) from a game kept open by
`tools/gametest/session.py`, on a protocol 50 build. An entity is addressed as the
game's data names it, `<blueprint>:<member>[/<member>...]`. They test engine
behaviour, so they carry over to main, where E0 and E11 are re-run once. The
probe sessions are `20261218-225325`, `-231037`, `-231927`, `-233134` and
`-234226` under `tools/gametest/results/`; which row came from which session was
not recorded. Everything is one mission. E16 and E21 are to be run on a scene
with several roles and on a second mission as well, since a lever that is meant
to be the same for every scene has only been seen on two.

| # | Question | Result | Sample |
|---|---|---|---|
| E0 | For every shared input a prompt reads: is there a native input, does a read-back match, does it still match five seconds later? | **Yes, 56 of 56.** Every `ValueBool_Basic` has `SetTrue`, `SetFalse`, `SetValue` and `Toggle`; every state takes `SetTrue`. All changed, held and were put back. | 42 values, 14 states, one run |
| E1 | Does writing a value or entering a state replay effects? | **Some, as wired.** Six "picked up" clue values played the game's narration. No objective or story-stage event fired. | The E0 sweep |
| E2 | Can a scene's start be held off? | **Yes, by one of the levers tried.** See below. | 2 scenes |
| E3 | Can a scene's lifecycle be written? | **No, but its conditions can be made to follow.** `m_bIsTerminated` accepts a write and the prompt's "terminated" condition ignores it. Forcing that condition through the getter hook and signalling `ForceUpdateValue` on the operations above it made "can talk" go false; releasing restored it. | 1 prompt |
| E4 | Is there a general signal that an NPC is back in its routine? | **Yes: its routine is a scene too.** The butler's "Introduce yourself" Talk To stopped his routine scene 0.5 s after it started, and the routine resumed 13 s later, after the scenes that followed the Talk To. "Which running scene has this NPC in its cast" answers it. | 1 NPC, one run |
| E6 | Can a state be set directly, including back to an earlier one? | **Yes, 14 of 14**, and each state machine returned to its original state. The instance's `SetTrue` is the writer; the inner entity's `SetCurrent` was not probed. | 14 states |
| E8 | Can a scene that was held before it started be let go? | **Yes.** It started and ran to its end. This says nothing about a scene that was already running. | 2 scenes |
| E9 | Can a scene's cast be known before it starts? | **From the data, mostly.** A role's actor is unset in the live scene until the scene casts it. From the brick: 305 of Dartmoor's 474 scenes name every NPC directly, 129 through a provider, 4 name several candidates, 32 leave a role open, 4 have no roles. | Data; live check open (E23) |
| E10 | Does a hold on the controller's cached flag survive the start condition announcing itself again? | **No.** The announcement overwrites the flag and the scene starts at once. | 1 scene |
| E11 | Can the controller's notification be intercepted, so a hold stays held? | **Yes.** With one controller's notifications withheld, its scene stayed stopped through activation and through both conditions announcing themselves again. Let go and told again, each started. | The butler's Talk To and "React to bell" |
| E12 | Does a held controller miss a stop? | **Yes.** A running scene whose enable condition was withdrawn while held stayed flagged as running for the 20 s watched, past its natural end, and stopped once let go and told again. | 1 scene |
| E13 | Does a scene start in a game that does not drive its NPC? | **Yes.** With an NPC handed to the bot, triggering its Talk To in the host's game started the scene, played a line, fired `OnDone` after 3 s and changed mission state. Two games each doing so is inferred, not observed. | 1 scene, one run, conditions below |

"The Talk To scene" means the template's own scene, from its start to the brick
signalling its `Done` input; its length is authored per prompt. In the bot runs of
the `story` scenario (`20261218-185433`, `-194526` and `-195014`) it ended 0.4 to 0.8 s after the press for the
prompt used.
The lines and the escort are other placed scenes that its outputs enable.

**Holding a scene (E2, E10, E11).** A `DramaSituation` is started by its
`ZDramaController`, which is *told* its enable and start conditions by
notification and caches them in `m_bIsEnabledCondValid` and
`m_bIsStartCondValid`.

- Forcing the enable condition's getter to answer false: **no effect.** The
  controller never asks; the scene started.
- Clearing the controller's `m_bIsStartCondValid`: holds only while the start
  condition is quiet. An announcement overwrites it (E10).
- **Withholding the notification holds (E11).** The controller's
  `IBoolConditionListener` interface has one method of its own, slot 5 of its
  table, called as (listener, condition, value). `plugin/Src/SceneHold.cpp` routes
  that method through a hook for the whole controller class and returns early for
  held controllers. In the experiment, letting go was followed by
  `ForceUpdateValue` on the scene's enable and start operations so the controller
  caught up. The design replaces that with replaying the withheld calls (E16).
- Other controllers kept being told while one was held, and the game ran on
  through both sessions.
- A control instance of "React to bell" without the hold started within two
  seconds of its enable value going true. A running scene stopped when that value
  went false again; it is not stopped by its `Reset` input. For a Talk To the
  enable condition is its `Activated` latch.
- The only scene inputs wired anywhere in the Dartmoor brick are `Reset` (34),
  `Done` (22) and a few skips. None is a seek.

Conditions of the E13 run: the mission was not at rest. The player had knocked out
the detective and wore his disguise, and the NPC the scene ran on was one the host
had handed to the bot by itself (the bug below), not one picked for the test.

### Open

| # | Question | Decides | Solo? |
|---|---|---|---|
| E26 | Where does the engine deliver a wired input? Find the internal function between an output and the inputs wired to it, and whether it can be hooked per target. | Whether a write can be dropped in the game that does not own its cause | Yes |
| E15 | Loopback. In one game, swallow every writing input on catalogued keys, queue it, and apply it next frame through the apply scope with a read-back. Blocked on E26: the input hook does not see those inputs. Pass: every apply reads back, no apply is captured as a new write, the Dartmoor story completes. Records per key whether an apply fires player-visible effects. | Swallow, apply and provenance together | Yes |
| E16 | Release by replay. Replaying withheld calls starts a held scene, including one whose conditions read a state directly and one held from load; it does not start one whose conditions went false. | The scene lever | Yes |
| E17 | Does a scene that already ran elsewhere run again? Restart of a finished, non-one-shot scene while its conditions stay true; what a written `m_bIsTerminated` or the `Done` input does to a scene that never ran. | Whether "ran elsewhere" needs more than the three rules | Yes, by writing the owner's state |
| E18 | A running scene whose NPC is taken, knocked out or killed: does it end? Which outputs fire when a scene is stopped by its enable condition? | The lease's endings | Yes |
| E19 | With its controller held, does a press run anything else off `Activated`? Does writing `Activated` false cancel it? | The press as a request | Yes |
| E20 | A replayed line with its outputs swallowed: does it play to its end, and does no catalogued key change? | Presentation | Yes |
| E21 | The getter of each class that reads a scene's lifecycle: can it be bound and forced, and do the operations above follow? | Lifecycle in the non-owner | Yes |
| E22 | `SetCurrent` on a state's inner entity; E0 for int and float leaves, including whether an int counter takes an absolute value. | Class A for non-bools; counter repair | Yes |
| E23 | The catalogue's cast against the live cast after each scene casts. | Whether casts can be pinned from data | Yes |
| E24 | E13 again at rest, on a chosen NPC, with a control run of the same scene on a driven NPC. | The double-execution claim | Yes |
| E5 | Does a puppet NPC look right for the other player through an escort, from stream, pose and line events alone? | If not, the fix is in presentation; degraded visuals are accepted until then | No |
| E7 | How long does a scene wait for its cast in practice, including a walking NPC and a guest's press on a host-driven NPC? | The casting deadline | No |
| E25 | Offline: what share of catalogue keys is the same across two content builds, and across Steam and Epic? | Story sync across builds | Needs a second build |

### E14: what the pin hooks see (run 2026-12-19)

`probe trace` (`plugin/Src/CauseTrace.cpp`) lists every placed entity, makes both
pin hooks run the game's function inside a frame, and counts every signal with
what it is nested in. It also polls 120,234 bool fields for changes.
`tools/cause-trace.py` reads the result against the census. Two runs of about
eight minutes of Dartmoor's story, solo, no bot: `20261219-164453-session`
(inputs only) and `20261219-170002-session` (inputs and outputs).

| Question | Result |
|---|---|
| Do wired writes pass the input-pin hook? | **No.** Run 1: 387,832 input events with 11 distinct pins, none of them `SetTrue`, `SetFalse` or `SetValue`. Run 2: 365,491 input events, 0 of the brick's 636 writing inputs. What the hook sees are the few inputs native code signals itself (activations, resets). 98.5% of inputs came from an empty stack. |
| Do values and states change without one? | **Yes, all of them.** Run 2: 344 changes of a value or state in the Dartmoor brick, none with an input seen on it or on a setter that names it. |
| Does a change show up as an output? | **Yes, every time.** All 344 were announced by an output of the value or state itself in the same frame or the one before. 85 of the brick's 471 values and states announced a change in the run. |
| Is that output nested in what caused it? | **Nearly always.** Of 21,879 such outputs, 9 came from an empty stack. |
| Does the chain's root agree with the census? | **Mostly.** Of the 66 announcing values and states the census gives an owned cause, 59 were only ever under that kind, 3 under that and another, 2 under another kind, 2 under none. The other 19 have no owned cause in the census. |
| Threads | Every input was on the game's thread. Outputs were not counted by thread. |
| Depth | Up to 56 signals deep; the stack kept 64 and never overflowed. |
| Cost | 33.3 million outputs in eight minutes. 5.9 ms a frame with the trace on against 5.4 ms without, in different stretches of play, so read it as "small", not as a number. |

Not measured: whether a timer's later write can inherit what armed it (arming is
an input); which other mods' detours the bracket skips; a second mission.

**What E14 leaves open.**

- *Capture works from outputs.* A state change can be captured where today's
  `Coop_Pin` already captures it, at the output of the value or state, and the
  stack at that moment names the chain it belongs to. That is enough for the
  origin of a write.
- *Dropping the other game's copy has no mechanism yet.* The design drops a write
  "in the game that does not own the cause". The input hook cannot, because the
  write never passes it. Three ways out, none tried: find the engine's internal
  pin delivery and hook that (E26, research like the scene-hold hook); swallow
  the cause's output instead of the write, which also drops whatever else is
  wired to it; or not drop at all outside leased scenes and let host order and
  the hash settle it. A held scene sends no outputs, so leased scenes do not need
  any of the three. What needs it is everything in stage 7.
- *Applying is unaffected.* An apply signals the input through the same call the
  probe uses, which works (E0), and what it triggers nests under it.

**A bug seen on the way.** In the protocol 50 working tree the host handed an NPC
standing next to its own player to the bot, with reason `scene`. The bot has no
scenes: it mirrors the host's NPC list, flags included, and so sent the host's own
scene back as a client claim. What was observed is that echo. The inferred cause
in real play is dual execution, which this design removes: both games run each
story scene on their own clock, the host read a claim
from only one side as "that side should drive", and the copy that ended later
pulled the NPC over for its last seconds. `Session::UpdateSharedNpcs` now has an
interim rule (commit `8a73b58`, two core tests): once both games have flagged a
story scene on an NPC, a claim left over from one of them does not move it. It is
keyed by NPC, not by scene, so it cannot tell one scene's tail from a different
scene starting in the other game within the four seconds a claim lives. Scene
leases replace it; `m_SceneEpisodes`, `NpcFlag_StoryScene` and story claims go
with stage 6. With the bot far away, the unfixed build handed three NPCs to the
bot for a scene in four minutes (`20261218-234226-session`) and the fixed build
none in six (`20261218-235758-session`). One run each, and the bot's
claims are an echo, not a second game's scenes.

**A clash caused by the test itself.** In one session
(`20261218-235758-session`) the probe forced the butler's Talk To while the player stood in the foyer conversation with him. From
that instant one of 47's lines restarted 194 times in two minutes, until the
mission moved on. Two scenes wanted the same speakers and the engine did not
arbitrate, because the forced one had skipped the conditions that normally keep
it out. Two things follow. A scene is only ever started by its own conditions in
the game that runs it, never forced from outside; that is why a grant replays
withheld notifications and does not signal a start. And a scene's cast includes
the player it binds through `m_rHeroRole`.

**Where this leaves the scene half.** A story scene can be kept from starting in
one game and let go again, by a lever that is the same for every scene. That is
shown on two scenes, in one game. Not shown: letting go by replay, what happens to
a scene that already ran elsewhere, how a running scene ends when its NPC is
taken, and everything about two games.

## Open decisions for the two of us

0. **How is the other game's copy of a write dropped, now that the input hook
   cannot?** See "What E14 leaves open". This decides what stage 7 is. Recommended:
   run E26 first; if the engine's delivery cannot be hooked, do not drop outside
   leased scenes, and let host order and the hash settle those keys.
1. **A player's own action: originate the state, or propose the cause?** This
   design has the acting game apply its writes and send them. `origin/main` does
   the other thing for a guest: it holds the action's output pin, asks the host,
   and both games run it on the host's copy. That costs a round trip before the
   consequence and has no "ran locally, refused" case; it also replicates an
   event, and each game still derives the consequence. Recommended: originate
   state, with propose-the-cause as the measured fallback for contended keys.
2. **One Talk To at a time across both games, or per player?** The template's
   token was authored for one 47. Recommended: per player. Exclusivity across
   games is then the cast. It is also cheaper, because the other game never runs
   the scene and its native token already reflects only local conversations. The
   cost: both players can talk to different NPCs at once, which the missions were
   never authored for; a mission that depends on global exclusivity would show as
   a state difference in the hash.
3. **Is clue narration shared or per player?** Recommended: shared, played once in
   each game when the write is applied.
4. **May a scene start before its cast has been handed over?** Proposed: it waits
   for the handover with a deadline and goes back to Idle visibly if that passes.
   E7 measures the real wait. Scenes whose cast the brick does not name start
   first by necessity.
5. **Should the census stop at a template it has no rule for?** Today it walks
   through such an instance as if it were a wire. Reporting it as "not sorted:
   template" is more honest and moves inputs out of the sorted rows. It only
   affects the cross-check, not the mechanism.

## Alternatives considered

- **Keep per-prompt tracking, fix the cases.** What both branches do. With busy
  conditions counted, 175 of 183 prompts depend on more than shared state, and
  prompts relate to each other through that state, which a per-prompt flag cannot
  express.
- **Host runs everything, guest views a stream.** Removes dual simulation. The
  guest's game cannot be reduced to a viewer through the hooks we have.
- **Deterministic lockstep.** The engine is not deterministic across machines and
  we do not control its simulation loop.
- **Replicate every pin event.** Protocol 46 and earlier. Events are not
  idempotent, and each game still runs its own copy of the consequence. A
  filtered pin replay is live on both branches (`Coop_Pin`); it is converted, not
  kept.
- **Propose and wait for every shared write.** Gives a true total order. It means
  swallowing a native pin in the origin and replaying it a round trip later,
  which reorders the origin's own script. Kept as the fallback for contended keys.
- **Static cause labels as the mechanism.** The first version. See "Attribution at
  runtime".
- **Scene owner is the NPC's driver.** The first version. It moves a running scene
  whenever contact or chase moves the driver, gives no owner to scenes that bind
  only 47, and covers 81% of scenes at best.
- **A separate channel for story state.** It would lose the common order of
  leases and writes that the release barrier needs.
- **A bucketed or Merkle hash.** Not needed at a few hundred keys per mission.
- **A scene key in protocol 50's story claims**, to make the interim fix exact. A
  wire change for code this design deletes.

## Out of scope

- Whatever native code moves a placed puppet. Suppressing it at the source is
  research of its own.
- Continuing a scene from the middle in another game.
- More than two players, save games.
- Reworking kills, bodies and items. They stay as they are, except that their
  appliers run inside the apply scope and the knocked-out-then-killed path named
  under "State classes" is checked.
- Cutscenes and sequences as a cause of writes.
- Fencing untagged mission events across a restart.

## Review response

The review of 2026-12-19 (`docs/sync-design-review.md`) had 84 findings. Each was
checked again against the code on both branches and the game's data. All 84 hold
at least in part; 27 hold only in part. By theme:

| Theme | Taken | Taken differently, or not |
|---|---|---|
| 1. Consistency model | "One order for all" withdrawn. Per-key versions, after-images, derived state in the hash, comparison only when nothing is pending, class per pin. | Propose-and-wait for keys with several origins: not taken as the default. Host arrival order is enough where the origin has already applied the write; it is the fallback if shadow mode shows edges diverging. Bucketed hash: not taken. Compare-and-set on registers: removed, not added. |
| 2. Attribution and provenance | The dispatch stack as the proposed primary mechanism (E14), the apply scope, the write record with a lease revision, the threading contract, a `Decide` function in core. Player-caused kinds no longer fall to the host. | "An empty stack means class C" is wrong: a timer inherits the cause that armed it. The per-class default replaces "anything else goes to the host". |
| 3. Scenes | A lease apart from NPC driving, a state machine, the default holder, `m_rHeroRole`, release by replay, "ran elsewhere", liveness, the press, follow-on scenes. Mid-scene pickup declared unsupported. | "The player is not a role in the data" is wrong: the reader did not read `m_rHeroRole`. The review's "146 resolve, 19 do not" is wrong both ways; the tool now gives 129 and 32 of 474. "Mark the scene ended, effects lost" on owner loss: not taken, because most scene writes sit on `OnDone` and the story would stall; the scene runs again instead. |
| 4. Unmentioned channels | The channel table, class P, presentation as a mechanism, consequences of kills as derived. | Kills do not become a story origin. "Exactly the same keys, two writers" on `Coop_Pin` overstates: both branches already take a key off it when another channel carries it. |
| 5. Migration | Host-to-guest state before scene leases, capability bits, deletions as their own stage, scripted gates, the scripted peer, the invariant list, the event line. | "Main has no fencing" is wrong: it fences the NPC stream by `authority`. The scene's own revision removes the dependency on the NPC handshake altogether. |
| 6. Robustness | The synced set per key, sync start as one path with a new epoch, contiguous sequence numbers and resync, bounds per class, hooks as capabilities, the message table. | Across builds the usual failure is disjoint keys, not conflicting classes. A dropped message of an old epoch is correct, not a defect. |
| 7. Figures | All corrected in place from the tools; the errata list is gone; run-derived figures name their run where it is known and say so where it is not. | "No log contains gate lines": four local runs do; the search skipped an ignored folder. The first version's claim that protocol 50's `SetCurrent` tier never fires is withdrawn: the State template exposes `SetCurrent` as `SetTrue`, so it needs measuring (E22). |

Not done in the tools yet, and part of stage 0 because stage 2's gate and the
grant rule depend on them: counting `valueint` holders behind their steppers,
resolving `statecontrolproxy` targets, the figures marked "scratch" as census
lines (the holder groups, the cross-tabs, the types that read a scene as a
condition), following a scene's writes through the conversations and acts it
dispatches, and links across bricks and into templates.

This revision was itself checked for coverage, contradictions and facts before
it was committed, and what that found is folded in. It has not been reviewed by
a person.
