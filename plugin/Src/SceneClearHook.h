#pragma once

#include <functional>
#include <string>

// A callback inside the game's scene clear, right after the step that deletes the scene's entities
// (SceneClearCode.h): the one point where the mod's stand-in can be deleted like the game's own
// NPCs (StandInRetire.h). Found by its code pattern (3.300.0, 3.300.1); without it the callback
// never runs, and the mod spawns no stand-in (StandInRetire::SpawnBlocker).
namespace SceneClearHook {
    // Retargets the call site. Returns "on (+0x...)" or "off: <why>", for the log.
    std::string Install();
    std::string InstallBodyIcons();
    void Uninstall();
    bool Installed();

    // Runs p_After once after the matching scene's entities are deleted. It runs without the
    // session lock and owns what it needs. Clear a pending callback with nullptr and {}.
    void SetAfterSceneDeleted(const void* p_Scene, std::function<void()> p_After);
}
