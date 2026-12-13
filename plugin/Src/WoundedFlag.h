#pragma once

// Whether an NPC is "wounded" in the sense the game's coup de grace uses: a fist fight leaves it
// dazed on the ground with this set, and the coup de grace's query
// (ZActorControlQueryCameraNearestWoundedActor) offers it while it is set (pacified NPCs come
// through a separate query). A fight's victim pair stays open while it is set and the NPC is
// alive and not pacified (the mod's own condition: a pacified one is settled as knocked out),
// so the finish is part of the same pair.
//
// The flag is a byte of the actor's animated-actor state: [[actor + animated] + state] + flag,
// with the three offsets taken from that query's filter. No game types here: reads go through
// p_Read (tested in plugin/tests/TestWoundedFlag.cpp).

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace WoundedFlag {

// mov rax,[rax+animated]; test rax,rax; jz; mov rax,[rax+state]; cmp byte [rax+flag],0; jz
inline constexpr const char* c_Pattern = "48 8B 80 ?? ?? ?? ?? 48 85 C0 74 ?? 48 8B 40 ?? 80 B8 ?? ?? ?? ?? 00 74";

struct Fields {
    uint32_t animated = 0;
    uint32_t state = 0;
    uint32_t flag = 0;
    explicit operator bool() const { return animated && state && flag; }
};

// The offsets from the pattern's match (all zero when they don't look like the game's).
inline Fields FromCode(const uint8_t* p_Match) {
    Fields s_Fields;
    std::memcpy(&s_Fields.animated, p_Match + 3, sizeof(s_Fields.animated));
    s_Fields.state = p_Match[15];
    std::memcpy(&s_Fields.flag, p_Match + 18, sizeof(s_Fields.flag));
    // The middle offset is an x86 disp8, sign-extended: one of 0x80 and up would be negative.
    const bool s_Plausible = s_Fields.animated % alignof(void*) == 0 && s_Fields.animated < 0x2000 &&
        s_Fields.state < 0x80 && s_Fields.state % alignof(void*) == 0 && s_Fields.flag < 0x1000;
    return s_Plausible ? s_Fields : Fields {};
}

// p_Read(from, to, size): false when that memory can't be read.
template <class Read>
bool IsSet(const void* p_Actor, const Fields& p_Fields, Read&& p_Read) {
    const void* s_Animated = nullptr;
    const void* s_State = nullptr;
    uint8_t s_Flag = 0;
    return p_Actor && p_Fields &&
        p_Read(static_cast<const uint8_t*>(p_Actor) + p_Fields.animated, &s_Animated, sizeof(s_Animated)) && s_Animated &&
        p_Read(static_cast<const uint8_t*>(s_Animated) + p_Fields.state, &s_State, sizeof(s_State)) && s_State &&
        p_Read(static_cast<const uint8_t*>(s_State) + p_Fields.flag, &s_Flag, sizeof(s_Flag)) && s_Flag != 0;
}

} // namespace WoundedFlag
