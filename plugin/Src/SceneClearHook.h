#pragma once

#include <functional>
#include <string>

// A callback inside the game's scene clear, right after the step that deletes the scene's entities
// (SceneClearCode.h): the one point where the mod's stand-in can be deleted like the game's own
// NPCs (StandInRetire.h). Found by its code pattern (3.300.0); without it the callback never runs.
namespace SceneClearHook {
    // Retargets the call site. Returns "on (+0x...)" or "off: <why>", for the log.
    std::string Install();
    void Uninstall();
    bool Installed();

    // Runs p_After right after the scene's entities are deleted, on the game thread, inside the
    // next clear. It runs without the mod's session lock, so it must hold what it uses by value.
    // Anything it throws is caught and logged. Reset with an empty function once that clear ran.
    void SetAfterSceneDeleted(std::function<void()> p_After);
}
