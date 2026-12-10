#include "CrashGuardCode.h"
#include "TestFramework.h"

#include <Windows.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <memory>

namespace {
    constexpr size_t c_Lookup = CrashGuards::c_NpcCandidateLookupOffset;
    constexpr size_t c_NextCandidate = c_Lookup + 46;

    std::array<uint8_t, c_Lookup + 68> PlayerNpcLookup() {
        constexpr uint8_t c_LoopHead[] = { 0x48, 0x0F, 0xBF, 0x03, 0x48, 0xFF, 0xC0, 0x48, 0x03, 0xC0 };
        // mov r14,[r9+rax*8]; movzx eax,byte [r14+1178h]; and al,3; cmp al,3; jne next.
        constexpr uint8_t c_ActorLookup[] = {
            0x4D, 0x8B, 0x34, 0xC1, 0x41, 0x0F, 0xB6, 0x86, 0x78, 0x11, 0, 0,
            0x24, 0x03, 0x3C, 0x03, 0x0F, 0x85, 24, 0, 0, 0
        };
        // The game's rejection branch restores xmm8 and advances to the next 16-bit ID.
        constexpr uint8_t c_Advance[] = {
            0xF3, 0x44, 0x0F, 0x10, 0x85, 0x18, 0x02, 0, 0,
            0x48, 0x83, 0xC3, 0x02, 0x49, 0x3B, 0xDC, 0x0F, 0x85, 0xB2, 0xFF, 0xFF, 0xFF
        };
        std::array<uint8_t, c_Lookup + 68> s_Code {};
        std::ranges::copy(c_LoopHead, s_Code.begin());
        std::ranges::copy(c_ActorLookup, s_Code.begin() + c_Lookup);
        std::ranges::copy(c_Advance, s_Code.begin() + c_NextCandidate);
        return s_Code;
    }
}

TEST(CrashGuards_NpcCandidateSkipsAnEmptySlotAndKeepsTheNativeFlagCheck) {
    // Adapt the game's register inputs to a function taking one actor pointer. The test replaces
    // the two engine continuations with returns so it can observe each branch independently.
    // The entry provides the candidate index directly and jumps over the native loop header.
    constexpr uint8_t c_Entry[] = { 0x41, 0x56, 0x51, 0x4C, 0x8B, 0xCC, 0x31, 0xC0, 0xEB, c_Lookup };
    constexpr uint8_t c_Accept[] = { 0xB8, 4, 0, 0, 0, 0x48, 0x83, 0xC4, 8, 0x41, 0x5E, 0xC3 };
    constexpr uint8_t c_Skip[] = { 0x48, 0x83, 0xC4, 8, 0x41, 0x5E, 0xC3 }; // return the activation flags in eax
    const auto s_Free = [](uint8_t* p_Code) { VirtualFree(p_Code, 0, MEM_RELEASE); };
    const std::unique_ptr<uint8_t, decltype(s_Free)> s_Buffer(
        static_cast<uint8_t*>(VirtualAlloc(nullptr, 4096, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE)), s_Free);
    REQUIRE(s_Buffer);

    auto* s_Loop = s_Buffer.get() + sizeof(c_Entry);
    auto* s_Site = s_Loop + c_Lookup;
    auto* s_Stub = s_Buffer.get() + 128;
    const auto s_Lookup = PlayerNpcLookup();
    std::ranges::copy(c_Entry, s_Buffer.get());
    std::ranges::copy(s_Lookup, s_Loop);
    std::atomic<uint32_t> s_Skipped { 0 };
    const auto s_Guard = CrashGuards::BuildNpcCandidateGuard({ s_Loop, s_Lookup.size() }, s_Skipped);
    REQUIRE(!s_Guard.empty());
    REQUIRE(s_Guard.size() <= 4096 - 128);
    std::ranges::copy(s_Guard, s_Stub);
    std::ranges::copy(c_Accept, s_Site + 22);
    std::ranges::copy(c_Skip, s_Loop + c_NextCandidate);
    constexpr uint8_t c_Jump[] = { 0xFF, 0x25, 0, 0, 0, 0 }; // jmp qword ptr [rip+0]
    std::ranges::copy(c_Jump, s_Site);
    std::memcpy(s_Site + sizeof(c_Jump), &s_Stub, sizeof(s_Stub));

    DWORD s_Previous = 0;
    REQUIRE(VirtualProtect(s_Buffer.get(), 4096, PAGE_EXECUTE_READ, &s_Previous));
    REQUIRE(FlushInstructionCache(GetCurrentProcess(), s_Buffer.get(), 4096));
    const auto s_Check = reinterpret_cast<int (*)(const uint8_t*)>(s_Buffer.get());
    std::array<uint8_t, 0x1179> s_Actor {};
    CHECK(s_Check(nullptr) == 0);
    CHECK(s_Skipped.load() == 1);
    s_Actor.back() = 2;
    CHECK(s_Check(s_Actor.data()) == 2);
    s_Actor.back() = 3;
    CHECK(s_Check(s_Actor.data()) == 4);
    CHECK(s_Skipped.load() == 1);
}

