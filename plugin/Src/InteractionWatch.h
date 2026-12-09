#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <unordered_set>

// Diagnostics only, never writes: whether the game's interaction manager still lists entities of
// an item the mod destroyed. The crashes when the partner put their camera away executed a freed
// interaction's vtable in the manager's update (3.300.0: +0x1fd2718 via +0x251399, and +0x25107f).
// The SDK this mod builds against doesn't describe the manager, so it is found by its class name
// and read with the 3.300.0 layout: its interactions at +0x38 (begin, end), 0x150 bytes each, the
// entity at +0x138. Every read is guarded; when anything doesn't fit, it reports nothing.
namespace InteractionWatch {
    // A section by its offsets in the image: where it starts, where its initialised part (the
    // bytes from the file) ends, and where it ends.
    struct Section {
        std::size_t begin = 0, initialisedEnd = 0, end = 0;
    };

    // In an image of p_Size bytes mapped at p_Image: the offset of the first global object whose
    // first field is the primary vtable of the class with this MSVC RTTI name, or 0. The name is
    // looked for in p_Data's initialised part and the object in all of p_Data, the locator and the
    // vtable in p_Rdata's initialised part.
    std::size_t FindObjectByRtti(const uint8_t* p_Image, std::size_t p_Size, std::string_view p_DecoratedName,
        Section p_Data, Section p_Rdata);
    // How many whole entries in p_Entries hold an entity of p_Tree at p_EntityOffset.
    std::size_t CountReferencing(std::span<const uint8_t> p_Entries, std::size_t p_Stride, std::size_t p_EntityOffset,
        const std::unordered_set<const void*>& p_Tree);

    // Starts looking for the manager in HITMAN3.exe, on a thread of its own (it reads tens of MB),
    // once the game has built it (call when a scene is ready). Ready() says how it went.
    void Start();
    enum class State { NotStarted, Looking, Found, NotFound };
    State Ready();
    // Waits for that thread (on unload).
    void Stop();
    // Its offset in HITMAN3.exe, 0 if not found.
    std::uintptr_t Offset();
    // Reads a pointer, false instead of a crash if it can't be read.
    bool ReadPointer(const void* p_At, const void*& p_Out);

    struct Count {
        bool ok = false;       // the manager was found and read
        std::size_t entries = 0;
        std::size_t referencing = 0;
    };
    // How many of the manager's interactions name an entity in p_Tree.
    Count Referencing(const std::unordered_set<const void*>& p_Tree);
}
