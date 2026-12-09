# RC-E: crash on loading a mission again after leaving it to the menu

The same-mission reload still crashes. The experimental decal guard skipped one invalid render
node during verification, and the actor manager crashed five seconds later on the same surviving
stand-in. The experiment is recorded here to help investigate how the game removes an actor from
the scene and its manager.

Addresses are Steam 3.300.0 RVAs (`HITMAN3.exe+...`) unless marked otherwise.

## Symptom

Dartmoor, then exit to menu, then Dartmoor again: the game dies during the second load (level state
3/4) on the render thread.

- Steam 3.300.0: AV at `+0x13009e1` reading `0x62`.
- Epic: `+0x12f6ab1` (same code).
- Restart Mission does not reproduce it. That path is "clearing (full)", not "clearing (for a rebuild)".
- Without a session (mod loaded, no stand-in spawned) it does not reproduce either.

Crash stack: render command loop `0x11993c0`, then the render command interpreter `0x123d270`, opcode 42
(case at `0x123db0a`), then the decal processor `0x13008b0` (crash at `0x13009e1`).

## Cause (proven)

The mod's stand-in (spawned with `ZEntityManager_NewEntity` under the scene root in `SdkWorld.cpp`)
is not owned by the scene, so the game's scene clear deactivates it but never deletes it. Before this
work the mod only retired it (`CrashGuards::RetireActor`, restart guard 2), so it survives every clear.

The stand-in's geometry renderable keeps `m_nRenderBaseIndex` (renderable `+0xC8`), the index of a render
node that the clear frees with the scene. The node is never released through the normal path
(`0x12398c0`, which sets `+0xC8` to -1), because the stand-in is never deleted. On the next load of the
same mission, the renderable asks the decal system to drop the decals of that index again (type-2 command),
the node table entry for it is null, and the decal processor reads `[null+0x62]`.

Evidence:

1. Bisection by variant: puppets handed back to the AI still crashed, the session's own NPC ranges still
   crashed, mod loaded with no session (so no stand-in) did not crash. So it is the stand-in, not the
   puppets or their count.
2. A render node probe (a diagnostic build, since removed) showed the object issuing the crashing type-2
   command for node 74459 is the stand-in's geometry renderable (class vtable `+1f5dc18`). At the exit
   clear it requested the drop while 74459 was live; the clear then freed the node, but the renderable
   kept the index; on the next load it requested the drop of 74459 again.
3. Crash batches named index 74459 first, then 58564, then 58621 (58717 in a run with ~97 puppets).
   74459 also appears in the Epic crashes, so it is a deterministic object of the first Dartmoor load.

## Decal guard experiment

An experimental guard skipped the request when the render node pointer was null. The affected
render node still belonged to the surviving stand-in, and the same reload then crashed in the
actor manager. The two faults point to the stand-in lifetime. A recycled node index could also
refer to a live node owned by a different object.

## Second crash during the experiment

