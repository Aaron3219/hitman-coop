#pragma once

#include <string>

// DIAGNOSTIC, off unless [debug] actor_lifecycle = true. Records how the game itself takes actors
// through their lifetime (activate, enable, alive, runtime id, the actor manager's lists,
// deactivate, delete, destroy, render node release) so the stand-in's teardown can follow the
// same path instead of a guessed one (see docs/rc-e-standin-render-node.md).
//
// Every probe only observes: it records its arguments and returns into the game's own code
// unchanged. The probes are found by code pattern (3.300.0); one a build doesn't have is left out
// and the file's header says which are on. Events go to a lock-free ring; a writer thread turns
// them into mods\HitmanCoop-lifecycle.txt (<test_control>.lifecycle when testing) every 200 ms:
// a line for each event of a watched actor (the stand-ins, and two of each mission's own NPCs to
// compare them with), and at every marker (load, clear, level state, first frame after a clear)
// a summary of what happened to every actor since the last one, and where each watched actor
// stands in the actor manager.
namespace ActorLifecycle {
    // Installs the probes and starts the writer. Returns what is on, for the log.
    std::string Install(const std::string& p_Path, const std::string& p_Header);
    void Uninstall();
    bool Installed();

    // An actor to follow line by line (the stand-in). Game thread.
    void Watch(void* p_Actor, const std::string& p_Label);
    // A marker. p_Snapshot adds where each watched actor stands in the actor manager: game thread only.
    void Mark(const std::string& p_Text, bool p_Snapshot);
    // ZEntityManager::DeleteEntity is about to delete p_Entity (p_Actor: its ZActor, if any).
    void OnDelete(void* p_Actor, const void* p_Entity);
    // Every frame, game thread: picks each mission's witness NPCs, marks level state changes and
    // the first frame after a clear, and installs the ZActor hooks once an actor exists.
    void Poll(bool p_InMission, int p_LevelState);
    // The next Poll marks "first frame after the clear" (called from the clear's detour).
    void NoteClear();
}
