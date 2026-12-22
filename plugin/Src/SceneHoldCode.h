#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <vector>

// Where the game keeps the method SceneHold routes through, found without a live scene.
namespace SceneHoldCode {
    // A scene's controller (ZDramaController) is told its scene's enable and start conditions
    // through one method of its IBoolConditionListener interface (slot 5 of that interface's
    // table; 3.300.1 +0x40f8f0). The method compares the condition it is told about with the
    // controller's enable and start conditions (+0x30 and +0x40 from the interface), stores the
    // value in the matching cached flag (+0x61 and +0x60 from the controller, which starts 0x18
    // before the interface), and goes on to start or stop the scene. The pattern covers all of it
    // but the jump distances, so a match also confirms the layout the hold relies on.
    inline constexpr const char* c_ControllerListenerPattern =
        "48 8B 42 08 48 3B 41 30 75 ?? 48 83 C1 E8 44 88 41 61 E9 ?? ?? ?? ?? 48 3B 41 40 75 ?? 48 83 C1 E8 44 88 41 60 E9 ?? ?? ?? ?? C3";
    inline constexpr std::size_t c_ListenerSlot = 5;

    // Where p_Data (a section of the game's image) holds p_Value as an 8-byte table entry.
    inline std::vector<std::size_t> FindPointers(std::span<const uint8_t> p_Data, uint64_t p_Value) {
        std::vector<std::size_t> s_Found;
        for (std::size_t i = 0; i + sizeof(p_Value) <= p_Data.size(); i += sizeof(p_Value)) {
            uint64_t s_Entry = 0;
            std::memcpy(&s_Entry, p_Data.data() + i, sizeof(s_Entry));
            if (s_Entry == p_Value)
                s_Found.push_back(i);
        }
        return s_Found;
    }
}
