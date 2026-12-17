# Changelog

All notable changes to HITMAN Co-op, created by **Jordan Rodrigues**.
Both players always need the same version.

## Unreleased

- Both players need network protocol 46. Steam and Epic players can now match
  story lines by name even when their copies of the game use different IDs.
  Lines still playing after a reconnect can reach the other player.

- Mission scripts recover connections while the level loads. Starting a
  conversation requests control of the NPC through the session. Some scenes
  may still repeat or progress at different times on the two PCs.

- During a drag, each game simulates the body locally. The observer
  attaches the selected limb to the agent's local hands. Release and
  landing synchronize the body pose again.

- Wardrobes and chests place the hip in the final animation frame and
  update the occupant's pose as it settles, including when a second NPC
  enters the same container. These updates do not repeat the insertion.

- Each game handles unconscious markers through its native HUD. Loose
  bodies use the same world-space hip placement as stored bodies. After
  a drag, the observer blends from the last local pose over 240 ms.

- Neither agent can push, pull or kick the other through a window or over
  a ledge. Those prompts remain available for NPCs.

- Wardrobes and chests receive the NPC's animation in world space, including
  the final pose on reconnect.
  The watching player keeps the occupant in the container's inventory and
  the game clears the marker at the old location.

- Picking up a dropped item again removes its model from the floor in the
  other player's game. Dropping it again makes it visible and pickable.

- Footprint triggers use the local player's position. In Dartmoor, climbing into
  the manor clears the shoe effect for both walking and stopping.

- F2 now scales with the game viewport and remembers manual window sizing across resolutions.
  Settings > Menu appearance offers menu scale (70–180%) and text size (65–120%) in 5% steps.
  The new 100% defaults match the previous 70% menu and 125% text settings at 4K.
  Saved multipliers within the new ranges are preserved. Menu controls and custom labels
  use the same text scale when the SDK applies additional font multipliers.

- Takedowns sync for both players. The partner's victim stood still through the takedown,
  then dropped and flung its ragdoll at the end. Several causes:
  - The pair ended the moment 47's move let go, before the game had registered the knock-out, so
    the watching game let the NPC stand up and later knocked it out from wherever it stood.
  - Each stream mixed poses from the NPC's two animators. A pose for the other animator's bone
    count moved only the root, so the NPC stayed in its own idle animation.
  - Frames went out with no pose.
  - The pair ended and restarted whenever the victim couldn't be read for a frame.

  Each pair is now numbered and kept through read gaps. It streams poses from one animator and
  only once a pose exists, and lasts until the knock-out or death is settled. Its end carries
  that outcome, which the watching game applies from the frame it played last. A fist fight that
  ends with the NPC on its feet lets it go at once, and dragging the body ends the pair. The NPC
  under 47's subdue prompt keeps streaming its pose until the takedown starts. Each pair writes
  one `victim` line to both players' logs.

- Takedowns are recognised at all. 47's moves were read from the wrong word of his state: a game
  flag word (aiming, surrendering, "fired last frame") was taken for the list of his movements, so
  no takedown was ever seen. The host's takedowns showed anyway, through the host's own NPC sync;
  a joining player's stood still on both screens. They are now read from 47's current movement, as
  the game's own takedown checks do, and only the current move can name a victim (a finished
  move's old victim no longer starts a stream). Carrying and dumping bodies used the same reading.

