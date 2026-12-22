#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

// The test channel's look at how a scene's controller is told its conditions, and a way to keep
// one controller from being told. A controller (ZDramaController) listens to its scene's enable
// and start conditions; the game calls a method of its IBoolConditionListener interface when one
// changes, and the controller starts or stops the scene from inside that call.
//
// For experiments only (docs/sync-evidence.md, E16b; E11 in docs/sync-design-by-cause.md): nothing here is used in play. With the
// test channel configured, the controllers' method is routed through the hook from startup
// (InstallForScenes), so a scene can be held from the moment a mission loads.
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
    // What the first argument pointed at when the call was withheld. The game passes the
    // condition as a reference to a temporary on the caller's stack (E16), so the address is
    // worthless afterwards and a replay hands the game this copy instead.
    uint64_t pointed[4] {};
    bool copied = false;
};

// The first methods of an interface's table, to find the one worth hooking. Slots read.
size_t Table(const void* p_Interface, Slot* p_Out, size_t p_Count) noexcept;

// Routes one method of this interface's class through the hook: every object of that class is
// then seen, and held ones are not told. One class and slot at a time; false if it can't be done,
// and always false for another entry while the controllers' entry found at startup is in.
bool Install(void* p_Interface, size_t p_Slot);
void Uninstall();
// Finds ZDramaController's listener method by its code and the one table entry that holds it
// (SceneHoldCode.h), and routes it through the hook. Returns "on (+0x...)" or "off: <why>".
std::string InstallForScenes();
// The same, for a table entry already found. It stays across scene changes, unlike a slot the
// probe hooked by hand.
bool InstallScenes(void** p_Slot);

// A held listener's calls return at once, without reaching the game's method. The latest call
// withheld per condition is kept: per what the first argument points at, or per the argument
// itself where that can't be read.
void Hold(const void* p_Interface, bool p_Held);
// Lets a held listener go by telling it what it missed: the kept calls reach the game's method,
// in the order they last changed, and calls the game makes meanwhile after them; then it is no
// longer held. A listener that is no longer an object of the hooked class (freed with its scene)
// is let go without a call. Calls made, or -1 if it was not held. On the game's thread only: the
// method starts and stops scenes.
int Replay(void* p_Interface);
// Tells a listener of the hooked class that a condition now has this value, as the game would:
// the condition goes as a reference (its entity and its interface) to a temporary. False when no
// method is hooked. On the game's thread only.
bool Tell(void* p_Interface, const void* p_ConditionEntity, const void* p_ConditionInterface, bool p_Value);
// What is kept for a held listener, oldest change first. Calls copied.
size_t Withheld(const void* p_Interface, Call* p_Out, size_t p_Count);
// Frees every listener and forgets what was kept, and holds nothing until SceneDeleted: what the
// teardown tells the controllers is let through. Holding everything stays as it was: it is set
// before a mission loads.
void ClearScene();
// The cleared scene's entities are deleted, or the next scene starts loading: what was held during
// the teardown is forgotten, and holding goes on, before the new scene's controllers are told.
void SceneDeleted();

// Holding everything: every listener of the controllers' entry is held from its first call,
// without being named, until it is let go (Replay, ReplayAll or Hold off); a listener let go stays
// free until the next scene change. Only with the controllers' entry found at startup in.
void HoldAll(bool p_On);
bool HoldingAll();
// Lets every held listener go, each by Replay. Listeners let go. On the game's thread only.
int ReplayAll();
struct Totals {
    size_t held = 0;     // listeners held now
    size_t withheld = 0; // calls kept for them
    size_t released = 0; // listeners let go since the scene started
};
Totals Counts();

// The latest calls seen, newest last. Calls copied.
size_t Recent(Call* p_Out, size_t p_Count);

}
