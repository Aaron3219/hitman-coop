#include "CrashGuardCode.h"
#include "TestFramework.h"

#include <Windows.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <memory>
#include <span>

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

TEST(CrashGuards_ForgottenActorLeavesAGuardListWithoutAGap) {
    std::atomic<void*> s_List[4] {};
    std::array<int, 3> s_Actors {};

    for (size_t i = 0; i < 3; ++i)
        s_List[i] = &s_Actors[i];

    CrashGuards::ForgetIn(s_List, 3, &s_Actors[1]);
    // Readers stop at the first null: the forgotten one is replaced, never cleared.
    CHECK(s_List[0] == &s_Actors[0] && s_List[2] == &s_Actors[2]);
    CHECK(s_List[1] != nullptr && s_List[1] != &s_Actors[1]);
    CHECK(s_List[3] == nullptr);
}

namespace {
    // The decal processor's type-2 command ("drop the decals of render node idx"), as 3.300.0 has it
    // (+0x13009e1): rbx is the node, null for a freed one. A test entry sets the registers up the
    // way the game does (rbx node, rsi processor) and the native "next command" (inc ebp; add
    // rdi,140h) returns 1. Past the patched bytes, the call that follows is replaced by returning
    // (rcx << 16) | rdx, so the test sees both what the call would get and the node's decal count.
    constexpr size_t c_DecalSite = 12;
    constexpr size_t c_DecalResume = c_DecalSite + CrashGuards::c_DecalNodePatchLength;
    constexpr size_t c_DecalNext = 48;

    std::array<uint8_t, 80> DecalProcessor() {
        std::array<uint8_t, 80> s_Code {};
        // push rbp; push rdi; push rbx; push rsi; mov rbx,rcx; mov esi,5A5Ah
        constexpr uint8_t c_Entry[] = { 0x55, 0x57, 0x53, 0x56, 0x48, 0x89, 0xCB, 0xBE, 0x5A, 0x5A, 0, 0 };
        static_assert(sizeof(c_Entry) == c_DecalSite);
        // movzx edx,word ptr [rbx+62h]; test dx,dx; je next; mov rcx,rsi
        constexpr uint8_t c_Read[] = { 0x0F, 0xB7, 0x53, 0x62, 0x66, 0x85, 0xD2, 0x0F, 0x84,
            c_DecalNext - (c_DecalSite + 13), 0, 0, 0, 0x48, 0x8B, 0xCE };
        static_assert(sizeof(c_Read) == CrashGuards::c_DecalNodePatchLength);
        // mov rax,rcx; shl rax,16; or rax,rdx; pop rsi; pop rbx; pop rdi; pop rbp; ret
        constexpr uint8_t c_Call[] = { 0x48, 0x89, 0xC8, 0x48, 0xC1, 0xE0, 0x10, 0x48, 0x09, 0xD0, 0x5E, 0x5B, 0x5F, 0x5D, 0xC3 };
        // inc ebp; add rdi,140h; mov eax,1; pop rsi; pop rbx; pop rdi; pop rbp; ret
        constexpr uint8_t c_Next[] = { 0xFF, 0xC5, 0x48, 0x81, 0xC7, 0x40, 0x01, 0, 0, 0xB8, 1, 0, 0, 0, 0x5E, 0x5B, 0x5F, 0x5D, 0xC3 };
        static_assert(c_DecalResume + sizeof(c_Call) <= c_DecalNext && c_DecalNext + sizeof(c_Next) <= 80);
        std::ranges::copy(c_Entry, s_Code.begin());
        std::ranges::copy(c_Read, s_Code.begin() + c_DecalSite);
        std::ranges::copy(c_Call, s_Code.begin() + c_DecalResume);
        std::ranges::copy(c_Next, s_Code.begin() + c_DecalNext);
        return s_Code;
    }

    std::span<const uint8_t> DecalSite(const std::array<uint8_t, 80>& p_Code) { return std::span(p_Code).subspan(c_DecalSite); }
}

