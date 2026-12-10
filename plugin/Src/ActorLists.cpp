#include "ActorLists.h"

#include <Windows.h>

#include <Globals.h>
#include <Glacier/ZActor.h>

#include <iterator>

namespace {
    bool Guarded(void* p_To, uint64_t p_From, std::size_t p_Size) {
        return ActorLists::CopyGuarded(p_To, reinterpret_cast<const void*>(p_From), p_Size);
    }
}

bool ActorLists::CopyGuarded(void* p_To, const void* p_From, std::size_t p_Size) {
    return p_From && ReadProcessMemory(GetCurrentProcess(), p_From, p_To, p_Size, nullptr) != FALSE;
}

ActorLists::Entries ActorLists::ArrayAt(uint64_t p_Array) { return ReadArray(p_Array, Guarded).value_or(Entries {}); }

ActorLists::Check ActorLists::Holding(const void* p_Actor) {
    const ZActorManager* s_Manager = Globals::ActorManager;
    return s_Manager ? Holding(*s_Manager, p_Actor) : Check { Held::Unknown, "(no actor manager to check)" };
}

#if COOP_LEGACY_SDK

ActorLists::Check ActorLists::Holding(const ZActorManager&, const void*) { return { Held::Unknown, "(not checked with the legacy SDK)" }; }

#else

ActorLists::Check ActorLists::Holding(const ZActorManager& p_Manager, const void* p_Actor) {
    Verdicts s_Lists;
    const auto s_InMax = [&](const char* p_Name, const auto& p_List) {
        for (const auto& s_Ref : p_List) {
            if (s_Ref.m_pInterfaceRef == p_Actor) {
                s_Lists.Add(p_Name, Held::Yes);
                return;
            }
        }
    };
    const auto s_InArray = [&](const char* p_Name, const void* p_Array) {
        s_Lists.AddFreeable(p_Name, InArray(reinterpret_cast<uint64_t>(p_Array), p_Actor, Guarded));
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
            s_Lists.Add("actor slot " + std::to_string(i), Held::Yes);
            break;
        }
    }

    return s_Lists.Result();
}

#endif