Verification run, 2026-12-08 23:35, Steam 3.300.0, automated Dartmoor -> menu -> Dartmoor with the test
bot (Session's own NPC ranges):

- The guard installed ("game patches: 9 of 9 (... reload decal guard on ...)") and fired once during the
  second load: `reload decal guard skipped 1 decal drops for a freed render node`.
- 5 s later, still in level state 4, the game crashed at `+0x16dc48` reading `0x18`: `mov rbx,[rax+18h]`
  with rax = 0, in the actor manager function `+0x16dab1` (one of the "remove an actor" candidates
  below), called from `+0xf1736c` (function `+0xf17220`).
- r14 = rcx = `0x1BA413C30`, which the log names as the stand-in actor spawned in the first Dartmoor
  load ("partner | spawned, actor ID 113 actor 00000001BA413C30"). Through the clear and the second
  load the mod's trace shows it with ID 113 and an empty actor slot.

So the left-over stand-in has at least two readers on the next load: the decal system (through its
geometry renderable) and the actor manager (through the actor itself). Guarding each reader is chasing
symptoms with no known end; the stand-in has to be gone before the clear. `+0x16dab1` reaching the
stand-in may also be a lead for the next steps below: it is code that walks actors the manager still
knows about after the clear.

## The root fix that was tried: delete the stand-in before the clear

`SdkWorld::OnSceneCleared` runs as a detour before the game's clear. Exit to menu and Restart Mission both
emit ContractFailed in the same frame as the clear, so there is no earlier signal. An ordered teardown was
written and unit-tested (kept on the local branch `wip/standin-teardown`, not pushed):

1. drop the stand-in's items;
2. the mod lets go (PoseHook cleared, `CrashGuards::SetKnowledge(nullptr)`);
3. disable it (`IActor` at actor `+0x2E8`, vtable[2]) if enabled;
4. settle: call the actor manager's pass over its outgoing queue (`0x16b4c0`, see below);
5. `Deactivate(0)` on the entity;
6. check every actor manager list; if any still holds it, stop and keep it;
7. otherwise `DeleteEntity`;
8. remove the retired actor from the guard's records after deletion.

What each in-game run taught:

| Run | Teardown then | Result | Lesson |
|---|---|---|---|
| 1 | forget, then delete | AV in the guard stub reading 0x50 during the delete | The m_pAnimatedActor guard (actor `+0x10b8`) must cover the actor until it is deleted: forget last. |
| 2 | no settle | Deleted, then AV at `+0xf1967e` from listener `0x4f9b40` called by `0x16b4c0` during the clear | The manager's outgoing queue still held the stand-in. Settle first, then check the lists. |
| 3 | list check with the SDK's TArray loop | AV in the mod | Three manager arrays can store entries inline (see below). |
| 4 | all of the above | Exit clean, stand-in **kept**; the reload crashed as before | Disable, settle and deactivate leave it in activated, enabled, alive, alive characters and the actor slots. |

**Blocker:** the game calls the mod uses do not take the stand-in out of the actor manager's lists, and
deleting it while it is listed crashes the clear. The open question is how the game itself removes an
actor from `ZActorManager`.

## Actor manager facts (SDK `Glacier/ZActor.h`)

| Offset | Member |
|---|---|
| 0x8 | m_aActors[500] |
| 0x1F68 | m_activatedActors |
| 0x4688 | m_enabledActors (count at +0x1f40 = 0x65C8) |
| 0x65D0 | m_disabledActors |
| 0x8518 | m_aOutgoingEnabledActors (TArray) |
| 0x8D04 | m_bLockEnabledActorId |
| 0x8D08 | m_aliveActors |
| 0xCD30 | m_aliveHm5Characters |
| 0xED28 | m_aliveActorsByDistanceToHM |
| 0x10630 | m_SpawnedActors (TArray) |
| 0x10648 | m_aActiveLookAtActors (TArray) |

- `0x16b4c0` (pattern `40 55 41 57 48 81 EC 88 00 00 00 48 89 9C 24 B0 00 00 00 4C 8D B9 18 85 00 00 C6 81 04
  8D 00 00 01`) walks m_aOutgoingEnabledActors. For each queued ref found in m_enabledActors it calls the
  delegates at `+0xecc0` and removes it from the enabled list. Called from the clear (`0x169450` at
  `0x16a0cc`) and from `0x16ca00`. Listener `0x4f9b40` calls QueryInterface (`0xf19670`) on the entity ref.
- Candidates for "remove an actor" (they use these offsets): `0x166b50`, `0x1684e0`, `0x16b1c0`,
  `0x16b400`, `0x16c683`, `0x16ca00`, `0x16cfc3`, `0x16dab1`, `0x16f9ac`, `0x12812c0`, `0x1287d80`,
  `0x1289b40`. `0x16a940` adds to m_SpawnedActors; `0x169c78` walks it.
- Game TArray inline form: if bit 62 of word[2] is set, entries are inline from the array's own address and
  the count is the low byte of word[2]; otherwise begin = word[0], end = word[1]. The SDK's TArray
  iteration does not handle this.
- The mod's crash handler sees exceptions before SEH, so `__try` in the mod does not protect a read.

## Decal system (from the binary)

| Item | Address or layout |
|---|---|
| Decal container | global `0x32b95b8` |
| Command batches | 16 commands of 0x140 bytes, built by `0x1300730`; type at cmd+0x10, render node index at cmd+0x20 |
| Command types | 1 = remove by id, 2 = drop the decals of render node idx, 3 = add (gated by `0x1379ae0` and bitset `0x37bc190`) |
| Flush | `0x123f910` emits opcode 42 with N batch pointers |
| Released-node filter | opcode 5 (case `0x123d2b3`) sets `[ctx+0x4150]`/`[ctx+0x4158]` from `[ctx+0x4100/0x4108]`; type-2 commands for nodes in its bitsets are skipped |
| Render node table | global `0x3167478`, 64-byte entries, node pointer first; node+8 = `ZRenderableEntity*` |
| Normal node release | `0x12398c0`: zeroes the entry in the 8-byte table `0x31674d8`, sets renderable+0xC8 to -1 |
| Type-2 producers | `0x11d5c30` (vtable slot 45 of ZGeomEntity and five other classes; uses this+0xC8) and `0x1235a50` (ZLinkedProxyEntity; target at +0x328) |

## Static reading of 3.300.0 (2026-12-09)

Read from the binary only; nothing here was run in game.

- `ZActor::Deactivate` (vtable slot 7, `0x14d830`) sets the actor's state to 4 (`+0x1188`) and
  calls the actor state function `0x14e300` (at `0x14da07`). For state 4 that function calls set
  enabled (`0x14efc0`) and set alive (`0x14f040`) with "off" (`0x14e46f`, `0x14e479`). It is the
  only caller of set enabled; set alive has one other (`0xbff4b`). So Deactivate is the engine's
  own way off the enabled and alive lists.
- Set enabled with "off" does not take the actor off `m_enabledActors` at once: it adds it to
  `m_disabledActors` and queues it in `m_aOutgoingEnabledActors` (`0x16b400`). Only the pass
  `0x16b4c0` (from the manager's update and from the clear) takes it off the enabled list.
- Releasing the runtime id (`0x16abd0`, from Deactivate) clears the id's actor slot and then looks
  the actor up in `m_disabledActors` (not read further).
- The teardown on `wip/standin-teardown` ran disable, then the pass, then Deactivate, then
  checked the lists. If Deactivate is what queues the actor, the pass ran before anything was
  queued, which would explain run 4. The alive and activated lists in run 4 are not explained by
  this; the trace below is meant to show which calls the game makes for its own NPCs.
- The second crash of the decal guard experiment (`+0x16dc48`) is the manager's frame update
  walking `m_enabledActors` and reaching the stand-in.

## Actor lifecycle trace

`[debug] actor_lifecycle = true` (`plugin/Src/ActorLifecycle.*`) installs observe-only probes on
the entries above (state, set enabled, set alive, allocate and release id, the outgoing pass,
render node release) and, once an actor exists, takes over ZActor's vtable slots 0, 6 and 7
(destructor, Activate, Deactivate) to record them with their two callers. It follows the
stand-ins and two of each mission's own NPCs (picked on entering the mission) line by line.

At every marker it writes a summary of what happened to every actor since the last one, and
where each followed actor stands in the actor manager. The markers are: loading, clearing
(before the mod lets go), after the mod let go (from here the game's own clear runs), level state
changes, the first frame after the clear, and entering a mission.

The run that answers the open question: host with a partner (or the test bot), Dartmoor, exit to
the menu, nothing else. In the phase after "the mod let go; the game's clear runs now", compare
the lines of one `npc ...` with the `stand-in ...` lines:

- the calls the NPC gets and the stand-in does not (Deactivate, state, set enabled, set alive,
  release id, the outgoing pass, delete, destroy, render node release), in order, with callers;
- the snapshot at "first frame after the clear": which lists still hold the stand-in.

That order is what the stand-in's teardown should reproduce. Write the teardown's tests from it
(`StandInTeardown` on `wip/standin-teardown` has the test harness to reuse), then verify with
Dartmoor -> menu -> Dartmoor and Restart Mission.

## Next steps for the root fix

Offline reversing first; no in-game run until step 2 gives a concrete removal path.

1. What `IActor` vtable[2] (the "disable" the mod calls) actually does. Run 4 shows it does not queue the
   stand-in in m_aOutgoingEnabledActors, or the settle pass would have removed it from m_enabledActors.
2. Which of the candidate functions above remove from m_activatedActors, m_enabledActors, m_aliveActors,
   m_aliveHm5Characters and the m_aActors slots, and which ZActor method (deactivate, OnUnregister,
   destructor) reaches them. The game removes NPCs it despawns, so that path exists.
3. Rewrite the teardown's disable/deactivate steps to use that path (tests first), then one verification
   run of Dartmoor -> menu -> Dartmoor.

Alternative at the origin, not investigated: spawn the stand-in so the scene owns it (for example under a
brick or entity the clear deletes), so the game's own clear removes it.

After the stand-in retirement is implemented, verify both Restart Mission and Dartmoor → menu →
Dartmoor with a stand-in present. Check actor manager registration and render node release during
the clear before removing restart guard 2's retired-actor check (`CrashGuards::RetireActor`).

The run tooling (automated reload script, reversing helpers) and the run folders with logs and dumps
are kept outside the repository, in the local handoff folder `local/scene-resource-lifetimes/`.