TEST(CrashGuards_DecalDropForAFreedRenderNodeGoesToTheNextCommand) {
    // RC-E: a stand-in that outlived the scene clear asked for the decals of a render node the clear
    // had freed to be dropped; the processor read the null node (+0x13009e1 reading 0x62, 3.300.0).
    const auto s_Free = [](uint8_t* p_Code) { VirtualFree(p_Code, 0, MEM_RELEASE); };
    const std::unique_ptr<uint8_t, decltype(s_Free)> s_Buffer(
        static_cast<uint8_t*>(VirtualAlloc(nullptr, 4096, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE)), s_Free);
    REQUIRE(s_Buffer);

    const auto s_Code = DecalProcessor();
    std::ranges::copy(s_Code, s_Buffer.get());
    auto* s_Site = s_Buffer.get() + c_DecalSite;
    auto* s_Stub = s_Buffer.get() + 128;
    std::atomic<uint32_t> s_Skipped { 0 };
    const auto s_Guard = CrashGuards::BuildDecalNodeGuard({ s_Site, s_Code.size() - c_DecalSite }, s_Skipped);
    REQUIRE(!s_Guard.empty());
    REQUIRE(s_Guard.size() <= 4096 - 128);
    std::ranges::copy(s_Guard, s_Stub);
    constexpr uint8_t c_Jump[] = { 0xFF, 0x25, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x90, 0x90 }; // jmp qword ptr [rip+0]
    std::ranges::copy(c_Jump, s_Site);
    std::memcpy(s_Site + 6, &s_Stub, sizeof(s_Stub));

    DWORD s_Previous = 0;
    REQUIRE(VirtualProtect(s_Buffer.get(), 4096, PAGE_EXECUTE_READ, &s_Previous));
    REQUIRE(FlushInstructionCache(GetCurrentProcess(), s_Buffer.get(), 4096));
    const auto s_Process = reinterpret_cast<uint64_t (*)(const uint8_t*)>(s_Buffer.get());
    std::array<uint8_t, 0x64> s_Node {};

    // Freed: counted and on to the next command, as the game does for a node with no decals.
    CHECK(s_Process(nullptr) == 1);
    CHECK(s_Skipped.load() == 1);
    // A live node with no decals: the game's own test still decides.
    CHECK(s_Process(s_Node.data()) == 1);
    // A live node with decals: on to the call with the processor in rcx and the count in edx.
    s_Node[0x62] = 7;
    CHECK(s_Process(s_Node.data()) == 0x5A5A0007);
    CHECK(s_Skipped.load() == 1);
}

TEST(CrashGuards_DecalNodeGuardRejectsAnUnverifiedSite) {
    std::atomic<uint32_t> s_Skipped { 0 };
    auto s_Code = DecalProcessor();
    CHECK(CrashGuards::BuildDecalNodeGuard(DecalSite(s_Code).first(CrashGuards::c_DecalNodePatchLength), s_Skipped).empty());
    s_Code[c_DecalSite + 3] = 0x60; // another field of the node
    CHECK(CrashGuards::BuildDecalNodeGuard(DecalSite(s_Code), s_Skipped).empty());
    s_Code = DecalProcessor();
    s_Code[c_DecalSite + 15] = 0xCF; // mov rcx,rdi: not the processor
    CHECK(CrashGuards::BuildDecalNodeGuard(DecalSite(s_Code), s_Skipped).empty());
    s_Code = DecalProcessor();
    s_Code[c_DecalSite + 9] += 2; // the branch skips somewhere other than the next command
    CHECK(CrashGuards::BuildDecalNodeGuard(DecalSite(s_Code), s_Skipped).empty());
    s_Code = DecalProcessor();
    s_Code[c_DecalNext + 5] = 0x48; // the next command is a different size
    CHECK(CrashGuards::BuildDecalNodeGuard(DecalSite(s_Code), s_Skipped).empty());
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
