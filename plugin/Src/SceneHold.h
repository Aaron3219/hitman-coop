#pragma once

#include <cstddef>
#include <cstdint>

// The test channel's look at how a scene's controller is told its conditions, and a way to keep
// one controller from being told. A controller (ZDramaController) listens to its scene's enable
// and start conditions; the game calls a method of its IBoolConditionListener interface when one
// changes, and the controller starts or stops the scene from inside that call.
//
// For experiments only (docs/sync-design.md, E11): nothing here is used in play.
namespace SceneHold {

struct Slot {
    uintptr_t offset = 0;      // the method's address, from the game's base
    uint8_t code[8] {};
    bool inGame = false;       // points into the game's own code
};

struct Call {
    const void* listener = nullptr;
    uintptr_t a = 0, b = 0, c = 0;
    bool withheld = false;
};

// The first methods of an interface's table, to find the one worth hooking. Slots read.
size_t Table(const void* p_Interface, Slot* p_Out, size_t p_Count) noexcept;

// Routes one method of this interface's class through the hook: every object of that class is
// then seen, and held ones are not told. One class and slot at a time; false if it can't be done.
bool Install(void* p_Interface, size_t p_Slot);
void Uninstall();

// A held listener's calls return at once, without reaching the game's method.
void Hold(const void* p_Interface, bool p_Held);
void ClearScene();

// The latest calls seen, newest last. Calls copied.
size_t Recent(Call* p_Out, size_t p_Count);

}