- The partner's stand-in keeps facing the way the partner turns after a vault (Dartmoor's
  restricted area most easily). It kept one fixed heading until a restart, often even after one:
  the game moves characters through their motion component, which keeps its own rotation and put
  it back whenever it settled the character onto the ground. The mod now gives that component the
  same rotation for every character it places itself (the stand-in, the NPCs the partner's game
  runs, the partner's takedown victim). Where the game build doesn't match, placement is as before
  and the log's start lines say `character motion sync: off`.

- A fist fight that leaves the NPC dazed, finished with a coup de grace, is one takedown on both
  screens. The fight's stream stays open (10 s at most) while the NPC can still be finished, and the
  coup de grace streams too, so the partner's copy no longer gets up in between and then drops.
  The knock-out finisher on a dazed NPC is recognised as well. The end of each pair's `victim` line
  says how long the NPC could be finished.

- The next takedown's victim stays still for 47's move. Going straight from one takedown into the
  next (or from a fist fight into another NPC), the new victim was moved by the partner's NPC sync
  for a moment before its own stream began, undoing the game's line-up into the move. NPCs the move
  has just named are now left alone for that moment, and one misread of the move (a frame on
  another NPC) no longer ends a stream or starts a stray one.

- Plays the partner's evaluated body pose on the avatar timeline during drags and dumps. The
  container is filled at the visible end of the move and the game's own HUD clears the actor's
  unconscious icon. Both players need network protocol 32.

- Keeps the partner's equipment visible through draw and holster transitions by sampling model
  transforms with the avatar pose. Picked-up world copies are hidden by their item ID, including
  copies that finish streaming after the pickup. Both players need network protocol 31.

- Fixed a crash when loading the same mission again after returning to the main menu (seen in
  Dartmoor, game 3.300): the partner's stand-in is now deleted inside the game's scene clear, at
  the step where the game deletes its own characters. Before, the stand-in outlived its scene and
  every later scene activated it again. On a game build where the mod can't find that step, the
  stand-in is kept and guarded as before. See `docs/rc-e-standin-render-node.md`.
- Fixed a crash when starting a mission after leaving another to the main menu (seen going from
  Dubai to Dartmoor): the stand-in's helpers (its AI modifier, the perceptibility switches and the
  steering entities) are now deleted before every scene clear, and the templates they were built
  from released only after that. Before, the templates were released when the next scene loaded
  while the helpers lived on, and the next clear read the freed memory. Releasing them also lets
  the game unmount the previous mission's packages. A helper that is still alive keeps its
  template loaded.
- Mitigated a crash on Restart Mission after the partner left (game 3.300): the stand-in the
  restart leaves behind is no longer activated again while it still holds the actor ID the restart
  released. With the fix above the stand-in no longer outlives the restart; the guard stays for
  game builds where the fix can't apply.
- Restart guard logs identify calls that try to activate a retired stand-in. The test channel can
  trace, on game 3.300.0, interactions that still refer to destroyed item copies.
- `[debug] actor_lifecycle = true` writes a trace of how the game takes actors through their
  lifetime (`mods\HitmanCoop-lifecycle.txt`), for crashes like the one above. Off by default.
- Mitigated a crash when the partner puts away their camera. The partner's stand-in skips the
  camera model and both players can still use their own cameras. Showing the camera again needs
  a safe way to retire the game's interaction reference before destroying the stand-in's copy.
- A player whose game crashes while loading can reconnect without waiting for the two-minute
  loading timeout. The host can recognize the player by Steam ID or the reconnect key saved in
  the mod settings. This works over Steam, direct UDP and the co-op relay.
- Each connection attempt has its own network ID. Delayed packets from a previous game, including
  its welcome reply, cannot affect the new session when it uses the same address. Both players
  need network protocol 30.
- Joining no longer fails now and then with "No answer from the host" on a link that loses
  packets. When the host's first answer to a joining game was lost on the way, the host read the
  joining game's next packet as confirming the answer had arrived, and never sent it again.
- Fixed a hitch every 20 s in missions (one frame of 50-60 ms): the mod searched the whole scene
  for the game's Instinct colours each time. It now searches once when the mission starts, and
  again only in scene parts that load later.

## 0.15.0 (2026-12-01): made for game 3.300, with Steam invites