namespace {
    constexpr uint32_t c_RuntimeIdOffset = 0x119C; // ZActor's runtime id in 3.300.0

    using ActorArray = std::array<uint8_t, c_RuntimeIdOffset + 4>;

    void SetRuntimeId(ActorArray& p_Actor, int32_t p_Id) { std::memcpy(p_Actor.data() + c_RuntimeIdOffset, &p_Id, sizeof(p_Id)); }
}

TEST(CrashGuards_RetiredStandInIsNotActivatedAgain) {
    // Deactivate releases a stand-in's runtime id but leaves it stored on the actor, and Activate
    // reuses a stored id without allocating it. A retired stand-in activated again published an id
    // whose manager slot was empty (+0x43d823, +0x306e4e on 3.300.0). The check runs at Activate's
    // entry with the actor in rcx, ahead of the game's own code (here: mov rax,rcx; ret, so a
    // clobbered rcx would show), and is reached through a call so its caller can be recorded.
    CrashGuards::RetiredActor s_Retired[4] {};
    size_t s_Next = 0;
    std::atomic<uint32_t> s_Blocked { 0 };
    std::atomic<uint64_t> s_Callers[CrashGuards::c_BlockedCallers] {};
    const auto s_Code = CrashGuards::BuildRetiredActivateCheck(s_Retired, s_Blocked, s_Callers, c_RuntimeIdOffset);
    REQUIRE(!s_Code.empty());

    const auto s_Free = [](uint8_t* p_Code) { VirtualFree(p_Code, 0, MEM_RELEASE); };
    const std::unique_ptr<uint8_t, decltype(s_Free)> s_Buffer(
        static_cast<uint8_t*>(VirtualAlloc(nullptr, 4096, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE)), s_Free);
    REQUIRE(s_Buffer);
    REQUIRE(s_Code.size() + 4 <= 0x800);
    std::ranges::copy(s_Code, s_Buffer.get());
    constexpr uint8_t c_GameCode[] = { 0x48, 0x89, 0xC8, 0xC3 };
    std::ranges::copy(c_GameCode, s_Buffer.get() + s_Code.size());
    // The caller: call <check>; ret
    uint8_t* s_Caller = s_Buffer.get() + 0x800;
    const int32_t s_Rel = static_cast<int32_t>(s_Buffer.get() - (s_Caller + 5));
    s_Caller[0] = 0xE8;
    std::memcpy(s_Caller + 1, &s_Rel, sizeof(s_Rel));
    s_Caller[5] = 0xC3;

    DWORD s_Previous = 0;
    REQUIRE(VirtualProtect(s_Buffer.get(), 4096, PAGE_EXECUTE_READ, &s_Previous));
    REQUIRE(FlushInstructionCache(GetCurrentProcess(), s_Buffer.get(), 4096));
    const auto s_Activate = reinterpret_cast<void* (*)(void*)>(s_Caller);

    ActorArray s_Other {}, s_Old {}, s_Live {};
    SetRuntimeId(s_Other, 40);
    SetRuntimeId(s_Old, 113);
    SetRuntimeId(s_Live, 114);

    // Nothing retired yet: every actor runs the game's code.
    CHECK(s_Activate(s_Old.data()) == s_Old.data());
    CHECK(s_Activate(s_Live.data()) == s_Live.data());

    // Listed second, behind another retired actor.
    CrashGuards::AddRetired(s_Retired, 3, s_Next, s_Other.data(), 40);
    CrashGuards::AddRetired(s_Retired, 3, s_Next, s_Old.data(), 113);
    CHECK(s_Activate(s_Old.data()) == nullptr);
    CHECK(s_Blocked.load() == 1);
    CHECK(s_Callers[0].load() == reinterpret_cast<uint64_t>(s_Caller + 5));
    CHECK(s_Activate(s_Live.data()) == s_Live.data());

    // Another actor at a retired one's address: it starts with no id, or is handed another one.
    SetRuntimeId(s_Old, -1);
    CHECK(s_Activate(s_Old.data()) == s_Old.data());
    SetRuntimeId(s_Old, 7);
    CHECK(s_Activate(s_Old.data()) == s_Old.data());
    CHECK(s_Blocked.load() == 1);

    // Deleted by the mod: no longer stopped.
    SetRuntimeId(s_Old, 113);
    CHECK(s_Activate(s_Old.data()) == nullptr);
    CrashGuards::ForgetRetired(s_Retired, 3, s_Old.data());
    CHECK(s_Activate(s_Old.data()) == s_Old.data());
    CHECK(s_Activate(s_Other.data()) == nullptr);
    CHECK(s_Blocked.load() == 3);
    CHECK(s_Callers[1].load() == reinterpret_cast<uint64_t>(s_Caller + 5));
}

