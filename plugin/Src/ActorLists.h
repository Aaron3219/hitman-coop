#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

class ZActorManager;

// Where the game's actor manager holds an actor. Reads that can't be made fail quietly instead of
// raising an exception in the game.
namespace ActorLists {
    bool CopyGuarded(void* p_To, const void* p_From, std::size_t p_Size);

    template <class T>
    T ReadOr(uint64_t p_At, T p_Default) {
        T s_Value = p_Default;
        return CopyGuarded(&s_Value, reinterpret_cast<const void*>(p_At), sizeof(T)) ? s_Value : p_Default;
    }

    // A TArray<TEntityRef<ZActor>> as the game reads it: inline when bit 62 of its third word is
    // set (the count in its low byte, the entries from the array's own address).
    struct Entries {
        uint64_t begin = 0;
        uint64_t count = 0;
    };

    Entries ArrayAt(uint64_t p_Array);

    // Which of the actor manager's lists hold p_Actor, "" when none. Pointers are only compared.
    // Never "" when it can't tell (no actor manager, or the legacy SDK's layout).
    std::string Holding(const void* p_Actor);
    std::string Holding(const ZActorManager& p_Manager, const void* p_Actor);
}
