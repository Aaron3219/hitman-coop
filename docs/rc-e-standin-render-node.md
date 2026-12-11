# RC-E: crash on loading a mission again after leaving it to the menu

**Regression on 2026-12-10:** the in-clear deletion sometimes kept the stand-in because its
post-batch list check could not read the actor manager's "looking at" array. The next Dartmoor
load crashed at the same decal instruction. Removing that check passed a two-player run on Steam
and Epic 3.300.1 on 2026-12-11 ("Two-player verification" below); why the list can't be read
remains open.
Where the stand-in can't be deleted inside the clear, it is no longer spawned ("Fail-safe" below).
The sections before "Resolution" are the investigation that led to the original in-clear deletion.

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

## Resolution (2026-12-09/10)

### Cause

Found with the actor lifecycle trace (below), comparing the stand-in with the mission's own NPCs
through Dartmoor -> menu:

- The game's clear deactivates the stand-in exactly like its NPCs (the activation registry's
  deactivate pass, then the actor manager's outgoing pass). After that it is in no list of the
  actor manager.
- The NPCs are then destroyed by their brick; the stand-in, spawned with `NewEntity` and owned by
  no scene, never is. It stays in the global activation registry, and every later scene activates
  and deactivates it again (what restart guard 2 hid) until the render thread reaches its freed
  render objects: RC-E.
- Only the entity factory's teardown takes an entity out of that registry, and
  `ZEntityManager::DeleteEntity` runs it.
- Deleting it after the game's whole clear destroyed it cleanly, but the render thread crashed a
  frame later (`VCRUNTIME140+0x4cc6` via `+0x123d4c7 <- +0x119977b`). It has to go inside the
  clear, where the NPCs' render nodes are released.

### Initial fix

`SceneClearHook` redirects one call site in `ZEntitySceneContext::ClearScene`: the step that
deletes the scene's entities in one batch (`+0xb2061 call +0xb3600`; the batch includes the NPC
bricks). The site is found by a
pattern (at `+0xb2045`, one match; the site `+0xb205a`, Epic `+0xb197a`), and only its call's
rel32 changes: to a near jump into an ordinary C++ function that makes the same call, then calls
the mod. The game's own call stays, so crash reports, minidumps and the trace's stacks walk
through it, and nothing the mod throws reaches the game's frames.

The clear detour registers the stand-in with restart guard 2 while it still has its original
runtime ID. It releases the scene state, arms a callback for that scene context and returns
`Continue` so the game and other detours can run. Once the scene's entity-delete batch has
completed, `StandInRetire` calls `DeleteEntity` and removes the activation guard. The next frame,
scene load or clear reports the outcome.

Order in the clear, from the trace's stacks (RVAs):

