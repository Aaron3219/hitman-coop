# Review of `docs/sync-design.md` (worktree/story-npc-authority, 02fd36b)

Reviewed 2026-12-19. Method: six independent reviewers (figures and consistency, distributed-systems correctness, scenes and the NPC driver, accuracy about the code on both branches, migration plan and testing, evidence and methodology). An adversarial verifier then checked each reviewer's findings, and a completeness pass looked for gaps. The reviewers re-ran `mission-census.py` and `prompt-coverage.py` against the installed game, and read the code with `git show origin/main:` and `git merge-tree`. Nothing was run in the game.

Result: 84 findings survived verification, none were refuted, and many were downgraded (31 major, 43 minor, 10 nit). Below they are grouped into seven themes. Every finding, with its evidence and the verifier's note, is in the appendix.

## Verdict

**The direction is right. As a specification it cannot be implemented yet.**

Keep these:

- The diagnosis: both games run the whole script, so most state has two writers.
- Replicating sources and deriving views locally.
- Choosing the origin by cause rather than "the host writes everything".
- Running a story scene once.
- Fencing ownership.
- The release barrier that carries the last write's sequence number.
- Shadow mode before applying anything.
- Agreement you can observe.

The evidence base is unusually good. Every whole-game census figure and the prompt table reproduce exactly from the tools.

Four things stop it from being a root-cause design that someone could build from:

1. **The consistency model it claims, "one order for all", is not the one it delivers**, and the gap matters exactly where the doc says it matters (latches, flapping repair).
2. **Attributing each write to a cause rests on static type-name labels.** The origin table does not cover the census's cause kinds, and three paths lose writes silently.
3. **The scene half is missing its state machine.** Nothing says which game holds what by default, what happens when the NPC driver moves mid-scene, or how letting go of a hold avoids re-running a scene the other game already ran. The player-role question contradicts itself.
4. **It ignores live replication paths on both branches.** `Coop_Pin`, `Coop_Presence`, replayed voice outputs and main's `ActionRequest` would stay as second writers after stage 6, which brings the bug back by another route.

The migration plan also turns off dual execution (stage 5) before anything carries the owner's writes.

## Themes, by priority

### 1. The consistency model (DS-1, DS-3, EV-9, fig-mixed-holders, DS-8)

- The origin game's engine applies a write natively before the host sequences it. So the guest sees [own, host n] and the host sees [host n, guest]. What the design actually gives is **a single origin per write plus a host compare-and-set**, not a total order.
- About 15 to 19% of holders can be written by causes that different games own. 8% are written both by derived wiring and by an owned cause, which gives two writers per game with no rule for which wins.
- A′ (derived) latches are neither hashed nor repaired. A latch that sees edges in a different order stays wrong, and nothing detects it.
- A hash "at sequence n" cannot match on a guest with unacknowledged local writes in flight. The repair ("take the host's values") reverts the guest's own writes, then re-applies them. That replays narration (E1) and flaps prompts during normal play.

**Recommendation:**

- State the real model: **each key has one owner per epoch.**
- Keys with several origins use propose-and-wait (server-authoritative, no local prediction). Optimistic local apply is only for keys with a single writer.
- Use a per-key versioned hash (bucketed or Merkle) that excludes keys with pending proposals, and include A′ in it.
- Replicate the result of relative operations (toggle, NextState) as an absolute class A value where E0/E6 show an absolute input exists. Class B then shrinks to counters and pulses.

### 2. Cause attribution and provenance (EV-1, EV-3, DS-6, DS-7, DS-2, CMP-2, P8-1, EV-2, ARCH-1)

- The origin table has 6 rows and the census has 10 kinds. Area triggers, props, cutscenes, mission events and deaths fall to "host".
  - On Dartmoor, 29 of 38 area-trigger inputs are "hero in area" and most prop inputs are player-operated peepholes and cameras. A guest's write is swallowed in its own game and never fires in the host's: it is lost.
- **Timers follow "host", but a timer is started by something.** When a guest-owned scene starts it, the host never starts it and the guest's write is swallowed: lost again. The default to the host for the ambiguous quarter (L156-160) is "at most one origin", not "exactly one".
- The write record carries no fencing token. It has `(origin, seq)` and a base version but no ownership revision, so the host cannot check "from a cause it owns", and 643 of the 3,667 scene inputs belong to several scenes.
- **There is no provenance rule.** A replicated apply signals the same input pin that the swallow rule drops. Today a `ReplayScope` and the 1000 ms `c_ReplayEchoMs` window paper over this, and that window is one of the tuned constants the doc wants removed.
- No threading contract: the swallow decision runs in the input-pin detour on arbitrary threads without the session lock.
- **The main alternative was not considered.** L131 says the hook "sees only the entity and the pin". The plugin already hooks `SignalOutputPin` and keeps thread-local dispatch scopes. A **dispatch stack** (push (entity, output pin) around `CallOriginal`; on a writing input, walk out to the first entity with an owner) would attribute writes at runtime. It would follow wires across bricks and into templates, which the census cannot.

**Recommendation:**

- Run a solo experiment, E14: log the stack-derived origin next to the census label for one Dartmoor run, and measure agreement, the share of deferred (empty-stack) writes, and the hook cost.
- If it holds, make runtime attribution primary. The census then becomes the key catalogue and an offline cross-check.
- Add per-write `cause + ownership revision`, an explicit apply scope, and an immutable ownership snapshot read atomically in the hook.

### 3. The scene half (SC-1, SC-2, SC-3, SC-5, SC-6, SC-9, fig-player-role, fig-cast-unresolvable, EV-4, fig-e8, SC-12)

- **The player role contradicts itself** (L244, L263 and L494). The data settles it: 47 is bound through `m_rHeroRole`/`HeroStandIn`, which `missiondata.py` does not read, though `SdkWorld.cpp:8427` does. On Dartmoor, 8 state-writing scenes bind 47 and 3 bind only 47; for those, "owner = driver of its NPC" gives no owner.
- **The census leaves out every Talk To scene** (474 = 440 + 34 in templates), which are the scenes the design is about. In E9, 146 casts resolve through providers, not 165, and 19 do not resolve at all. "Talk to Butler"/Alexa is one of them.
- **The default holder is never stated.** It follows from E12 that the guest holds every story scene of every NPC it does not drive, from load. Hold swaps are not tied to Offer/Ready/Commit.
- **A driver change during a running scene is undefined.** Contact and chase commit without a handshake (`NpcAuthority.h:56-59, 88-90`; `Session.cpp:2605`). So "scene owner = NPC driver" moves running scenes, and no experiment shows that is possible.
- **Letting go re-runs scenes.** Letting go re-announces true conditions. A scene that already ran in the other game starts again on a handover or on fail-open: 109 of Dartmoor's 134 state-writing scenes are not one-shot.
- **The release lever is proven only for condition operations.** 76 of the 134 also read a `State_Get` or value directly.
- The follow-on rule contradicts itself (L278 against L288/L378), and the bridge from Talk To to escort disappears with `directed`.
- E8 (release before start) is cited for picking up a scene halfway through, which nothing supports.

**Recommendation:**

- Give class D a real **scene lease**, separate from NPC driving. It is granted at start and held until the acknowledged release. While it is live, only contact, chase or KO/death may move the driver, and those end the scene through state rather than migrating it.
- Add a terminal "ran elsewhere" per controller instead of letting go.
- On let-go, replay the withheld (listener, condition, value) calls; `SceneHold` already sees them.
- Define the cast key as NPC roles ∪ hero player.
- Write a scene-ownership state machine.

### 4. Replication paths the design does not mention (ACC-1, ACC-2, ACC-3, ACC-4, CMP-3, CMP-4)

On both branches:

- `Coop_Pin` replays ProgressFlag, StoryState and MissionValue pins: exactly classes A and B.
- `Coop_Presence` merges volumes, values, hero keywords and story gates across players (local OR partner), which is per-player and computed.
- A replayed partner line dispatches its OnStart/OnDone into the local scene, setting flags and states.
- Main's `GateTalk`/`RequestAction`/`Coop_ActionRequest` is already a working propose-to-host path, so "protocol 47 does it for one narrow case" is wrong.
- A replicated kill re-runs the death wiring in the receiver, and the cause table has no row for NPC death, the second-largest cause.
- Voice and narration have one sentence of design (L200), while the 9 voice timing constants survive every stage.

**Recommendation:**

- Add a table of every `Coop_*` channel, with the class it carries and the stage that keeps, converts or deletes it.
- Add a Presentation mechanism: shared or per-player cues, line events keyed by (scene, run, line), and suppression by provenance, not by time.
- Add a stage that deletes the voice constants.

### 5. Migration plan (ORD-1 to ORD-7, ACC-6, TEST-1, TEST-2, OBS-1)

- **Stage 5 regresses state.** Main drops a guest's shared write unless it is a ProgressFlag rising edge (`origin/main SdkWorld.cpp:10853-10858`). When the non-owner stops running scenes, a guest-owned scene's leaf writes have no carrier, and the stage 5 gate does not measure state.
- **Split stage 6.**
  - 6a: host→guest class A/C leaves. This needs no attribution: L229-231 already names host-originates-everything as valid, and it fixes the 1,494/1,504 failure directly.
  - Then stage 5.
  - Then 6b: class B and guest-owned causes.
  - Deletions go in a cleanup stage of their own.
- **Stage 5's fencing is conditional.** It uses the NPC generation from stage 3, which is ported only "if the baseline supports it". Make the fencing primitive unconditional and leave only the policy port conditional.
- **No per-stage switch or rollback.** Reuse the `shareScripts` pattern (ini key → advertised → AND-ed across peers, `Session.cpp:1387`) as a capability bit for each stage. Set a protocol-numbering policy: only 51 is reserved.
- **Gates are not machine-checkable.** Add `analyze-story-run.py --compare` with stated limits. Most gates need two people, and the bot runs no scenes, so add a scripted protocol-level guest.
- Main lacks every tool, probe and scenario the gates use.
- The property-test list misses the doc's own invariants: messages from an old owner dropped, release-after-last-write, fail-open liveness, hash convergence, no write accepted under a revoked revision.

### 6. Robustness and compatibility (CMP-1, DS-4, DS-5, DS-10, CMP-7, CMP-8, SC-7, ACC-5, CMP-5, CMP-6)

- **Catalogue keys across builds.** `allowGameVersionMismatch = true`, and member ids change per content build and between Steam and Epic (`SceneKeys.h:35-41`). Comparing a hash of key names does not detect a class or owner disagreement.
- **Reconnect is a late join.** The stage 6 gate wants "clean across reconnect", but a dropped connection does not bump the epoch (`Session.cpp:219-243`). Nothing keeps class B commands across the drop, and there is no snapshot-plus-log resync.
- **No lease on ownership.** A connected owner whose scene never ends keeps the cast forever. Protocol 50's lease semantics are dropped without saying why.
- **Delivery.** There is no gap detection on sequence numbers and no flow control, coalescing or memory bound, while today's paths cap and drop.
- **The fallback without the pin hook brings back dual writers.** Make it "story sync off" instead, and add the same fallback for `SceneHold`.
- The getter hook used for lifecycle conditions is not general (six fixed kinds, two byte patterns).
- Non-bool values: about 13% of holders, with no encoding and no float-hash rule.
- There is no protocol spec: no message table and no ownership state machine.

### 7. Figures and doc hygiene (CONS/ACC minors)

- 440 against 474 scenes; 110 against 89 at rest.
- "about 320 setter links" is a different metric from the census.
- Three different Talk To durations (0.4-0.8 s, 3 s and 13 s).
- 14 conflicting files should be 15.
- The corrections section leaves the corrected text in place and misattributes the 1,494/1,504 run.
- "Routines write nothing" against "3 of those write state".
- "9 of 34" and "48 timed pulses" cannot be reproduced. Decrement is missing from class B.
- "Nothing here is implemented" against the committed fix.
- The UpdateSharedNpcs fix is per NPC, not per scene, and becomes dead code under principle 3.

## How far the verification goes

- The verifiers were adversarial but ran on a smaller model. Several findings were downgraded (critical to major, major to minor) rather than refuted; the appendix shows the adjusted severity and the verifier's correction.
- Some counts were computed by one agent and not re-run by its verifier. They are marked as such in the appendix: whole-game 1,513/3,167 holders, the timer start-cause numbers in DS-6, and SC-3's game-wide 263/152/17.
- Nothing about two games was tested. Every recommendation that depends on engine behaviour (dispatch stack, replaying withheld calls, the lifecycle getter) is phrased as an experiment to run first.

## Strengths to keep

- [CONS] Every whole-game census figure reproduces exactly from `uv run tools/mission-census.py --all`: 310 bricks, 17,105 values, 1,617 states, 23,643 inputs, each cause row, 643/3,667, 35,436, 9.1%, 14,953 scenes, 18.6%, 83.5%, 56.4%. So does the Dartmoor column at L138-154 from `--brick 004f945201f83ab1`.
- [CONS] The prompt table (L33-38) and its derived counts reproduce exactly from `prompt-coverage.py --all`: 183 prompts in 32 bricks, 8/75/98/2 and 7/44/131/1, 127 of 168, 60 one-shot, 22 and 6, 302 and 16. L507's 175 of 183 is consistent with it (44+131).
- [CONS] Dartmoor spot checks match: 401 of 440 scenes have no incoming pin (and none receives a Start pin); the three butler prompts share the outcome 'Escorting Investigator to Zacharys room'; the first two read the same five offer inputs; E0's 42 values + 14 states are all valuebool_basic and state; there are no SetCurrent links (supports the L446 correction); E9's 271/165/4 totals add to 440.
- [CONS] The doc states its evidence limits honestly (L62-71, L165-167, L393-394, L440, L500-502) and keeps solo results apart from claims about two games.
- [CONS] The core direction is sound: single-writer by cause, replicating leaves rather than computed conditions, ordered commands with idempotency keys for non-idempotent ops, fencing epochs, and hash-based drift detection.
- [DIST] Write origin is assigned by cause rather than by 'the host writes everything' (L110-129). This is the right generalisation of single-writer ownership to a game where guests run scenes, and it is backed by a reproducible whole-game census (my run of tools/mission-census.py --all reproduces the L138-154 table exactly).
- [DIST] Release carries the sequence number of the owner's last write, and neither game treats the scene as over before applying it (L301-304). This is a correct causal barrier and removes the 'scene done, state unchanged' prompt-reoffer race without a timer.
- [DIST] Principle 2 (replicate sources, derive views) is supported by data: L54-60 shows 120/133 and 128/150 watched gates are computed wrappers. Moving to leaf values and states removes a whole class of unwritable 'corrections'.
- [DIST] The doc separates naming a pattern from showing the engine allows it (L107-108) and backs the scene-hold lever with solo experiments (E2, E10, E11, E12), including negative results.
- [DIST] Staged rollout with a shadow phase (stage 4: send and compare, apply nothing) and observable agreement (principle 6, the F2/test-channel status) is sound practice for replacing replication in a live system.
- [DIST] Epoch fencing on mission restart matches existing Session behaviour (Session.cpp:1203-1204 drops mismatched-epoch events). Planned property tests over SimNetwork with loss, delay, duplication and cuts (L362-364; core/tests/SimNetwork.h:12) are the right verification harness for the invariants listed.
- [DIST] Making refusals and non-repairable keys explicit and logged (L346-347), not silently corrected, follows the fail-visible principle.
- [SCENE] The diagnosis is right and general: both games run the whole mission script, so most state has two writers. Single-writer ownership by cause, with fencing, is the right model.
- [SCENE] Holding at the controller's notification (E11) is the right kind of lever: it does not depend on the scene and is the same for every controller. E10 and E12 honestly record its limits (announcements overwrite cached flags; held controllers miss stops).
- [SCENE] Experiments come before design commitments, and each claim is marked with its limits ('one mission, one session, no second game'). The 'Corrections the experiments force' section is good practice.
- [SCENE] Class B (ordered, idempotent commands) is separated from class A registers, and the doc explicitly rejects 'resend until visible' as what applies increments, NextState and toggles twice.
- [SCENE] Release carries the sequence number of the owner's last write (L301-304). This closes a real reopen-the-prompt race.
- [SCENE] Routines are left out of run-once. The decision is backed by data (they write nothing) and by the observation that progress cannot move between games.
- [SCENE] The NPC driver policy is kept as a pure, unit-testable function, and core gets property tests over the simulated network (L362-364). Those tests should be extended with the scene lease invariants in SC-1, SC-4 and SC-5.
- [SCENE] The 'clash caused by the test itself' lesson ('a scene is only ever started by its own conditions in the game that runs it, never forced from outside') is the right constraint, and it should also cover the press replay (SC-8).
- [CODE] The per-mission ids at L15-18 are accurate on both branches: Dartmoor butler stages, 'butler consulted', the Dubai terminals and Ingram's photo are in MissionGraph.h on both, and SdkWorld.cpp has more Dartmoor and Ingram special cases on both.
- [CODE] The 'ten or more tuned time constants' claim holds: each branch has nine *Ms constants in WorldScript.cpp, plus 5 s story timers in SdkWorld.cpp and StoryAuthority.h, and c_StoryClaimGrace in Session.cpp on protocol 50.
- [CODE] MissionPresence::LocalWrite is described correctly: on main only, it swallows SetFalse while the partner holds true (origin/main MissionPresence.cpp:135-144).
- [CODE] The per-prompt bookkeeping names exist where the document says: once and SetConsumed on main; consumed, consumedFor, Reserves (cast reservation) and completedDestination on protocol 50.
- [CODE] The gate writer does try SetCurrent first (SdkWorld.cpp:11250). ProbeTest, SceneHold, SimNetwork (loss, duplication, reorder, cuts) and FakeWorld exist, and the two new core tests are present.
- [CODE] The prompt and census tables add up: 183 prompts per column, 175 of 183, 18,123 single-cause inputs = 76.7%, 552 = 86.8%, 23,643 in total.
- [CODE] The statement that the receive rate gate currently drops story messages is accurate (Session.cpp:1206-1209), and so is the epoch tagging of world events.
- [PLAN] The stages put shadow mode (stage 4) before any applied behaviour, which is the right strangler-style move. It only needs to stay on through stages 5 and 6 as the regression signal.
- [PLAN] The doc is explicit about the limits of its evidence (L62-71, L163-167, L393-394, L440, L502): solo-only results, heuristic labels and single samples are all marked as such.
- [PLAN] Core holds pure policy (ChooseNpcOwner, ownership tables) and is tested against a deterministic SimNetwork that already models jitter, loss, duplication and cuts. That is a sound base for deterministic simulation testing.
- [PLAN] Principle 8 is phrased as declared exceptions, each with a reason and a test, not as an absolute ban, and stage 7 removes per-mission entries one at a time.
- [PLAN] Mechanism 4 (hash of the keys found at scan, named missing keys, one state hash tagged with a sequence number, status exposed to the test channel) gives assertions that can be automated across both games.
- [PLAN] Acknowledged release, carrying the sequence number of the last write (L301-304), deals correctly with the prompt coming back for a round trip.
- [PLAN] Making the drop of a former owner's messages a principle (4), and starting a new epoch on restart, matches established fencing practice.
- [EVID] The tools read the installed game's data by template and class name and work on any mission. They list what they could not sort instead of dropping it, and the report states its own limits (L62-71, the census docstring).
- [EVID] Class B is grounded in real counts: the 25 increments, 22 NextState and 9 toggles on Dartmoor match a recount of the links exactly, and 'resent until acknowledged, never until visible' is the right fix for non-idempotent writes.
- [EVID] The scene-hold work went the right way. E2 found that forcing the getter does not work, E10 found that the cached flag gets overwritten, E11 found the notification hook that holds, and E12 found that a held controller misses stops and drew the right rule from it (hold only before start, re-announce on release). The lever is the same for every scene.
- [EVID] Many limits are stated honestly: 'Naming the pattern is not evidence' (L107-108), the experiments 'show what the engine allows, not how two games behave' (L393-394), and the bug write-up ends with 'one run each' (L484).
- [EVID] Staging with shadow mode (stage 4: send and compare, apply nothing) before acting, failing open, and observable agreement (hashes, keys named on mismatch) are the right practice for validating replication before it changes behaviour.
- [EVID] Replicating leaves and deriving computed conditions locally, instead of replicating EnableConditions wrappers, matches the evidence from both branches (120 of 133 and 128 of 150 watched values are computed wrappers).

## Appendix: all findings

