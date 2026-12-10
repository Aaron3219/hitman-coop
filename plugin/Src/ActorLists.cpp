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

ActorLists::Check ActorLists::Holding(const void* p_Actor, bool p_AfterSceneDelete) {
    const ZActorManager* s_Manager = Globals::ActorManager;
    return s_Manager ? Holding(*s_Manager, p_Actor, p_AfterSceneDelete) : Check { Held::Unknown, "(no actor manager to check)" };
}

#if COOP_LEGACY_SDK

ActorLists::Check ActorLists::Holding(const ZActorManager&, const void*, bool) { return { Held::Unknown, "(not checked with the legacy SDK)" }; }

#else

ActorLists::Check ActorLists::Holding(const ZActorManager& p_Manager, const void* p_Actor, bool p_AfterSceneDelete) {
    using ActorRef = TEntityRef<ZActor>;
    static_assert(sizeof(ActorRef) == c_EntrySize && offsetof(ActorRef, m_pInterfaceRef) == c_ActorOffset);

    Verdicts s_Lists;
    const auto s_InMax = [&]<int N>(const char* p_Name, const TMaxArray<ActorRef, N>& p_List) {
        using Array = TMaxArray<ActorRef, N>;
        const auto s_Address = reinterpret_cast<uint64_t>(&p_List);
        uint32_t s_Count = 0;
        if (!Guarded(&s_Count, s_Address + offsetof(Array, m_nSize), sizeof(s_Count)) || s_Count > N) {
            s_Lists.Add(p_Name, Held::Unknown);
            return;
        }
        s_Lists.Add(p_Name, CheckEntries({ s_Address + offsetof(Array, m_data), s_Count, true }, p_Actor, Guarded).held);
    };
    const auto s_InArray = [&](const char* p_Name, const void* p_Array) {
        const auto s_Check = InArray(reinterpret_cast<uint64_t>(p_Array), p_Actor, Guarded);
        if (p_AfterSceneDelete && s_Check.unreadableHeap)
            s_Lists.AddFreedStorage(p_Name);
        else
            s_Lists.Add(p_Name, s_Check.held);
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

    // The slot table is inline even after the batch delete. Failed reads here are ambiguous.
    const Entries s_Slots { reinterpret_cast<uint64_t>(p_Manager.m_aActors), std::size(p_Manager.m_aActors), true };
    s_Lists.Add("actor slots", CheckEntries(s_Slots, p_Actor, Guarded).held);

    return s_Lists.Result();
}

#endif
