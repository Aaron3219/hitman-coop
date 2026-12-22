# Building

## Requirements

- Visual Studio 2022 (or its Build Tools) with the "Desktop development with C++" workload.
  ZHMModSDK's headers need C++23. VS 2019 can build and test `core/` but not the plugin.
- CMake 3.20+ (it comes with Visual Studio).
- PowerShell 5.1+, Python 3.10+ (tests, relay).
- [uv](https://docs.astral.sh/uv/) for the Python tools that need packages (`pefile`, `capstone`,
  `pillow`, listed in `pyproject.toml`): `uv sync` once, then `uv run tools/<script>.py`. The
  relay and the test runners use only the standard library and also run on a plain `python -I`.

## Two builds, one download

HITMAN Co-op is built twice, once for each game version it supports, because each needs its own
ZHMModSDK (the SDK finds the game's code and data by version):

| Folder        | Game     | ZHMModSDK | Configure with                                   |
|---------------|----------|-----------|--------------------------------------------------|
| `_build`      | 3.290.x  | 4.2.1     | `-DZHMMODSDK_DEVPKG_DIR=_deps/devpkg`            |
| `_build-3280` | 3.280.x  | 4.1.1     | `-DCOOP_SDK=4.1.1 -DZHMMODSDK_DEVPKG_DIR=_deps/old-4.1.1/devpkg` |

The code sees `COOP_SDK_VERSION` (40201 or 40101) and `COOP_GAME_TARGET` ("3.290", "3.280");
`plugin/Src/SdkCompat.h` gives both SDKs the same names where they differ. Anything new must
build in both. A build started on the wrong game version keeps co-op off and says so (it never
crashes on fields that moved); `[general] any_game_version = true` overrides that for testing.
(`-DCOOP_SDK=4.0.0-rc.1`, game 3.240, is started but doesn't build yet: that SDK lacks a lot.)

The download holds both: `files/` and `files-3.280/`. `installer.ps1` (and the setup window,
which runs it) and `installer.sh` read the game's `HITMAN3.exe` version and install the build for
it. The self-updater reads the update file for the game version it runs on (`update.txt`, or
`update-3.280.txt` on 3.280), and reinstalls when the wrong build is in: a player who updates the
game gets switched to the right build by itself.

## Steps

```powershell
# 1. Download ZHMModSDK v4.2.1 and v4.1.1 (developer packages + releases) and DirectX-Headers, SHA-256 checked
./tools/fetch-sdk.ps1

# 2. Configure, build and install both builds
#    (CMakePresets.json: game-3290 configures _build, game-3280 configures _build-3280)
cmake --preset game-3290
cmake --build --preset game-3290
cmake --install _build --config RelWithDebInfo --prefix _build/install
cmake --preset game-3280
cmake --build --preset game-3280
cmake --install _build-3280 --config RelWithDebInfo --prefix _build-3280/install

# 3. Check the DLL will load next to the shipped SDK (exports, imports, SDK ABI, no VC++ runtime)
./tools/check-dll.ps1

# 4. The player downloads, in _dist/: HitmanCoop-<v>.zip, HitmanCoop-Setup-<v>.exe and
#    HitmanCoop-<v>-linux.tar.gz (each with both builds), and _dist/update-<v>/ for the
#    self-updater. Write installer/WHATSNEW.txt first: players see it in game after updating, and
#    packaging refuses to run without this version in it. The version comes from CoopText.h.
./tools/package.ps1

# 5. The tests that need no game (see "Tests" below)
core/build22/RelWithDebInfo/coop_tests.exe
python -I tools/gametest/gametest.py installers netsim
```

Editors: VS Code (with the recommended C/C++ and CMake Tools extensions), Visual Studio and CLion
read `CMakePresets.json`; pick `game-3290` (or `game-3280` to see the 3.280 code paths) and
IntelliSense uses the build's own flags. Personal presets go in `CMakeUserPresets.json`
(git-ignored).

Version strings: `core/include/coop/Session.h` (modVersion), `plugin/Src/CoopText.h`
(c_ModVersion), `core/res/Version.h` (the DLL's and Test-Connection.exe's version resource),
`installer/setup/Setup.cs` (the constant and the Assembly*Version attributes),
`installer/setup/setup.manifest`, `installer/README.txt`. Packaging checks they agree.
The network protocol is `kProtocolVersion` in `core/include/coop/Protocol.h`: raise it whenever a
message changes, so mismatched versions refuse each other with a clear message.

## Releasing

A release has the setup, the zip, the Linux tarball and the two update manifests
(`update.txt`, `update-3.280.txt`), labelled, with the checksums in the notes. All of
`_dist/update-<version>/` (the manifests, the 3.290 game files, and `game-3.280/` with the 3.280
ones) also goes on the repo's `updates` branch, one commit replacing the last, with the branch's
own README saying it's not for players. The mod reads its manifest from that branch first
(GitHub's raw file server) and from the latest release only if that fails: on a player's
connection Windows couldn't reach the server GitHub sends release downloads to.

```powershell
# in a fresh folder: the files of _dist/update-<version>/ (game-3.280/ included), plus that README
git init -b updates; git add -A; git commit -m "Update files for HITMAN Co-op <version>"
git push --force https://github.com/JordanRodrigues021/hitman-coop.git updates
```

Push the branch before publishing the release, and wait until
`https://raw.githubusercontent.com/JordanRodrigues021/hitman-coop/updates/HitmanCoop.dll` serves
the new file (its cache keeps the old one up to 5 minutes). Installed mods read their manifest when
the game starts, download the files that differ, and use them from the next start (see
`plugin/Src/Updater.h`). Every release must have both manifests, or players stop getting updates.
Set `update_url = <url of a manifest>` under `[general]` in `HitmanCoop.ini` to try an update from
somewhere else; plain http is allowed only to 127.0.0.1.

### Signed updates

Since 0.13.95 the mod takes an `update.txt` only with a matching `update.txt.sig` next to it (an
ECDSA P-256 signature with the key in `.signing/update-key.blob`, made once by
`tools/update-key.ps1 -Create`; the public half is `plugin/Src/UpdateKey.h`). `tools/package.ps1`
signs both manifests; the `.sig` files go on the `updates` branch and the release with them.
`.signing/` never leaves the release PC: keep a backup of it somewhere safe, because without it no
released mod can be updated any more. Test servers on `http://127.0.0.1` are let through unsigned.

### Signing the downloads (antivirus, SmartScreen, Chrome)

Unsigned, new and rarely downloaded files are what SmartScreen, Chrome and some antivirus products
warn about or quarantine, and a game mod that hooks the game looks suspicious to their heuristics on
top. What the downloads do about it themselves: the setup does all of its work in C# (no PowerShell,
nothing hidden, no `-ExecutionPolicy Bypass`), the zip has no batch files, and every exe and DLL of
ours has a full version resource. What only the publisher can do:

- Sign the files. `tools/package.ps1` signs the setups, `HitmanCoop.dll` and Test-Connection.exe
  when signing is set up, and `-RequireSigning` refuses to package without it:
  - Azure Trusted Signing (about $10 a month, identity checked by Microsoft, trusted by SmartScreen
    soonest): set `HITMANCOOP_SIGN_DLIB` (the path of `Azure.CodeSigning.Dlib.dll`) and
    `HITMANCOOP_SIGN_METADATA` (its `metadata.json`).
  - Any code signing certificate as a .pfx: `HITMANCOOP_SIGN_PFX`, `HITMANCOOP_SIGN_PASSWORD`.
  - Free for open-source projects: SignPath Foundation (signpath.org), signing in CI.
  signtool.exe comes with the Windows SDK.
- Report each release as a false positive: https://www.microsoft.com/wdsi/filesubmission ("Software
  developer", the setup and the zip), and to any other vendor that flags it (VirusTotal shows which).
  Microsoft usually clears a file within a day or two, and a signed publisher's files from then on
  build reputation instead of starting over.

To build in a default co-op server, add `-DCOOP_DEFAULT_RELAY=relay.example.com:47100` to the
configure step. Without it, players set the server under Settings in the CO-OP window, or use
direct IP connections.

## The log

`Retail\mods\HitmanCoop.log` (the last session's is `HitmanCoop-previous.log`) has everything the
mod and its session say, one line each:

```
2026-11-03 14:02:11.123   +3261.71  INFO  net     | connected to host 'Jordan' in 0.4 s: mod 0.13.94, game 3.290.1 (ours 3.290.1)
```

wall-clock time (to line up two players' logs), the game's clock, the level, a category and the
text. IP addresses are masked (`203.0.x.x`) unless `[log] show_addresses = true`. The level is
`[log] level` in `HitmanCoop.ini`, or CO-OP > Settings > Log: `info` for players, `debug`
("verbose") for bug hunting, `trace` for one bug (large).

- `start` lines first: version and build, game version and store, Windows, CPU, memory, the mod
  loader's version, the other mods in `mods.ini`, game patches applied, all settings.
- `stats` every 10 s while connected: round trip, loss, jitter, bandwidth, messages held a frame
  or dropped, NPCs listed / ours / puppets / the partner's without data, snapshots and poses sent
  and received per second, hand-overs, puppets made and released, how far puppets drift from where
  they were put, playback delays. The first line to read about lag or NPCs out of place.
- `check` every 10 s: the sync check (each game sends where it has every NPC; the other compares):
  how many are in the same place, 1-5 m apart, over 5 m, only in one game, and the worst with why.
- `perf` every 10 s: frame rate, what the mod took of each frame, puppets and how many of their
  AI updates were skipped (warns if puppets' AI isn't being skipped).
- `npcs` when it changes: how many NPCs can be shared, how many can't (actors sharing an id).
- `net`, `sync`, `npc`, `partner`, `item`, `body`, `update`... as things happen; `debug` adds why
  (each hand-over, puppets released for want of data).

CO-OP > About > Save bug report zips both logs, crash reports, the settings (masked) and the
diagnostics into `Retail\mods\HitmanCoop-reports\`.

### Actor lifecycle trace (diagnostic)

`[debug] actor_lifecycle = true` in `HitmanCoop.ini` records how the game takes actors through
their lifetime, into `Retail\mods\HitmanCoop-lifecycle.txt` (`<test_control>.lifecycle` when
testing; the last session's is kept as `-previous`). Off for players. It only observes: each
probe records its arguments and runs the game's code unchanged. Save bug report includes both
files. See
`docs/rc-e-standin-render-node.md` for why and how to read it.

### The flight recorder and crash reports

`plugin/Src/BlackBox.cpp` keeps the last 8192 entries of everything the log would say at debug
level, plus engine-side detail that never goes to the file (every game event, every pin of a
level interaction, stand-in items, the nearest NPCs every 20 s), whatever the log level is. It is
saved as `HitmanCoop-blackbox.txt` into every bug report and, by the crash handler, as
`HitmanCoop-blackbox-crash.txt` beside the crash report. New code should `BlackBox::Note(category,
format, ...)` what it decides and why; `BlackBox::Scope` names the section a crash report then
says the mod was in, and a call into the game that may fault goes under SEH inside a
`BlackBox::Guarded` scope (reported as caught, no dump).

A crash report (`HitmanCoop-crash.txt`) has the registers, the faulting instruction's bytes, the
stack with the mod's own frames by name, and the recorder's last 40 entries. The names come from
`HitmanCoop.sym` beside the DLL, written by `tools/package.ps1` from the build's symbol file
(`tools/symbolize.py --export`). The symbol files themselves are kept per version in
`_dist/symbols/<version>/` (not published). To look into a report:

    python tools/symbolize.py x _dist/symbols/0.13.96/game-3.290/HitmanCoop.pdb --crash HitmanCoop-crash.txt
    uv run tools/gamedis.py "<game>/Retail/HITMAN3.exe" at 0x16ab68        (the game's code around an address)
    uv run tools/check-patterns.py "<game>/Retail/HITMAN3.exe"             (every patch pattern against a game build)

### The game's own files

`installer/setup/GameFiles.cs` (and `plugin/Src/GameTweaks.cpp`, `tools/gamecfg.py`) read and write
the game's encrypted settings file `Retail\thumbs.dat`. The setup sets
`[application] OnlineDisableAutoReconnect=0`, keeps the original beside it and notes the old value
in the install manifest; uninstalling puts it back; the mod re-applies it after a game update.
Changes to the game's code are made in memory only (`plugin/Src/CrashGuards.cpp`), found by
pattern, so they survive game updates and never leave a changed executable on disk.

## Tests

- `core/build22/RelWithDebInfo/coop_tests.exe` (or `core/build/Release` in CI): the session,
  connection, protocol and NPC sharing against a fake world (`core/tests/FakeWorld.h`), lossy
  simulated networks included. Fast; run after every change.
- `python -I tools/gametest/gametest.py <scenarios>`: results (report.md, report.json, logs,
  status timeline, screenshots) in `tools/gametest/results/<time>/`.
  - `installers`, no game: fake 3.290 and 3.280 game folders (another mod already in), both
    installers (the Linux one through WSL): the right build goes in, uninstall restores the folder.
  - `netsim`, no game: the connection test's host mode and the bot through a local relay adding
    60 ms each way, jitter and 3% loss: NPC hand-over, puppets following the bot's NPCs, the sync
    check, puppets released when their stream stops, the health line.
  - `smoke`, `npc`, `restart`, the real game (`--game "<Steam>/steamapps/common/HITMAN 3"`, Steam
    copies only, the game closed): the build is installed (the game's files backed up, put back
    after unless `--keep`), the game started, driven through the test channel into Freeform
    Training, the bot joining through a local relay; `npc` stands the bot away from 47 so the host
    hands it NPCs and checks they become puppets, follow, are skipped by the AI, are in place by
    the sync check, are released when the bot stops sending, and come back. `bodies` (after
    `npc`) knocks out an NPC and moves its body as the partner's word would (`bodymove here`),
    drags it as the partner's stream would (`bodymove drag`), and shows the pause screen.

### The test channel

`plugin/Src/TestChannel.*` lets a script drive the mod. In `Retail/mods/HitmanCoop.ini`:

```ini
[general]
test_control = C:\path\to\coop-cmd.txt
```

Write one command at a time to that file (the mod deletes it once taken): `host`,
`join <code or address>`, `leave`, `relay <host[:port]>`, `restart`, `press <action>`, and the
others in `HitmanCoop::RunTestChannel`. The mod writes its state to `coop-cmd.txt.status` (JSON)
twice a second (`npc.puppets`, `npc.check`, `npc.skippedThinks`, `log.level`...), every log line
and a heartbeat to `coop-cmd.txt.trace`, and the first access violations with a stack walk to
`coop-cmd.txt.crash`.

### Experiments in the real game

For the experiments in `docs/sync-evidence.md`, where the next step depends on what the last one
showed, `tools/gametest/session.py` keeps one game open between calls: `start` installs a build
from `_dist/HitmanCoop-<version>` (the game's files backed up) and launches the game, `mission`
waits for a loaded mission (`--new`: for a load that starts after the call, such as a reload),
`enter <mission>` goes there from the title screen by itself, `bot` hosts and lets the test bot join, `join` lets the test bot host
and the game join it as the guest, `bot "<command>"` sends the bot a command, `do "<command>"` sends
a test channel command and prints the log lines it caused (`--mission`: only while in a mission),
`stop` closes the game and puts its files back. Every command that reaches the game refuses unless
the game is the process `start` launched and its mod wrote its status in the last 3 s, so nothing is
sent to a restarted game or one that is still starting.

Test channel commands made for this, none of them reachable without `test_control`:

- `probe <what> <entity>` looks at and pokes one placed mission entity, named as the game's data
  names it (`<brick blueprint id>:<member id>`): `find`, `members`, `dump`, `get` and `set` a
  property, signal a `pin`, read or `force` a condition, and hold a scene's controller (`table`,
  `hook`, `hold ... on|off|kept|replay`, `tell`). `probe scenes` lists the running scenes, `probe
  motion npc <id>` an NPC's movement order, `probe motion puppets` how far the game moved each puppet
  between two placements. The full list is above `SdkWorld::ProbeTest`.
- `npctrace <id>[,<id>...] [seconds]` writes those NPCs' movement order and position every frame to
  `coop-cmd.txt.npctrace.csv`.
- `catalogue get <key>` says what a key of the mission catalogue holds, `catalogue apply <key> <value>`
  puts a value on it as mission sync would, and says what became of it (`already`, `applied`,
  `refused`, `gone`). A state machine's value is the index of its current state.
- `catalogue mission [name]` writes mission sync's catalogue to `coop-cmd.txt.mission[-<name>]`: each
  brick with its digest, then each key with its brick, kind and value, so two loads can be compared
  (`CatalogueRules.h`). `catalogue types` writes the mission's value and state types, with one example
  of each (`.valuetypes`).
- `catalogue shared` writes the values main shares one by one and whether mission sync keeps them
  instead (`.shared`); `script outputs` lists the outcomes of the mission's actions, and `script act
  <key> <pin>` does one as the guest's player would.
- Mission sync (docs/sync-design.md) has three switches, all off by default. `[sync] full = 1` in both
  games' ini: the guest takes the host's mission values, and offers it those only its own game changed. `[sync] acts = 1` with it, in both: the
  guest's actions go as requests the host answers. `[sync] shadow = 1` in the guest's: its values are
  only compared with the host's. Set in one game alone, `full` and `acts` do nothing, and both players
  are told; so are they when `acts` is on without `full`, or when parts of the mission differ in the two
  games and are left out. F2 says what is on. The switches are read when a session is hosted or joined.
- The guest's log counts the values every ten seconds and names each one that stays different for 2 s,
  and again once it is equal; the host's says what became of each action, with the reason, and which of the guest's values it took. `shadow` says
  the same counts now; `shadow dump` writes every compared key to `coop-cmd.txt.shadow`. The test bot as
  guest asks for every value of the host and logs how many arrived.
- `orderhold on|off|keep` switches the puppet order hold (`ActorMotion.h`), for comparisons.
- `scenehold all on|off`, `scenehold release`, `scenehold status`: with the test channel configured,
  every scene controller's notifications go through `SceneHold` from startup. `all on` holds each
  controller from its first notification (set it before a mission loads, or before `restart`);
  `release` lets every held one go by replay; `all off` stops holding new ones and leaves the held
  ones held until `release`.

The bot can also have a mission of its own, so that it is a guest like any other: `missionrec start` and
`stop` in the game write its mission to `coop-cmd.txt.rec`, and `bot "mission load <file>"` gives it to the
bot. `bot "mission set <key> <value>"` is then a change only the guest's game made. As the host, `replay load`,
`replay set <key> <value>` and `replay accept | refuse` do the same.

The bot's commands (`act <key> <pin>`, `at <x y z>`, `npcstill`, `npcrewind <m>`, `npcshift <dx> <dy>`, and the rest)
are listed above `RunBot` in `core/nettest/NetTest.cpp`.

The game ignores keyboard and mouse input injected through Windows (SendInput, PostMessage), so
scripts drive the menus through the mod: `press <action>` makes that input action read as pressed
for one frame. `KBMButtonA` is Enter, `KBMButtonB` is Back, `KBMButtonR1` is the next tab, and
`KBMButtonLeft/Right/Up/Down` move. `inputlog` traces the actions the current screen polls.

`HitmanCoop-NetTest.exe bot <code or address> [command file] [--relay host:port]` plays the
friend: it follows the host's mission, circles the host's 47 in the host's disguise, and takes
commands (see `RunBot` in `core/nettest/NetTest.cpp`): `kill`, `ko`, `at x y z`, `stand`,
`orbit`, `npcwalk`, `npcstill`, `npcdrop`, `npcback`, `npcs`, `quit`... It prints the session's
own log lines (`log: ...`). `HitmanCoop-NetTest.exe host [--seconds N]` is a fake host.

`HitmanCoop-NetTest.exe hostbot [command file] [--relay host:port]` is a host for the game to join
as the guest: it prints a join code, takes over the mission the guest says it is in, and has no NPCs
and no mission state of its own, so every NPC stays on the guest's own AI and the guest's story
requests go unanswered, unless `replay load <file>` gives it a recorded mission to play as its own
(`missionrec`): `replay play` and `pause` run it, `replay accept` or `refuse` answers the guest's actions. It tests the guest's side of the session; its commands (see `RunHostBot`)
are `stall <s>` (a frozen host: its relay registration lapses too), `drop <s>` (the network drops
everything while the host runs on), `reload` (a new epoch), `orbit`, `stand`, `at x y z`, `chat`,
`status` and `quit`.

### Two players

`docs/paired-session.md` is the checklist for a session with two real games. Its kit is one build with
`Paired.cmd` (`tools/paired/`), which installs the build in one of three modes, saves a run's logs
and puts the player's own files back. `tools/paired/make-kit.ps1 -Stage _dist/HitmanCoop-<version>`
packs it. `tools/paired-report.py <host's zip> <guest's zip>` compares two runs (a zip, a folder or a
log); `--escort <start> <end>` says which game drove the NPCs in that time, `--game "<game folder>"`
names the values that differed. Tests: `tools/test_paired_kit.py` (the kit on made-up game folders) and
`tools/test_paired_report.py`.

### Voice lines, alone

Each voice cue is logged under the category `voice` at log level debug: on the side that played
the line, whether it was sent, with which speaker and how that speaker's binding resolved (`role,
not cast`, `role, actor only in m_rActorProvider`, ...); on the other side, whether it was received,
skipped (and why), dropped after 1.5 s (and what it waited for), or what the replayed `Start` did
(the line's voice handle before and after), then whether the replay started (`plays here`) or not
(`no start seen here`), and when this game's own scene started the same line too (`also started by
this game's scene`: the line is this game's again; or `not started twice` when the replay still
plays it). A replayed line's start and end reach the receiving game's scene as the partner's
(narration endings set mission flags, one-liners reset their state), and what they set off there is
not sent back. A line started while the two games aren't in sync (joining, reconnecting) is
logged `not sent yet` and sent once they are, if it still plays (a line's voice handle goes back to
-1 when it ends; narration until its AudioDone). Distances are the speaking NPC's from our 47.
A line's key is its place in the scene; inside IOI's generated conversation templates (root named
`Conversation`, ids new in every content build) members count by name (`plugin/Src/SceneKeys.h`),
so two games on different content builds (Steam and Epic, or two patch levels) still agree.
The blueprint constructor supplies the names while loading. Only numeric member mappings survive
in the voice catalog, since the factory can have a null blueprint by the time the scene is scanned.
To check a build solo, start a fresh mission and look for `keys | dialogue placements keyed by name`.
The first count measures actual placement keys in this scene. The load and resource counts cover
the whole process, including resources reused across restarts. On Steam 3.300.1 Dartmoor had 857
dialogue placements. Zero named placements there indicates a regression.

The same constructor also captures mission pin connections and forwardings. The `script` log
reports wired factories, how many lacked a live blueprint, mismatched factories skipped, and
reachable outcome targets. Compare both peers on the same mission. For NPCs more than a metre
apart the receiving game's `check` line distinguishes protected interactions, missing entities,
immediate placement rejection, and movement since a confirmed placement. A local Talk To
activation requests ownership through the session while the current driver keeps control.

See [Story sync validation](docs/story-sync.md) for measured coverage, remaining issues
and the two-player regression run.

Both halves can be run by one player:

1. The side that starts the line: host a mission with the bot joined (it gets in sync on its
   own), start the line, then read `voice | our line <key> sent, speaker <id> (...)` in the log;
   the bot prints the same cue as `Host world event Coop_Voice:...`. Note the key and speaker.
2. The side that only hears it: restart the mission (keys and NPC ids stay the same), go near the
   speaker without starting the scene, and send the test channel `script voice <key> [speaker]`
   (both in hex, as the log prints them): the cue goes through the same queue as the partner's.
   `script lines [n]` lists the nearest lines with their keys, handles and speakers. No bot needed.

The bot's `worldevent <name> [text]` sends any mission event as the partner's game does
(`worldevent Coop_Voice <key> <pin> 0 0 <speaker>`, all decimal; the pin is 2236299602 for a
line's `OnStart`, 2244332869 for narration's `OnUnlocked`), only while in sync.

## Notes on the developer packages

- The SDK headers include `<directx/d3d12.h>` from DirectX-Headers, which the packages don't
  ship; `fetch-sdk.ps1` pins v1.614.0.
- fmt, bundled in the headers, needs `/utf-8`. Windows' `minwindef.h` defines `near` and `far`:
  don't use them as names.
- `IPluginInterface` uses ImPlot, but the packages' `ZHMModSDK` target doesn't link `implot.lib`,
  so the plugin links it itself.

Pushing the repo to GitHub runs the same steps in `.github/workflows/build.yml` (both builds,
the core tests, the Linux installer's syntax), and the downloads show up as a workflow artifact.

## Updating the SDK

Change `$SdkVersion` and both SHA-256 values in `tools/fetch-sdk.ps1`. Get the digests from
`gh api repos/OrfeasZ/ZHMModSDK/releases/tags/<tag> --jq '.assets[] | .name + " " + .digest'`.
Then rebuild and rerun the core tests. When the game updates, the build for the version before
can stay as another `COOP_SDK` (as 4.1.1 did for 3.280).
