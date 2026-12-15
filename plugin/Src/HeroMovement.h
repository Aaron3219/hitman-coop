#pragma once

// The hero's current movement, read the way the game's own ZHeroVictimMovementConditionEntity
// reads it: the movement object in one slot of the hero, owned by the hero (+0x38), with its
// EBaseMovementType at +0x28. The game allocates one object of each kind for the whole mission,
// and each keeps its last victim, so only the current one says what 47 is doing now.
//
// The mod used to read a word of the hero (+0xE28 on 3.300.1) as "1 << movement type" for each
// active movement. That word is the hero's EHeroGameState flags (what ZHeroStateConditionEntity
// tests), numbered differently: a takedown is its bit 41, while the bits tested as TakeDown (15)
// and SnapNeck (35) mean "fired last frame" and "surrendering". No takedown was ever recognised.
//
// No game types here: the memory reads go through p_Read, so this is tested on its own
// (plugin/tests/TestHeroMovement.cpp).

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace HeroMovement {

// ZHeroVictimMovementConditionEntity: mov r9,[rax+slot]; cmp edx,0Ah; je; test r9,r9.
inline constexpr const char* c_SlotPattern = "4C 8B 88 ?? ?? ?? ?? 83 FA 0A 74 ?? 4D 85 C9";
inline constexpr size_t c_SlotDisp = 3;
inline constexpr uint32_t c_TypeAt = 0x28;
inline constexpr uint32_t c_OwnerAt = 0x38;
inline constexpr uint32_t c_VictimAt = 0x50;

enum class LedgeAction { Push, Pull, Kick };

// These movements pick a target independently of the ordinary close-combat prompt.
// Apply after selection, before the game consumes the offer and any buffered input.
// Leave the engine's actor reference and movements already in progress alone.
inline void SuppressPartnerAction(uint8_t* p_Move, const void* p_Partner, LedgeAction p_Action) noexcept {
    if (!p_Partner || !p_Move || p_Move[0x0C])
        return;

    const void* s_Target = nullptr;
    std::memcpy(&s_Target, p_Move + c_VictimAt, sizeof(s_Target));
    if (s_Target != p_Partner)
        return;

    p_Move[0x0D] = 0; // available
    p_Move[0x70] = 0; // input
    if (p_Action == LedgeAction::Push)
        p_Move[0x6C0] = 0; // pending push, also tested after the late target refresh
}

// The slot's offset in the hero, from the pattern's match: 0 when it can't be one.
inline uint32_t SlotFromCode(const uint8_t* p_Match, size_t p_HeroSize) {
    uint32_t s_Slot = 0;
    std::memcpy(&s_Slot, p_Match + c_SlotDisp, sizeof(s_Slot));
    return s_Slot && s_Slot % alignof(void*) == 0 && s_Slot + sizeof(void*) <= p_HeroSize ? s_Slot : 0;
}

// p_Read(from, to, size): false when that memory can't be read.
template <class Read>
const void* Current(const void* p_Hero, uint32_t p_Slot, Read&& p_Read) {
    const void* s_Move = nullptr;
    const void* s_Owner = nullptr;
    if (!p_Hero || !p_Slot || !p_Read(static_cast<const uint8_t*>(p_Hero) + p_Slot, &s_Move, sizeof(s_Move)) || !s_Move ||
        !p_Read(static_cast<const uint8_t*>(s_Move) + c_OwnerAt, &s_Owner, sizeof(s_Owner)) || s_Owner != p_Hero)
        return nullptr;
    return s_Move;
}

template <class Read>
bool IsCurrent(const void* p_Hero, uint32_t p_Slot, const void* p_Move, Read&& p_Read) {
    return p_Move && Current(p_Hero, p_Slot, p_Read) == p_Move;
}

// The current movement's EBaseMovementType (-1: none).
template <class Read>
int32_t Type(const void* p_Hero, uint32_t p_Slot, Read&& p_Read) {
    const void* s_Move = Current(p_Hero, p_Slot, p_Read);
    int32_t s_Type = -1;
    if (!s_Move || !p_Read(static_cast<const uint8_t*>(s_Move) + c_TypeAt, &s_Type, sizeof(s_Type)))
        return -1;
    return s_Type;
}

// "1 << EBaseMovementType" of the current movement (0: none), the mask the victim lookups test.
template <class Read>
uint64_t Mask(const void* p_Hero, uint32_t p_Slot, Read&& p_Read) {
    const int32_t s_Type = Type(p_Hero, p_Slot, p_Read);
    return s_Type >= 0 && s_Type < 64 ? uint64_t { 1 } << s_Type : 0;
}

} // namespace HeroMovement
