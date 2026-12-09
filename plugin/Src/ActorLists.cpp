#include "ActorLists.h"

#include <Windows.h>

#include <Globals.h>
#include <Glacier/ZActor.h>

#include <iterator>

bool ActorLists::CopyGuarded(void* p_To, const void* p_From, std::size_t p_Size) {
    return p_From && ReadProcessMemory(GetCurrentProcess(), p_From, p_To, p_Size, nullptr) != FALSE;
}

ActorLists::Entries ActorLists::ArrayAt(uint64_t p_Array) {
    uint64_t s_Words[3] {};

    if (!CopyGuarded(s_Words, reinterpret_cast<const void*>(p_Array), sizeof(s_Words)))
        return {};

    if ((s_Words[2] >> 62) & 1)
        return { p_Array, s_Words[2] & 0xFF };

    if (!s_Words[0] || s_Words[1] < s_Words[0])
        return {};

    return { s_Words[0], (s_Words[1] - s_Words[0]) / 16 };
}

std::string ActorLists::Holding(const void* p_Actor) {
    const ZActorManager* s_Manager = Globals::ActorManager;
    return s_Manager ? Holding(*s_Manager, p_Actor) : std::string("(no actor manager to check)");
}

#if COOP_LEGACY_SDK

std::string ActorLists::Holding(const ZActorManager&, const void*) {
    return "(not checked with the legacy SDK)";
}

#else

std::string ActorLists::Holding(const ZActorManager& p_Manager, const void* p_Actor) {
    std::string s_Lists;
    const auto s_Add = [&](const char* p_Name) { s_Lists += (s_Lists.empty() ? "" : ", ") + std::string(p_Name); };
    const auto s_InMax = [&](const char* p_Name, const auto& p_List) {
        for (const auto& s_Ref : p_List) {
            if (s_Ref.m_pInterfaceRef == p_Actor) {
                s_Add(p_Name);
                return;
            }
        }
    };
    const auto s_InArray = [&](const char* p_Name, const void* p_Array) {
        const Entries s_Entries = ArrayAt(reinterpret_cast<uint64_t>(p_Array));

        for (uint64_t i = 0; i < s_Entries.count && i < 1024; ++i) {
            if (ReadOr<uint64_t>(s_Entries.begin + i * 16 + 8, 0) == reinterpret_cast<uint64_t>(p_Actor)) {
                s_Add(p_Name);
                return;
            }
        }
    };

    s_InMax("activated", p_Manager.m_activatedActors);
    s_InMax("enabled", p_Manager.m_enabledActors);
    s_InMax("disabled", p_Manager.m_disabledActors);
    s_InArray("outgoing enabled", &p_Manager.m_aOutgoingEnabledActors);
    s_InMax("alive", p_Manager.m_aliveActors);
    s_InMax("alive characters", p_Manager.m_aliveHm5Characters);
    s_InMax("alive by distance", p_Manager.m_aliveActorsByDistanceToHM);
    s_InArray("spawned", &p_Manager.m_SpawnedActors);
    s_InArray("looking at", &p_Manager.m_aActiveLookAtActors);

    for (std::size_t i = 0; i < std::size(p_Manager.m_aActors); ++i) {
        if (p_Manager.m_aActors[i].m_pInterfaceRef == p_Actor) {
            s_Add(("actor slot " + std::to_string(i)).c_str());
            break;
        }
    }

    return s_Lists;
}

#endif