| Step | Where |
|---|---|
| Deactivate pass | `+0xb1fbe call +0xf15ea0` -> ... -> `+0x95170` -> `+0xf15310` (the registry's deactivate pass) |
| Batch delete | `+0xb2061 call +0xb3600` -> `+0xf221b0`; NPCs destroyed via `+0xf1a133 -> +0xf1e071` |
| **Stand-in deleted** | right after the batch delete returns |
| Render-side teardown | the rest of the clear, e.g. `+0xb21bb call +0x1291aa0` |

Other addresses read on the way: activation registry `+0x31974c0` (activate pass `+0xf15030`,
remove `+0xf14f10`), factory slot 7 `+0xf1e4e0` (unregister) and slot 9 `+0xf1df40` (destroy),
`DeleteEntity` `+0xf22090`, `NewEntity` `+0xf20c40`.

### Verified

- Test bot, Dartmoor -> menu -> Dartmoor: no crash. The trace shows the stand-in destroyed at the
  batch delete by the NPCs' own path, and never touched again by the menu.
- Two players, about 30 minutes, Steam and Epic 3.300.0: exits to the menu, Restart Mission (three
  times), Dartmoor and `mission_gecko`. The stand-in was deleted in all 7 clears on each PC, no
  crash, no warning, and the retire mitigation never had to stop an activation.
- After the review rework (call retargeted to a plain function, detour `Continue`), test bot:
  Dartmoor -> menu -> Dartmoor, then Restart Mission twice. No crash, the stand-in deleted in all 3
  clears, and its destroy stack now walks through the mod into ClearScene (`+0xb2066`).
  - The first run of the rework crashed (RC-E): its stricter list check kept the stand-in because
    the "looking at" array could not be read. The later change that treated wholly unreadable
    heap storage as freed passed this run, but the array's lifetime was not established.
- Not covered: about 97 puppets at once, and game builds other than 3.300.0. The call site was
  later also found on Steam and Epic 3.300.1 (2026-12-11 runs below); 3.290.x and 3.280 are
  untested.

### Regression and candidate correction (2026-12-10)

In the two-player sessions of 2026-12-10 (v16, three game starts from 19:44 to 22:05) the list
check kept the stand-in in all 7 clears that had one, each time with `(couldn't read: looking at)`.
The exception for wholly unreadable heap storage never applied there: the read failed some other
way (a malformed header, a partial read or an implausible count).

At 22:04:35 (restart clear) and 22:05:12 (exit-to-menu clear), the list check returned
`(couldn't read: looking at)` and kept the stand-in. The next Dartmoor load crashed at
`+0x13009e1` reading `0x62`, the same freed-render-node fault. The current dump does not contain
the actor manager's array header, so it cannot identify which read failed or which of the two
surviving stand-ins issued the decal command.

Adversarial static review on 2026-12-11 found that the earlier explanation for the unreadable
array was wrong. The manager destructor at `+0x1684e0` does call `+0xaa450` on
`m_aActiveLookAtActors`, which frees storage and resets its header, but the trace's `Drained`
event at `+0x16a0d1` does not prove that destructor ran. In the archived 3.300.0 `ClearScene`
disassembly, after the batch callback at `+0xb2061`, code at `+0xb23de` calls `+0x16a940` on the
same static actor manager. No destructor and reconstruction are visible in that function. The
manager's destruction during the batch is unproven and conflicts with this later use.

The 3.300.0 lifecycle trace shows the stand-in deactivated, set not alive and drained before the
callback. All checked fixed lists are empty at the callback, but "looking at" is unreadable.
Exactly what invalidates that array's backing storage, and whether it can still hold the
stand-in, remain unresolved.

There is stronger conditional evidence for list safety: `ZActor::SetAlive(false)` at `+0x14e479`
calls `+0x14f040` on the observed alive-to-not-alive transition. That calls manager function
`+0x16be50`, whose path through `+0x16c047` searches `m_aActiveLookAtActors` for the entity ref
and removes its first match. The stand-in was in `alive` before the clear, and its `Alive not alive`
event precedes the callback. Static analysis has not established that look-at entries are unique
or ruled out reinsertion between that removal and the callback.

The correction uses the completed batch as the deletion boundary and removes the list read from
`StandInRetire`. Earlier 3.300.0 runs survived deletion at this point, so this is a candidate
fix, not a proof that no manager list can retain the actor. The strongest of those runs is the
two-player one under "Verified" (7 clears on each PC): the first in-clear delete (`b9eeb89`) read
an unreadable array as empty, so it deleted the stand-in in the state the later check refused. The callback still keeps it if the
batch was never reached or the engine delete function is unavailable. The diagnostic
`ActorLifecycle` snapshot is the only remaining caller of `ActorLists::Holding`; its post-clear
list reports are observational and may reflect an array in transition.

A focused Steam UI run on 2026-12-11 used game **3.300.1** and spawned the real stand-in beside
47 through the test channel, exited Dartmoor to the menu, then loaded Dartmoor again. The trace
shows actor `0x1BB3ECBA0`
spawned at 20:52:45, deleted in the scene batch callback at 20:54:25, and the next Dartmoor
reaching level state 10 at 20:57:18. The game remained running past that point, with no new crash
dump. This run used no network peer or puppets. Evidence is in
`local/scene-resource-lifetimes/runs/rootfix-batch-20261210/steam-ui-dartmoor-reload-20261211.trace`.
This run does not verify the original crash on 3.300.0. That binary is preserved under
`local/scene-resource-lifetimes/fixture/steamapps/common/HITMAN 3/Retail/HITMAN3.exe` for static
analysis. The next static step is to trace all writes and removals for `m_aActiveLookAtActors`
and the stand-in's path through them; if that does not settle list safety, capture the raw three
header words immediately before and after the batch in one targeted 3.300.0 run.

### Fail-safe: no stand-in that can't be deleted (2026-12-11)

A stand-in kept through a clear is the cause of RC-E, and nothing after the clear can delete it
safely. Until now that was still the outcome wherever the in-clear delete could not run: the call
site not found in a game build, or the engine's delete function missing. `SpawnPartner` now asks
`StandInRetire::SpawnBlocker` first and spawns no stand-in in those cases. The player gets the
existing "your partner can't be shown" notice and follows the marker and radar dot. The log's
start lines and the bug report name the hook's state (`scene clear hook: on` or `off`).

One path can still keep a stand-in: the hook is installed but the batch step is not reached in a
clear (another mod's detour ending the clear early). Restart guard 2 then stops its activation,
which is a mitigation, not a fix.

Not verified: whether the call site's pattern matches on 3.290.x and on 3.280 (the legacy build).
Where it does not, players on those builds no longer see the stand-in at all.

### Two-player verification (2026-12-11)

The build with both changes on top of v17 (protocol 38), two players for about 16 minutes: the
host on Steam 3.300.1, the guest on Epic 3.300.1. Both logs start with `scene clear hook: on`.

| | Host (Steam) | Guest (Epic) |
|---|---|---|
| Stand-ins spawned | 9 | 8 |
| Deleted inside a clear | 9 of 9 | 7 of 7 (the 8th was alive when the log was collected) |
| `kept the stand-in`, `restart guard 2 kept`, `no stand-in` | 0 | 0 |
| Crashes | none | none |

What the host's log shows was run:

- Dartmoor -> menu -> Dartmoor, twice: the sequence that crashed.
- Dartmoor -> menu -> `scene_gecko_basic` -> menu -> Dartmoor.
- Restart Mission four times (three in Dartmoor, one in the other mission), never back to back.

The guest's log (info level, so without scene names) has the matching clears, among them one
mission -> menu -> same mission round trip. On v16 and v17 the same kind of session kept the
stand-in in 7 of 7 clears.

Puppets: the guest's game ran 93 to 211 of them in the last report before each of its 7 deletes,
the host's 0 to 20. This covers the "about 97 puppets" case left open above.

Not covered: game 3.300.0 (both PCs had moved to 3.300.1), 3.290.x and 3.280, and several
restarts in a row. Evidence is in `local/scene-resource-lifetimes/runs/standin-fix-v17-20261211/`
(both logs).

## Actor lifecycle trace (for the next crash like this)

`[debug] actor_lifecycle = true` in `HitmanCoop.ini` (`plugin/Src/ActorLifecycle.*`, off by
default) writes `mods\HitmanCoop-lifecycle.txt`. It installs observe-only probes on the actor's
state, set enabled, set alive, runtime id allocate/release, the outgoing pass and render node
release, and ZActor's Activate, Deactivate and destructor. It follows the stand-ins and two of each
mission's own NPCs line by line, with the whole call stack when one is deactivated or destroyed.
At every marker (load, clear, after the mod let go, after the batch delete, level state, first
frame after the clear) it writes a summary of every actor and which actor manager lists hold the
followed ones.

To read it: compare a followed `npc ...` with the `stand-in ...` lines in the same phase. What the
NPC gets and the stand-in doesn't, with callers, is where the stand-in leaves the game's own path.
The bug report (CO-OP > About) includes the file.

Limits: the ring can overflow in a large clear (the summary says how many events were lost), and
a snapshot may list a destroyed NPC's address once a new NPC is built there.