| Severity | Verdict | Id | Lines | Title |
|---|---|---|---|---|
| major | confirmed | [ACC-1](#acc-1) | L205-207, L378-379, L514-515 | Live pin-event replication (Coop_Pin) on both branches is not mentioned, and stage 6 does not remove it |
| major | confirmed | [ACC-2](#acc-2) | L88-91, L200 | Replayed voice lines write mission state in the non-owner |
| major | partly | [ACC-3](#acc-3) | L85-87, L95-96, L117-124, L146, L297-300 | MissionPresence condition union (Coop_Presence) is an unmentioned replication path that conflicts with principles 2 and 5 |
| major | confirmed | [ACC-4](#acc-4) | L178-182, L221-225, L120 | 'Protocol 47 does it for one narrow case' is inaccurate: main already intercepts by cause and proposes guest writes to the host |
| major | confirmed | [ACC-5](#acc-5) | L294-300, L401 | The getter hook used for lifecycle conditions is not general in the current code |
| major | partly | [fig-player-role](#fig-player-role) | L242-245, L263-265, L272-274, L493-495, L499-501 | The player is not a scene role in the data, yet the design needs it in every cast |
| major | confirmed | [fig-cast-unresolvable](#fig-cast-unresolvable) | L246-248, L288-290, L405, L245, L258-262 | E9 overstates how many casts are known from data, and L246-248 contradicts it |
| major | partly | [fig-mixed-holders](#fig-mixed-holders) | L117-124, L156-160, L169-176, L186-188, L190-198 | Per-input cause rule and per-entity state classes give one register two origins |
| major | confirmed | [fig-e8-open-or-answered](#fig-e8-open-or-answered) | L343-344, L403, L460 | E8 is reported answered and also cited as open, and it answers a different question |
| major | partly | [DS-1](#ds-1) | L82-85, L169-176, L178-182, L195, L331-333, L346 | "One order for all" is not achieved: origins apply natively before the host sequences, and derived latches that diverge are never detected |
| major | confirmed | [DS-2](#ds-2) | L126-129, L131-132, L178-179, L219-225 | No provenance rule: a replicated apply passes through the same hook that swallows or proposes writes |
| major | confirmed | [DS-3](#ds-3) | L331-333, L347, L178-182, L399 | A hash "tagged with the sequence number it reflects" cannot match on a guest with unacknowledged local writes, and the repair it triggers replays effects |
| major | partly | [DS-4](#ds-4) | L193, L196, L343, L345, L379, L521-522 | Reconnect is a mid-mission late join, but the design has no snapshot-plus-log resync and today's epoch does not change on disconnect |
| major | partly | [DS-6](#ds-6) | L122, L124, L156-160, L194, L221, L280-287 | "Timer or random -> host" and "unsorted cause -> host" lose writes whose trigger only happens in the guest |
| major | confirmed | [DS-7](#ds-7) | L92-94, L131-132, L161-162, L179-182, L255-257 | The fencing token is not on the write path, and the host cannot check "from a cause it owns" |
| major | partly | [EV-1](#ev-1) | L117-124, L126-128, L156-160 | The cause-to-origin table sends player-caused kinds to the host, so a guest's own writes are swallowed in its game and never happen in the host's |
| major | partly | [EV-3](#ev-3) | L131-132, L221-225, L384-385 | The claim that the hook cannot see who signalled a write is contradicted by the mod's own code; runtime attribution is available |
| major | partly | [EV-4](#ev-4) | L235-252, L263-265, L288-290, L404-405, L493-495 | Scene statistics leave out every Talk To scene, and no role binds the player, contradicting 'its other role is that player's 47' |
| major | partly | [CMP-1](#cmp-1) | L186-187, L328-330, L392, L178-182 | Catalogue keys and classes are assumed to be the same in both games, but the mod allows different game builds by default and member ids change between builds |
| major | confirmed | [CMP-2](#cmp-2) | L126-129, L219-225, L255-257, L352-358 | The swallow-by-cause decision must be made synchronously in a pin hook on arbitrary threads; the design never states this threading and consistency contract |
| major | confirmed | [CMP-3](#cmp-3) | L17-18, L90, L200, L399, L379 | Voice, narration and UI cues have no mechanism; E1 shows applied state replays narration, and the 9 tuned voice timing constants survive every stage |
| major | partly | [ORD-1](#ord-1) | L378, L54-60, L88-91, L384-385 | Stage 5 stops the non-owner's scene before anything can carry that scene's writes, so mission state regresses and the gate does not measure it |
| major | confirmed | [ORD-2](#ord-2) | L379, L384-385, L229-231 | The stage 5 before 6 argument holds only for guest-originated writes; host-to-guest class A/C can come first |
| major | confirmed | [ORD-3](#ord-3) | L255-257, L311-314, L376, L92-94 | Stage 5 depends on generation fencing from stage 3, but stage 3 is conditional and main has no fencing |
| major | partly | [ORD-4](#ord-4) | L368-380, L373, L229-231 | No runtime switch or rollback per stage; the new path and the deletion of the old one ship together; one protocol number for several wire changes |
| major | confirmed | [SC-1](#sc-1) | L196, L255-257, L315-317, L269-271, L403, L460 | Moving an NPC's driver while its story scene runs is left undefined, and 'scene owner = NPC driver' would move a running scene |
| major | partly | [SC-2](#sc-2) | L99-100, L294-300, L343, L401, L407, L421-423, L433-434, L460 | Letting go of a hold creates a rising edge the game never saw: handovers and fail-open re-run scenes that already ran in the other game |
| major | confirmed | [SC-3](#sc-3) | L242-245, L255-257, L263-265, L278-279, L493-495 | The player's role exists in the data and the census does not read it; the rules for the presser and for scenes with only 47 rest on that gap |
| major | confirmed | [SC-5](#sc-5) | L255-262, L280-287, L311-317, L460 | Which game holds each story scene by default, and when holds are applied, is never stated |
| major | confirmed | [SC-6](#sc-6) | L419-420, L432-434, L460, L497-502 | The release lever is shown only for condition operations; most story scenes also read a state or value directly |
| major | partly | [SC-9](#sc-9) | L74-78, L278-279, L288-290, L305-307, L378 | The follow-on rule contradicts itself, and the gap between a Talk To and its escort lets the escort start in the wrong game |
| minor | partly | [ACC-6](#acc-6) | L368-374, L389-392 | Order of work bases on origin/main, which lacks every tool and probe the gates require |
| minor | confirmed | [ACC-7](#acc-7) | L476-484 | The UpdateSharedNpcs fix is per NPC, not per scene, and the text overstates it |
| minor | confirmed | [ACC-8](#acc-8) | L193, L334-335, L345 | Session drops only epoch-tagged events, and drops them after transport delivery |
| minor | confirmed | [ACC-9](#acc-9) | L361 | Conflict count is 15 files, not 14 |
| minor | confirmed | [ACC-10](#acc-10) | L235, L240, L282, L404-405 | Dartmoor scene counts disagree within the document |
| minor | confirmed | [ACC-14](#acc-14) | L54-60 | Several load-bearing figures cannot be reproduced from the repo |
| minor | partly | [fig-scene-universe](#fig-scene-universe) | L235-248, L282, L404, L405 | 440 and 474 Dartmoor scenes; the scene statistics exclude every Talk To scene |
| minor | partly | [fig-routines-write](#fig-routines-write) | L88-91, L238-241, L266-271, L404 | "Routines write nothing" is contradicted by the doc's own count |
| minor | confirmed | [fig-corrections-stale](#fig-corrections-stale) | L54-60, L442-447 | The corrections section leaves the corrected text in place and misattributes the 1,494/1,504 run |
| minor | confirmed | [fig-setter-links](#fig-setter-links) | L113-115, L138-149 | The "about 320 setter links" figure uses a different metric from the census table that follows it |
| minor | confirmed | [fig-talkto-duration](#fig-talkto-duration) | L74-78, L278-279, L404, L461 | Three different durations for "the Talk To scene" |
| minor | confirmed | [fig-unsourced](#fig-unsourced) | L76-78, L201-203, L398 | Several figures cannot be reproduced by the named tools |
| minor | confirmed | [fig-stale-plan](#fig-stale-plan) | L284-286, L373, L389-392 | Order of work and experiment cross-references are stale after the experiments |
| minor | partly | [DS-5](#ds-5) | L301-304, L315-317, L344, L348, L437-438, L460 | Ownership without a lease: a connected owner whose scene never releases holds its cast indefinitely |
| minor | partly | [DS-8](#ds-8) | L186-187, L192-193, L200-203, L346-347, L398, L402 | Class B ordered commands are avoidable for nearly all stateful ops; classifying keys rather than writes makes repair unnecessarily lossy |
| minor | confirmed | [DS-9](#ds-9) | L88-91, L238-241, L266-271 | "Routines write nothing" contradicts the doc's own data; state-writing routines still run in both games |
| minor | partly | [DS-10](#ds-10) | L178-179, L334-335 | Exempting story messages from the rate gate is not enough: a sequenced log must not be silently dropped anywhere |
| minor | partly | [EV-2](#ev-2) | L131-133, L156-167, L181-182 | The label accuracy evidence is too weak, and a label gives a kind of cause, not which game owns it |
| minor | partly | [EV-5](#ev-5) | L88-91, L238-241, L266-271, L404 | The 'routines write nothing' premise is contradicted by the doc's own numbers and unsupported by the census |
| minor | partly | [EV-6](#ev-6) | L343-344, L403, L460, L269-271 | E8 is cited for picking up a scene mid-run, but it only released a scene that had never started |
| minor | partly | [EV-7](#ev-7) | L181-182, L186-187, L193, L200-203 | The catalogue cannot key NextState operations, the class B case it was built to handle |
| minor | partly | [EV-9](#ev-9) | L82-84, L104-106, L178-182, L346 | One key in six can be written by causes with different owners, so ownership is not single-writer per key |
| minor | confirmed | [EV-10](#ev-10) | L249-251, L404, L461-466, L497-502 | Single-sample experiments are stated as general results, and E13 does not observe double execution |
| minor | partly | [EV-11](#ev-11) | L221-225, L449-455, L399, L373 | Swallowing setters at scale is called 'new and unproven' but no experiment tests it; other load-bearing assumptions are unlisted too |
| minor | partly | [CMP-4](#cmp-4) | L117-124, L142, L163-164, L205-207, L523 | Kills and other excluded channels re-run the game's own consequence wiring in the receiver, yet the cause table has no row for NPC life or death, the largest outside cause |
| minor | partly | [CMP-5](#cmp-5) | L192, L214-218, L331-333, L398 | Class A is specified, tested and transported for booleans only; about 13% of mission values are int or float, and the census misses a whole int type |
| minor | partly | [CMP-6](#cmp-6) | L178-182, L194-196, L258-262, L301-304, L315, L318-324, L328-333, L341-348 | No protocol specification: no message table, no scene-ownership state machine, and invariants not tied to transitions |
| minor | confirmed | [CMP-7](#cmp-7) | L174-176, L178, L194, L334-335 | Ordered, never-dropped, per-change delivery has no flow control, coalescing or memory bound, while today's paths cap and drop |
| minor | confirmed | [CMP-8](#cmp-8) | L126-129, L229-231 | The 'host-originates-everything' fallback without the input-pin hook cannot be enforced and reproduces dual writers |
| minor | partly | [ORD-5](#ord-5) | L373, L376, L378, L380 | Gates cannot be evaluated as written: no thresholds, no comparison tool, one-run samples, and no established baseline |
| minor | partly | [ORD-6](#ord-6) | L369, L375-380, L382-384, L471-484 | Most gates need two people, and the test bot cannot exercise scenes; stage 7 multiplies paired sessions |
| minor | confirmed | [TEST-1](#test-1) | L362-364, L92-94, L99-100, L178-182, L301-304, L326-333, L345 | The property-test list misses the protocol's main invariants, and the test harness cannot yet reproduce the bug class |
| minor | partly | [P8-1](#p8-1) | L156-160, L126-129, L101-102, L380 | Defaulting a quarter of inputs to the host loses guest actions silently, and stage 7 cannot see it |
| minor | partly | [ARCH-1](#arch-1) | L352-359, L221-225, L131-133, L165-167 | The doc does not say where cause attribution and the swallow decision live, and the catalogue classification has two unchecked implementations |
| minor | partly | [TEST-2](#test-2) | L379, L64-66, L219-220 | Stage 6's coverage gate checks Talk To inputs being sent, using a protocol 47 log line, not leaves applied |
| minor | confirmed | [ORD-7](#ord-7) | L377, L382, L334-335 | Stage 4 shadow traffic goes through the story receive rate gate, so dropped messages show up as false differences |
| minor | partly | [SC-4](#sc-4) | L242-245, L258-262, L348, L497-501 | 'One scene in six' understates the case that matters: 28% of story scenes have several NPCs, and a refused one has no path to ever run |
| minor | partly | [SC-7](#sc-7) | L427-435, L229-231 | The SceneHold hook freezes every scene in the game if unhooking fails, finds its slot by index only, and has no fallback |
| minor | partly | [SC-8](#sc-8) | L263-265, L280-281, L318-324, L454 | Talk To press: the latency budget is missing, and a refused or late press can fire later on its own |
| minor | partly | [SC-10](#sc-10) | L101-102, L272-274, L294-296, L493-495 | A Talk To token shared by both games contradicts 'a player is in one conversation at a time' and principle 5 |
| minor | partly | [SC-11](#sc-11) | L88-91, L200-203, L221-225, L156-161, L453 | The E5 fallback brings back double execution and double lines |
| minor | partly | [SC-12](#sc-12) | L343-344, L403 | E8 is cited as if it allowed picking up a scene in the middle; it shows a released scene restarts from the top |
| minor | confirmed | [SC-13](#sc-13) | L471-484 | The 'general' fix in UpdateSharedNpcs is keyed by NPC, not scene, and is made obsolete by principle 3 |
| nit | partly | [ACC-11](#acc-11) | L311-317, L376 | Generation fencing already exists on main; ChooseNpcOwner has six story inputs to remove |
| nit | partly | [ACC-12](#acc-12) | L402, L446-447 | The SetCurrent correction may also apply to both branches' StoryState replay |
| nit | partly | [ACC-13](#acc-13) | L229-231, L427-436 | SceneHold is described as 'dependable' but has no build validation or fallback |
| nit | confirmed | [ACC-15](#acc-15) | L379 | The 'Both 5 s resends' to delete are not identified |
| nit | confirmed | [ACC-16](#acc-16) | L3, L479-481 | 'Nothing here is implemented' does not match the committed fix and experiment code |
| nit | partly | [fig-share-framing](#fig-share-framing) | L156-160, L163, L242, L258-259 | Headline shares need their bases stated |
| nit | partly | [EV-8](#ev-8) | L156-167, L195, L68 | Several cause-label heuristics are wrong for specific types, and the walk-through treats unknown templates as wires |
| nit | partly | [EV-12](#ev-12) | L58-60, L113-114, L156-157, L238-240, L404, L442-447 | Stale and inconsistent figures remain in the body |
| nit | partly | [OBS-1](#obs-1) | L373, L97-98, L326-337 | "One log vocabulary" is undefined; structured events and counters are needed for gates and principle 6 |
| nit | partly | [P8-2](#p8-2) | L101-102, L380, L15-18 | Principle 8 is only enforced at stage 7, and MissionGraph.h mixes engine-template ids with per-mission ids |

### ACC-1

**Live pin-event replication (Coop_Pin) on both branches is not mentioned, and stage 6 does not remove it** (major; reviewer said major; verifier: confirmed). Lines: sync-design.md:L205-207, L378-379, L514-515

**Claim.** The document says replicating pin events is something from protocol 46 and earlier (L514). In fact both branches still send pin events through Coop_Pin and replay them, and they cover exactly the keys the design puts in classes A and B: ProgressFlag, StoryState, MissionValue, Objective, Pickup, CameraScan, Conversation, Narrator and StoryReveal. Stage 5 keeps 'today's replication'. Stage 6 deletes only computed-gate replication, the correction loop and the 5 s resends. So once class A/B application ships, the same keys have two writers on two channels: host-ordered state and Coop_Pin replays. That breaks principle 1 and brings back double application.

**Evidence.** WorldScript.h:23-27 (Source enum). WorldScript.cpp:145-156 ReplayInput: ProgressFlag and MissionValue use SetTrue, StoryState uses SetCurrent. Main has the same at origin/main:plugin/Src/WorldScript.cpp:144. SdkWorld.cpp:11054 calls Tell("Coop_Pin", ...). SdkWorld.cpp:11881 calls PrepareReplay on receipt. origin/main:plugin/Src/SdkWorld.cpp:10883 sends Coop_Pin or Coop_ActionRequest.

**Recommendation.** Add a table listing every Coop_* channel on both branches (Pin, ActionRequest, Presence, Voice, Story, StoryState, Talk, TalkRequest, Gate, QuestItem, Kill, Challenge, BodyOutfit, Aware) with the state class each one carries and the stage that retires or keeps it. Put 'Coop_Pin replay of class A/B keys deleted' into the stage 6 deliverables, or turn Coop_Pin into the class-B command transport carrying (origin, sequence). Correct L514.

**Verifier.** Doc never names Coop_Pin (grep finds nothing). HEAD still sends it at SdkWorld.cpp:11054 and 9880, and main at 10883. WorldScript.cpp:145-154 maps ProgressFlag, MissionValue and StoryState to SetTrue or SetCurrent replay, the same key classes as A/B. L514 lists 'replicate every pin event' as a rejected protocol-46 alternative, but a filtered form is live today. Stage 5 says 'today's replication' stays. Stage 6 deletes only gate replication, the correction loop and the resends, so a dual-writer window is not addressed.

### ACC-2

**Replayed voice lines write mission state in the non-owner** (major; reviewer said major; verifier: confirmed). Lines: sync-design.md:L88-91, L200

**Claim.** The document treats voice as a presentation event that follows the scene owner, and principle 3 says the non-owner gets the scene's effects 'as state, voice and NPC motion'. On both branches, a partner's line replayed locally dispatches its start and end outputs into the local scene. That sets flags, one-liner states and conditions locally (LineOutput::Partners and ChainPeerVoice), so voice replay is itself a second writer of mission state. The design does not account for this.

**Evidence.** WorldScript.h:208-213: 'what it sets off here (a flag, an actor one-liner's state, a condition) is the partner's line's'. WorldScript.h:273-279 DispatchPeerVoiceOutput runs the game's own dispatch inside a ReplayScope. HitmanCoop.cpp:2668-2673 carries the comment 'mission flags, conditions and one-liner states hang off it', and main has the same detour.

**Recommendation.** State that a line replayed in the non-owner is presentation only. Either swallow its outputs (no local dispatch of OnStart/OnDone into the scene) or count the writes they cause as duplicates dropped by cause. Tag voice cues with the scene owner's epoch and revision. Add a core or plugin test showing that a replayed line changes no class A/B key.

**Verifier.** WorldScript.h:208-213 and 273-279 and HitmanCoop.cpp:2668-2673 show a replayed partner line dispatches its outputs into the local scene (flags, one-liner states, conditions) inside a ReplayScope. The design treats voice only as a presentation event (L88-91, L200). E1 (L399) says voice 'cannot be attributed' and nothing covers this write path.

### ACC-3

**MissionPresence condition union (Coop_Presence) is an unmentioned replication path that conflicts with principles 2 and 5** (major; reviewer said major; verifier: partly). Lines: sync-design.md:L85-87, L95-96, L117-124, L146, L297-300

**Claim.** Both branches hook IBoolCondition getters for volumes, values, hero keywords (disguise), delayed volumes and story gates, and answer 'local OR partner'. Each game sends its own observation over Coop_Presence. This replicates computed and per-player conditions, which principles 2 and 5 forbid, and the document never names it. The cause table has no row for area triggers (1,005 writing inputs game-wide, 38 on Dartmoor, L146), so they fall to the default 'host'. That would drop a guest-only occupancy unless this union path survives. The document also relies on the same getter hook for scene lifecycle (L297-298) without naming it.

**Evidence.** MissionPresence.h:13-36 (State local/peer, Active() = local || peer) and MissionPresence.h:38 (Kind Volume, Value, HeroKeyword, DelayedVolume, StoryGate, Probe). MissionPresence.cpp:36-44: Observe returns PeerTrue || original. SdkWorld.cpp:11743 sends Tell("Coop_Presence"), and SdkWorld.cpp:9734-9741 receives it. On main, the input-pin detour swallows SetFalse while the peer holds true: origin/main:plugin/Src/HitmanCoop.cpp:2663-2665.

**Recommendation.** Add an explicit state class for condition inputs observed per player and merged across players (for example union of occupancy). Each player's game originates its own bit, and the mission reads the merge. Or state that MissionPresence stays and say how it interacts with drop-by-cause. Add area-trigger and hero-keyword rows to the cause table.

**Verifier.** Checked MissionPresence.h:13-38 and .cpp:36-44, and the doc origin table versus the census table. The core gap holds. The 'no row for area triggers' claim is true only for the origin table.

**Corrected claim.** MissionPresence/Coop_Presence is a live peer-union path (volumes, values, hero keyword, delayed volume, story gate; Active() = local || peer; SdkWorld.cpp:11743 sends, 9734 receives). It replicates per-player and computed conditions, which sits against principles 2 and 5 and class E ('Not sent'). The doc names it only in passing at L224 as LocalWrite. Correction: area triggers do have a row in the census table (L142, 1,005 / 38). What is missing is a row in the origin table (L113-120), so they fall to the 'host' default.

### ACC-4

**'Protocol 47 does it for one narrow case' is inaccurate: main already intercepts by cause and proposes guest writes to the host** (major; reviewer said major; verifier: confirmed). Lines: sync-design.md:L178-182, L221-225, L120

**Claim.** Main's input and output detours swallow much more than SetFalse on occupancy. GateTalk turns Talk To activations and presses into host requests. RequestAction swallows a guest's mission outputs from Source::Action and sends them as Coop_ActionRequest. Rising edges of ProgressFlag from private actions are also proposed to the host. That is a working propose-to-host path for guest-caused writes on the base branch. The cause table (L120) says 'that player's game' originates such writes, while main has the host approve them. The design neither reuses this path nor says it retires it. Protocol 50 has dropped Coop_ActionRequest but swallows Talk presses (InterceptTalkPress).

**Evidence.** origin/main:plugin/Src/HitmanCoop.cpp:2630 (RequestAction in NoteScriptPin) and 2639-2675 (GateTalk on output and input). origin/main:plugin/Src/WorldScript.cpp:320-333 RequestAction and 344-382 GateTalk. origin/main:plugin/Src/SdkWorld.cpp:10853-10858 and 10877-10881 send Coop_ActionRequest. HEAD: HitmanCoop.cpp:2657-2663 InterceptTalkPress and 2689-2697 BlocksReplay/RepeatsPeerVoice. HEAD has no Coop_ActionRequest (rg).

**Recommendation.** Rewrite L221-225 to list the existing swallow sites on each branch: LocalWrite, GateTalk, RequestAction, BlocksReplay, RepeatsPeerVoice, SuppressFalse on main; InterceptTalkPress, BlocksReplay, RepeatsPeerVoice, SuppressFalse on 50. Decide whether a guest action is proposed to the host (main's model) or originated by the guest and ordered by the host (L120), and name ActionRequest as the code stage 6 replaces.

**Verifier.** origin/main HitmanCoop.cpp:2630 calls RequestAction in NoteScriptPin. 2639-2675 has GateTalk on both output and input. WorldScript.cpp:320-333 RequestAction swallows a guest's Source::Action outputs and queues them for the host, which sends Coop_ActionRequest (SdkWorld.cpp:10857, 10883). HEAD has no Coop_ActionRequest. L221-225 says main swallows 'one narrow case', which is inaccurate. The doc's claim that every setter decided by cause is new stays fair, but the existing propose-to-host path and its conflict with L120 are not addressed.

### ACC-5

**The getter hook used for lifecycle conditions is not general in the current code** (major; reviewer said major; verifier: confirmed). Lines: sync-design.md:L294-300, L401

**Claim.** The design has busy, 'any Talk To playing' and 'not terminated' conditions follow the replicated lifecycle 'through the getter hook'. The only getter hook in the code is MissionPresence. It has six fixed kinds, binds one condition class (vtable slot) per kind, and accepts only getters that match two byte patterns. E3 used the Probe kind, which is one class at a time and has to be released before another class can bind. Hooking the lifecycle-reading condition classes of every scene is unproven, and the document presents it as available.

**Evidence.** MissionPresence.cpp:46-49 (one hook per Kind). MissionPresence.cpp:59-79 StockGetter accepts only `movzx eax,[rcx+off]; ... ret` patterns. MissionPresence.cpp:84-104 Register refuses a second slot for a kind already bound. MissionPresence.h:37 ('Probe ... one condition class at a time') and MissionPresence.h:49-52 (Release).

**Recommendation.** Use mission-census.py to list which condition classes read scene lifecycle and check that each one's getter can be hooked. Make 'generic lifecycle condition override' an explicit experiment with a gate before stage 5. Define the behaviour when a class cannot be hooked (fail open: the non-owner keeps its native lifecycle conditions, logged by name).

**Verifier.** MissionPresence.cpp:46-49 has one hook per Kind. 59-79 StockGetter accepts only two byte patterns. 84-104 Register refuses a second slot for a bound kind. The doc relies on 'the getter hook' for general lifecycle conditions (L294-300) with only E3's single Probe case as evidence, and gives no fallback when a condition class cannot be hooked. Principle 7 and L229 cover only the pin hook.

### fig-player-role

**The player is not a scene role in the data, yet the design needs it in every cast** (major; reviewer said major; verifier: partly). Lines: sync-design.md:L242-245, L263-265, L272-274, L493-495, L499-501

**Claim.** The doc gives three incompatible accounts of the player's place in a scene. L244 says "no sampled scene had the player as a role". L263 says a Talk To "has to run in the presser's game, because its other role is that player's 47". L494 makes it a rule that "a scene's cast includes the player's own role". The game's data agrees with L244 only. Under the design, the contention key is the cast (L272), and that cast comes from the catalogue's role providers (L288-290, E9). Such a cast never contains the player, so the rule from the 194-restart clash (L486-495) has no input. The figure "five scenes in six have one participant" is also NPC roles only. Once the player counts, every Talk To and every scene where 47 speaks has several participants, so the "one-participant owner = NPC driver" shortcut (L255-257, L499-500) does not hold for exactly the scenes the design is built around.

**Evidence.** In the Talk To template (blueprint 00c0e761c7c18ea7, factory 0x350a2f02b2459d; and 0091b55e6c41f785), the DramaSituation has m_aRoles = ['Role'] only: one role. 47 is a separate `HeroStandIn` (zherostandin) member, not a role. The Dartmoor brick has 541 role providers: npcactor 286, zactorproviderapproach 245, zactorprovidercollection 10. None is hero-typed or hero-named (0 found). "Talk to Butler" (L245) has roles Alexa and Butler, no 47. The "one scene in six" figure (L259) is the whole-game 2,462/14,902 = 16.5%. On Dartmoor it is 94/436 = 21.6%, about one in five.

**Recommendation.** Reconcile L244, L263 and L494 into one statement. The player participates through the template's HeroStandIn, not a role. Define the cast key explicitly as {NPC roles from the catalogue} ∪ {the presser's player for Talk To, and any scene whose HeroStandIn or 47 dialogue is wired}. Say where that second part comes from. Then re-derive the "one participant" share with the player counted, or drop the 5-in-6 shortcut. Fix L263's justification: the Talk To runs in the presser's game because of the HeroStandIn and the press, not because of a 47 role.

**Verifier.** The internal contradiction is real: sync-design.md:L244 says no sampled scene had the player as a role. L263 says a Talk To's 'other role is that player's 47'. L494 says 'a scene's cast includes the player's own role'. The cast is taken from the catalogue (L288-290, E9), and the role providers contain no player, so L494 has no input. I checked mission-census on Dartmoor: 541 roles, all bound through NPC actors or providers. The 'one participant' shortcut is overstated, though. L263 deals with Talk To explicitly (a press demands the NPC), and the 'five in six' figure is stated as NPC roles only. 'One scene in six' is whole-game (16.5%). The census gives 94 of 436 (21.6%) on Dartmoor, so about one in five there. I did not check the template's role count.

**Corrected claim.** L244, L263 and L494 give inconsistent accounts of whether the player is in a cast, and the cast key (L272, E9) has no source for the player. This leaves the L494 'player is in one conversation at a time' rule without a mechanism. The 'one participant' shortcut itself is covered for Talk To by L263.

### fig-cast-unresolvable

**E9 overstates how many casts are known from data, and L246-248 contradicts it** (major; reviewer said major; verifier: confirmed). Lines: sync-design.md:L246-248, L288-290, L405, L245, L258-262

**Claim.** E9 says 165 of Dartmoor's 440 scenes are cast "through a provider whose waypoint acts belong to one NPC", so the cast is known before the scene starts. That is the basis for the follow-on rule and the multi-participant hold (L259-262, L288-290). L246-248 says the opposite for those roles: "only the role's name says who it is". Following each provider's m_aWaypoints to their m_rActor/m_pActor, only 146 of the 165 resolve to one NPC per role. In 19 scenes at least one role does not resolve. One of them is the doc's own multi-participant example, "Talk to Butler", whose Alexa role uses a zactorprovidercollection with no waypoints. mission-census.py does not compute the 165 split at all: it only counts direct roles against provider roles.

**Evidence.** Script over brick 004f945201f83ab1 using missiondata (m_aRoles → m_rActorProvider → m_aWaypoints → m_rActor/m_pActor). Roles: direct 286; provider whose waypoints name one actor 234; provider with no waypoints read 11 (mostly zactorprovidercollection); provider whose waypoints name several actors 10. Scenes: all roles direct 271; every provider role resolves to one NPC 146; some role unresolved 19; no roles 4. Examples: "Talk to Butler"/Alexa, "Talk to lawyer 47"/Alexa, "Vent about last called associate"/Alexa, "Tell Lawrence to search by greenhouse"/Patrick, all zactorprovidercollection.

**Recommendation.** Correct E9 to 271 direct, 146 resolved through waypoints, 19 not resolvable from the brick, and 4 with no roles. Delete or rewrite L246-248 so it agrees. State what happens to an unresolvable cast, for example the host grants such scenes only to the game that drives the provider's candidate set, or the cast is read at cast time and the scene held until then. Add this resolution to mission-census.py so the number is reproducible.

**Verifier.** I reproduced it on brick 004f945201f83ab1 by following role, then m_rActorProvider, then m_aWaypoints, then m_rActor/m_pActor. Roles: direct 286, provider resolving to one actor 234, provider with no waypoints 11, provider with several actors 10. Scenes: 271 direct, 146 resolved through waypoints, 19 unresolved, 4 with no roles. So 146 plus 19 equals the doc's 165, and only 146 resolve. Unresolved examples include 'Vent about last called associate' (zactorprovidercollection) and 'Ambient talk' (several actors). One 'Talk to Butler' scene has Alexa on a zactorprovidercollection. L246-248 says 'only the role's name says who it is', which contradicts E9 at L405. The doc says nothing about unresolved casts.

### fig-mixed-holders

**Per-input cause rule and per-entity state classes give one register two origins** (major; reviewer said major; verifier: partly). Lines: sync-design.md:L117-124, L156-160, L169-176, L186-188, L190-198

**Claim.** The cause table assigns origin per writing input: "Other state changing → Nobody: each game derives it" (L123). The state classes assign one class per entity, and class A' is only "a value or state only other state writes" (L195). A holder written both by other state and by an owned cause (a scene, a player, a timer) would be written locally in each game and also replicated from the owner. That is two writers on one register, against principle 1, and the doc does not say which wins. Separately, L158-160 defaults inputs with no single known cause to the host, while L187-188 says an entity that fits no class "is not handled by a fallback".

**Evidence.** Computed with mission-census.py's writing_inputs/holder_causes. Game-wide, 18,722 holders: 1,696 are written only by other state (the 9.1% quoted at L172), and 1,513 (8.1%) are written by other state and at least one other known cause. On Dartmoor, 471 holders: 33 only by other state, 23 mixed. Also 3,167 holders game-wide (16.9%) have no writer in their own brick, so the scan cannot classify them by cause.

**Recommendation.** Add a rule for mixed holders. One option is to treat any holder with an owned writer as class A or B from that owner and swallow the local derived write in the non-owner. Another is to split derivation from replication explicitly. Report the 1,513 and 3,167 counts. Reconcile the host default (L158) with the no-fallback rule (L187): say whether the host default is the declared fallback, and that it is logged by name.

**Verifier.** On Dartmoor I recomputed holder_causes: 471 holders, 33 written only by other state, 23 written by other state plus another known cause, and 59 with no writer in their brick. The 33 matches the doc's 7.0%. The whole-game 1,513 and 3,167 I did not rerun. The gap is real. The L123 cause table assigns origin per input, and class A' (L195) covers only holders written solely by other state. A holder with both an owned writer and a derived writer has two writers per game, with no stated resolution. The sub-claim about the host default (L158) versus 'no fallback' (L187) is weak. One is about inputs with unknown cause and the other about entities fitting no class, so they are not clearly in conflict.

### fig-e8-open-or-answered

**E8 is reported answered and also cited as open, and it answers a different question** (major; reviewer said major; verifier: confirmed). Lines: sync-design.md:L343-344, L403, L460

**Claim.** The experiments table reports E8 as "Yes. Released, the held scene started and ran to its end." The failure table still treats E8 as open: "If it can be picked up (E8) it continues; if not…" and "Whether the other game can pick up a scene it suppressed is experiment E8". The run releases a scene that was held before it started. The failure rows ask whether a scene the lost owner was in the middle of can be continued, which E12 suggests cannot be done with the hold lever: holds apply only before a scene starts.

**Evidence.** L403 against L343-344. E12 (L460): "a hold is applied before a scene starts, never to a running one".

**Recommendation.** Split E8 into E8a, releasing a scene held before start (answered: yes), and E8b, continuing a scene whose owner vanished mid-run (open, needs two games). List E8b under "Still open" and state the fallback now: unfinished effects are lost. Note that revoke after start is unsupported until E8b passes.

**Verifier.** The E8 row (L403) answers 'Can a held scene be let go?' with 'Yes. Released, the held scene started and ran to its end.' That is release before start. The failure table (L343-344) and the related row cite E8 as the open question of whether another game can pick up a scene the lost owner was in the middle of. E12 (L460) says holds apply only before a scene starts, never to a running one. So E8 as answered does not answer the failure-table question, and the doc's fallback for mid-scene loss is left as a conditional.

### DS-1

**"One order for all" is not achieved: origins apply natively before the host sequences, and derived latches that diverge are never detected** (major; reviewer said critical; verifier: partly). Lines: sync-design.md:L82-85, L169-176, L178-182, L195, L331-333, L346

**Claim.** Principle 1 promises that both games apply one host-assigned order. The write path does not give that. Every origin's engine has already applied its own write natively (the setter fired inside its scene or player action) before the host sequences it. When the two games originate writes close together, the guest sees [own write, host write n] and the host sees [host write n, guest write n+1]. The doc relies on that order exactly where it matters: L172-176 says latches (class A') only agree if every input edge arrives in order. A' is never hashed (L331 covers class A only) and is never repaired (L195: 'Follows from its inputs'), so a latch that saw edges in a different order stays wrong for good and nothing reports it. On class A keys, the version check (L180-181) refuses a stale guest write only after the guest has already applied it, and L346 admits there is no undo for B. The real model is per-key single writer plus host-side compare-and-set, not a total order. It only holds where each key has one writer, and the data shows many keys have several.

**Evidence.** Computed with tools/mission-census.py (holder summary, which the doc does not quote): Dartmoor brick 004f945201f83ab1 has 89 of 471 values/states (18.9%) 'written by several kinds of cause'; the whole game has 2,884 of 18,722 (15.4%). These are keys whose writers can sit in different games (for example a scene owned by the guest plus a timer owned by the host, per the L117-124 table). Dartmoor has 33 A' holders; my scratch walk found 52 of their writing causes are other holders' outputs, so A' edges come straight from replicated keys. E1 (L399) shows writes replay side effects (narration), so the transient wrong order is visible to players too. Origin-applies-first is inherent: the doc itself says the setter has already fired in the origin game (L126-129, L221).

**Recommendation.** State the consistency model the design actually gives: each key has exactly one owning game per epoch. Make key ownership explicit, derived from cause ownership. A key whose writers span several causes is leased together with the scene or cause that currently holds it. For such multi-origin keys, a write in the non-owning game is swallowed and sent to the host as a proposal, and the proposing game applies it only when the sequenced write comes back (server-authoritative, no local prediction). Keep optimistic local apply only for single-writer keys. Add A' to the hash, or hash A' separately as an anti-entropy check, and give it a repair path. Add a core property test with two origins writing the same key and a latch over two keys concurrently, asserting both sides reach equal A' state.

**Verifier.** Core holds. Principle 1 (sync-design.md:L82-85) says the host orders everything and both games apply that order. L126-129 and L221 show the origin's engine has already fired the setter natively, so the origin sees [own write, host write] while the other game sees the host order. A' (L172-176) is hashed nowhere: L331 covers class A only. L195 says A' 'follows from its inputs', and I found no repair path for a divergent latch. The overstatement is the label critical. The doc's actual model is one origin per write plus a base-version check (L178-182), and a divergent derived latch is a gap, not a design that cannot work. The doc does not state the weaker consistency model it really gives, so the recommendation to say so is right. I did not recompute the census figures (18.9%, 15.4%, 52 of 33).

**Corrected claim.** The doc claims a total order but delivers per-key single-origin plus host compare-and-set. Multi-writer keys can see a transient wrong order, and A' latches are neither hashed nor repaired. This is a major gap in the consistency model and its detection, not a fatal flaw.

### DS-2

**No provenance rule: a replicated apply passes through the same hook that swallows or proposes writes** (major; reviewer said major; verifier: confirmed). Lines: sync-design.md:L126-129, L131-132, L178-179, L219-225

**Claim.** Mechanism 1 applies a replicated change 'using the entity's native input' (L219) and also swallows 'a setter firing in a game that does not own the cause' (L221). Cause is decided statically per (entity, pin) input (L131-133). The apply signals that same input pin, for example SetTrue on a scene-written ValueBool, in the game that does not own the scene. By the doc's own rule it would be swallowed. If the key defaults to the host, it would instead be proposed back as a new write, creating an echo loop. The host applying a guest's sequenced write hits the same problem. The doc never says how an applied write is told apart from a local one, or how the synchronous and deferred consequences of an apply are handled.

**Evidence.** Detour: plugin/Src/HitmanCoop.cpp:2679ff (OnSignalInputPin), with the existing swallow path at HitmanCoop.cpp:2666. Today this works through a thread-local ReplayScope (plugin/Src/WorldScript.cpp:100, 1009-1017) plus a time-window echo filter: c_ReplayEchoMs = 1000 (WorldScript.cpp:97, used at :746). That is one of the tuned time constants the doc wants removed (L17-18). A thread-local scope covers only synchronous propagation. E11/E2 (L409-434) show controllers learn of condition changes by notification, so some consequences of an apply can land outside the scope.

**Recommendation.** Add an explicit provenance rule to mechanism 1. (a) Every apply or repair runs inside an apply scope. The targeted input always passes and is never proposed. (b) Writes that fire synchronously inside the scope are classified by static cause as usual: derived ones pass, ones owned elsewhere are swallowed. (c) Deferred consequences are judged by key ownership, never by elapsed time. (d) Echo detection compares the applied (key, version), not timestamps. Forbid time-window echo filters in the new path. Add a FakeWorld test where an apply re-enters the hook synchronously, and one where it re-enters on the next tick.

**Verifier.** The doc says an apply uses the entity's native input (L219) and that setters in a game that does not own the cause are swallowed (L221). The doc contains no apply-scope, provenance or echo rule: grep for echo, provenance, re-enter and ReplayScope finds nothing relevant. L224-225 admits that swallowing by cause is unproven. Existing code uses ReplayScope and the time-window filter c_ReplayEchoMs=1000 (WorldScript.cpp:97, :746, :1008). This confirms the gap, and the time-window filter conflicts with the doc's goal of dropping tuned time constants. I did not open HitmanCoop.cpp:2679.

### DS-3

**A hash "tagged with the sequence number it reflects" cannot match on a guest with unacknowledged local writes, and the repair it triggers replays effects** (major; reviewer said major; verifier: confirmed). Lines: sync-design.md:L331-333, L347, L178-182, L399

**Claim.** The host's hash at sequence n covers writes 1..n. A guest that has applied its own writes natively but not yet seen them sequenced (each is at least one round trip in flight) holds a state that is not 'state at n'. The hashes differ even though nothing is wrong. L347 then makes the guest 'take the host's values', which reverts the guest's in-flight write. When the sequenced copy arrives, the write is applied again. Each revert and re-apply fires the value's outputs: narration (E1), A' latches, prompt changes. So the drift detector itself causes visible flapping during normal play, at exactly the moments when the guest is acting.

**Evidence.** Guest-originated writes exist by design (L117-121: a scene, a player act, an NPC driven by the guest). The doc gives no rule for the guest's pending proposals during comparison. E1 (L399): writing a value replayed narration for six clue values, so repair writes are not side-effect free.

**Recommendation.** Use the standard reconciliation rule from client-side prediction. Track the guest's outstanding proposals per key, and have each host write acknowledge the proposal (origin, seq) it carries. The guest compares the hash only when it has no unacknowledged proposals. Alternatively, the host hashes per key with versions and the guest excludes keys that have pending proposals. Only repair after two consecutive mismatches at a quiescent sequence. Mark repair writes so their outputs are logged as repair. Prefer bucketed or Merkle hashes so a mismatch names a key range instead of requesting the whole table.

**Verifier.** L331-333 makes the host send one hash 'tagged with the sequence number it reflects', and L347 has the guest take the host's values on a mismatch. The doc has no rule for guest writes that were applied natively but not yet sequenced. Those exist by design (guest-owned causes, L117-121) and are not in the host's hash at n. Applying the repair would revert them, and the later sequenced copy would re-apply them. E1 (L399) shows writes can replay narration, so the flapping is visible. The doc says nothing to counter this.

### DS-4

**Reconnect is a mid-mission late join, but the design has no snapshot-plus-log resync and today's epoch does not change on disconnect** (major; reviewer said major; verifier: partly). Lines: sync-design.md:L193, L196, L343, L345, L379, L521-522

**Claim.** Stage 6's gate requires 'hash clean across reconnect' (L379), yet late join is out of scope (L521). A guest reconnecting without reloading is exactly a late join of a game that is mid-mission. The failure table says the disconnected owner's 'epoch's ownership table is void' (L343). In today's Session a disconnect does not change the epoch: the host keeps m_Epoch and announces the same epoch to the returning partner. So the fencing (revision, epoch) cannot tell pre-gap state from post-gap state. Class B is 'resent until acknowledged' (L193), but nothing places that outbox above the transport. The connection's reliable queue, and every unacknowledged command in it, is destroyed on drop. Principle 7 makes both games fail open during the gap, so both may run each other's scenes, and the reconnect has no defined way to reconcile class B or scene progress.

**Evidence.** core/src/Session.cpp:219-243 (DropPeer: ResetSceneState, m_Conn.reset() at :232, no ++m_Epoch). core/src/Session.cpp:1266-1307 (HandleHello -> SendSceneInfo with s_Info.epoch = m_Epoch at :1302). The epoch is bumped only on a host mission load (:270-280) or a share-mode change (:1337). The client's Join resets m_Epoch = 0 (:146, :189) and adopts the host's. SendWorldSnapshot (:1436ff) resends bodies, items and world events only. Test Session_ReconnectTakesTheOldPlace (core/tests/TestSession.cpp:2152) covers reconnect at session level, keeping the mission.

**Recommendation.** Pick one. Either bring reconnect-without-reload into scope, with a session incarnation (epoch plus connection generation) in every ownership token and every write id, or drop 'across reconnect' from the stage 6 gate and force a mission resync on reconnect. If it is in scope: (1) keep an application-level outbox of proposals keyed by (origin incarnation, seq) that survives the connection, with host-side dedupe that also survives; (2) on (re)sync the host sends a full class A (+A') snapshot, the ownership table and its current sequence number, then streams the log from there; (3) define what happens to scenes either game ran natively during the gap. Add a SimNetwork test that cuts the link mid-scene with proposals in flight and asserts equal state after resync.

**Verifier.** Code facts verified. DropPeer (Session.cpp:219-243) calls m_Conn.reset() and does not bump m_Epoch. Epoch increments only at :121, :276 and :1337, and Join resets it to 0 at :146 and :189. The doc has no application-level outbox for class B (L193) and no snapshot-plus-log resync. Stage 6's gate (L379) says 'hash clean across reconnect', while L521 excludes only 'late join in the middle of a scene'. The tension is real but narrower than claimed. L343 shows the doc intends a void ownership table on owner disconnect, so the epoch behaviour is a design detail to define, not a flat contradiction. L521 does not clearly cover reconnect mid-mission.

**Corrected claim.** The reconnect gate in stage 6 is under-specified. The doc defines no reconnect resync (snapshot plus ownership table plus class B outbox), and today's epoch does not change on a drop, so fencing cannot tell pre-gap from post-gap state. Either specify it or narrow the gate.

### DS-6

**"Timer or random -> host" and "unsorted cause -> host" lose writes whose trigger only happens in the guest** (major; reviewer said major; verifier: partly). Lines: sync-design.md:L122, L124, L156-160, L194, L221, L280-287

**Claim.** Timers and random picks are host-originated (L122, class C L194), and any input without a single known cause defaults to the host, which L159 calls 'safe (one origin)'. Timers, though, are often started by a scene, a player act or an NPC. When that cause is owned by the guest, the scene is suppressed in the host (L280-287) and the host's area or player trigger never fires for the guest's 47. So the host never starts the timer and never originates the write. Meanwhile the guest's timer fires and its setter, labelled 'a timer' and not owned by the guest, is swallowed (L221). The write is lost in both games. Defaulting ambiguous inputs to the host has the same failure. 'Safe (one origin)' guarantees at most one origin, not exactly one.

**Evidence.** Computed by following each timer-caused writing input's timer back to what is wired into its own inputs (scratch script reusing mission-census.py input_causes). Whole game: of 1,734 timer-only writing inputs, the timer can be started by a scene in 52 (37 only by a scene), by an NPC/line/death in 102, and by the player or an area trigger in 99. Dartmoor: 3 of 24. Defaults, using mission-census.py classes: 5,524 writing inputs game-wide have no single known cause and go to the host. Of these, 1,860 (Dartmoor: 50 of 84) include a cause a guest can own (scene, player, area trigger, NPC/line, NPC life or death, prop), and 530 (Dartmoor: 10) include a scene.

**Recommendation.** Attribute a timer's writes to whoever started the timer: follow the timer's start input, which the census can already do with input_causes. The timer then runs in the game that owns that cause, and 'host' applies only to timers and random picks whose start is host-owned or unwired. For ambiguous inputs, replace 'host' with a runtime rule: the game where the input actually fires proposes it, and the host accepts the first proposal per (key, base version). Add both shares as census outputs, and as a stage 6 gate, so the count of inputs that would be dropped is tracked.

**Verifier.** The logic holds from the doc itself. Timers go to the host (L122, class C L194). Unsorted inputs default to the host, and L156-157 admits this 'loses a guest's own action where the guest was the real cause'. If a guest-owned scene starts a timer, the host copy never starts it, and the guest's timer setter is not owned by the guest and gets swallowed (L221), so the write is lost. The doc does not quantify the timer-started-by-scene case. The doc does acknowledge the default-loss cost. I did not recompute the finding's counts (52 of 1,734, 1,860 of 5,524), so they are unverified.

**Corrected claim.** Attributing timer writes to the host loses writes when the timer's start cause is guest-owned. The doc acknowledges loss only for unsorted inputs and does not follow a timer to its start. The finding's numbers are unverified.

### DS-7

**The fencing token is not on the write path, and the host cannot check "from a cause it owns"** (major; reviewer said major; verifier: confirmed). Lines: sync-design.md:L92-94, L131-132, L161-162, L179-182, L255-257

**Claim.** Principle 4 puts a revision and epoch on ownership, and L255-257 makes the NPC driver's generation the scene's fencing token. The write message, however, carries only (origin, sequence) and the base version (L179-181), so the host has no token to check against. The host is supposed to accept a guest write only 'from a cause it owns' (L181-182). L131 says the hook sees only entity and pin, not which scene signalled it, and the doc's own count shows many inputs can be signalled by several scenes. A write the former owner made just before a revoke or handover, already applied natively there, cannot be identified as stale. A write the current owner made under a fresh revision cannot be identified as valid.

**Evidence.** mission-census.py on the installed game: 643 of 3,667 scene-caused inputs (Dartmoor: 28 of 189) 'can be signalled by more than one scene' (the doc quotes this at L161-162). Today's protocol 50 messages already carry a serial or token per grant (plugin/Src/StoryAuthority.h:51-80, Message{command, request, actor, serial, token}). The proposed write format drops that.

**Recommendation.** Extend the write record to {key, value or op, origin incarnation, origin seq, base version, cause: {scene or NPC key, ownership revision}}. The origin resolves an ambiguous multi-scene input from the set of scenes it currently owns and runs, and the host accepts only if that revision is current. Writes refused for a stale revision go through the refusal path in L346, so the former owner converges. Cover this with the property 'no write accepted under a revoked revision'.

**Verifier.** L178-182 gives the write record as (origin, sequence) plus a base version, and says the host checks 'from a cause it owns'. No revision or epoch token is carried per write, although principle 4 (L92-94) requires fencing. L131-132 says the hook sees only entity and pin, and L160-162 says 643 of 3,667 scene inputs can be signalled by several scenes, so the host cannot resolve the cause. The release-with-last-seq barrier (L301-304) mitigates the normal handover but not a revoke (L344).

### EV-1

**The cause-to-origin table sends player-caused kinds to the host, so a guest's own writes are swallowed in its game and never happen in the host's** (major; reviewer said critical; verifier: partly). Lines: sync-design.md:L117-124, L126-128, L156-160

**Claim.** The census sorts writes into 10 kinds, but the origin table has only 6 rows. Area triggers, props, cutscenes, mission events and deaths all land in 'Anything else -> The host'. On Dartmoor most area-trigger and prop writes are really the player's own act. Under this table a guest walking into a volume, looking at something or using a peephole has its write swallowed in its own game. The host's game never fires the write either, because its trigger tests its own 47. So the write is lost and the games diverge, which is one of the bug classes the design targets. The doc admits losing guest actions only for the unsorted quarter (L158-160), not for these sorted kinds.

**Evidence.** Census on Dartmoor (004f945201f83ab1): 38 inputs with the single kind 'an area trigger'. prompt-coverage.py's own volume-trigger rule (`classify`, which reads the 'characters' property) labels 29 of them 'hero in area'; 7 more are look-at triggers (lookattriggerentity 6, zlookattriggerentity 1); only 4 are 'character in area'. The 'a prop' inputs are mostly player-operated: setpiece_general_peephole 22, setpiece_bulldog_photoopp_camera 8 (of about 37). Game-wide: 1,005 area-trigger and 836 prop inputs. mission-census.py:cause_of never asks whose place a trigger tests; prompt-coverage.py:classify does (the 'hero in area' branch).

**Recommendation.** Do not route by cause kind. Route by the instance that fired (see EV-3). If a static table stays as a fallback, give every census kind an explicit row. Split area triggers using the 'characters' property the way prompt-coverage already does, and treat look-at triggers and player-operated setpieces as 'the player'. Add a census column with the number of inputs each origin rule actually assigns, so the 'Anything else' bucket is measured instead of implied.

**Verifier.** The origin table (sync-design.md:L117-124) has 6 rows against 10 census kinds (L139-149), and area triggers, props, cutscenes and mission events are not named. The rule is not obviously 'anything else'. A hero-in-area trigger could be read as 'something a player does', and the death kind could be read as 'an NPC's act'. The doc does say the unsorted quarter defaults to the host and loses guest actions (L156-160), and the mapping gap is real. I did not re-run the Dartmoor counts (29 hero-in-area, 22 peephole). mission-census.py:cause_of (lines 72-98) does label area triggers without asking whose place they test. The effect is a table gap that must be closed, not proof that the design cannot work, so 'critical' is too strong.

**Corrected claim.** The origin table does not map all 10 census kinds, and it is silent on area triggers, props, cutscenes, mission events and deaths. cause_of never splits a hero-in-area trigger from a character-in-area one. If those kinds default to the host, a guest's own trigger write is lost. The doc only admits this loss for the unsorted quarter.

### EV-3

**The claim that the hook cannot see who signalled a write is contradicted by the mod's own code; runtime attribution is available** (major; reviewer said major; verifier: partly). Lines: sync-design.md:L131-132, L221-225, L384-385

**Claim.** L131 says the write hook 'sees only the entity and the pin, not who signalled it', and uses that to justify static cause labels. The plugin already hooks both SignalOutputPin and SignalInputPin. It already attributes one cause, its own replays, by keeping a thread-local marker for the duration of the dispatch, and the input hooks read that marker. That shows dispatch from an output pin to the input pins wired to it runs on the same thread, at least for the replay paths. Extended, the same pattern can attribute writes at runtime: keep a thread-local stack of (entity, output pin) around CallOriginal in the output-pin detour, and on a writing input walk the stack outward to the first entity with a known owner (scene, NPC, local hero, the mod's own replay). With an empty stack the write is native (timer, controller, polled value), which maps to class C. This follows wires across bricks and into template instances, which the census cannot (EV-8), and resolves the owner directly (EV-2). It also removes stage 5's prerequisite that writes can be attributed only once scenes have owners (L384-385), because the dispatching scene entity is on the stack.

**Evidence.** plugin/Src/HitmanCoop.cpp:364-366 installs the SignalOutputPin and SignalInputPin detours. WorldScript.cpp:100 declares `thread_local int t_Replaying`, and WorldScript.cpp:1012-1017 has ReplayScope and Replaying(). Input-side uses of Replaying(): BlocksReplay (WorldScript.cpp:441, 450) and OnPin (WorldScript.cpp:643-645). SdkWorld.cpp:4308 is one of ten ReplayScope call sites. HitmanCoop.cpp:2668-2673 (DispatchPeerVoiceOutput) already wraps CallOriginal for one output to scope what it sets off. SceneHold.cpp hooks the controller's condition-listener method, so the controller deciding a scene start can be put on the same stack.

**Recommendation.** Add attribution by dispatch stack as the primary mechanism, and keep the census only as the key catalogue and an offline cross-check. Cheap solo experiment first (E14): log every fired writing input with its stack-derived origin and its census label for one Dartmoor run. Measure agreement, the share of writes with an empty stack (deferred), and the hook overhead (the existing g_Filter prefilter shows cost already matters). If deferred dispatch proves common, record it as class C.

**Verifier.** The code evidence holds. HitmanCoop.cpp:364-366 installs both pin detours. WorldScript.cpp:100 has thread_local t_Replaying with ReplayScope. HitmanCoop.cpp:2660-2675 wraps CallOriginal for one output. So L131 'sees only the entity and the pin' is true of the hook arguments but not of what the mod could track. Whether native wiring dispatch is synchronous and nested on one thread is unproven. The existing scoping only covers the mod's own replays, which are synchronous by construction. The finding itself proposes an experiment (E14) for this. The point that the doc does not consider a runtime alternative is fair.

**Corrected claim.** The doc's claim that attribution needs static labels is not established. The mod already scopes dispatch with thread-local markers for its own replays, so a dispatch-stack attribution is plausible. It is untested because deferred and non-synchronous dispatch is unmeasured. The doc should name it as an alternative and add a solo experiment.

### EV-4

**Scene statistics leave out every Talk To scene, and no role binds the player, contradicting 'its other role is that player's 47'** (major; reviewer said major; verifier: partly). Lines: sync-design.md:L235-252, L263-265, L288-290, L404-405, L493-495

**Claim.** The census counts only brick members of type dramasituation. Scenes inside template instances are not read, and that includes the scene inside every Talk To, the scenes the bug classes are about. So '18.6% write state' and 'five scenes in six have one participant' describe non-Talk-To scenes only. In the data, no role binds the player anywhere. The doc says so itself (L243-245), and then asserts at L263-264 that a Talk To's other role is the presser's 47 and at L494 that a scene's cast includes the player's role. The catalogue cannot produce that cast, and the follow-on and cast rules depend on it.

**Evidence.** Dartmoor: 440 dramasituation members, 34 dramahelper_talkto instances and 475 dramasituationproxy. E4's runtime count of 474 scenes equals 440 + 34, so the 34 Talk To scenes exist at runtime but are missing from the census. All 541 role providers on Dartmoor are npcactor (286), zactorproviderapproach (245) or zactorprovidercollection (10); none is a hero. Scenes named 'Talk to 47 Photographer', 'Talk to lawyer 47' and 'Talk to Zachary' have the single role 'Alexa'. The scene named 'Talk to Butler' has roles Alexa and Butler, both NPCs. Game-wide, the top unsorted types include evergreenorganizerdrama (190), evergreentargetdrama (190) and evergreenarrivaldrama (38). They contain 'drama' without the prefix, so they are not counted as scenes either.

**Recommendation.** Extend missiondata to read the internals of template instances, at least the Talk To templates (both ids), and report Talk To scenes separately. Define 'player participates' by something the data or runtime actually shows: hero lines dispatched by the scene, or Talk To template membership. Cheap solo check: probe a live Talk To DramaSituation's m_aRoles during its run and log which actors speak. Until then, replace L263-264 and L494 with what is actually known.

**Verifier.** The internal contradiction is real. L243-245 says no sampled scene had the player as a role, and L263-264 says a Talk To's other role is the presser's 47. L494 repeats the point. L68 admits the tool does not read state inside template instances. mission-census.py:cause_of counts only names starting 'drama' as scenes. Since 440 is a brick-member count and E4 says 474, the Talk To scenes inside templates are plausibly missing from the scene statistics. I did not recompute 440+34=474 or the role-provider counts. The claim that every 'five in six' figure excludes Talk To scenes is probable but not checked.

**Corrected claim.** The scene statistics (440 scenes, 18.6% write state, five in six one-participant) come from brick-member dramasituation entities and likely exclude template-internal Talk To scenes. The doc says no role binds the player (L243-245) yet rules rely on the presser's 47 being a role (L263-264, L494). Those rules have no supporting data.

### CMP-1

**Catalogue keys and classes are assumed to be the same in both games, but the mod allows different game builds by default and member ids change between builds** (major; reviewer said major; verifier: partly). Lines: sync-design.md:L186-187, L328-330, L392, L178-182

**Claim.** The design keys every synced fact by its catalogue entry (`<blueprint>:<member>`). It decides each entry's class and cause owner when each game scans its own wiring (L186). It only compares the hash of key names (L328). It never says that both games must run the same content build, how a key stays the same across builds and platforms, or what happens when the two scans disagree on a key's class or owner. The session today lets different game builds play together. Raw member ids are not stable across content builds. If the two games' catalogues differ, the same key can get two origins or none, and class A/B can be chosen differently on each side. The key-name hash does not detect that.

**Evidence.** core/include/coop/Session.h:235-236: `// Different game builds can still play together; NPCs whose ids differ simply don't sync.` `bool allowGameVersionMismatch = true;`. core/src/Session.cpp:767-770 only shows a notice. plugin/Src/SceneKeys.h:35-41: IOI's dialogue export gives members new random ids in every content build. All 255 Dartmoor conversations changed ids from 3.300.0 to 3.300.1 on Steam, and the Epic build has ids of its own. Only templates whose root is `Conversation` are keyed by name. core/src/Protocol.cpp:76-104 and plugin/Src/HitmanCoop.cpp:2559-2569: each PC also loads its own simulation-quality bricks (`intel_<n>core`), so the bricks scanned differ by machine. I did not check whether those bricks hold values or scenes. The doc has no mention of game version, build, Steam/Epic or content ids (grep for build|version|epic|steam finds only L74, L180, L229, L373).

**Recommendation.** Add a 'Catalogue identity and compatibility' section. (1) Specify a key scheme that is stable across builds and platforms. Extend the name-path keying in SceneKeys.h beyond conversations, or have the host's catalogue be authoritative and send it to the guest. (2) Hash key + class + cause-owner rule per key, not only key names. (3) State a policy for a mismatch: refuse story sync when the game versions differ, or demote mismatched keys to 'not synced, each game runs its own' and show that in F2. (4) Exclude per-machine bricks from the catalogue explicitly. Add a stage-2 gate that runs the scan on two builds, for example the 3.300.0 and 3.300.1 Dartmoor data, and counts keys that survive.

**Verifier.** The core holds. Session.h:236 has allowGameVersionMismatch = true. SceneKeys.h:35-41 says member ids change per content build and across Steam and Epic. Doc L392 keys by <blueprint>:<member>. The doc has no build or compatibility policy, and class and owner are decided per game at scan (L186). Stage 2 does name keys one side lacks (L328-329, stage 2 gate). So a missing key is partly handled. A class or owner mismatch on a shared key is not, and neither is a differing id scheme. The claim 'hash of key names only' fits L328. The per-machine intel brick point is unverified, as the finding itself says.

**Corrected claim.** The doc has no cross-build key-stability or version-mismatch policy and does not detect class or owner disagreement between scans. It does name keys one side lacks (L328, stage 2).

### CMP-2

**The swallow-by-cause decision must be made synchronously in a pin hook on arbitrary threads; the design never states this threading and consistency contract** (major; reviewer said major; verifier: confirmed). Lines: sync-design.md:L126-129, L219-225, L255-257, L352-358

**Claim.** Principle 1 depends on swallowing a setter in the game that does not own its cause (L221). That decision cannot wait for a round trip or for the game thread. It runs inside the input-pin detour, which can run on any thread that signals a pin. It has to read the ownership tables (scene owner, NPC driver generation) that core updates under the session lock on the game thread. The design puts ownership in core and the swallowing in the plugin 'script adapter' (L352-358) but says nothing about how ownership reaches the hook, how stale it may be, or what happens to a write signalled while an owner changes. A handover can race with an in-flight setter, so the write is either applied in both games or in neither. ARCH-1 covers which module decides. This finding is about when and on which thread.

**Evidence.** plugin/Src/WorldScript.h:156: `// Called from the pin hooks, on whichever thread signals the pin.` plugin/Src/WorldScript.cpp:24-25: a lock-free bit filter, since nearly every pin in the game passes through the hook. WorldScript.cpp:457: `// Never dispatch SDK calls from an input hook. Drain on the game thread.` plugin/Src/HitmanCoop.cpp:2679-2707: OnSignalInputPin takes no m_SessionMutex, while other detours do (HitmanCoop.cpp:2711, 2722). The doc has no mention of threads (grep for 'thread' finds nothing). L216-218 widens the watched set from Talk To gates to every value and state a condition reads or a setter writes, which puts many more pins on this path.

**Recommendation.** Specify the contract. (1) Core publishes an immutable ownership snapshot per frame: per-key cause owner, scene owner and NPC generation. The hook reads it with one atomic pointer load and does no locking or SDK calls. (2) Every swallow or originate decision records the snapshot revision it used. The write carries it, and the host fences it against the ownership revision (this links to DS-7). (3) Define the handover rule: writes signalled under revision r belong to the owner at r, and the new owner starts originating only after it has applied r+1. (4) Put a budget on the hook's hot path and measure it in stage 1, because the widened catalogue makes more pins pass the pre-filter.

**Verifier.** The doc never mentions threads (grep for 'thread' returns nothing). L221 puts swallowing on every setter in the pin detour. HitmanCoop.cpp:2679-2707 (OnSignalInputPin) takes no m_SessionMutex, while the other detours at 2708 and 2718 do. So how ownership state reaches the hook, and how a handover race resolves, is unspecified. Principle 1 depends on this decision.

### CMP-3

**Voice, narration and UI cues have no mechanism; E1 shows applied state replays narration, and the 9 tuned voice timing constants survive every stage** (major; reviewer said major; verifier: confirmed). Lines: sync-design.md:L17-18, L90, L200, L399, L379

**Claim.** The design handles presentation in one sentence: 'Voice lines and UI cues are events that follow the scene's owner' (L200). E1 (L399) found that applying a replicated value in the receiver plays the game's narration through native wiring. That narration is not inside a scene, so no scene owner covers it. The design does not say which presentation is shared and which is per player. For example, 47's narration on a clue pickup is arguably per player under principle 5. It also does not say how the receiver tells 'played natively because I applied the state' from 'arrives as an event', or how a line is keyed so it plays once. Both branches handle this today with timing heuristics, which is the class of tuned constants the doc criticises (L17-18). No stage deletes or replaces them (L373-380).

**Evidence.** plugin/Src/WorldScript.cpp:71-98 on this branch and the same at origin/main WorldScript.cpp:63-90: c_TakenOverMs 3000, c_PeerVoiceWaitMs 1500, c_PeerVoiceMs 120000, c_RepeatStartMs 3000, c_HeldLineMs 10000, c_HeldNarrationMs 60000, c_DuplicateMs 250, c_ReplayEchoMs 1000, c_ConversationDuplicateMs 1500. plugin/Src/HitmanCoop.cpp:2668-2675 and 2693-2697: lines are suppressed with 'already playing from the partner's cue: not started twice'. plugin/Src/SdkWorld.cpp OnPeerWorldEvent: a Coop_Voice cue is queued with `m_Now + 1.5` and dropped at 64 pending. Stage 6 (L379) deletes only computed-gate replication, the correction loop and 'both 5 s resends'.

**Recommendation.** Add a 'Presentation' mechanism with three explicit classes. (a) Effects of applied state, such as E1's narration: decide per cue whether it is shared or per player (principle 5), and suppress per-player cues in the receiver by provenance, not by time. (b) Lines inside a once-run scene: send them as events keyed by (scene key, run id, line key) in the scene's sequenced stream. The receiver plays each one once on the puppet. (c) UI cues: derived locally from replicated state. Add a stage that removes the voice timing constants and has a gate: no line heard twice and no per-player narration heard by the partner.

**Verifier.** The doc's only presentation rule is L200 (voice and UI follow the scene's owner). E1 (L399) says narration played from applied values and voice cannot be attributed. The timing constants exist in WorldScript.cpp (finding cites them) and HitmanCoop.cpp:2693-2697 suppresses on 'already playing from the partner's cue'. No stage removes the constants. Stage 5's gate 'no repeated line on the paired run' (L378) is a partial check but not a mechanism. Per-player versus shared narration is not decided.

### ORD-1

**Stage 5 stops the non-owner's scene before anything can carry that scene's writes, so mission state regresses and the gate does not measure it** (major; reviewer said critical; verifier: partly). Lines: sync-design.md:L378, L54-60, L88-91, L384-385

**Claim.** In stage 5 the non-owner stops running story scenes, so its setters stop firing. The doc says the owner's writes still travel by today's replication. On main, that replication is host-authoritative sampling of mostly computed wrappers: 120 of 133 are EnableConditions (L54-57). A guest's write to a shared value is dropped unless it is a progress-flag rising edge. So when the guest owns a scene, the host never learns of that scene's leaf writes. The host's 100 ms sampler and its 5 s snapshot then push the host's stale values back to the guest. When the host owns a scene, only the few watched leaves reach the guest. Today both games at least converge by accident because both run the scene. Stage 5 removes that and puts nothing in its place until stage 6. The stage 5 gate checks only prompts and repeated lines, not whether story state agrees, so it would not catch this.

**Evidence.** main SdkWorld.cpp (git show origin/main:plugin/Src/SdkWorld.cpp) lines 10853-10858: a write by the guest to an m_SharedFlags key does `if (!m_WorldHost && kind == ProgressFlag) Tell("Coop_ActionRequest"...); continue;`, so every other kind is dropped. Lines 10586-10593: only the host takes the 5 s snapshot. main docs/story-sync.md: "The host samples shared values every 100 ms ... Every five seconds ... it sends the current values". There are 401 of Dartmoor's 440 scenes with no incoming pin (L281-282), so nearly every non-Talk-To story scene relies on running in both games today.

**Recommendation.** Do not stop a scene in the non-owner until its writes have a working carrier. Either (a) ship stage 5 together with leaf class A/C replication for scene-caused inputs: the catalogue already labels these, and their origin is simply the scene owner. Or (b) reorder as in ORD-2. In either case, keep stage 4's shadow hash running through stages 5 and 6. Add a stage 5 gate that the number of class A keys that differ does not rise above what stage 4 measured, at the same script step.

**Verifier.** Core holds: main drops a guest write to a shared key unless it is a ProgressFlag rising edge (origin/main SdkWorld.cpp:10853-10858 quoted, `continue` otherwise). Doc L378 says the owner's writes 'still travel by today's replication' and gates only on prompts/repeated lines (L378). So a guest-owned scene's leaf writes have no carrier until stage 6 and the gate would not catch state divergence. But 'critical' and 'nothing in its place' overstate it: the doc admits the transition is host-biased, stage 4's hash (L377) can be kept as a measure, and the guest's host-driven values do still sync for watched keys. It is a real sequencing gap, not an unworkable design.

**Corrected claim.** Stage 5 makes the non-owner stop running scenes while the only carrier for the owner's writes is main's host-sampled, progress-flag-only replication. Guest-owned scene writes are dropped on main. The stage 5 gate (L378) does not measure state agreement. Major sequencing/gate gap.

### ORD-2

**The stage 5 before 6 argument holds only for guest-originated writes; host-to-guest class A/C can come first** (major; reviewer said major; verifier: confirmed). Lines: sync-design.md:L379, L384-385, L229-231

**Claim.** The doc says "a write can only be attributed to a cause once scenes have owners". That is true only for writes the guest originates. Applying class A and C from host to guest needs no attribution: the doc already defines host-originates-everything as a valid mode (L229-231), and main already works that way for the values it samples. Replacing main's computed wrappers with leaf entities, host to guest, would fix the measured failure directly (1,494 of 1,504 corrections failed because no writable input was found, L58-60; E0 shows all 56 leaves are writable). It would also give stage 5 a carrier. Stage 6 as written combines this independent step with the steps that really do depend on stage 5 (class B, and writes from causes the guest owns).

**Evidence.** L229-231 fallback: "The session then falls back to host-originates-everything". Main is already host-authoritative for sampled values (origin/main SdkWorld.cpp:10853-10858; story-sync.md on main). E0 (L398): 56 of 56 leaves have native inputs, and a read-back matched.

**Recommendation.** Split stage 6. 6a: class A/C leaves applied host to guest, next to the old path and behind a switch (see ORD-4), gated on stage 4's shadow hash going clean. Then stage 5: scenes, with the owner originating the class A writes its scene causes. Then 6b: class B and the other causes the guest owns. Delete the old paths last, in a stage of their own. Correct L384-385 so it says that only guest-originated writes depend on scene owners.

**Verifier.** L384-385 says 'a write can only be attributed to a cause once scenes have owners'; that holds only for guest-originated writes. L229-231 already defines host-originates-everything as valid, and host-to-guest class A/C needs no attribution. Stage 6 (L379) bundles that with class B and guest-owned causes. Splitting is a sound recommendation.

### ORD-3

**Stage 5 depends on generation fencing from stage 3, but stage 3 is conditional and main has no fencing** (major; reviewer said major; verifier: confirmed). Lines: sync-design.md:L255-257, L311-314, L376, L92-94

**Claim.** Stage 5 uses the NPC driver's generation as the scene's fencing token (L255-257, principle 4). That generation exists only in protocol 50's NpcAuthority. Stage 3 ports it only "if the baseline supports it", and L314 says the paired baseline decides. Main hands NPCs over instantly without a handshake (L320) and has no generation fence. The doc gives no plan B if the baseline rejects the port, and then stage 5 has no fencing token at all.

**Evidence.** `git show origin/main:core/include/coop/NpcAuthority.h` fails: the path is not in origin/main. No 'generation' in origin/main core/src/Session.cpp. `git diff --stat origin/main...HEAD` adds NpcAuthority.h (+92) and changes Session.cpp by +450/-141.

**Recommendation.** Separate the fencing primitive (per-key owner, generation and epoch in core) from the protocol 50 handover policy (Offer/Ready/Commit, stability gate). Make the primitive an unconditional stage before stage 5, tested in core. Leave only the policy port conditional on the baseline. State what stage 5 uses if the policy port is rejected.

**Verifier.** L255-257 uses the NPC driver's generation as the scene fencing token; L311-313 and L376 make porting that driver conditional on the baseline. origin/main core/src/Session.cpp has 0 occurrences of 'generation' and L320 confirms main hands NPCs over instantly. The doc gives no plan B for stage 5 if the port is rejected.

### ORD-4

**No runtime switch or rollback per stage; the new path and the deletion of the old one ship together; one protocol number for several wire changes** (major; reviewer said major; verifier: partly). Lines: sync-design.md:L368-380, L373, L229-231

**Claim.** Each stage is said to "ship alone", but stages 5 and 6 delete the old mechanism in the same stage that brings in the new one: per-prompt bookkeeping, computed-gate replication, the correction loop and both 5 s resends. So no paired run can A/B the two in one build, and a stage that fails in play cannot be turned off. Stage 0 reserves only protocol 51, yet stages 2, 4, 5 and 6 each add or change wire messages. Peers must match the protocol exactly, so either each stage needs its own number or the stages cannot ship separately. The code already has a negotiated kill switch that the doc does not use.

**Evidence.** core/src/Session.cpp:1243 rejects any `p_Hello.protocol != kProtocolVersion`. Existing switch: plugin/Src/HitmanCoop.cpp:363 `WorldScript::SetShared(GetSettingBool("sync", "scripted_actions", true))`, advertised as `shareScripts` (Session.cpp:1303, 829, 860) and AND-ed across both peers at Session.cpp:1387 `m_PeerSharesScripts && m_World.SharesScripts()`.

**Recommendation.** Give every stage that changes behaviour a capability bit, built on the shareScripts pattern: an ini key per stage, advertised in the scene info, AND-ed across peers, defaulting to the old path until its gate passes, logged at session start and shown in F2. Make host-originates-everything (L229-231) the named fallback level. Move every deletion into a cleanup stage that runs after the gate has passed on two runs. Bump the protocol once per stage that changes the wire format, or say explicitly that stages 2 to 6 ship as one protocol.

**Verifier.** Real: stages 5 and 6 list deletions in the same row as the new mechanism (L378-379), stage 0 reserves only protocol 51 (L373), and Session.cpp rejects protocol mismatch; shareScripts exists and is AND-ed (Session.cpp:1303,829,860). The doc has no per-stage switch/rollback section (grep for capability/switch finds nothing relevant). However L229-231 does name a fallback level, and a stage 'shipping alone' could reasonably take its own protocol number; the doc is silent, not contradictory. Claim that stages 2,4,5,6 each add wire messages is plausible but I did not verify each.

**Corrected claim.** The staged plan deletes old paths in the same stage that introduces the new ones and has no per-stage capability switch or protocol-numbering policy (only 'protocol 51 reserved'), so stages cannot be A/B tested or turned off individually. The existing shareScripts negotiation is a ready pattern.

### SC-1

**Moving an NPC's driver while its story scene runs is left undefined, and 'scene owner = NPC driver' would move a running scene** (major; reviewer said critical; verifier: confirmed). Lines: sync-design.md:L196, L255-257, L315-317, L269-271, L403, L460

**Claim.** The doc makes a one-NPC scene's owner the NPC's driver and uses the driver generation as the scene's fencing token (L255-257). It also feeds the scene demand into a policy that "treats that like contact or chase" (L316). The existing policy lets contact and chase from the other player override everything, and commits them with no handshake. So a running scene changes owner whenever the other player makes contact, chases, or demands the NPC. The experiments give no safe way to do that. E12 says a hold must never be applied to a running scene. E8 shows a released scene starts from its beginning. L269-271 admits that nothing moves scene progress to the other game. Fencing on the driver generation also drops the old owner's remaining writes for that scene. L196 gives class D its own `{key, revision, epoch, owner}` record, which contradicts 'no second kind of ownership is needed' at L256.

**Evidence.** core/include/coop/NpcAuthority.h:56-59 checks contact and chase before talk and scene. NpcAuthority.h:88-90: `NeedsPreparation` is false for Contact, Chase and Recovery. core/src/Session.cpp:2605-2613 commits those changes at once, with no Offer. The receiver refuses an Offer on a running story scene only when the reason is Proximity (Session.cpp:2352-2355); Talk, Scene, Director and Investigation offers are accepted mid-scene. Session.cpp:2404-2407 already special-cases an NPC that changes hands with a running scene (`s_RunningScene`), so the case happens today.

**Recommendation.** Separate scene ownership from NPC driving. When a story scene starts, grant it an explicit class D lease, and keep that lease until the owner's acknowledged release, whoever drives the NPC. While a lease is live on an NPC, ChooseNpcOwner must not move the driver for proximity, talk, scene or investigation. Allow only contact, chase or KO/death to move it. In those cases the scene ends in its owner's game through replicated facts (pacified, alert), not by migrating. Fence the scene's writes with the lease's own revision, not the driver generation. Add a core property test: no driver change commits while a lease on that NPC is live, except for the listed reasons.

**Verifier.** Code cites check out. NpcAuthority.h:56-59 puts contact and chase before talk and scene. NeedsPreparation (line 88-90) is false for Contact, Chase and Recovery, so those commit with no handshake. Session.cpp:2354 refuses a running story scene only for Proximity offers. Session.cpp:2404 already handles s_RunningScene, so the case happens today. The doc (L255-257, L315-317) makes a scene's owner the NPC driver and feeds demand into that policy. Nowhere does it say what happens to a running scene when the driver moves (contact, chase or a talk claim from the other player). Revoke is said to be safe only before start (L344). The L196 versus L256 'second ownership' contradiction is weak: L256 covers one-participant scenes, and class D is the record format. I'd rate it major, not critical. It is an undefined case in the design, not proof the design cannot work.

**Corrected claim.** The doc does not define what happens to a running scene when its NPC's driver changes for contact, chase or an other-player talk or scene claim. Owner = driver plus driver generation as the fencing token would move or fence a running scene. The L196/L256 contradiction is minor.

### SC-2

**Letting go of a hold creates a rising edge the game never saw: handovers and fail-open re-run scenes that already ran in the other game** (major; reviewer said critical; verifier: partly). Lines: sync-design.md:L99-100, L294-300, L343, L401, L407, L421-423, L433-434, L460

**Claim.** From the experiments, the controller starts a scene when it is told a condition changed (L421-423, L407). Letting go of a hold requires announcing the conditions again (L433-434, L460), which hands the controller a fresh 'true'. The game that ran a scene saw that edge once and does not start it again. The other game held the controller the whole time, and E3 says its lifecycle cannot be written (L401). So whenever a hold is let go and the scene's conditions are still true, the scene starts in that game too. That happens when an NPC moves to the other driver, and when fail-open lets every hold go (L99-100, L343). The fail-open row says only that 'scenes not yet started run natively'. The remaining game cannot tell 'not yet started' from 'already ran in the other game'. This brings back the doubled lines and doubled class B effects the design is meant to remove.

**Evidence.** Computed from Dartmoor's brick (004f945201f83ab1) with the repo's own `missiondata`/`mission-census` functions: 134 of 440 scenes write state, and 109 of those 134 are not authored `m_bTerminateOnDone`. For them, only authored state stops a re-run. The other 25 are authored one-shot, but E3 shows `m_bIsTerminated` cannot be replicated in a way the game honours. E12 (L460) shows a held controller's view goes stale: it stayed 'running' past the scene's natural end.

**Recommendation.** Make 'ran (or is running) in the other game' an end state per controller in the non-owner, not a hold that gets let go. Let go of a hold, on handover or on fail-open, only for scenes whose replicated lifecycle is 'never started' in this epoch. On fail-open, keep both the holds and the forced lifecycle conditions for scenes that already ran in the departed game. Add an experiment before stage 5: hold scene S, let S run in the other game (or simulate that), keep its conditions true, let go, and check whether S runs again. Also test whether the controller honours a written `m_bIsTerminated`, or a Done/Terminate input on the scene, as a lifecycle lever.

**Verifier.** I recomputed on Dartmoor brick 004f945201f83ab1 with the repo's census functions: 134 state-writing scenes, 25 authored one-shot (brick.one_shot), 109 not. That matches. E8 (L403) only covers a held scene that had never started, and E12 (L460) says letting go always announces the conditions again. So a let-go of a scene that already ran in the other game can start it a second time for the non-one-shot scenes. The doc partly addresses this: lifecycle is replicated class A state (L294-300), and the fail-open row says 'scenes not yet started run natively' (L343). But the lifecycle only feeds conditions that read it ('not terminated', busy, 'any Talk To'), so it only reliably covers authored one-shot scenes. The doc never says how let-go is gated on replicated lifecycle. 'Critical' overstates it: this is an unspecified interaction that needs an experiment, not a proven failure.

**Corrected claim.** Letting go of a hold on handover or fail-open can re-run a non-one-shot scene that already ran in the other game (109 of 134 on Dartmoor). E8 does not cover that case. The doc says only that unstarted scenes run natively and never ties let-go to the replicated lifecycle.

### SC-3

**The player's role exists in the data and the census does not read it; the rules for the presser and for scenes with only 47 rest on that gap** (major; reviewer said major; verifier: confirmed). Lines: sync-design.md:L242-245, L255-257, L263-265, L278-279, L493-495

**Claim.** L243-245 says 'no sampled scene had the player as a role'. L263-264 says a Talk To has to run in the presser's game because 'its other role is that player's 47'. L494-495 says 'a scene's cast includes the player's own role'. These three statements contradict each other. The data settles it: a scene binds 47 through `m_rHeroRole` to a `HeroStandIn`, separately from `m_aRoles`. `tools/mission-census.py` reads only `m_aRoles`, so the 'no player role' figure comes from what the tool reads, not from the game. Scenes that bind only 47 have no NPC, so 'owner = driver of its NPC' assigns them no owner. In each game `HeroStandIn` stands for that game's own 47, so the NPC's driver is the wrong game whenever the other player is the 47 in the scene.

**Evidence.** tools/missiondata.py:23-24 `PROPERTY_NAMES` has `m_aRoles` but not `m_rHeroRole`, and tools/mission-census.py:211 counts only `m_aRoles`. The plugin already sorts story scenes by `m_rHeroRole` (plugin/Src/SdkWorld.cpp:8426-8428). Computed with `m_rHeroRole` added; references to other bricks are dropped, so these are lower bounds. Dartmoor: 12 scenes bind `HeroStandIn`. 8 of them write state ('Greet investigator 47 in foyer': Alexa + Butler + 47; 'Meet with investigator'; 'Talk to lawyer 47'; ...). 4 bind 47 only ('React to Zacharys body', 'React to butlers pills', 'React to poison dosage table', 'React to secret door'). 'Banter during escort' binds the Butler and 47. Game-wide: 263 of 14,953 scenes bind 47; of the 2,775 that write state, 152 bind 47 and 17 bind 47 only.

**Recommendation.** Extend the census to read `m_rHeroRole` and references across bricks, and restate L242-245 from that. Add an ownership rule: a scene with a hero role belongs to the player whose 47 fills it, and its NPCs have to be in that player's game. A scene that binds only 47 is per-player (principle 5) or belongs to the player who triggered it, and needs no NPC demand. Remove the contradiction between L243-245, L263-264 and L494.

**Verifier.** tools/mission-census.py:211 counts only m_aRoles, and missiondata.py:23-24 PROPERTY_NAMES has no m_rHeroRole. The plugin does read m_rHeroRole (SdkWorld.cpp:8427). I added the property and recomputed Dartmoor: 12 scenes bind a hero role, 8 of the 134 state-writing ones, and 3 of those bind only 47 (the finding's '4' counts all 12). L244 ('no sampled scene had the player as a role') contradicts L264 ('its other role is that player's 47') and L494 ('a scene's cast includes the player's own role'). Hero-only scenes have no NPC, so 'owner = driver of its NPC' gives them no owner. Game-wide figures not re-run.

**Corrected claim.** As stated. Dartmoor: 8 hero-bound state-writing scenes, 3 of them with 47 only.

### SC-5

**Which game holds each story scene by default, and when holds are applied, is never stated** (major; reviewer said major; verifier: confirmed). Lines: sync-design.md:L255-262, L280-287, L311-317, L460

**Claim.** From the rules, the answer is the game that does not drive the scene's NPC. Because of E12, that hold must already be in place before the scene's conditions can ever become true. So the non-driver holds every story scene on every NPC it does not drive, all the time, and every driver change swaps those holds in both games. At mission start the host drives everything, so the guest must hold every story scene from load, before its first condition notification. That moment comes before the session is synced. The doc states none of this. It also does not tie hold changes to the Offer/Ready/Commit handshake. Without that tie, the outgoing driver can start a scene between the decision and its hold, or be asked to hold a scene that is already running.

**Evidence.** core/include/coop/NpcDriver.h:12 `owner = NpcOwner_Host` by default. Dartmoor has 134 state-writing scenes (computed), all held by the guest at start. Proximity handovers are frequent by design: core/include/coop/Session.h:177-192 describes the ranges and a flapping history. Only Proximity offers are refused on a running story scene (core/src/Session.cpp:2354).

**Recommendation.** Add a 'Default holder' paragraph. Install holds on every catalogued story controller at scan time in the guest, before mission scripts run. The outgoing driver applies holds on the NPC's story scenes when it answers Ready, and refuses with Refused if any of them is running, whatever the reason except contact or death (SC-1). The incoming driver lets go only after Commit. Add core tests with FakeWorld: no scene runs in both games through any interleaving of Offer, Ready and Commit with conditions becoming true.

**Verifier.** I searched the whole doc. Nothing says which game holds a story scene by default, when holds are first installed (E12 requires before start), or how hold changes tie to Offer/Ready/Commit. L255-262 and L311-317 describe only the demand and 'until they are all there the scene is held'. core NpcDriver.h:12 defaults the owner to host, so the guest would have to hold every story scene from load. Session.cpp:2354 refuses only Proximity offers while a scene runs, so a scene can start between decision and hold. This is a real specification gap. The 'before session sync' timing is the reviewer's inference but follows from E12.

**Corrected claim.** As stated.

### SC-6

**The release lever is shown only for condition operations; most story scenes also read a state or value directly** (major; reviewer said major; verifier: confirmed). Lines: sync-design.md:L419-420, L432-434, L460, L497-502

**Claim.** Letting go is described as signalling `ForceUpdateValue` on the scene's enable and start operations. It was shown on two scenes. Many story scenes list a `State_Get` or a value directly as a condition, and no experiment shows those can be made to announce themselves again. If they cannot, a let-go controller misses a condition that is already true, and the scene never starts in its new owner's game.

**Evidence.** Computed for Dartmoor's 134 state-writing scenes: the condition references are 125 + 56 `EnableConditions` operations, 81 `State_Get`, one `ValueBool_Basic` and one `ValueBool_Delayed`. 76 of the 134 have at least one condition that is not an operation. E0 (L398) lists `SetTrue`/`SetFalse`/`SetValue`/`Toggle` for values, not `ForceUpdateValue`. The hook already receives every withheld (listener, condition, value) call (plugin/Src/SceneHold.cpp:39-49).

**Recommendation.** Replay what was withheld instead of relying on the game to announce again. For each held listener, keep the last value per condition the hook dropped. On let-go, pass those values to the original method, in order. That removes the dependence on `ForceUpdateValue` and fixes the stale view E12 shows, while SC-2 decides whether a let-go is allowed at all. Until then, state that the lever is proven for operation conditions only, and test one scene that reads a `State_Get` directly.

**Verifier.** I reproduced the Dartmoor numbers: scene condition refs are 181 enableconditions, 81 state_get, 1 valuebool_delayed and 1 valuebool_basic, and 76 of the 134 writing scenes have at least one non-operation condition. The doc (L419-420, L432-434) describes release as ForceUpdateValue on the enable and start operations, shown on two scenes (E11). Nothing shows that scenes reading a State_Get directly catch up that way. Replaying the withheld calls is a sound alternative, since the hook already sees every (listener, condition, value) call (SceneHold.cpp:39-49).

**Corrected claim.** As stated. The lever is shown only for operation-listed conditions, and 76 of 134 Dartmoor writing scenes also list a direct state or value condition.

### SC-9

**The follow-on rule contradicts itself, and the gap between a Talk To and its escort lets the escort start in the wrong game** (major; reviewer said major; verifier: partly). Lines: sync-design.md:L74-78, L278-279, L288-290, L305-307, L378

**Claim.** L278-279 says 'No separate follow-on rule is needed'. L288 says 'The follow-on rule needs a scene's cast'. Stage 5 (L378) ships 'with the follow-on rule'. Two assumptions behind 'they run where that NPC is driven' fail. First, follow-on scenes do not share the Talk To's cast: 'Banter during escort' binds 47 as hero, and 'Greet investigator 47 in foyer' adds Alexa. Second, the lines and escort start only after the Talk To scene ends (L75). In that gap no story scene runs on the NPC, and the design deletes protocol 50's `following`/directed bridge (L305-307). Proximity can then hand the NPC back, and the escort starts in the other game with that game's 47 as hero.

**Evidence.** plugin/Src/StoryAuthority.h:269-296 (`following`, `ObserveContinuation`, 5 s) is the bridge being deleted. `held` lasts `ownerHoldTime` = 8 s (core/include/coop/Session.h:181), while the butler's Talk To ran 13 s (L404), so it has expired by the scene's end. core/include/coop/NpcAuthority.h:83 hands a client-driven NPC to the host whenever the host is within 32 m (`ownerHostTakeRange`), outside the 8 m talk-target band. Computed scene casts are in SC-3.

**Recommendation.** Settle on one rule: a scene released by owner X passes X's lease to the scenes its outputs enable, found from the catalogue wiring, for a bounded window. The hero role in those scenes is X's 47. The NPC driver stays pinned to X while the lease chain is live. Delete the 'no separate follow-on rule' sentence and say how a follow-on with a different NPC set is handled (as a scene with several NPCs granted to X).

**Verifier.** The textual contradiction is confirmed: L278-279 'No separate follow-on rule is needed', L288 'The follow-on rule needs a scene's cast', and stage 5 (L378) 'with the follow-on rule'. The doc also never says how the NPC stays with the owner in the gap between a Talk To and its escort (L75-76 describe the 'directed' bridge). The doc does not explicitly say it deletes `following`/directed. That is inferred from L316 ('reads nothing else from story state') and from the deletion list, which names `consumed` and not `following`. The code facts hold (ownerHoldTime 8 s at Session.h:181, ownerHostTakeRange 32 m at Session.h:191, `following` in StoryAuthority.h:269-296). The follow-on cast claims come from the reviewer's computation, which I did not fully re-run.

**Corrected claim.** The doc contradicts itself on the follow-on rule (L278 vs L288/L378). It also leaves undefined who drives the NPC between the Talk To and the escort once the `directed` bridge no longer feeds the policy. That removal is implied, not stated.

### ACC-6

**Order of work bases on origin/main, which lacks every tool and probe the gates require** (minor; reviewer said major; verifier: partly). Lines: sync-design.md:L368-374, L389-392

**Claim.** Stage 0 and 1 gates need tools/save-run.ps1, docs/baseline-run.md, the gametest 'story' scenario, tools/gametest/session.py, prompt-coverage.py, mission-census.py, the test channel's probe (ProbeTest) and SceneHold to run E0-E3 and E6. None of these exist on origin/main, so the gates cannot be met on the stated base without first porting them. The plan does not say so.

**Evidence.** 'git ls-tree origin/main tools/ tools/gametest/ docs/' has no save-run.ps1, prompt-coverage.py, mission-census.py, missiondata.py, session.py, story.py or baseline-run.md. origin/main:tools/gametest/gametest.py defines no scenario_story (HEAD defines it at tools/gametest/gametest.py:1004). origin/main has no SceneHold.cpp, and its TestChannel has no probe verb.

**Recommendation.** Add a stage 0 item: port the measurement tooling, ProbeTest and SceneHold to main as a no-behaviour-change commit. Or state that the experiments and baselines run on a protocol 50 build and say how their results carry over to main.

**Verifier.** Verified the absences on main. Stage 0 text (L372) covers some of it.

**Corrected claim.** origin/main lacks save-run.ps1, prompt-coverage.py, mission-census.py, missiondata.py, session.py, baseline-run.md, SceneHold, ProbeTest and the gametest 'story' scenario (confirmed by git ls-tree and rg). But stage 0 already lists test-channel verbs and save-run.ps1 as deliverables, so part of the porting is implied. Not stated: porting the census and coverage tools, SceneHold and the story scenario, which the stage 1 gate ('story') and stage 6 gate (prompt-coverage) need.

### ACC-7

**The UpdateSharedNpcs fix is per NPC, not per scene, and the text overstates it** (minor; reviewer said minor; verifier: confirmed). Lines: sync-design.md:L476-484

**Claim.** The document says the fix applies 'once both games' copies of a scene have run'. The code records host and client scene claims per NPC id, and claims carry no scene identity. Two different scenes on one NPC, one per game and within one claim lifetime plus grace (up to 3 s + 2 s), count as one episode. The host's choose(true, true) then keeps the current owner while the other game's new scene runs on a puppet: two authorities over one NPC, the hazard L318-320 describes. Both new tests cover only the same-scene tail.

**Evidence.** core/include/coop/Session.h, commit 8a73b58 (SceneEpisode {host, client} keyed by NPC id; StoryClaim {until, kind}). core/src/Session.cpp:36 (c_StoryClaimGrace = 2.0) and 1179 (until = now + clamp(tenths/10, 0.5, 3.0) + grace). Tests: Session_ASceneEndingLaterInOneGameDoesNotMoveItsNpc and Session_ASceneEndingLaterOnTheHostDoesNotTakeItsNpcBack.

**Recommendation.** Describe it as a per-NPC heuristic that is removed once scenes have owners (stage 3/5). Add a core test where a different scene starts in the other game inside the grace, or carry the scene key in the claim.

**Verifier.** Session.h:736-740 SceneEpisode {host, client} is keyed by NPC id. Session.cpp:2576-2582 sets the episode from flags with no scene identity, and claims last up to 3 s plus a 2 s grace. A different scene starting in the other game within that window is read as the same episode. The doc text at L476-484 says 'copies of a scene'. The tests only cover the same-scene tail.

### ACC-8

**Session drops only epoch-tagged events, and drops them after transport delivery** (minor; reviewer said minor; verifier: confirmed). Lines: sync-design.md:L193, L334-335, L345

**Claim.** 'As Session already does for events' is true only for MissionEvents that carry a non-zero epoch. Epoch-0 mission events such as kills and challenges are not fenced. Epoch-tagged events that arrive while !IsSynced(), or over the per-name rate gates, are dropped silently after the reliable transport has already acknowledged them. Class B's 'resent until acknowledged' therefore cannot rely on transport reliability.

**Evidence.** core/src/Session.cpp:1204-1220: epoch check plus IsSynced, and Admit gates for Coop_Voice 24/64, Coop_Talk 16/32, Coop_Gate 32/128 and other world events 60/256. Epoch 0 only goes through m_EventGate.

**Recommendation.** Reword L345 to cover epoch-tagged world events only. State that class B acknowledgements are application-level, sent after apply, and that any message received before sync is queued or refused explicitly, never dropped silently.

**Verifier.** Session.cpp:1204-1220: only s_Event.epoch != 0 events get the epoch check, IsSynced check and Admit gates, and failures break silently. Epoch-0 events go through m_EventGate only. L345 and L193 generalise ('as Session already does for events'), and class B 'resent until acknowledged' cannot assume delivery to the world layer.

### ACC-9

**Conflict count is 15 files, not 14** (minor; reviewer said minor; verifier: confirmed). Lines: sync-design.md:L361

**Claim.** 'git merge-tree --write-tree --name-only origin/main HEAD' reports 15 conflicting files.

**Evidence.** Conflicts: core/include/coop/Protocol.h, core/include/coop/Session.h, core/src/Session.cpp, core/tests/FakeWorld.h, core/tests/TestSession.cpp, docs/story-sync.md, plugin/Src/HitmanCoop.cpp, MissionGraph.h, MissionPresence.cpp, MissionPresence.h, SdkWorld.cpp, SdkWorld.h, WorldScript.cpp, WorldScript.h, plugin/tests/TestWorldScript.cpp.

**Recommendation.** Say 15, or say how the count was made (code files only would be 14).

**Verifier.** I re-ran git merge-tree --write-tree --name-only origin/main HEAD and it lists 15 conflicting files (including core/tests/FakeWorld.h and plugin/tests/TestWorldScript.cpp). Doc L361 says 14.

### ACC-10

**Dartmoor scene counts disagree within the document** (minor; reviewer said minor; verifier: confirmed). Lines: sync-design.md:L235, L240, L282, L404-405

**Claim.** Dartmoor has 440 scenes at L235, L282 and L405 but 474 at L404 (E4). L240 says 'about 110 scenes run while nothing happens'; E4 says 89 'run at rest'.

**Evidence.** Quoted lines. E9's 271 + 165 + 4 = 440.

**Recommendation.** Reconcile the numbers. Say which tool and version, or which live probe, produced each, and whether 474 counts template-instanced scenes.

**Verifier.** Doc L404 (E4) says 474 Dartmoor scenes and 89 at rest. L235, L282 and L405 say 440. L240 says about 110 run while nothing happens. The numbers are not reconciled and no source is given. It is minor because they may come from different probes.

### ACC-14

**Several load-bearing figures cannot be reproduced from the repo** (minor; reviewer said minor; verifier: confirmed). Lines: sync-design.md:L54-60

**Claim.** 120/133, 128/150 and 22/150 come from `prompt-coverage.py --watched/--gates`, which need protocol 47/50 host logs. No log in the repo contains 'script list' entries or 'host gate' lines. Only 1,494/1,504 is traceable, to docs/story-sync.md:259.

**Evidence.** tools/prompt-coverage.py:294-295 and 307-308 (log-driven). rg over tools/gametest/results finds no 'host gate' or '#N key ... type' lines.

**Recommendation.** Cite the log file (saved with tools/save-run.ps1) and the exact command for each figure, or mark them as from an unsaved run.

**Verifier.** The doc (L54-60) cites no log file or command for 120/133, 128/150 and 22/150. Only 1,494/1,504 traces to docs/story-sync.md:259. L42-49 'Limits of this evidence' hedges the tools but not these figures. I could not reproduce them from the repo.

### fig-scene-universe

**440 and 474 Dartmoor scenes; the scene statistics exclude every Talk To scene** (minor; reviewer said major; verifier: partly). Lines: sync-design.md:L235-248, L282, L404, L405

**Claim.** The doc says Dartmoor has 440 scenes (L235, L282, L405) and also 474 (L404), and never explains the difference. 474 = 440 + 34: the census counts only DramaSituations placed directly in a brick, and each of Dartmoor's 34 Talk To prompts holds its own DramaSituation inside the template instance. All census scene figures therefore leave out the Talk To scenes, which are the scenes the design is mainly about: 14,953 game-wide, 18.6% writing state, 83.5% one role, and 401 of 440 with no incoming pin. The "at rest" counts also disagree: L240 says "about 110", E4 (L404) says 89.

**Evidence.** mission-census.py --brick 004f945201f83ab1 gives 440 scenes, 342/94/4 by role count. prompt-coverage gives 34 Talk To prompts, and the brick holds 34 dramahelper_talkto members. The Talk To template contains one DramaSituation (factory 0x350a2f02b2459d, member 17). The mission-census docstring says wires and references into other bricks are not followed. SdkWorld.cpp:12394 says `probe scenes` lists every running DramaSituation "by where it is placed", which includes template instances.

**Recommendation.** State the universe of each figure. Use "440 placed in the brick, 474 including the 34 inside Talk To instances" consistently. Either extend the census into template instances or label the scene shares as excluding them. Reconcile 110 against 89 at rest: give the source, the run and the definition of "at rest".

**Verifier.** The numeric inconsistencies are real. L235, L282 and L405 say 440 Dartmoor scenes, but L404 says 474. L240 says about 110 scenes run at rest, but L404 says 89. Neither difference is explained. mission-census reports 440 scenes, and its roles/scene counts exclude template internals. The 474 = 440 + 34 explanation is plausible, but I could not verify it without a runtime. The claim that Talk To scenes are silently excluded is overstated. The doc already says at about L60 that the tool does not read inside template instances, and L281-282 treats Talk To as the one activation-based case. The 401-of-440 figure is therefore not misused.

**Corrected claim.** The doc uses 440 and 474 for Dartmoor's scenes and 110 and 89 for scenes running at rest, with no definitions. The scene statistics cover placed scenes only, and this is only partly signposted.

### fig-routines-write

**"Routines write nothing" is contradicted by the doc's own count** (minor; reviewer said major; verifier: partly). Lines: sync-design.md:L88-91, L238-241, L266-271, L404

**Claim.** Principle 3 and the routine rule rest on routines writing nothing: "Routines, which write nothing, are not covered" (L90) and "They write nothing, so both games running them does no harm to state" (L266-267). L238 claims story scenes and routines are "different sets". Yet L240 says that of about 110 scenes that run at rest, "3 of those write state". Those 3 are routines by the doc's operational definition, and story scenes by principle 3's criterion. If they are held, the unsolved routine-hold problem applies (L269-271: a released routine starts over). If they are not held, both games write their state twice, which is the bug class the design targets.

**Evidence.** Quotes at L90, L240 and L266-267. The census gives 134 of Dartmoor's 440 scenes (30.5%) as writing state through their own outputs. The "runs at rest" partition comes from a live run, not from the tool, so the overlap cannot be ruled out from data.

**Recommendation.** Define story scene and routine by one criterion: writes mission state, or involves a player. Delete "different sets". Name the 3 overlapping scenes and say which mechanism covers them. If a routine that writes state must be held, move the routine-hold experiment (L468-469, currently "not run") back into the open experiments.

**Verifier.** There is a genuine wording contradiction. L90 and L266-267 say routines write nothing, and L238 says story scenes and routines are different sets. L240 says 3 of the roughly 110 scenes running at rest write state. Principle 3's own criterion (writes mission state) would cover those 3, so the fix is a clear definition, not a design hole. Only 3 of about 110 scenes are affected, and the 30.5% figure is the all-scenes share, not a routine count. The routine-hold experiment is explicitly marked 'not run' with a stated reason, so major is too high.

**Corrected claim.** The doc claims routines write nothing but also counts 3 at-rest scenes that write state. It should define story scene versus routine by one criterion and say how those 3 are handled.

### fig-corrections-stale

**The corrections section leaves the corrected text in place and misattributes the 1,494/1,504 run** (minor; reviewer said minor; verifier: confirmed). Lines: sync-design.md:L54-60, L442-447

**Claim.** L442-447 corrects L58 ("writable input for 22 of its 150 value gates" was about computed wrappers), but L54-60 still reads as evidence that inputs are not writable. The same sentence cites "an earlier paired run logged 1,494 of 1,504 corrections failing for want of one" next to protocol 50's gates. The source is a protocol 47 run with 159 gates. It records "failed dispatches" on 28 keys, not failures for want of a writable input. Note also 150 − 128 = 22: the 22 writable gates are exactly the non-wrapper gates, which supports the correction.

**Evidence.** docs/story-sync.md:255-260: "Historical paired Dartmoor run on protocol 47 (fc1ab6d) … discovered 159 gates … 1,504 correction attempts, with 1,494 failed dispatches on 28 keys".

**Recommendation.** Edit L54-60 in place: "128 of 150 gates are wrappers; the other 22 are leaves, and all leaves have native inputs (E0)". Attribute the 1,494/1,504 figure to the protocol 47 run with its 159 gates and 28 keys. Remove the corrections list, or keep it only as a changelog, once the body is fixed.

**Verifier.** L58-60 still states that protocol 50 'found a writable input for 22 of its 150 value gates', while L442-447 corrects it as being about computed wrappers. The body text was not fixed. docs/story-sync.md:255-260 shows that 1,504 correction attempts and 1,494 failed dispatches on 28 keys come from a protocol 47 run (fc1ab6d) with 159 gates. It says 'failed dispatches', not 'for want of a writable input'. The doc's attribution at L59-60 is therefore unsupported.

### fig-setter-links

**The "about 320 setter links" figure uses a different metric from the census table that follows it** (minor; reviewer said minor; verifier: confirmed). Lines: sync-design.md:L113-115, L138-149

**Claim.** L113-115 says "of about 320 links into setters in the Dartmoor brick, 154 come from scenes and 3 from item pickups". This reproduces only as links into *_set members: 332 links, 154 from DramaSituation, 3 from item types. The census 25 lines later counts writing inputs: 636 on Dartmoor, 189 caused by a scene, 88 by the player. Two sources in one section give scenes 46% or 30% of writes, and player writes 3 or 88. The "3 from item pickups" figure understates guest-caused writes, which is the point the paragraph argues.

**Evidence.** Script over brick 004f945201f83ab1: links whose sink type ends with _set = 332, from dramasituation 154, from item/pickup 3. Links into any setter or holder writing pin = 826, from scenes 190. mission-census.py: 636 inputs, a scene 189, the player 88.

**Recommendation.** Replace L113-115 with the census figures (189 of 636 writing inputs from scenes, 88 from the player), or say exactly what the 332 counts and why it differs.

**Verifier.** I reproduced this on Dartmoor: 332 links whose sink type ends in _set, 154 from DramaSituation and 3 from item types. The census gives 636 writing inputs, 189 caused by scenes and 88 by the player. L113-115 says 'about 320', 154 and 3, and mixes this metric with the census table that follows. The '3 from item pickups' figure does understate player-caused writes, which the census puts at 88.

### fig-talkto-duration

**Three different durations for "the Talk To scene"** (minor; reviewer said minor; verifier: confirmed). Lines: sync-design.md:L74-78, L278-279, L404, L461

**Claim.** L74-75 says the Talk To trigger scene ends 0.4-0.8 s after the press, and the lines and escort are follow-on scenes. E13 says the Talk To scene fired OnDone after 3 s. E4 says the butler's Talk To ended 13 s later and his routine resumed then. These cannot all be the same entity. The release rule (L301-304) and the "back in its routine" signal (L291-293) depend on which scene is meant.

**Evidence.** Quotes at L75, L404 ("resumed when the Talk To ended 13 s later") and L461 ("fired OnDone after 3 s").

**Recommendation.** Name the scenes. For example: trigger scene (template DramaSituation, 0.4-0.8 s), then line/escort scene(s) on the same NPC (3-13 s). Say which one E4 and E13 measured, and which one the release and lifecycle state refer to.

**Verifier.** L75 says the Talk To trigger scene ended 0.4-0.8 s after the press. E13 (L461) says its Talk To scene 'fired OnDone after 3 s'. E4 (L404) says the butler's Talk To ended 13 s later. The doc never says which scene each figure measures. The runs differ: E13 used a bot-driven NPC and a non-rest mission. The release rule and 'back in routine' signal depend on which scene is meant, so the text can mislead. It is a clarity issue, not a contradiction of data.

### fig-unsourced

**Several figures cannot be reproduced by the named tools** (minor; reviewer said minor; verifier: confirmed). Lines: sync-design.md:L76-78, L201-203, L398

**Claim.** (a) "9 of Dartmoor's 34 prompts" moved a story state. prompt-coverage's outcome_targets finds 11 Dartmoor prompts whose outputs set a State, so the 9 needs a stated source. (b) "48 timed pulses" does not reproduce. The brick has 31 ForceTimeout links (all into zactorproviderapproach), 14 SetTrue links into ValueBool_Timeout, and the census counts 24 timer-caused writing inputs. Increments 25, NextState 22 and Toggle 9 reproduce, but 2 Decrement links are omitted. (c) E0 says "For every prompt input", but the 56 tested are the shared inputs only (42 valuebool_basic + 14 state). Dartmoor prompts read 73 offer and 18 busy distinct inputs.

**Evidence.** Scripts over brick 004f945201f83ab1: pin counts Increment 25, Decrement 2, NextState 22 (all into statecontrolproxy), Toggle 9, ForceTimeout 31. Prompts with a State outcome: 11. Shared prompt inputs: 56 = valuebool_basic 42 + state 14.

**Recommendation.** Give the source for 9 and 48, or replace them with tool output. Add Decrement to class B's list. Reword E0 as "every shared input a prompt reads (56)".

**Verifier.** (a) I counted prompt-coverage outcome targets: 32 of 34 prompts have a value or state target. The doc's 9-of-34 'moved a story state' (L76-78) is not reproducible from the tool, and I did not verify the 11 State-only count. (b) The pin counts on Dartmoor are ForceTimeout 31, Increment 25, NextState 22, Toggle 9 and Decrement 2. Increment 25, NextState 22 and Toggle 9 match L201. '48 timed pulses' does not reproduce, since 31 plus 14 is 45, and Decrement 2 is omitted. (c) E0 says 'every prompt input', but prompt-coverage says the 56 tested are the shared inputs, out of 73 offer and 18 busy distinct inputs.

### fig-stale-plan

**Order of work and experiment cross-references are stale after the experiments** (minor; reviewer said minor; verifier: confirmed). Lines: sync-design.md:L284-286, L373, L389-392

**Claim.** Stage 0 still lists test-channel verbs to read and signal mission entities, and gates on "Experiments E0 to E3 and E6 run solo and written up". Both exist already: the probe command (by blueprint:member, not by sync key) and the Experiments section. L284-286 credits "E2 and E11" with finding the notification lever. E2's lever was clearing the cached m_bIsStartCondValid flag (L415-418), which E10 shows is not stable. Only E11 is the notification hold.

**Evidence.** plugin/Src/SdkWorld.cpp:12377-12395 (probe get/set/pin/hold/scenes). L415-418 and L406.

**Recommendation.** Mark the done parts of stage 0, or reduce it to the remaining item: reading by sync key, plus the paired baseline. Change L285 to "E11 (E2's flag lever fails, E10)".

**Verifier.** Stage 0 (L373) lists test-channel verbs to read and signal mission entities, and gates on E0-E3 and E6 being run solo and written up. The Experiments section shows those experiments are already written up, and the probe command exists (by blueprint:member, not sync key). L284-285 credits 'E2 and E11' with the lever of withholding the notification. That lever is E11 alone. E2's working lever was clearing the cached flag, which E10 shows is unstable (L406, L415-418). I did not open SdkWorld.cpp:12377-12395.

### DS-5

**Ownership without a lease: a connected owner whose scene never releases holds its cast indefinitely** (minor; reviewer said major; verifier: partly). Lines: sync-design.md:L301-304, L315-317, L344, L348, L437-438, L460

**Claim.** L348 says ownership has no timeout, on the grounds that 'nothing can be held by a game that is gone'. That covers only a crashed or disconnected owner. A connected owner whose scene never ends keeps the cast demanded for the NPC driver (L315-317). The other player's prompts on those actors then stay blocked, and the doc offers no recovery, because revoke is 'only safe before the scene starts' (L344). The doc's own data says scenes do not reliably end: they stop only when their enable condition goes false (L437-438), and a scene that missed a stop stayed 'running' 20 s past its natural end (E12, L460). This moves away from the lease semantics the code already has, without saying why. Also, 'gone' is itself detected by a timeout, which a busy announcement extends to as much as 600 s.

**Evidence.** Today's protocol 50 story claims are leases: core/src/Session.cpp:1179 (until = now + clamp(tenths/10, 0.5, 3.0) + c_StoryClaimGrace 2.0, defined at :36), expired at :2542. A busy peer is not timed out until m_PeerBusyUntil (Session.cpp timeout check near :577; MsgBusy allows seconds <= 600, core/include/coop/Protocol.h:587). The test helper ClientCrashesWhileLoading (core/tests/TestSession.cpp:2192) asserts the host holds a crashed guest's place past the timeout.

**Recommendation.** Make scene ownership a lease. The owner renews it while its own read of the scene's lifecycle says the scene is running, carrying that lifecycle and the ownership revision. The host revokes the lease when renewals stop, when the owner's lifecycle shows the scene idle without a release, or when a hard maximum passes. A stuck running scene is then declared abandoned: its cast is freed and its lifecycle state set from the host, with a logged reason. Keep the 'release carries the last write seq' barrier (L301-304) for the normal path. Add a core test where the owner stays connected but never sends release.

**Verifier.** Verified: L348 says ownership has no timeout. Protocol 50 claims are leases (Session.cpp:1179, grace c_StoryClaimGrace). A crashed or disconnected owner is covered by L343. The gap for a connected owner whose scene never releases is real but speculative. The cited E12 (L460) is about a held controller missing a stop while a hold was applied. It does not show an owner failing to release, so it is misused as evidence. A lease or maximum-hold watchdog is still reasonable best practice, and the doc never explains why it dropped the leases. This is a missing safeguard, not an evidenced bug.

**Corrected claim.** The doc drops protocol 50's lease semantics without justification, so a connected owner that never releases has no recovery path. E12 does not support the stuck-scene scenario.

### DS-8

**Class B ordered commands are avoidable for nearly all stateful ops; classifying keys rather than writes makes repair unnecessarily lossy** (minor; reviewer said major; verifier: partly). Lines: sync-design.md:L186-187, L192-193, L200-203, L346-347, L398, L402

**Claim.** L186 says each synced fact belongs to exactly one class. A state machine, though, is class A by its current state (L192) and class B by its NextState writers (L193, L201). Class is a property of the write, not of the key. The doc's own experiments show the post-state of every such op can be written absolutely: every ValueBool_Basic has SetValue (E0) and any state can be entered directly, including an earlier one (E6). Replicating the after-image (the resulting value with its version) instead of the op makes these idempotent class A writes. Then no op is applied twice, the 'not repairable' cases in L346-347 go away, and so does the outbox-across-reconnect problem (DS-4). Ordered once-only delivery is then needed only for stateless pulses.

**Evidence.** Input pins on Dartmoor (scratch scan of brick 004f945201f83ab1): NextState 16 (statecontrolproxy), Toggle 5 (valuebool_basic) + 3 (valuebool_set), Increment 11 + Decrement 2 (valueint_stepcount). The remaining 'Reset' inputs are on drama, conversation and signal-once entities, which are scene or pulse plumbing. E0 (L398) and E6 (L402) cover the bool and state targets. Whether valueint_stepcount has an absolute setter is not verified.

**Recommendation.** Redefine classes per write. A relative write (toggle, increment, next state) is applied natively at its origin and replicated as the resulting absolute value with a version, as class A. Class B (ordered, once, acknowledged) is kept only for pulses that leave no state. Add an E0-style probe for ValueInt step counters' absolute input. If one is missing, those counters are the declared B exception, with a test.

**Verifier.** L186 says each fact has exactly one class, while L192-193 put a state machine's current state in A and NextState writes in B. E6 (L402) shows states can be set directly (14 of 14), and E0 shows a SetValue and Toggle on every ValueBool_Basic. Replicating the after-image as class A for those is sound. The finding's own admission stands that valueint_stepcount absolute setters are unverified, and increments and pulses remain B. The doc's case for B (L202-203) is mostly about pulses, increments and toggles, so the claim 'nearly all' is overstated. It is a reasonable design alternative, not a defect.

**Corrected claim.** The classification mixes per-key and per-write. Relative ops on bool and state targets could be replicated as absolute class A, shrinking class B to counters and pulses. This is an improvement opportunity, not an error.

### DS-9

**"Routines write nothing" contradicts the doc's own data; state-writing routines still run in both games** (minor; reviewer said minor; verifier: confirmed). Lines: sync-design.md:L88-91, L238-241, L266-271

**Claim.** Principle 3 and L266-267 exclude routines from single execution because 'they write nothing'. L240-241 says 3 of about 110 at-rest Dartmoor scenes write state. Those keep running in both games. Their writes then rely entirely on swallowing by cause, which is unproven (L224-225). A handover restarts the routine in the new driver (L267-271), which can fire its writes, including relative ones, a second time.

**Evidence.** L240-241 versus L89-90 and L266-267. mission-census.py: 134 of 440 Dartmoor scenes write state through their outputs, and the doc does not say how many of them are routines.

**Recommendation.** Define the single-execution set as 'scenes whose outputs reach a holder', not 'story scenes', and report how many at-rest scenes fall in it per brick. Alternatively, declare the state-writing routines as an exception with a reason and a test, as principle 8 requires.

**Verifier.** L266-267 says routines 'write nothing', but L240-241 says 3 of about 110 at-rest Dartmoor scenes write state. This is an internal inconsistency. Principle 8 requires a declared exception with a written reason and test. Verified in the text. The additional census figure (134 of 440) was not recomputed.

### DS-10

**Exempting story messages from the rate gate is not enough: a sequenced log must not be silently dropped anywhere** (minor; reviewer said minor; verifier: partly). Lines: sync-design.md:L178-179, L334-335

**Claim.** Removing the rate gate (L334) is right, but the receive path drops epoch-tagged world events silently in other cases too. A sequenced write log with silent drops has gaps that are found only by the next hash round, which may be wrong anyway (DS-3). The doc specifies no gap detection on sequence numbers.

**Evidence.** core/src/Session.cpp:1203-1212: an epoch-tagged MissionEvent is delivered only if epoch == m_Epoch && IsSynced(), and 'Coop_Gate' additionally passes Admit(m_StoryGate, 32/s, burst 128). Anything else is dropped without a count or a resync.

**Recommendation.** Specify that the receiver checks sequence numbers are contiguous, buffers or rejects out-of-epoch writes explicitly, and requests a snapshot from the last applied sequence when it sees a gap or has to drop anything. Count such resyncs in the F2/test-channel status next to the hash result.

**Verifier.** Session.cpp:1203-1212 confirms epoch-tagged MissionEvents are delivered only if epoch matches and synced, and are otherwise silently dropped, and Coop_Gate passes the rate gate. L334-335 removes only the rate gate. The transport is reliable and ordered, so gaps arise only from these drops. Epoch-mismatch drops are intended behaviour (L345). With the rate gate removed, gaps are unlikely, so the missing sequence-gap check is a hardening point rather than a defect. The doc does not state it, which is accurate.

### EV-2

**The label accuracy evidence is too weak, and a label gives a kind of cause, not which game owns it** (minor; reviewer said major; verifier: partly). Lines: sync-design.md:L131-133, L156-167, L181-182

**Claim.** The design decides statically, per (entity, pin), which game's write to swallow. The only accuracy evidence is two unrecorded hand checks of 65 inputs. They are not reproducible and not independent of the tool's own type-name reading. They weight every input equally instead of by how often it fires. And they score the kind label, not the decision that matters: whether the right game originates. Even a correct kind does not name the owner. 'A scene' still needs to know which scene (643 of 3,667 scene inputs have several possible scenes). 'The player' still needs to know which player. 'An NPC or a line' still needs to know which NPC.

**Evidence.** rg finds no record of the hand checks in docs/ or tools/, and commit d45002e does not mention them. With 55/65 and 57/65 agreeing, the Wilson 95% intervals are [73.9%, 91.4%] and [77.6%, 93.6%]. Applied to the 18,123 labelled inputs, that allows roughly 1,100 to 4,700 mislabelled inputs. Each would either drop a legitimate write or let a duplicate through, and a class B duplicate cannot be undone (L346). Dartmoor examples where the kind does not name the owner: 'the player' includes socialactortargetbyoutfit_greeting (34 inputs, an NPC reacting to some 47's outfit); 'an NPC or a line' includes zactorcanseecondition (20) and conversation (57). L165-167 itself says the tool went through three versions, each correcting the one before.

**Recommendation.** Commit the sampled inputs and their verdicts as a fixture under tools/ so the check can be repeated. Score the origin decision, not the kind. Better, replace the hand check with the measurement in EV-3: log what actually signalled each fired writing input and compare it with the census label. That gives accuracy weighted by what fires in play.

**Verifier.** The doc does say the labels are estimates ('read these as estimates', L165-167), so it hides nothing. Two unrecorded hand checks at 85% and 88% are weak evidence, and the doc does not say the checks score the kind, not the owner. L156 does state that one kind is not always one owner (643 of 3,667 scene inputs). The Wilson intervals and the 1,100 to 4,700 mislabelled-input range are the reviewer's own arithmetic, and I did not recompute them. I did not find the hand checks recorded anywhere.

**Corrected claim.** The label accuracy rests on two unrecorded hand checks of 65 inputs. They score the kind label, not whether the correct game originates. The doc admits that labels are estimates and that one kind is not always one owner, so the gap is a missing reproducible fixture, not a hidden flaw.

### EV-5

**The 'routines write nothing' premise is contradicted by the doc's own numbers and unsupported by the census** (minor; reviewer said major; verifier: partly). Lines: sync-design.md:L88-91, L238-241, L266-271, L404

**Claim.** Principle 3 and mechanism 2 leave routines running in both games because 'they write nothing'. Four lines earlier, L240-241 says 3 of the about 110 scenes that run at rest write state. The census cannot separate routine writes from story writes anyway. Many writes come from acts and conversations that run inside scenes, and those are labelled 'an NPC or a line', not 'a scene'. If routines do write state, both games produce those writes, and the static swallow has to catch every one of them.

**Evidence.** Dartmoor census: 96 inputs labelled 'an NPC or a line', from conversation (57), zactorcanseecondition (20), act_mr_stand_confident_armscrossed (9), act_mr_guard_stand_armsback (9), act_fr_stand_phone_text_pacing (4), actoroneliner (3) and others. Which scene runs each conversation or act is not modelled by mission-census.py (scene_writes follows only the dramasituation member's own outputs, to depth 3). The at-rest counts disagree: 'about 110' (L240) against '89 of Dartmoor's 474' (L404).

**Recommendation.** Drop 'write nothing' as a premise. Either attribute routine writes at runtime (EV-3), or extend the census to link conversations and acts to the scene that dispatches them and count routine-originated writes. Reconcile 110 against 89 from one saved run log.

**Verifier.** Principle 3 (L88-91) and mechanism 2 (L266-267) say routines 'write nothing', while L240-241 says 3 of about 110 at-rest scenes write state. That wording contradiction is real. But 3 of 110 is small. The claim about conversations and acts that run inside scenes being labelled 'an NPC or a line' is plausible but not shown. The 110 versus 89 at-rest discrepancy (L240 against L404) is real in the text, and could be two different measurements. Calling the premise 'unsupported' is too strong.

**Corrected claim.** 'Routines write nothing' overstates the doc's own data: 3 of about 110 at-rest scenes write state (L240-241). Routine-originated writes through conversations and acts are not measured. The 110 and 89 figures need reconciling.

### EV-6

**E8 is cited for picking up a scene mid-run, but it only released a scene that had never started** (minor; reviewer said major; verifier: partly). Lines: sync-design.md:L343-344, L403, L460, L269-271

**Claim.** The failure table treats E8 as the test of whether the remaining game can continue a scene its lost owner was running, and of whether revoke is safe after start. E8 released a held scene that had not started; it then started and ran from the beginning. Nothing tested continuing from the middle, and L269-271 says nothing moves scene progress to the other game. E12 adds that a held controller misses stops. The 'hard case' on disconnect, and revoke after start, have no supporting evidence, yet the table reads as though E8 is pending or positive.

**Evidence.** E8 at L403 reads, in full: 'Can a held scene be let go? **Yes.** Released, the held scene started and ran to its end.' L344 then makes 'whether the other game can pick up a scene it suppressed' the question E8 answers. L270-271: 'nothing moves scene progress to the other game, so a released routine would start over.'

**Recommendation.** State plainly that taking over mid-scene is not supported. Make revoke start-only. On owner loss, define the scene's outcome explicitly: rerun from the start, or mark its effects lost and make the prompt available again. Open a separate experiment: catalogue the input pins of DramaSituation and DramaSetup for any seek or progress input, and if there is none, close the question as 'no'.

**Verifier.** E8 (L403) reads 'Released, the held scene started and ran to its end': a held scene that had not started. L343 says that a scene the lost owner was in the middle of 'continues' if it can be picked up (E8). E8 does not test continuing mid-scene, so that attribution is wrong. L344 asks whether the other game can pick up a scene it suppressed. E8 answers that for a never-started scene, and L344 already limits revoke to before the start. L269-271 admits that scene progress cannot be moved. The doc is not contradictory on revoke, and only L343's reading is misleading.

**Corrected claim.** L343 wrongly treats E8 as evidence that a mid-run scene can continue. E8 only shows a held, never-started scene can be released and run from its start. L344's before-start restriction on revoke is consistent with it.

### EV-7

**The catalogue cannot key NextState operations, the class B case it was built to handle** (minor; reviewer said major; verifier: partly). Lines: sync-design.md:L181-182, L186-187, L193, L200-203

**Claim.** Class B exists for non-idempotent operations, and the host accepts only 'keys the scan found'. On Dartmoor, none of the NextState setters (statecontrolproxy) resolves to a state machine, because the property that names its target is not read. NextState writes therefore have no key. A guest's NextState would be refused, or would have to be handled by a fallback, which L187 rules out ('is not handled by a fallback').

**Evidence.** Dartmoor: 22 NextState links (matching L201-202); 16 statecontrolproxy members, none with any entity reference read; 16 setter writing inputs with no resolvable target, all statecontrolproxy NextState. missiondata.PROPERTY_NAMES has no state-control target property. One holder (a valuebool_basic) takes SetTrue, SetFalse and Toggle, so it would be class A and class B at once, against 'exactly one class' (L186). Class is a property of the pin, not of the key.

**Recommendation.** Find and read statecontrolproxy's target property (for example from the factory's unnamed property ids). Add a test, and a census line for 'writing inputs with no resolvable key', with a gate of zero for class B. Define class per (key, pin) rather than per key, or state the rule for a key with both kinds of pin.

**Verifier.** I could not confirm the statecontrolproxy target gap from the code. tools/mission-census.py:69 treats statecontrol and *controlproxy as holders, and the test fixtures include 'NextState' as a state-machine step, but I did not run the census to check the claimed 16 unresolved setters. The conceptual point holds: the doc claims one class per fact (L184-187), yet L193 lists toggle and next state as class B beside a ValueBool that has absolute setters, so class is a property of the pin and the doc is loose on this. 'Critical'-style impact is not shown, and the doc already says unfitting entities are reported by name.

**Corrected claim.** The doc gives each fact one class (L184-187) while class B operations such as Toggle exist on the same entity as absolute setters, so class is per pin. Whether NextState targets are resolvable on Dartmoor was not independently verified.

### EV-9

**One key in six can be written by causes with different owners, so ownership is not single-writer per key** (minor; reviewer said major; verifier: partly). Lines: sync-design.md:L82-84, L104-106, L178-182, L346

**Claim.** The design says it applies 'single-writer ownership' but assigns origin per write. For a sizeable share of keys, writes come from causes that two different games own, so two games can originate concurrent writes to one key. The rule 'the version it was made against so a late write cannot undo a newer one' then refuses one of them. Its local effects have already run, and class B has no undo. The doc does not measure how many keys are in this situation.

**Evidence.** From the census's own holder figures: 'written by several kinds of cause', 89 of 471 Dartmoor holders (18.9%) and 2,884 game-wide (15.4%). Excluding 'other state', 77 of 471 Dartmoor holders have more than one non-derived kind of cause. L346: 'A refused class B command that already ran locally has no undo.'

**Recommendation.** Report the number of keys whose writers map to different origin games under the chosen rule. For those keys, either make the host the only origin and have the guest propose and wait (no local apply), or define a merge or last-writer policy per class. Change 'single-writer ownership' at L104 to what is actually guaranteed (a single origin per write).

**Verifier.** The doc's own table shows 'Several kinds' 1,946 inputs (8.2%) and 46 on Dartmoor (L150-ish), so multi-cause keys exist. The 89 of 471 holders figure is not in the doc, and I did not recompute it. The doc says 'one origin per write' (L77-78), not single writer per key, but the closing paragraph names 'single-writer ownership' (L104-106), which is looser than what the design guarantees. The refused-class-B-has-no-undo risk is acknowledged at L346. The point that the number of keys with multiple origin games is unmeasured is fair.

**Corrected claim.** Principle 1 is origin per write. L104-106 describes the pattern as single-writer ownership, which the design does not guarantee for keys with several kinds of cause. The census shows 8.2% of inputs have several causes, but the number of keys whose causes map to different origin games is unmeasured.

### EV-10

**Single-sample experiments are stated as general results, and E13 does not observe double execution** (minor; reviewer said minor; verifier: confirmed). Lines: sync-design.md:L249-251, L404, L461-466, L497-502

**Claim.** E13 ran once, with the mission not at rest, on an NPC a bug had handed to the bot. The bot is not a second game and runs no scenes. So 'This is the double execution, observed' (L251) claims more than the run shows: one game ran a scene on an NPC it did not drive. E4 generalises 'its routine is a scene too' and 'resumes afterwards' from the butler alone. E11 holds on two scenes.

**Evidence.** L463-466 lists the E13 conditions: the detective knocked out, the player in his disguise, an NPC picked by the bug, 'One scene, one run'. In E13 OnDone fired after 3 s; in E4 the butler's Talk To ran 13 s. Without a control run there is no way to tell whether a scene on a puppet runs in full. That matters for E5's fallback 'plays the scene for show'.

**Recommendation.** Reword L249-251 to 'a scene runs on an NPC this game does not drive'. Rerun E13 at rest on a chosen NPC with the fixed build, with an unpuppeted control on the same NPC, and compare duration, lines and writes. Repeat E4 and E11 on at least one NPC and scene that are not the butler's, and on a second mission, before calling them general.

**Verifier.** L463-466 lists the E13 conditions (mission not at rest, detective knocked out, NPC handed to the bot by the bug, one scene, one run). L249-251 calls it 'the double execution, observed' with no second game involved and no control. E4 rests on the butler's Talk To, and E11 on two scenes. The wording overstates what a single bot-driven run shows, though the doc does disclose the conditions itself.

**Corrected claim.** E13 shows one game running a scene on an NPC it did not drive, in a single unrepeated run, not a double execution between two games. E4 and E11 generalise from one NPC and two scenes.

### EV-11

**Swallowing setters at scale is called 'new and unproven' but no experiment tests it; other load-bearing assumptions are unlisted too** (minor; reviewer said major; verifier: partly). Lines: sync-design.md:L221-225, L449-455, L399, L373

**Claim.** The 'Still open' table lists only E5 and E7, both of which need two players. Several load-bearing assumptions could be checked solo and have no experiment. (a) Swallowing every setter by cause leaves the game consistent: L224-225 says it is new and unproven. (b) Dispatch is synchronous enough for attribution. (c) Replicated writes applied with native inputs replay effects such as narration, as E1 saw, and that is either wanted or a duplicate. (d) Scene and cast casting via approach providers resolves to one NPC: 10 of 258 Dartmoor approach providers name 2 or 3 NPCs through their waypoints, and 11 name none.

**Evidence.** E1 (L399): 'Six "picked up" clue values played the game's narration.' Approach providers, resolved through m_aWaypoints to m_rActor/m_pActor: 237 resolve to one NPC, 11 to none, 9 to two, 1 to three; there are also 10 zactorprovidercollection roles. Stage 0's gate (L373) names only E0 to E3 and E6.

**Recommendation.** Add solo experiments with gates. E14: attribution by dispatch stack against census labels (EV-3). E15: swallow every setter input attributed to one held scene's cause for a full Dartmoor playthrough of that scene's story, and diff the state hash against a run without the swallow. E16: for each class A key, record whether a native-input apply fires effects visible to the player, and decide per class whether the receiver should suppress them. Add an 'ambiguous cast' rule for providers that name several NPCs.

**Verifier.** L224-225 says swallowing every setter by cause is 'new and unproven', and the Still open table (L449-455) lists only E5 and E7, both needing two players. So the doc does flag the swallow as unproven without an experiment to test it. Proposed experiments E14-E16 are suggestions, not defects. The approach-provider counts (237, 11, 9, 1) were not recomputed. E1's narration replay (L399) is documented. The missing solo experiment is a fair but moderate gap.

**Corrected claim.** The doc calls cause-based swallowing unproven but plans no experiment for it. The open table lists only two-player experiments, so solo-testable assumptions (swallow consistency, ambiguous casts) have no gate.

### CMP-4

**Kills and other excluded channels re-run the game's own consequence wiring in the receiver, yet the cause table has no row for NPC life or death, the largest outside cause** (minor; reviewer said major; verifier: partly). Lines: sync-design.md:L117-124, L142, L163-164, L205-207, L523

**Claim.** The design declares kills, bodies and items out of scope (L205-207, L523). But the receiver applies a replicated kill by running the engine's own death handling, so every death-wired mission write, such as the four per-target flags (L163-164), fires natively in both games. The cause table (L117-124) has no row for 'an NPC's life or death', although the census counts it as the second-largest cause (3,400 inputs, L142). So for each kill it is undefined whether the receiver's death-flag writes are a duplicate to drop, an origin to propose, or a replicated application. Depending on how this is implemented, a kill's mission consequences happen twice or never on one side. Cutscene (713) and mission-event (497) causes have no row either and fall to 'anything else → host'. DS-2 covers the design's own replicated applies, and EV-1 covers player-caused kinds. Neither covers the seam with these other channels.

**Evidence.** plugin/Src/SdkWorld.cpp:3947-3958 KillForPartner: `// Its AI back first: the game's own death handling runs as for any NPC.` It then calls `Functions::ZActor_KillActor`. SdkWorld.cpp:3870-3906: a replicated kill or knock-out is applied natively. core/include/coop/Protocol.h:67-68, 82: NpcDied, NpcKillRequest and NpcKnockedOut are separate channels. The census table L141-149 has 10 cause kinds, and the origin table L117-124 has rows for only 5 of them plus 'anything else'.

**Recommendation.** Give each excluded channel a declared interface to the story design. Add rows: 'NPC life or death: origin = the game whose kill or knock-out was accepted by the kill channel'. Mark the receiver's native consequences of an applied kill, pickup or door as replicated application (a provenance flag set around KillForPartner and the item and door appliers). They are then neither swallowed nor proposed. Do the same for cutscene and mission-event causes, or state explicitly why the host default is correct for them. Add a paired gate: kill a target in each game and check that the death-flag keys hash equal.

**Verifier.** The doc excludes kills explicitly (L206, L523, 'work and stay as they are'). The cause table (L117-124) lists no row for life or death, though the census does (L141: 3,400 whole game, but only 27 in Dartmoor). It also lacks rows for cutscene, area trigger, prop and mission event, which fall to 'anything else: host'. The seam is real and unspecified. Most death-wired writes are absolute setters, and those are idempotent when both games run them. 'Twice or never' is speculative and only bites for class B consequences. The 'second-largest cause' wording is right for the whole game but not for Dartmoor.

**Corrected claim.** The doc does not say how receiver-side native consequences of replicated kills interact with swallow-by-cause. This matters mainly for class B death-wired writes, and the death census rows have no origin rule.

### CMP-5

**Class A is specified, tested and transported for booleans only; about 13% of mission values are int or float, and the census misses a whole int type** (minor; reviewer said major; verifier: partly). Lines: sync-design.md:L192, L214-218, L331-333, L398

**Claim.** Class A's examples are ValueBool_Basic and states (L192). E0's evidence covers only 42 bools and 14 states (L398). The current value path drops any non-bool value. The design does not say how int, float, vector and colour values are encoded, versioned or hashed. In particular it does not say whether floats are compared bitwise, which a flat hash (L331) implies, or with a tolerance. It also does not say which int writers are class B (step counters). Floats that each game accumulates or polls locally will not hash equal. The census figures the design relies on also leave out a common int type.

**Evidence.** I computed this by running the census tool's own `is_value` and `writing_inputs` over all 563 bricks that `bricks_using(SCENE_TEMPLATE_ID)` returns. Script: C:\Users\max\AppData\Local\Temp\claude\s\035063897981\scratchpad\holder_types.py. Holders: valuebool 14,773 (12,055 with a writing input), valuefloat 1,357 (669), valueint_ 842 (710), and 133 vector, colour and persistent. The total of 17,105 matches L135, so 2,199 holders (12.9%) and 1,379 written ones are not bool. tools/mission-census.py:40 matches the prefix `valueint_`, so the 1,395 members of type `valueint` (no underscore) are not counted at all (scratchpad entity_values.py). I did not check whether they are holders. plugin/Src/WorldScript.cpp:709-711: `if (p_Kind != Value_Bool || p_Bits > 1) return;`. There are also 431 `valueint_stepcount` and 94 `valuebool_timeout` members game-wide.

**Recommendation.** Extend the class table with an encoding per value type: bool, int32, float (with canonical bit hashing, or excluded from the hash with a reason), vector and colour. Classify step-count and increment writers as class B explicitly. Repeat E0 for int and float leaves. Fix the census prefix so `valueint` members are classified, and re-state the 17,105 and cause-share figures.

**Verifier.** The doc is silent on int and float encoding. It gives bool examples (L192) and E0 covers only bools and states (L398). Its '17,105 values' (L135) already counts all value types, and L216 says 'every value'. WorldScript.cpp:709-711 drops non-bool values in the current path, which is the old design, not this one. The class table is generic ('A value or state'). So this is an under-specification of encoding and float hashing, not a design flaw. I did not re-run the holder-type counts or the valueint prefix point, so I treat them as unverified.

**Corrected claim.** The doc does not specify wire encoding, hashing (floats) or experiment coverage for non-bool values, which are a minority of holders. Class B classification of step counters is already implied by L193 and L201.

### CMP-6

**No protocol specification: no message table, no scene-ownership state machine, and invariants not tied to transitions** (minor; reviewer said major; verifier: partly). Lines: sync-design.md:L178-182, L194-196, L258-262, L301-304, L315, L318-324, L328-333, L341-348

**Claim.** As an implementation spec, the design names at least eleven message kinds only in passing: write proposal, sequenced broadcast, acknowledgement, scene grant, demand, refusal, release with sequence number, revoke, key hash, state hash, and key/value request. None of them has defined fields, sender and receiver, delivery channel (ordered or unordered), idempotency key or epoch scoping. Scene ownership has implied states (requested, granted and waiting for cast, held, running, releasing, released, revoked, void on disconnect), but no state machine or transition table, and no rule for what each state does to the hold, the NPC demand and the prompt. Several contradictions other reviewers found (SC-5, SC-9, DS-5, ORD-1) come from this missing structure. Implementers would each reconstruct it differently in core and in the plugin.

**Evidence.** Ownership is given only as the tuple `{key, revision, epoch, owner}` (L196). The write is given as `(origin, sequence)` plus 'the version it was made against' (L179-181). Release appears only at L301-304. 'Refused visibly' (L322) and 'the loser is refused' (L348) define no refusal message. The repair columns of L190-198 name repair actions with no messages. The 'Where the code goes' section (L350-364) lists modules, not interfaces.

**Recommendation.** Add a 'Protocol' section before 'Order of work'. It needs a message table (name, fields, direction, channel, ordering and dedup key, epoch rule, rate class) and a scene-ownership state diagram listing every transition, including disconnect, epoch change, revoke, cast timeout and hold failure. For each state, say what the hold, the NPC demand and the lifecycle conditions do. Map each property-test invariant (L362-364) to the transitions that must preserve it, so the SimNetwork tests can be written from the spec.

**Verifier.** The doc is a design, not a protocol spec. It does give the ownership tuple (L196), the class table's wire column (L190-198) and the (origin, sequence) write (L179), and the mechanisms sections describe request, grant and release. Stage 0 reserves protocol 51, so a message table is expected later. The absence of a scene-ownership state table and per-message fields is real and would help implementers, but it is not a contradiction of the design. The claim that this root-causes other reviewers' findings is unverified.

### CMP-7

**Ordered, never-dropped, per-change delivery has no flow control, coalescing or memory bound, while today's paths cap and drop** (minor; reviewer said minor; verifier: confirmed). Lines: sync-design.md:L174-176, L178, L194, L334-335

**Claim.** The design needs every change of a latch input delivered in order (L174-176). It sends every accepted write through the host's sequence (L178), resends class B until acknowledged (L194), and drops no story message (L334-335). It gives no expected write rate, no bound on the outbox or log, no coalescing rule (class A registers could keep only the latest version, but not when they feed a latch), and no behaviour for a stalled peer. The session already waits up to 180 s for a loading partner. Today's receive paths cap and drop, and under the new rules each cap becomes either a correctness bug or unbounded growth. DS-10 covers dropping at the rate gate and DS-4 covers reconnect snapshots. Neither covers backpressure or compaction during a live but stalled session.

**Evidence.** core/include/coop/Session.h:232-233: `busyGraceMax = 180.0` (waits this long for a partner whose game is loading). core/src/Session.cpp:1228: world-state events are capped at `m_WorldStateEvents < 2048`. plugin/Src/SdkWorld.cpp OnPeerWorldEvent: voice is dropped at `m_PendingVoices.size() >= 64` and talk events are capped at 64. plugin/Src/WorldScript.cpp:458 caps talk requests at 32. core/src/Session.cpp:1438-1439: the reliable window paces delivery, so story writes share head-of-line blocking with snapshot bodies and items. The doc gives no rate or bandwidth figure (grep for rate|bandwidth finds only L334, L399).

**Recommendation.** Measure write rate per key class in stage 4's shadow run and state a budget. Mark which class A keys feed a latch (edge-exact delivery) and coalesce the rest to the latest version in the outbox. Bound the log. When the bound or a stall threshold is exceeded, switch the peer to snapshot plus truncation (the same path as reconnect, DS-4) instead of growing or dropping. Give story writes their own ordered channel so bulk snapshot traffic cannot block them.

**Verifier.** L334 says story messages are not dropped by the rate gate, and L194 says class B is resent until acknowledged. No bound, coalescing, stalled-peer or rate figure appears in the doc (grep for bound, queue, stall, truncat, compact finds nothing relevant). Session.h busyGraceMax and the existing caps are as cited. Unbounded growth during a stall is a plausible, unaddressed risk, not a demonstrated failure.

### CMP-8

**The 'host-originates-everything' fallback without the input-pin hook cannot be enforced and reproduces dual writers** (minor; reviewer said minor; verifier: confirmed). Lines: sync-design.md:L126-129, L229-231

**Claim.** L229-231 says that when the input-pin hook is unavailable the session falls back to host-originates-everything. Without the hook the guest cannot swallow its own native setter writes (L126-129 says this dropping is what makes one origin possible), and class B operations still apply natively in the guest. Host writes applied on top would double-apply increments, NextState and toggles. That is the bug class the design targets, now presented as a safe mode. The hook is optional in the code, so this path is real.

**Evidence.** plugin/Src/HitmanCoop.cpp:365-366: `if (Hooks::SignalInputPin) Hooks::SignalInputPin->AddDetour(...)`. HitmanCoop.cpp:486 logs `input pin hook: off` as a warning. Doc L126-129: 'That duplicate is dropped, not proposed. Telling the two apart is why ownership ... has to exist'.

**Recommendation.** Make the fallback match principle 7: with no input-pin hook (or no SceneHold hook), turn off story sync entirely. Each game runs its own mission, and the F2 window and log say so. Alternatively refuse to replicate class B and A' and apply only host class A registers with read-back, and state the remaining divergence. Add this mode to the test matrix.

**Verifier.** Doc L229-231 says the fallback is 'host-originates-everything', while L221 and L126-129 say swallowing in the non-owner game is what prevents duplicates. HitmanCoop.cpp:365-366 shows the hook is conditional. Without it the guest's native setters still run. Class A absolute writes stay idempotent, but class B (increments, NextState, toggles) would double-apply. The doc presents this fallback as safe and does not address that case.

### ORD-5

**Gates cannot be evaluated as written: no thresholds, no comparison tool, one-run samples, and no established baseline** (minor; reviewer said major; verifier: partly). Lines: sync-design.md:L373, L376, L378, L380

**Claim.** "Paired drift no worse than baseline" names neither a measure, nor a threshold, nor a tool to compare runs. analyze-story-run.py prints figures for each log and never compares two runs. On the only saved paired run, over-5 m drift came to 3 or 4 NPC-checks out of 4,329. The two logs of that same run disagree twice over on 1-5 m drift (25 against 56). One run per build cannot tell builds apart at that level, and baseline-run.md itself says to treat a difference as real only if it is large. No complete baseline exists yet: there is no p49 or p50 run, main-p47 has one side only, and the build is unconfirmed. Stage 5's gate is a human tally. Stage 0's "one log vocabulary" could change the `sync check` and `NPCs change hands` lines that the scorecard parses, which would break the comparison with the baseline.

**Evidence.** tools/analyze-story-run.py:728-754 (print_scorecard: per log only, no thresholds). Computed from local/log-backups/20261217-story-p47-fc1ab6d: both logs compared 4,329 NPCs; 1-5 m: 25 against 56; over 5 m: 4 against 3. local/log-backups holds only 20261217-story-p47-fc1ab6d and 20261218-main-p47-installed-adf8e166 (mine-* logs only). docs/baseline-run.md: main-p47 row says "Aaron to confirm it is his v42".

**Recommendation.** Write each gate as a check a machine can evaluate. Add `analyze-story-run.py --compare <baseline.json>` that emits pass or fail against stated limits. Examples: over-5 m share no more than baseline plus 0.1 percentage points on two runs; zero repeated line IDs from the voice log; zero class A keys differing 2 s after the last write. Settle the baseline before stage 3 depends on it. Keep the scorecard's log lines byte-compatible, or teach the analyzer both formats.

**Verifier.** Gates at L373-380 do lack numeric thresholds ('no worse than baseline', 'shows every shared input sent'), and baseline-run.md has only partial baselines. But the specific numbers (25 vs 56, 4 vs 3) and tooling claims were not independently reproduced here, and the doc's concern is design, with baseline settlement explicitly a stage 0 task (L373). The log-vocabulary-breaks-scorecard risk is speculative.

**Corrected claim.** Several gates (L376, L378, L380) are stated qualitatively without thresholds or a comparison tool; the baseline they depend on is still being established in stage 0. Recommend machine-checkable limits.

### ORD-6

**Most gates need two people, and the test bot cannot exercise scenes; stage 7 multiplies paired sessions** (minor; reviewer said major; verifier: partly). Lines: sync-design.md:L369, L375-380, L382-384, L471-484

**Claim.** The gates of stage 0 (its baseline) and stages 2 to 7 all need a paired run. The bot only mirrors the host's NPC list and has no scenes (L473-474), so it cannot test ownership, release, class B or hashes against a second script. Stage 7 removes entries "one at a time, each against its paired check". There are about 67 per-mission references in MissionGraph.h and SdkWorld.cpp, so this could mean dozens of paired sessions. "Each stage ships alone" therefore depends on scheduling two people rather than on the design. Stage 1 refactors SdkWorld.cpp with "all tests unchanged" as its gate, but SdkWorld.cpp is not built into any test target, so that gate says nothing about the split.

**Evidence.** plugin/CMakeLists.txt:74-102: coop_script_tests compiles WorldScript.cpp and others, not SdkWorld.cpp. core/nettest/NetTest.cpp:369 says the bot "mirrors the host's NPCs". grep counts of Dartmoor|Dubai|Ingram|Bulldog: 35 in SdkWorld.cpp and 32 in MissionGraph.h on HEAD. The gametest `story` scenario needs "a person at the game" (tools/gametest/gametest.py:26).

**Recommendation.** Give each stage a solo gate that can be automated, and keep paired runs as confirmation. Extend the NetTest bot into a scripted protocol-level guest that sends ownership claims, class A/B writes and releases from a recorded trace. gametest `story` already has it request a Talk To. Replay saved paired logs as input to core simulation. For stage 2, check solo that the key hash is the same across restarts and repeated loads. For stage 7, check entries offline (the catalogue classifies the key and gives it a cause) and do one paired run per mission, not per entry. For stage 1, add characterization: diff of gametest logs before and after the split.

**Verifier.** Many gates do need a paired run (L373, L377, L378-380), true. But the claim that stage 1's gate 'says nothing about the split' is wrong: L375 gates on gametest smoke, npc, restart, story, which do exercise SdkWorld.cpp (though they need the game). Stage 7's 'one at a time' (L380) is the doc's own wording, but dozens of paired sessions is an inference. The bot-has-no-scenes point (L473-474) is documented in the doc itself.

**Corrected claim.** Most gates need two players and the bot cannot exercise scenes; stage 7's per-entry paired checks could be expensive. Stage 1's gate does include gametest, so that part of the finding is incorrect.

### TEST-1

**The property-test list misses the protocol's main invariants, and the test harness cannot yet reproduce the bug class** (minor; reviewer said major; verifier: confirmed). Lines: sync-design.md:L362-364, L92-94, L99-100, L178-182, L301-304, L326-333, L345

**Claim.** The list covers only four properties, under "loss, delay and disconnects". Missing: (1) a message from a former owner or an old epoch is dropped (principle 4); (2) no game treats a scene as over before it has applied the release's last sequence number (L301-304); (3) fail-open liveness: after disconnect or loss of the owner, no scene stays held in any game (principle 7; E12 shows a held controller misses stops); (4) the hash converges: equal hashes mean equal state, and after a mismatch the repair converges; (5) a write made against an older version never undoes a newer one (L180-181); (6) a restart resets epoch, sequence and pending state (L345); (7) reordering and duplication. SimNetwork already supports (7) but the list leaves it out. "Both sides equal once messages stop" needs "after the link heals and every queue drains". Every one of the 127 Duo scenarios uses a single fixed seed, so these are not property tests yet. FakeWorld has no script model, so a setter firing in both games, which is the bug being targeted, cannot happen in core tests.

**Evidence.** core/tests/SimNetwork.h:12-21 ("latency, jitter (which reorders), loss, duplication and link cuts. Deterministic for a given seed"). core/tests/TestSession.cpp: 127 `Duo d(<constant>)`, and no loop over seeds. The IGameWorld interface (core/include/coop/Session.h:41-162) passes story state only as opaque `OnPeerWorldEvent(name, data)` strings.

**Recommendation.** Add the seven properties above as named invariants, checked after every step. Run each scenario over N seeds in CI plus a random seed nightly, print the failing seed, and shrink to a minimal case. Add a FakeScript to FakeWorld in which scenes and setters fire in both fakes from the same causes, so the double-application bug happens in the simulation. For the ownership handshake (Offer/Ready/Commit/Refused, epoch, release), explore every interleaving for 2 games, 1-2 keys and a few messages, or write a small TLA+ or P model.

**Verifier.** L362-364 lists only four properties. Missing ones (stale-epoch drop, release ordering, fail-open liveness, hash convergence, restart reset) are real principles elsewhere in the doc (L255-260, L341-346 table). 127 'Duo d(' occurrences in core/tests/TestSession.cpp, constants such as 29, 232, 59, so the seeds are fixed (a spot check found only numeric constants). Impact is a test-plan gap rather than a design defect, so major is high.

**Corrected claim.** The property-test list at L362-364 omits several invariants the design itself states; scenarios use fixed seeds and FakeWorld has no script model.

### P8-1

**Defaulting a quarter of inputs to the host loses guest actions silently, and stage 7 cannot see it** (minor; reviewer said major; verifier: partly). Lines: sync-design.md:L156-160, L126-129, L101-102, L380

**Claim.** For an input without a single known cause, the guest's own firing is swallowed and the host's game never fires it. The guest's action then has no effect in either game. That is a new failure that today's local apply does not have, not merely "losing" an action. Stage 7's gate counts table entries, so principle 8 can be met on paper while this mission-agnostic but lossy rule covers about 23% of inputs, and nothing measures it. For class A, a duplicate proposal is idempotent under versioning, so dropping the guest's write buys nothing.

**Evidence.** Computed with tools/mission-census.py functions over every brick that uses the scene template (scratch script C:\Users\max\AppData\Local\Temp\claude\s\035063897981\scratchpad\ambig.py). 23,651 writing inputs; 5,524 (23.4%) not of a single known kind; 1,839 of those include a cause a guest can own (the player, a scene, an NPC act or line, a prop, an area trigger); 391 include the player explicitly. Dartmoor brick 004f945201f83ab1: 84 ambiguous, 50 with a cause a guest can own, 7 with the player.

**Recommendation.** (a) Default by class. For ambiguous class A inputs, propose from whichever game fired and let the host deduplicate by key and version. Keep host-only for ambiguous class B. (b) Count and log "a write swallowed under the default whose value the host did not reach within T seconds", by key. Show it in F2 and in the test channel status. Make it a stage 6 gate. (c) Run an experiment on runtime provenance: wrap the pin detour with CallOriginal and keep a thread-local stack of origins for each synchronous signal chain, as the code already does with t_Replaying and g_GrantedActivation in WorldScript.cpp:29 and 100. Use it to attribute the inputs the static scan cannot.

**Verifier.** The doc already states the cost explicitly: L156-158 'treated as the host's. That is safe (one origin) and loses a guest's own action where the guest was the real cause.' So it is not hidden. The point that it is unmeasured and that class A could dedupe by version instead is a fair improvement, but not a contradiction. I did not recompute the 23.4% figure; the doc's own table gives about 3.7+10.7+0.7 = 15% unsorted plus 8.2% several kinds, which is consistent with roughly a quarter.

**Corrected claim.** The default-to-host rule for the unlabelled quarter is acknowledged at L156-158 but not measured or gated; class A could use version-based dedupe instead of dropping.

### ARCH-1

**The doc does not say where cause attribution and the swallow decision live, and the catalogue classification has two unchecked implementations** (minor; reviewer said major; verifier: partly). Lines: sync-design.md:L352-359, L221-225, L131-133, L165-167

**Claim.** The adapters hold "no policy", yet the script adapter "swallows setter inputs" on a decision made "by cause". That decision needs the cause label from the catalogue plus live ownership from core, and it has to be made synchronously inside the pin detour. Core's "direction and catalogue checks" is the host's accept check, not each game's own originate, drop or derive decision, so that decision has no home. The cause labels come from type-name heuristics in mission-census.py (L165). The C++ catalogue would have to repeat them, and no test keeps the two in step.

**Evidence.** tools/mission-census.py:72-98 (cause_of, keyword lists). plugin/Src/HitmanCoop.cpp:2679-2706 (OnSignalInputPin: the decisions about suppressing replay and peer voice are made inline in the detour today). plugin/tests/MissionCheck.cpp is a precedent: it replays layouts from tools/check-mission.py through StoryAuthority without the SDK.

**Recommendation.** Define in core a pure function `Decide(inputKey, causeLabels, ownershipSnapshot, localRole) -> Originate | DropDuplicate | Derive`. The script adapter calls it with a snapshot it can read from the game thread. Make the catalogue's output a declarative, serialisable model (key, class, cause set per input, cast per scene). Add a differential test that dumps the C++ catalogue through the test channel or MissionCheck and compares it with mission-census.py on the same bricks. Run Decide and the classification as offline data-driven tests over all 310 bricks.

**Verifier.** L352-359 does say adapters hold no policy while the script adapter swallows setters (L357), and L221-225 says the swallow is decided by cause, so the placement of that decision is under-specified. But the doc places 'direction and catalogue checks' in core (L353-354), which arguably covers the decision, and the second-implementation claim (C++ catalogue vs mission-census.py heuristics) rests on L165-167 which I did not fully verify. Reasonable clarity gap, not a major defect.

### TEST-2

**Stage 6's coverage gate checks Talk To inputs being sent, using a protocol 47 log line, not leaves applied** (minor; reviewer said minor; verifier: partly). Lines: sync-design.md:L379, L64-66, L219-220

**Claim.** `prompt-coverage.py --watched` reads a protocol 47 `script list` reply and covers only the 302 inputs Talk To prompts read (L64-65), while stage 6 replicates every leaf. It asserts that an input was sent, but the design requires an apply followed by a read-back (L219-220). After stage 6 deletes the protocol 47 watch list, the line it parses may no longer exist.

**Evidence.** tools/prompt-coverage.py:294 `--watched` ("a protocol 47 host log with a `script list` reply"); :307-308 parses `#\d+ key (\d+) type [0-9a-f]+ shared '`.

**Recommendation.** Gate stage 6 on the new structured events: every catalogue key in class A/B/C is either replicated with a successful read-back or listed as not repairable, across all leaves of the brick, not only prompt inputs. Update the tool's parser in the same stage.

**Verifier.** L379 gate relies on prompt-coverage.py --watched, which the doc itself says reads protocol 47 data and covers only prompt inputs (L64-66). Stage 6 deletes the watch list, so the gate tool would need updating; plausible, though the doc's point that the gate is sent-not-applied is correct against L219-220. Not independently verified in the tool source.

**Corrected claim.** The stage 6 gate (L379) uses a tool tied to protocol 47 output and prompt inputs only, and measures sending rather than apply plus read-back.

### ORD-7

**Stage 4 shadow traffic goes through the story receive rate gate, so dropped messages show up as false differences** (minor; reviewer said minor; verifier: confirmed). Lines: sync-design.md:L377, L382, L334-335

**Claim.** Mechanism 4 removes the receive rate gate for story messages, but no stage does it. Until then, a shadow send of every leaf at scan or join will be rate-limited, and the dropped messages are only counted. The shadow report would then show keys as different that were really lost to throttling, and "changes no sync behaviour" would hide the cause.

**Evidence.** core/src/Session.cpp:1206-1212: Coop_Gate is admitted at 32/s with a burst of 128 and other world events at 60/s with a burst of 256, and anything over is dropped (m_FloodDropped, Session.cpp:405-413).

**Recommendation.** Put the rate-gate change, and paging of the initial snapshot, into stage 4. Have the shadow report tell apart "not received (rate or loss)" from "received and different".

**Verifier.** Session.cpp:1206-1212 shows Coop_Gate admitted at 32/s burst 128 with the rest dropped. L334 ('Story messages are not dropped by the receive rate gate') is a mechanism not scheduled in any stage row (L373-380), while stage 4 sends every leaf as shadow traffic. Shadow comparison could show throttled drops as differences.

### SC-4

**'One scene in six' understates the case that matters: 28% of story scenes have several NPCs, and a refused one has no path to ever run** (minor; reviewer said major; verifier: partly). Lines: sync-design.md:L242-245, L258-262, L348, L497-501

**Claim.** The one-in-six share counts all scenes, routines included. Principle 3 covers only story scenes, and among those several NPCs are far more common. The rule for such scenes ('the host grants the scene to one game and that game's demand moves every NPC') names no default grantee for scenes started by polled conditions (401 of 440 have no incoming pin). Both games' conditions become true from the same replicated state, so both would ask, and 'grants in request order' (L348) quietly favours the host. A refused scene keeps its hold in both games with no retry ('Ownership has no timeout'), so a story scene can stall for good.

**Evidence.** Computed: of the 2,775 state-writing scenes game-wide, 779 (28.1%) have several `m_aRoles`, 1,977 have one, and 19 have none. Dartmoor: 28 of 134 (20.9%). The doc's 83.5% (L242-243) matches all scenes (12,440 of 14,902 with roles), not story scenes. L497-501 repeats 'five scenes in six'.

**Recommendation.** Restate the share for story scenes. Give scenes with several NPCs a deterministic owner computed the same way in both games: the hero-role player if there is one (SC-3), otherwise the driver of a chosen primary role, otherwise the host. Make the grant converge: a refused scene is retried with backoff, and the property tests check that every scene whose conditions hold is eventually owned by exactly one game.

**Verifier.** Dartmoor recomputation: of 134 state-writing scenes, 103 have one role, 28 several (20.9%) and 3 none. The doc's 78.4% (L243) is over all scenes, so the 'one in six' figure is a bit optimistic for story scenes. But the finding's 'far more common' is overstated: the difference is roughly 1 in 6 versus 1 in 5 (game-wide 28.1% is the reviewer's figure, not re-run). The real gap is that for polled-condition scenes the doc names no default requester or grantee. Row L348 gives only 'grants in request order', and nothing defines a retry after a refusal.

**Corrected claim.** Story scenes with several NPCs are about 21% on Dartmoor, not 17%. The doc names no deterministic grantee for polled multi-NPC scenes and no retry after a refusal, so a refused scene can stay held.

### SC-7

**The SceneHold hook freezes every scene in the game if unhooking fails, finds its slot by index only, and has no fallback** (minor; reviewer said major; verifier: partly). Lines: sync-design.md:L427-435, L229-231

**Claim.** The design rests on one vtable patch for the whole controller class. As written, it is not robust to game patches, to other mods hooking the same slot, or to its own unhooking failing. The doc names a fallback only for the input-pin hook (L229-231), not for the scene hold.

**Evidence.** plugin/Src/SceneHold.cpp:97-102: `Uninstall` sets `g_Original = nullptr` even when `Exchange` fails, for example because another hook has replaced the slot. Lines 80-84 do the same on reinstall. From then on `Hook` returns 0 for every controller (line 50: `!s_Original ? 0`), so no scene in the game hears a condition change. The slot is chosen by index and checked only for pointing into the game's module (lines 24-28, 85-87). A patch that reorders the interface goes unnoticed, and the hook passes three integer registers and returns 0 when withholding (lines 12-14, 50). Every notification takes a mutex and pushes onto a deque, held or not (lines 43-48). With holds applied in advance (SC-5) `g_AnyHeld` is always true. SceneHold.h:11 marks the code 'For experiments only'.

**Recommendation.** Before it is used in play: (1) on a failed exchange keep `g_Original` and leave the hook in place; never null it while the slot can still reach `Hook`. (2) Identify the method by a check of its code bytes (`Table` already reads 8 bytes) or by a pattern scan, and refuse to install on a mismatch. (3) Record calls only behind a debug flag, and check 'held' without a lock (an atomic flag on the controller, or a lock-free set). (4) Add a row to the failure table: if the hold cannot be installed, the session does not enter run-once mode and says so in the log and the F2 window, as L229-231 does for pins.

**Verifier.** The code facts are right. SceneHold.cpp:89-92 and 97-102 null g_Original even when Exchange fails, and Hook then returns 0 (line 50). Dispatch is by slot index with only an InGame check (lines 24-28, 85-87). Every call takes a mutex and pushes onto a deque (43-48). SceneHold.h:11 says 'For experiments only ... nothing here is used in play'. The doc proposes the mechanism only as a lever (E11) and never claims this file is production-ready. The freeze scenario needs another hook to have chained to Hook, since otherwise the slot no longer reaches it. So this is hardening for stage 5, a minor design-doc gap (no failure-table row for 'hold unavailable'), not a defect in the design as written.

**Corrected claim.** The experimental SceneHold hook has no hardening (it nulls the original on a failed exchange, matches the method by slot index only, and locks on every notification), and the failure table has no row for 'hold cannot be installed'. Both matter only at stage 5.

### SC-8

**Talk To press: the latency budget is missing, and a refused or late press can fire later on its own** (minor; reviewer said major; verifier: partly). Lines: sync-design.md:L263-265, L280-281, L318-324, L454

**Claim.** The proposed answer to the open decision ('waits for the handover with a short deadline and is refused visibly') gives no number and no derivation. The 0.01 s sample (L323) is the case with no handover. With a handover, the wait is the claim, Offer, Ready and Commit messages (about 2 RTT) plus the puppet stability gate. That gate needs at least 0.35 s of stable samples and is unbounded while the NPC walks. An Offer lapses after 1.5 s and is proposed again. The doc also does not say whether the press is swallowed or the `Activated` latch is set behind a held controller. In the second case a refused or expired press leaves the latch set, and a later let-go (any later handover) announces the conditions and starts the Talk To unprompted, minutes later and possibly with the player out of range.

**Evidence.** plugin/Src/ActorMotionCode.h:62-64 `Ready` needs `last - since >= 0.35` with samples ≤0.25 s apart. core/include/coop/NpcDriver.h:24: an Offer expires after 1.5 s. core/src/Session.cpp:2289-2293: `PrepareNpc` fails in contact or when the NPC is not resumable. Protocol 50's own press window is 2.0 s and its grant window 1.5 s (plugin/Src/StoryAuthority.h:113, 415). L437-438 confirms that a Talk To's enable condition is its `Activated` latch.

**Recommendation.** Specify the press as a request: swallow the activation pin in the presser's game, and after Commit signal the native activation input again, after re-checking the template's own press conditions (as `WorldScript::TalkGrant` does today). Never leave a latched activation behind a hold. State the budget: about 2 RTT + stability, capped at a deadline below the template's press window, with the 'waiting' cue protocol 50 already has (`ShowWaiting`, 0.5 s). E7 must include a walking NPC and a guest pressing on a host-driven NPC.

**Verifier.** The code cites are accurate: ActorMotionCode.h:62-64 needs 0.35 s of stable samples, NpcDriver.h:24 sets a 1.5 s offer expiry, and StoryAuthority.h:113 and 415 give a 2.0 s press window and a 1.5 s grant limit. But the doc deliberately leaves the wait open: it marks E7 'how long does a scene wait for its cast's handover in practice' as still to run (L318-324, L454), so a missing number is not a defect. The doc is silent on whether the press is swallowed and what happens to a latched Activated flag behind a hold. That is a real specification gap, but the 'fires minutes later' scenario is speculative and unverified.

**Corrected claim.** The doc does not specify how a refused or late Talk To press is handled (swallowed versus a latched activation behind a hold). It also gives no deadline relative to the template's press window, though E7 is expected to supply the latency.

### SC-10

**A Talk To token shared by both games contradicts 'a player is in one conversation at a time' and principle 5** (minor; reviewer said major; verifier: partly). Lines: sync-design.md:L101-102, L272-274, L294-296, L493-495

**Claim.** L273-274 makes the template's one-per-mission Talk To token apply across both games, and L294-296 feeds the replicated lifecycle into the 'no other Talk To playing' condition. Then every prompt on the other player's screen hides while one player talks to anyone. L494-495 argues the token is per player ('a player is in one conversation at a time'), and principle 5 keeps per-player things per player. The template's 'one per mission' assumes one 47. With two players, the authored intent is ambiguous, so this is a product decision the doc makes without saying so.

**Evidence.** L273-274: 'one Talk To plays at a time across both games, as the template intends'. L494-495: 'a scene's cast includes the player's own role: a player is in one conversation at a time.'

**Recommendation.** Make the choice explicit and record it. Recommended: the exclusivity across both games is the cast (NPCs plus the hero player). The 'any Talk To playing' token stays per player, so the getter-hook derivation feeds only the local player's conversations into it.

**Verifier.** L272-274 does say one Talk To plays at a time across both games 'as the template intends', and L294-296 feeds the replicated lifecycle into the game's own conditions. L494-495 says a player is in one conversation at a time. These are compatible, not contradictory: the second concerns the cast, the first the token. Principle 5 covers disguise, items and position, not scene tokens, so there is no contradiction with it either. The valid point is that cross-player exclusivity is a product decision made implicitly. It makes the other player's prompts vanish while one player talks to anyone, and the doc does not flag the trade-off.

**Corrected claim.** The doc makes an unflagged product decision, global Talk To exclusivity across both players. It does not contradict L494 or principle 5. It should be recorded as a choice.

### SC-11

**The E5 fallback brings back double execution and double lines** (minor; reviewer said major; verifier: partly). Lines: sync-design.md:L88-91, L200-203, L221-225, L156-161, L453

**Claim.** 'The non-owner plays the scene for show and its writes are dropped by cause' breaks principle 3 (the other game does not run the scene). It also breaks the rule that voice lines follow the scene's owner (L200), so lines play twice, the first bug class in L13-14. It depends on per-setter swallowing that the doc calls 'new and unproven' (L224-225), and on cause labels that cover 76.7% of inputs, with 643 of the 3,667 scene-caused inputs reachable from more than one scene. Outputs that are not state (dialog, acts, item spawns, UI cues) are not writes and would not be dropped.

**Evidence.** Quotes as cited. E13 (L461) already shows a scene running on a puppet NPC speaks and writes state.

**Recommendation.** Remove it as a fallback, or turn it into its own experiment with explicit suppression of dialog/voice and outputs that are not state. Better fallback if E5 fails: improve the puppet presentation (pose and act streaming) while the scene runs once, or accept degraded visuals. Do not run the scene twice.

**Verifier.** L453 gives the fallback for E5 ('non-owner plays the scene for show and its writes are dropped by cause'). That conflicts with principle 3 (L88-91), with L200 (voice and UI cues follow the owner) and with L224-225 (per-setter swallowing 'new and unproven'). The numbers match: 76.7% at L150 and 643 of 3,667 at L161. The doc does not say how dialog and non-state outputs would be suppressed in that mode. But it is a contingency row inside an open-experiment table, so 'major' overstates it. The fix is to flag it as unsolved or to drop it.

**Corrected claim.** The E5 fallback contradicts principle 3 and L200 and leaves non-state outputs (lines, acts, spawns) unaddressed. It is an unresolved contingency, not part of the primary design.

### SC-12

**E8 is cited as if it allowed picking up a scene in the middle; it shows a released scene restarts from the top** (minor; reviewer said major; verifier: partly). Lines: sync-design.md:L343-344, L403

**Claim.** The failure table says that a scene the lost owner was in the middle of continues 'if it can be picked up (E8)', and that whether revoke is safe after start 'is experiment E8'. E8 let go of a hold on a scene that had never started, and it 'started and ran to its end' (L403). That answers a different question. The evidence suggests that taking over mid-scene would replay the scene from the start, with its lines and class B commands applied twice.

**Evidence.** L403 vs L343-344. L269-271: 'nothing moves scene progress to the other game'.

**Recommendation.** Rewrite both rows. A scene in the middle of running when its owner is lost is not restarted. Its applied writes stand, the rest is lost, and its lifecycle is marked ended so it is not offered again unless authored state resets it. Revoke is allowed only before start. If picking up mid-scene matters, list it as an open experiment of its own.

**Verifier.** E8 (L403) shows only that a held, never-started scene starts and runs once released. The row at L343 cites E8 for a scene the lost owner was 'in the middle of', which E8 does not cover. L269-271 even says nothing moves scene progress to the other game. The row at L344 ('whether the other game can pick up a scene it suppressed is experiment E8') is consistent with E8, because a suppressed scene is by definition unstarted there. Only the first row is mis-cited. The replay-from-start inference is plausible but untested.

**Corrected claim.** Row L343 wrongly leans on E8 for a mid-scene pickup. E8 supports starting a never-started suppressed scene (row L344) and says nothing about continuing a half-run one.

### SC-13

**The 'general' fix in UpdateSharedNpcs is keyed by NPC, not scene, and is made obsolete by principle 3** (minor; reviewer said minor; verifier: confirmed). Lines: sync-design.md:L471-484

**Claim.** The fix merges any host scene flag and client claim on the same NPC into one 'episode' until both clear. A client claim lingers up to 4 s after its last message. So a different scene that starts on the same NPC in the other game within that tail counts as 'the same scene's tail', and the NPC stays where it is. The fix also exists only because both games run each scene. Under principle 3 one side never has a copy, so the episode logic becomes dead code. The doc calls the cause general but does not say the fix is temporary.

**Evidence.** core/src/Session.cpp:2572-2583 (`m_SceneEpisodes[s_Id]` per NPC id). Session.cpp:1179 plus `c_StoryClaimGrace = 2.0` (line 36): a claim of 2 s plus 2 s grace, resent every 1 s (line 2529).

**Recommendation.** State in the doc that this is a stopgap for dual execution, removed in stage 5. If it stays until then, key episodes by scene key and NPC (the claim message would need the scene key) so consecutive different scenes are not merged.

**Verifier.** Session.cpp:2570-2583 keys m_SceneEpisodes by NPC id (s_Id). The claim is held with a 2 s linger plus grace, as the reviewer says, so a different scene on the same NPC could be read as a tail. The doc (L471-484) calls the cause general and the fix covered by tests. It does not say the fix exists only because both games run each scene, so under principle 3 it is a stopgap. It is a minor documentation and keying issue.

**Corrected claim.** As stated.

### ACC-11

**Generation fencing already exists on main; ChooseNpcOwner has six story inputs to remove** (nit; reviewer said minor; verifier: partly). Lines: sync-design.md:L311-317, L376

**Claim.** Main already fences NPC stream and pose by an ownership generation (`authority`), so stage 3 ports the Offer/Ready/Commit/Refused handshake, OwnerReason, the stability gate (CanResumeNpc) and ChooseNpcOwner, not fencing. ChooseNpcOwner currently reads directed, hostTalk, clientTalk, hostScene, clientScene and talkTarget from story code. The document names none of these.

**Evidence.** origin/main:core/include/coop/Protocol.h:460-465 (NpcOwnership.authority). origin/main:core/src/Session.cpp:918, 1043 and 2234 (stale authority dropped). HEAD: core/include/coop/NpcAuthority.h:43-48 and 52-67. core/include/coop/Protocol.h:468 (HandoffPhase). plugin/Src/SdkWorld.cpp:3588-3592 (stability gate).

**Recommendation.** List exactly what stage 3 ports, and which NpcClaims fields are deleted and replaced by the single 'scene demand' input.

**Verifier.** Both facts check out, but the doc's wording ('generation fencing' kept; scene demand as the one input) is not wrong, only imprecise, so this is a wording-level gap.

**Corrected claim.** Main already carries a generation field (origin/main Protocol.h NpcOwnership.authority at 147 and 275), so fencing is not new there. HEAD's ChooseNpcOwner reads directed, hostTalk, clientTalk, hostScene, clientScene and talkTarget from story code. The doc's stage 3 is a wholesale port with 'scene demand as its only story input' and does not enumerate which claims are removed.

### ACC-12

**The SetCurrent correction may also apply to both branches' StoryState replay** (nit; reviewer said minor; verifier: partly). Lines: sync-design.md:L402, L446-447

**Claim.** The correction names only protocol 50's gate writer. Both branches also replay Source::StoryState through SetCurrent. If E6's 'states have no SetCurrent input' holds for those entities, state replay is a no-op on both branches as well. Not verified: the replayed entity is the state template's inner c_StateEntity, which E6 may not have covered.

**Evidence.** HEAD plugin/Src/WorldScript.cpp:152 and origin/main:plugin/Src/WorldScript.cpp:144 (StoryState: SetCurrent). plugin/Src/SdkWorld.cpp:8383-8384 (StoryState watches TemplateMember(..., c_StateTemplate, c_StateEntity)). plugin/Src/SdkWorld.cpp:11250 (gate writer SetCurrent first).

**Recommendation.** Probe the inner state entities named in c_DartmoorStates for a SetCurrent input. Extend the correction to the replay path if it is missing there too.

**Verifier.** Code lines confirmed (SdkWorld.cpp:8383 watches the TemplateMember). The consequence is speculative.

**Corrected claim.** WorldScript.cpp:152 does make StoryState replay use SetCurrent on both branches, so the doc's correction (L446-447, which names only the gate writer) may extend to the replay path. The finding itself admits this is unverified: the replayed entity is the state template's inner entity, which E6 may not have covered.

### ACC-13

**SceneHold is described as 'dependable' but has no build validation or fallback** (nit; reviewer said minor; verifier: partly). Lines: sync-design.md:L229-231, L427-436

**Claim.** The vtable slot is entered by hand (any slot from 5 to 15) and checked only for pointing into game code. There is no byte-pattern check, unlike MissionPresence::StockGetter. Only three integer registers are forwarded. Every notification for every controller takes a global mutex and is logged. The fail-open rule at L229-231 covers only a missing input-pin hook, not a missing or wrong scene-hold hook.

**Evidence.** plugin/Src/SdkWorld.cpp:12820-12824 (slot 5-15 from test channel). plugin/Src/SceneHold.cpp:24-28 and 85-87 (InGame check only), 39-51 (mutex plus g_Calls on every call), 12-14 (three uintptr args). plugin/Src/SceneHold.h:11 ('For experiments only').

**Recommendation.** Before stage 5, validate the slot by its code bytes and fall back to no suppression with a logged and F2-visible warning, as for the pin hook. Use a lock-free held set and drop the call log in production.

**Verifier.** Read SceneHold.cpp and .h. The code shortcomings are expected of experiment code and are not a flaw in the design doc. The missing fail-open for the hold is real but small.

**Corrected claim.** SceneHold has no byte-pattern check, a hand-entered slot, a global mutex and a call log. But SceneHold.h:11 itself says 'For experiments only ... nothing here is used in play', and the doc presents E11 as an experiment result. The valid point is that the fail-open rule (L229-231) covers only the pin hook, not an unavailable or wrong scene-hold hook.

### ACC-15

**The 'Both 5 s resends' to delete are not identified** (nit; reviewer said nit; verifier: confirmed). Lines: sync-design.md:L379

**Claim.** There is one periodic 5 s story snapshot per branch, plus other 5 s timers on main. The text does not say which ones it means.

**Evidence.** HEAD plugin/Src/SdkWorld.cpp:11177 (m_NextGateRefresh). origin/main:plugin/Src/SdkWorld.cpp:10592 (m_NextStorySnapshot), 10424 (talk pendingUntil 5 s) and 10954 (binding refreshAt 5 s). HEAD plugin/Src/StoryAuthority.h:291 and 502 (5.0 idle/retry).

**Recommendation.** Name them by member and branch, and say what replaces their repair role: the class A hash plus key request.

**Verifier.** L379 'Both 5 s resends' is not identified. HEAD has m_NextGateRefresh (SdkWorld.cpp:11177, 5.0). Main has m_NextStorySnapshot (10592, 5.0) and other 5 s timers (refreshAt 10952). It is probably one per branch, but the text does not say.

### ACC-16

**'Nothing here is implemented' does not match the committed fix and experiment code** (nit; reviewer said nit; verifier: confirmed). Lines: sync-design.md:L3, L479-481

**Claim.** The UpdateSharedNpcs fix and its tests are committed (8a73b58), and SceneHold and ProbeTest are in the tree.

**Evidence.** git show 8a73b58 --stat. plugin/Src/SceneHold.cpp. plugin/Src/SdkWorld.cpp:12542.

**Recommendation.** Say 'none of the target design is implemented; experiment code and one interim fix are'.

**Verifier.** L3 says 'Nothing here is implemented', yet commit 8a73b58 (UpdateSharedNpcs fix with tests), SceneHold.cpp and ProbeTest are committed and the doc itself describes the fix at L476-484. The wording needs qualifying.

### fig-share-framing

**Headline shares need their bases stated** (nit; reviewer said minor; verifier: partly). Lines: sync-design.md:L156-160, L163, L242, L258-259

**Claim.** (a) "About three inputs in four can be labelled with their cause" (76.7%) includes the 3,127 "other state" inputs, which have no origin under L123. Only 63.4% are attributable to an owner, which matters for the host-default trade-off at L158-160. (b) "Per brick the share runs from 54% to 100%, median 79%" is over the 50 bricks with 50 or more inputs, not the 310 bricks. (c) "Deaths are the largest outside cause": NPC life or death (3,400) is second to scenes (3,667), and "outside" is undefined.

**Evidence.** mission-census.py --all: "one kind that is not other state: 14996 (63.4%)" and "per brick with 50 inputs or more (50): median 79.0%, lowest 54.0%, highest 100.0%". All other whole-game figures at L135-154, L161 and L170-172 reproduce exactly.

**Recommendation.** Quote both 76.7% (labelled) and 63.4% (attributable to an owner). Add "over the 50 bricks with ≥50 inputs". Define "outside cause" or say "second largest cause after scenes".

**Verifier.** I checked the arithmetic: (a) 18,123 minus 3,127 gives 14,996, which is 63.4% of 23,643, so attributable-to-owner is lower than the quoted 76.7%. Other state has origin 'nobody' under L123, so the framing is a bit generous. (b) The doc does not state the per-brick base. The census report's own wording limits it to bricks with 50 or more inputs (from the finding; I did not rerun --all). (c) 'Largest outside cause' is ambiguous. NPC life or death at 3,400 is second to scenes at 3,667, and if 'outside' excludes scenes the claim holds. So (a) and (b) are valid framing nits and (c) is mostly arguable.

**Corrected claim.** The 76.7% includes 'other state' inputs that have no owner. Quote 63.4% for attributable inputs and state the base of the per-brick median. The 'largest outside cause' wording is ambiguous but not wrong.

### EV-8

**Several cause-label heuristics are wrong for specific types, and the walk-through treats unknown templates as wires** (nit; reviewer said minor; verifier: partly). Lines: sync-design.md:L156-167, L195, L68

**Claim.** Individual heuristics in mission-census.py produce wrong or inconsistent labels, and these feed the origin decision directly.

**Evidence.** (1) mission-census.py builds Game without the names mapping that prompt-coverage.py:102 passes. So the second Talk To template's root, 'dramahelper_talkto_lambic', falls through to startswith('drama') and becomes 'a scene', while 'dramahelper_talkto' is 'the player'. (2) cause_of tests for 'random' in the name, but the native random entity is zrandentity_float32. On Dartmoor 3 writing inputs are fed directly by zrandentity_float32 'Value'; they are walked through to its trigger instead of being labelled timer/random (class C, L195). (3) Template instances with no rule are walked through to whatever is wired into them. For example, secretdoor_bulldog_panel_a/c and bookshelf_a 'DoorOpen'/'DoorClose' (12 inputs) are credited to the door's input wires, not to whoever opened it. zaudioevententity 'MainEventEnded'/'Duration' (10) is treated the same way. (4) The largest unsorted causes game-wide cross bricks: zeventreceiverentity_void 530, eventchannelreceiver_void 73, zeventreceiverentity_int32 72, eventchannelreceiver_int32 64 and more. That is the 'links across bricks' limit (L68) and accounts for a large part of the 10.7% unsorted.

**Recommendation.** Pass the Talk To id-to-name mapping to the census. Match 'rand' and the timer and delay natives by class name. Classify template instances with no rule as 'not sorted: template <name>' instead of walking through them. Add these cases to tools/test_mission_census.py. Note in the doc that a large part of 'not sorted' is event receivers across bricks, which only runtime attribution (EV-3) resolves.

**Verifier.** mission-census.py:cause_of line 94 does test 'random' in name and line 74 does special-case only dramahelper_talkto, so a lambic Talk To template falling to 'a scene' via startswith('drama') is plausible. I did not verify the zrandentity_float32 or door-template counts, or the claim that prompt-coverage.py:102 passes a names mapping. These are tool-quality points, not design flaws, and the doc already says labels are estimates and that links across bricks are out of scope (L68).

**Corrected claim.** The census heuristics have some type-specific mislabelling (for example the second Talk To template id, and a 'random' substring test), which the doc could list among known label errors. Counts were not re-verified.

### EV-12

**Stale and inconsistent figures remain in the body** (nit; reviewer said nit; verifier: partly). Lines: sync-design.md:L58-60, L113-114, L156-157, L238-240, L404, L442-447

**Claim.** Several numbers come from earlier tool versions or disagree with each other. Corrections were added at L442-447 instead of being fixed where the figures appear.

**Evidence.** L113-114 says about 320 links into setters, 154 from scenes and 3 from pickups; the current tool gives 355 links into setters (175 from dramasituation, 3 itemspawner), or 636 writing inputs with 189 scene-caused. L58-60 still reads '22 of its 150 value gates' although L444-445 corrects it. 'Per brick the share runs from 54% to 100%, median 79%' (L156-157) covers only the 50 bricks with 50 or more inputs, out of 310. The scene count is 440 at L238 and 474 at L404; the at-rest count is 110 at L240 and 89 at L404.

**Recommendation.** Regenerate every figure from saved tool output, naming the tool's commit. Fix the body text in place. Add the '50 or more inputs' qualifier, and state the 440/474 difference as 'Talk To scenes inside templates'.

**Verifier.** Confirmed by reading: L58-60 still states '22 of its 150 value gates' while L442-447 corrects it; the scene count is 440 (L238) against 474 (L404); at-rest is 110 (L240) against 89 (L404); and 'median 79%' (L156-157) has no qualifier. The 440/474 difference may be an intended brick-versus-runtime distinction. I did not recompute the 320 versus 355 setter-link figures.

**Corrected claim.** Several figures are inconsistent or stale within the doc: the 22-of-150 claim corrected only later, 110 versus 89 at-rest scenes, and 440 versus 474 scenes. The link counts at L113-114 were not re-verified.

### OBS-1

**"One log vocabulary" is undefined; structured events and counters are needed for gates and principle 6** (nit; reviewer said minor; verifier: partly). Lines: sync-design.md:L373, L97-98, L326-337

**Claim.** Stage 0 asks for one log vocabulary but does not define it. The analysis tooling parses prose lines with about 35 regexes that change between builds. The design adds decisions that have to be counted to evaluate gates: originate, duplicate dropped, refused, defaulted to host, held, released, hash mismatch, time to converge. No schema or counters are specified for them.

**Evidence.** tools/analyze-story-run.py:21-89 defines regexes tied to each build's wording (TALK_MSG_RE, GATE_CORRECTING_RE and others). docs/baseline-run.md depends on lines "every build writes".

**Recommendation.** Define a versioned structured event format, for example one JSON or key=value line per decision with the fields epoch, seq, origin, key, class, cause, decision and version. Keep counters for each epoch in the test channel status and the F2 window. Base the analyzer and the gates on these and not on prose. Keep the legacy scorecard lines until baseline comparisons are finished.

**Verifier.** Stage 0 says 'One log vocabulary' (L373) without defining it, true. The doc does mention structured counters in F2/test-channel status (L335-336) and the regex-count claim was not verified. Mostly a wording/underspecification point.

**Corrected claim.** 'One log vocabulary' at L373 is undefined; decisions to be counted are listed elsewhere in the doc without a schema.

### P8-2

**Principle 8 is only enforced at stage 7, and MissionGraph.h mixes engine-template ids with per-mission ids** (nit; reviewer said minor; verifier: partly). Lines: sync-design.md:L101-102, L380, L15-18

**Claim.** Nothing stops stages 1 to 6 from adding new per-mission ids; principle 8 is checked only at the end. MissionGraph.h holds both general engine-template ids, which are legitimate general knowledge, and per-mission ids. "Per-mission tables in MissionGraph.h" does not tell the two apart, which invites deleting general ids or keeping mission ones.

**Evidence.** plugin/Src/MissionGraph.h:343-352 holds template ids (c_DramaSituation, c_TalkTo and others). :338-341 and :372-407 hold per-mission ids (c_DubaiMapTerminal, c_IngramPhoto*, c_DartmoorFootprintZone, c_DartmoorFoyerReply, c_DartmoorStates, c_DubaiStates). tools/check-patterns.py checks only byte patterns.

**Recommendation.** From stage 0, keep an allowlist file of per-mission ids, each with a reason and a test. Add a CI lint that fails on any new id or mission name outside the list. Move the template ids into a separate header that principle 8 does not cover.

**Verifier.** L101-102 and stage 7 (L380) do enforce principle 8 only at the end and the doc says some entries may stay. The split between template ids and per-mission ids in MissionGraph.h was not verified in detail. A lint from stage 0 is a sensible but optional improvement.

**Corrected claim.** Principle 8 is only checked in stage 7; an allowlist/lint from stage 0 would prevent new per-mission ids earlier.
