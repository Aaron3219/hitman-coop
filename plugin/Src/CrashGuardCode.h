#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace CrashGuards {
    inline constexpr std::size_t c_NpcCandidateLookupOffset = 10;
    inline constexpr std::size_t c_NpcCandidatePatchLength = 16;

    // p_Code starts at the candidate loop head and ends at the executable section boundary.
    std::vector<uint8_t> BuildNpcCandidateGuard(std::span<const uint8_t> p_Code, std::atomic<uint32_t>& p_Skipped);

    // Put in place of a list entry that must no longer match: lists are read up to their first null,
    // so an entry is never cleared while other threads read it.
    inline void* const c_Forgotten = reinterpret_cast<void*>(1);

    // A stand-in left behind by a scene clear, with the runtime id it held then.
    struct RetiredActor {
        std::atomic<void*> actor;
        std::atomic<int64_t> id;
    };
    static_assert(sizeof(RetiredActor) == 16);

    inline constexpr std::size_t c_BlockedCallers = 8;

    // Code for ZActor::Activate's entry (the actor in rcx). When the actor is in the null-terminated
    // list p_Retired and still holds the runtime id it was retired with, it counts the call in
    // p_Blocked, keeps the return address in p_Callers (c_BlockedCallers entries, by count) and
    // returns 0 at once; that path uses rax, rcx and rdx. Otherwise only rax and the flags are used
    // and it falls through to whatever follows it.
    std::vector<uint8_t> BuildRetiredActivateCheck(const RetiredActor* p_Retired, std::atomic<uint32_t>& p_Blocked,
        std::atomic<uint64_t>* p_Callers, uint32_t p_RuntimeIdOffset);
    // Adds p_Actor with p_Id to p_List (p_Capacity entries, then a null terminator), replacing the
    // oldest once all are taken. Listed already, it moves to the newest slot. Game thread only.
    void AddRetired(RetiredActor* p_List, std::size_t p_Capacity, std::size_t& p_Next, void* p_Actor, int64_t p_Id);
    void ForgetRetired(RetiredActor* p_List, std::size_t p_Capacity, void* p_Actor);
    // Marks p_Actor's entries in a null-terminated list of p_Capacity entries as forgotten.
    void ForgetGuarded(std::atomic<void*>* p_List, std::size_t p_Capacity, void* p_Actor);
}