TEST(CrashGuards_RetiredListKeepsTheNewestAndStaysTerminated) {
    CrashGuards::RetiredActor s_Retired[4] {};
    size_t s_Next = 0;
    std::array<int, 5> s_Actors {};
    const auto s_Listed = [&](const void* p_Actor, int64_t p_Id) {
        for (size_t i = 0; i < 3 && s_Retired[i].actor; ++i)
            if (s_Retired[i].actor == p_Actor && s_Retired[i].id == p_Id)
                return true;
        return false;
    };

    // Nothing to stop without an actor or an id.
    CrashGuards::AddRetired(s_Retired, 3, s_Next, nullptr, 5);
    CrashGuards::AddRetired(s_Retired, 3, s_Next, &s_Actors[0], -1);
    CHECK(s_Retired[0].actor == nullptr);

    for (int i = 0; i < 5; ++i)
        CrashGuards::AddRetired(s_Retired, 3, s_Next, &s_Actors[i], i);

    // The oldest are replaced; the list has no gap and its terminator is never overwritten.
    CHECK(!s_Listed(&s_Actors[1], 1));
    CHECK(s_Listed(&s_Actors[2], 2) && s_Listed(&s_Actors[3], 3) && s_Listed(&s_Actors[4], 4));
    CHECK(s_Retired[3].actor == nullptr);

    // Retired again (a later stand-in at the same address): it moves to the newest slot with its
    // new id, so the next retirement doesn't push it out.
    CrashGuards::AddRetired(s_Retired, 3, s_Next, &s_Actors[2], 20);
    CrashGuards::AddRetired(s_Retired, 3, s_Next, &s_Actors[0], 0);
    CHECK(s_Listed(&s_Actors[2], 20));
    CHECK(!s_Listed(&s_Actors[2], 2));
    CHECK(s_Listed(&s_Actors[0], 0));
    CHECK(s_Retired[3].actor == nullptr);
}

TEST(CrashGuards_NpcCandidateRejectsAnUnverifiedContinuation) {
    auto s_Code = PlayerNpcLookup();
    std::atomic<uint32_t> s_Skipped { 0 };
    CHECK(CrashGuards::BuildNpcCandidateGuard(std::span(s_Code).first(c_Lookup + 21), s_Skipped).empty());
    s_Code[2] = 0xB7; // the loop head zero-extends the candidate ID instead
    CHECK(CrashGuards::BuildNpcCandidateGuard(s_Code, s_Skipped).empty());
    s_Code = PlayerNpcLookup();
    s_Code[c_Lookup + 18] = 100; // target lies outside the executable section
    CHECK(CrashGuards::BuildNpcCandidateGuard(s_Code, s_Skipped).empty());
    s_Code = PlayerNpcLookup();
    s_Code[c_NextCandidate + 12] = 4; // the target advances by a different entry size
    CHECK(CrashGuards::BuildNpcCandidateGuard(s_Code, s_Skipped).empty());
    s_Code = PlayerNpcLookup();
    s_Code.back() = 0; // the loop branches somewhere other than the lookup's loop head
    CHECK(CrashGuards::BuildNpcCandidateGuard(s_Code, s_Skipped).empty());
}

// A stand-in deleted after the scene clear is freed, and a real NPC may get its address next: the
// guards must stop treating that address as the stand-in. The stubs read the list up to its first
// null on other threads, so the entry is marked, never cleared, and the rest still match.
TEST(CrashGuards_ForgottenStandInNoLongerMatchesAndTheListStaysTerminated) {
    std::atomic<void*> s_Guarded[4] {};
    std::array<int, 3> s_Actors {};
    s_Guarded[0] = &s_Actors[0];
    s_Guarded[1] = &s_Actors[1];
    s_Guarded[2] = &s_Actors[2];

    CrashGuards::ForgetGuarded(s_Guarded, 3, &s_Actors[1]);

    CHECK(s_Guarded[0] == &s_Actors[0]);
    CHECK(s_Guarded[1] != &s_Actors[1]);
    CHECK(s_Guarded[1] != nullptr);
    CHECK(s_Guarded[2] == &s_Actors[2]);
    CHECK(s_Guarded[3] == nullptr);

    // Nothing to forget: unchanged.
    CrashGuards::ForgetGuarded(s_Guarded, 3, nullptr);
    CHECK(s_Guarded[0] == &s_Actors[0] && s_Guarded[2] == &s_Actors[2]);
}
