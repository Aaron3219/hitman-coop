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