Both players need 0.15.0 (network protocol 19: it doesn't connect to 0.14.0). 0.14.0 updates itself
the next time the game starts, also on game 3.300. The full list is in
[installer/WHATSNEW.txt](installer/WHATSNEW.txt).

**Steam**
- Steam invites (from the Play page or Steam's own overlay), "Join Game" from the friends list, and
  the game started from an invite joining by itself. Traffic over Steam's networking (direct or
  Valve's relays); only Steam friends are let in, and only while you host.
- The Play page lists your Steam friends (playing HITMAN and hosting first, then the ones you've
  played with); you're told when a friend starts hosting.

**Instinct**
- The partner glows purple in the game's own Instinct: the game's unused "allies" glow is recoloured
  in its render settings when a mission loads, with the targets' range. A drawn silhouette is the
  fallback. Only while Instinct is held (or toggled, with the Settings option).

**The CO-OP window**
- F2 opens it anywhere (missions and menus). Side menu in the game's style; Play page with HOST and
  JOIN tiles, Steam friends, a large join code and a partner card; notification cards (at most four,
  long ones stay longer, words kept whole); chat scrolls again; the last page is remembered.

**Fixed**
- Game 3.300: co-op switched off, and a crash on Restart Mission (a game patch had moved).
- The partner glided in one pose since 0.14.0 (NPC pins applied to the partner).
- Guards stuck alerted: alerts raised for the partner are let down when theirs end, never told back.
- Targets dying at random: a death is told only by the game that runs the NPC or saw the kill, after
  it stood a moment; a knock-out isn't told as a death.
- NPCs changing hands by the hundred: the host keeps NPCs within 40 m; the client claims at 25 m and
  lets go at 36 m; lost NPCs are let go only at 10 m, for longer each time.
- No partner in missions with no NPCs (Hawke's Bay), and a log line every frame there; an item loop
  (own item and the partner's copy shared an id); takedown victims not posed; walking past an NPC
  counted as grabbing it; killing a knocked-out NPC didn't kill it in the other game.
- The ping shown counted the partner's wait before acking (up to double the real one). It shows
  directly acked packets now; playback still allows for the wait.
- The partner's gunshots made no noise here: NPCs by the shot and where it lands are now run by the
  shooter's game, as for thrown items.
- Player-facing messages rewritten; the Freelancer safehouse says it has no co-op.

## 0.14.0 (2026-11-12): the milestone

Both players need 0.14.0 (network protocol 18: it doesn't connect to 0.13.x). If you have 0.13.2 it
updates itself the next time you start the game. Run the new setup instead if you want the game
itself tuned for co-op (see below).

0.14.0 has everything from the 0.13.90 to 0.13.95 betas. Its full list is in
[installer/WHATSNEW.txt](installer/WHATSNEW.txt), and the short version is:

- a new setup that does everything itself, sets up Tailscale, shows up in Settings > Apps, and no
  longer trips antivirus;
- bodies your partner drags follow them on your screen;
- bodies and dropped items lie in the same place for both of you;
- NPCs animated the same in both games;
- a proper pause screen and signed updates;
- the "signed in on another computer" causes checked and reported;
- one download for game 3.290 and 3.280, and a Linux / Steam Deck installer.

New in 0.14.0:

**Logs: a new way of finding bugs**
- **A flight recorder.** The mod keeps the last several thousand detailed events in memory at any log
  level: NPC hand-overs and why, every game event, scripted mission steps, stand-in items, and the
  NPCs around you every 20 s. It goes into every crash and every bug report as
  `HitmanCoop-blackbox.txt`.
- **Much more detailed crash reports:**
  - the mod's functions by name (from `HitmanCoop.sym`, shipped beside the DLL);
  - the registers and the bytes of the instruction that failed;
  - what the mod was doing at that moment;
  - the last 40 events;
  - a crash dump kept on the player's PC.
- **Caught faults on record:** faults the mod catches and survives go to `HitmanCoop-crash-caught.txt`.
- **Bug reports** include the flight recorder and the mod loader's log.
- **Developer tools** in `tools/`: `symbolize.py` (crash addresses to function names),
  `gamedis.py` (the game's code around an address), `check-patterns.py` (every game patch against a
  game build), `gamecfg.py` (the game's encrypted settings file).

**Fixed**
- **The partner's game crashed when you drew a rifle** or another two-handed weapon. The game kept
  pointing at the item the mod had just taken from the stand-in. That's now cleared, and a fault
  while the game attaches an item is caught.
- **The partner's game crashed when you quit to the menu.** It was taken for a mission restart.
  Leaving is no longer a restart, a restart waits for the stand-in to settle, and a new guard covers
  the place in the game that went down.
- **NPCs walking one way and facing another** on one player's screen. Every NPC the other game runs
  is now pinned each frame to exactly how it stands there (the skeleton is corrected in the pose
  update).
- **Guards stuck with a "?"** after hearing something. NPCs near a thrown item, and NPCs your own game
  starts something with (going to look, spotting you, getting sick), are run by your game until
  they're done. Agitated, searching or alarmed NPCs no longer change hands.
- **Missions getting stuck** (Hawke's Bay: the target ignoring 47 after the NDA). Scripted
  interactions one player does now fire in the other game too. Doors, items, disguises and bodies
  keep their own sync. `[sync] scripted_actions = false` turns this off.

**The game itself**
- **The setup tunes the game for co-op.** It edits one line of `Retail\thumbs.dat` (the game's
  encrypted settings file), `OnlineDisableAutoReconnect=0`, so a dropped connection to IOI's servers
  reconnects by itself instead of stopping the mission. The original file is kept beside it, there's
  a tick box for it, uninstalling puts it back, and the mod makes the change again after a game
  update.

## 0.13.2 (2026-10-31)

If you have 0.13.0 or 0.13.1, it updates itself the next time you start the game. Plays with
0.13.0 and 0.13.1 (same network protocol).

**Fixed**
- **Bodies turned invisible by themselves** after a short while, though nobody had hidden them, and
  could still be dragged. A body that slid or settled on its own (each game's physics does that its
  own way) was taken for one your partner had moved, and hidden in their game. Now only a body a
  player actually drags, dumps or hides is shared.
- **Updates didn't download on some internet connections.** GitHub sends release downloads to a
  file server that, on some connections, has an address Windows can't reach, and Windows kept
  trying that one. The mod now gets its updates from the address GitHub serves the repository's
  files from, and tries the release only if that fails. If your 0.13.0 or 0.13.1 doesn't update by
  itself after a couple of game starts, install 0.13.2 by hand once.

## 0.13.1 (2026-10-31)

Fixes from the first reports on 0.13.0. If you have 0.13.0, it updates itself the next time you
start the game. Plays with 0.13.0 (same network protocol).

**Fixed**
- **Stripped bodies kept their clothes on your partner's screen.** The game leaves a body's outfit
  as it is when 47 takes it, and sets it again "nude", so the mod never saw a change. It now
  catches the game's own call and does the same in your partner's game.
- **A guard arresting you could freeze halfway, and the game crashed.** When you stand next to your
  partner, the host's game runs the NPCs around you both. A guard arresting, hunting or fighting
  you is now run by your own game, wherever you stand, until it calms down.
- **A body your partner put in a container could still be dragged in your game**, with its
  knock-out stars over it, and guards noticed it while it was dragged. It can't be dragged or
  grabbed any more, and the stars are gone.
- **Items your partner took from a table stayed there in your game** (like the ones at the start
  of Freeform Training). Those are drawn another way, which is now hidden too.

**Known limits**
- A body your partner drags still disappears in your game instead of moving (the game doesn't let
  a mod move a ragdoll body).
- A crash when leaving a mission was reported, without its crash file, and couldn't be reproduced
  here. If it happens to you, please send `Retail\mods\HitmanCoop-crash.txt`.
- Tested on game version 3.290.1 in Paris with the test partner; the arrest fix by the tests of
  the mod's core, as it needs two real players.

## 0.13.0 (2026-10-31)

Game version 3.290.1 moved things around inside the game, and a lot of the mod quietly stopped
working on it. This version is made for 3.290.1. **Both players need 0.13.0** (it can't play with
0.12.x).

**Fixed**
- **Items weren't shared at all**: picking up, dropping, throwing, and what your partner holds. The
  game update moved its list of items, so the mod saw none. It now finds the list where it is.
- **Outfit changes didn't show on your partner's screen**, and your partner never got your outfit.
  The mod loader HITMAN Co-op comes with, ZHMModSDK, is updated from 4.1.1 to 4.2.1, which knows
  where 3.290.1 keeps 47's outfit.
- **Taking a disguise off a body didn't show on your partner's screen.** The body now changes
  clothes on both screens.
- **Bodies your partner hid could still be found by guards in your game.** They are now also hidden
  from the AI, not only from sight.

**New**
- **HITMAN Co-op updates itself.** When the game starts, it checks GitHub for a new version and
  downloads only the files that changed, each checked by its SHA-256. The new version is used the
  next time you start the game, what's new is shown on screen, and the old files are deleted. Turn
  it off under CO-OP > About. (0.12.x can't update itself, so this one time, install 0.13.0 by hand.)

**Changed**
- Network protocol 13.

**Known limits**
- Tested on game version 3.290.1 in Paris with the test partner: items, outfits, stripped and hidden
  bodies, and the self-update end to end. Whether guards now ignore a hidden body, the item in your
  partner's hand while they really play, and dragged bodies couldn't be tried without a second
  player. A body your partner drags still disappears in your game instead of moving (the game
  doesn't let a mod move a ragdoll body).

## 0.12.2 (2026-10-31)

For players who were connected, with kills, marks and NPCs shared, but couldn't see each other's
47 at all. Plays with 0.12.0 and 0.12.1, but please update both PCs.

**Fixed**
- **Your partner's 47 didn't show at all, on either PC.** Before showing your partner, the mod
  needs to know their outfit. When it couldn't name the outfit 47 wears (likely with some unlocked
  or DLC suits), no outfit was ever sent, and your partner was never shown, on both PCs, without a
  word. Outfits are now also named by the outfit's own id, or the one it's based on, and if neither
  outfit is known after 3 seconds your partner is shown anyway in civilian clothes (with 47's
  head), with a message saying so.
- **The 0.12.1 download contained 0.12.0.** The mod inside it was the old one, so it said 0.12.0
  and none of the 0.12.1 changes were there. 0.12.2 contains them, and the release build now checks
  that the files it packs are the version being released.

**Changed**
- The log names an outfit that can't be named, and how one was found, to help with bug reports.

**Known limits**
- Tested on game version 3.290.1 in Paris and the ICA Facility with the test partner, including a
  partner whose outfit isn't known. The players' suits themselves couldn't be tried here: if you
  still can't see your partner, please send About > Copy diagnostics and `HitmanCoop.log` from
  both PCs.

## 0.12.1 (2026-10-30)

*The 0.12.1 download contained the 0.12.0 mod by mistake; these changes first shipped in 0.12.2.*

For a player who couldn't see their partner's 47 at all. Plays with 0.12.0 (same network protocol),
but updating both is best.

**Fixed**
- Your partner could stay invisible for good. Their stand-in is hidden for a moment while it is
  matched to their 47's skeleton; if that match never came, it never showed. Now it is shown
  anyway after 3 seconds.
- Your partner could fail to show without a word while the mod waited for something (their outfit,
  an outfit to dress the stand-in in, the game's NPC template). The log now says what it waits for
  after 10 seconds, and you're told on screen after 20.

**Changed**
- While your partner wears one of 47's own suits, you see them in civilian clothes with 47's head
  (a suit on their stand-in crashes the game). You're now told so once a mission, with a reminder
  to look for their name tag, so you don't take them for one of the crowd.
- About > Copy diagnostics has a new "Partner's 47" line: shown, hidden, or what it's waiting for,
  with distance and the outfit worn. The log names the outfit the stand-in was given.

**Known limits**
- Tested in Paris (game version 3.280.0) with the test partner. The 3-second fallback couldn't be
  triggered with the test setup. If you still can't see your partner, please send the diagnostics
  and `HitmanCoop.log` from both PCs.

## 0.12.0 (2026-10-29)

Fixes for the first reports from players. Thank you to everyone who tested 0.11.0 and wrote in!

**Fixed**
- **New York and Whittleton Creek main missions told both players they weren't in the same
  mission.** These missions (and Miami, Mumbai, Santa Fortuna, Isle of Sgail, Hawke's Bay and
  Himmelstein) add extra level content picked by each PC's number of CPU cores, so two different PCs
  never matched. That content is now left out of the comparison, and when you're taken to your
  partner's mission your game keeps the setting for your own CPU. The order of a mission's parts no
  longer matters either.
- **Dragged and hidden bodies had to be dealt with twice.** A body your partner drags away, or hides
  in a closet or container, is now hidden in your game too, so your guards don't find it. Dragging a
  body your partner knocked out is now noticed as well (it was skipped before).
- **Crash when reloading a mission.** Your partner's restart used to restart your game at once, even
  while your own restart or load was under way, or while your game was paused for them. It now waits
  until your mission is playing and lets go of the pause first, and is skipped if your mission is
  already reloading.
- **NPCs witnessed a takedown even when both players took down a pair at the same moment.** An NPC
  your partner has hold of now stops reacting in your game until they let go.
- **Weapons and items were invisible in your partner's hands.** What your partner holds is now given
  to their stand-in, in its right hand.

**Changed**
- Starting a mission on a different difficulty from your partner is now told as such ("picked
  different difficulties") instead of "a different mission".
- Location names in messages are right for Whittleton Creek, Isle of Sgail, Hawke's Bay, the sniper
  maps and the safehouse.
- The mod log lists each mission's parts as it loads, to help with bug reports.
- Network protocol 12 (0.11.0 and 0.12.0 can't play together).

**Known limits**
- A body your partner moves to a spot that isn't hidden disappears in your game, instead of showing
  where they left it: the game doesn't let a mod move a ragdoll body.
- Tested in Paris (game version 3.280.0) with the test partner. The HITMAN 2 locations, real drags
  into closets and the item in your partner's hand while they really play couldn't be tried with the
  test setup yet. Please report anything that looks wrong!

## 0.11.0 (2026-10-28)

First public release.

- A new CO-OP window with tabs (Play, Chat, Mission, Settings, Hotkeys, About) that always fits the screen.
- **Hotkeys tab**: see and rebind every action (with Ctrl, Shift or Alt), clear, reset, clashes shown in red.
- Teamwork: ready check, a 3-2-1 countdown that hits GO on both screens together, "come to me",
  signals over your head.
- Your own colour; away and idle indicators; friendly-fire notice.
- Marks hit walls, doors and balconies; up to 3 marks each; mark duration.
- Compass, radar range and size, optional target assist; your partner's map needn't pause you.
- Mission summary, co-op record, custom quick messages, chat with times and unread counter.
- Feet or metres, colour-blind colours, overlay size, notification filters, streamer mode, copy invite.
- NPC sync detail setting, remove a partner, reconnect now, mod version check.
- Fixes: settings saved safely from one thread, no IP address in diagnostics, accented names, long
  notifications wrap, faster per-frame status.

## Before 0.11.0

Development versions, not released publicly: shared NPCs, kills and knock-outs, the partner's
stand-in with their pose and disguise, doors and items, pause, restart and start together, join
codes through a relay server, the HUD, name tag, radar, marks, chat, reconnect, and the installer.
