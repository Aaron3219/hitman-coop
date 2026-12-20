#include "ActorMotionCode.h"
#include "TestFramework.h"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <sstream>
#include <string>
#include <vector>

namespace {
    // ZAnimatedActor's rotation setter as the game has it, from its first byte past the load of the
    // owning actor (+0xc8): 3.300.1 (+0x3bc920) and 3.300.0 (+0x3606d0). They differ only in the
    // rip-relative constant at bytes 13..16.
    const char* const c_Setter3001 =
        "48 89 5C 24 08 57 48 83 EC 60 0F 28 05 5F 12 99 01 0F 57 C9 0F 11 89 80 01 00 00 48 8B D9 0F 11 81 70 01 00 00 "
        "0F 11 89 40 01 00 00 0F 11 89 50 01 00 00 0F 10 02 0F 11 81 90 01 00 00 0F 10 42 10 0F 11 81 A0 01 00 00 "
        "0F 10 42 20 0F 11 81 B0 01 00 00 0F 10 02 0F 11 81 D0 01 00 00 0F 10 42 10 0F 11 81 E0 01 00 00 0F 10 42 20 "
        "0F 11 81 F0 01 00 00 0F 10 81 D0 01 00 00 0F 10 89 E0 01 00 00 0F 11 81 10 02 00 00 0F 10 81 F0 01 00 00 "
        "0F 11 89 20 02 00 00 0F 10 89 00 02 00 00 0F 11 81 30 02 00 00 0F 11 89 40 02 00 00 48 8B 89 C8 00 00 00";
    const char* const c_Setter3000 =
        "48 89 5C 24 08 57 48 83 EC 60 0F 28 05 9F D4 9E 01 0F 57 C9 0F 11 89 80 01 00 00 48 8B D9 0F 11 81 70 01 00 00 "
        "0F 11 89 40 01 00 00 0F 11 89 50 01 00 00 0F 10 02 0F 11 81 90 01 00 00 0F 10 42 10 0F 11 81 A0 01 00 00 "
        "0F 10 42 20 0F 11 81 B0 01 00 00 0F 10 02 0F 11 81 D0 01 00 00 0F 10 42 10 0F 11 81 E0 01 00 00 0F 10 42 20 "
        "0F 11 81 F0 01 00 00 0F 10 81 D0 01 00 00 0F 10 89 E0 01 00 00 0F 11 81 10 02 00 00 0F 10 81 F0 01 00 00 "
        "0F 11 89 20 02 00 00 0F 10 89 00 02 00 00 0F 11 81 30 02 00 00 0F 11 89 40 02 00 00 48 8B 89 C8 00 00 00";

    // UpdateCurrentOrder's first 50 bytes in 3.300.1 (+0x3b72b0).
    const char* const c_UpdateOrder3001 =
        "40 53 48 83 EC 30 48 8B D9 0F 29 74 24 20 48 8B 49 68 0F 28 F1 48 85 C9 74 51 48 8B 01 FF 50 28 48 8B 4B 68 0F 28 CE 48 8B 01 "
        "FF 50 08 84 C0 74 3A 48";

    // ClearQueuedOrders' and StopCurrentOrder's first 40 bytes in 3.300.1 (+0x3b5830, +0x3b5920).
    const char* const c_ClearQueued3001 =
        "40 55 48 83 EC 20 83 B9 B0 00 00 00 00 48 8B E9 0F 86 CF 00 00 00 48 89 5C 24 30 48 8D 99 98 00 00 00 48 89 74 24 38 4C";
    const char* const c_StopCurrent3001 =
        "48 83 EC 28 48 89 5C 24 30 48 8B D9 48 8B 49 68 48 85 C9 0F 84 D0 00 00 00 83 BB B0 00 00 00 00 48 89 7C 24 20 75 04 33";

    std::vector<uint8_t> Bytes(const char* p_Hex) {
        std::vector<uint8_t> s_Out;
        std::istringstream s_In(p_Hex);
        std::string s_Token;
        while (s_In >> s_Token)
            s_Out.push_back(static_cast<uint8_t>(std::stoul(s_Token, nullptr, 16)));
        return s_Out;
    }

    // Replaces the 32-bit displacement of the store that writes p_From with p_To (the layout moved).
    std::vector<uint8_t> Moved(std::vector<uint8_t> p_Code, uint32_t p_From, uint32_t p_To) {
        for (size_t i = 0; i + 4 <= p_Code.size(); ++i) {
            const uint32_t s_Value = p_Code[i] | p_Code[i + 1] << 8 | p_Code[i + 2] << 16 | static_cast<uint32_t>(p_Code[i + 3]) << 24;
            // movups [reg+disp32], xmm: 0F 11 <modrm> <disp32>
            if (s_Value == p_From && i >= 3 && p_Code[i - 3] == 0x0F && p_Code[i - 2] == 0x11) {
                p_Code[i] = p_To & 0xFF;
                p_Code[i + 1] = (p_To >> 8) & 0xFF;
                return p_Code;
            }
        }
        return {};
    }

    struct Matrix {
        float m[16];
    };
}

TEST(ActorMotion_ThePatternFindsTheRotationSetterInBothGameBuilds) {
    const auto s_3001 = Bytes(c_Setter3001);
    const auto s_3000 = Bytes(c_Setter3000);

    CHECK(ActorMotionCode::PatternLength(ActorMotionCode::c_SetRotationPattern) == s_3001.size());
    CHECK(ActorMotionCode::MatchesAt(s_3001, ActorMotionCode::c_SetRotationPattern));
    CHECK(ActorMotionCode::MatchesAt(s_3000, ActorMotionCode::c_SetRotationPattern));
}

// The mod reads the component's owner at +0xc8 and relies on the setter writing the rotation into
// the cache the game's motion loop reads back (+0x210): a build with another layout must not match.
TEST(ActorMotion_ThePatternRejectsAnotherComponentLayout) {
    const auto s_Code = Bytes(c_Setter3001);
    const auto s_OtherCache = Moved(s_Code, 0x210, 0x218);
    const auto s_OtherRootMotion = Moved(s_Code, 0x170, 0x178);
    auto s_OtherOwner = s_Code;
    s_OtherOwner[s_OtherOwner.size() - 4] = 0xD0;

    CHECK(!s_OtherCache.empty() && !ActorMotionCode::MatchesAt(s_OtherCache, ActorMotionCode::c_SetRotationPattern));
    CHECK(!s_OtherRootMotion.empty() && !ActorMotionCode::MatchesAt(s_OtherRootMotion, ActorMotionCode::c_SetRotationPattern));
    CHECK(!ActorMotionCode::MatchesAt(s_OtherOwner, ActorMotionCode::c_SetRotationPattern));
    CHECK(!ActorMotionCode::MatchesAt(std::span(s_Code).first(s_Code.size() - 1), ActorMotionCode::c_SetRotationPattern));
}

// The cause of the stand-in facing one fixed way: placed by its spatial entity alone, the game's
// motion component keeps the rotation it had and writes it back. A placement must give the
// component the same rotation, after the spatial has the whole transform.
TEST(ActorMotion_APlacementGivesTheMotionComponentTheSameRotation) {
    static int s_Objects[2] = { 1, 2 };
    int& s_Actor = s_Objects[0];
    int& s_Component = s_Objects[1];
    std::vector<std::string> s_Order;
    const Matrix s_Wanted { { 0.f, -1.f, 0.f, 0.f, 1.f, 0.f, 0.f, 0.f, 0.f, 0.f, 1.f, 0.f, 3.f, 4.f, 5.f, 1.f } };
    const Matrix* s_World = nullptr;
    const Matrix* s_Rotation = nullptr;

    const auto s_Result = ActorMotionCode::Place(s_Wanted, &s_Actor, &s_Component, &s_Actor, true,
        [&](const Matrix& m) { s_Order.push_back("spatial"); s_World = &m; },
        [&](const Matrix& m) { s_Order.push_back("component"); s_Rotation = &m; });

    CHECK(s_Result == ActorMotionCode::Rotation::Synced);
    CHECK((s_Order == std::vector<std::string> { "spatial", "component" }));
    CHECK(s_World == &s_Wanted);
    CHECK(s_Rotation == &s_Wanted);
}

// Test channel (probe motion puppets): the readout returns the component's input, output and
// cached positions, each the translation row of its transform.
TEST(ActorMotion_ThePositionReadoutReturnsInputOutputAndCached) {
    std::vector<std::byte> s_Component(0x260, std::byte { 0 });
    const float s_In[3] { 1.f, 2.f, 3.f }, s_Out[3] { 4.f, 5.f, 6.f }, s_Cached[3] { 7.f, 8.f, 9.f };
    std::memcpy(s_Component.data() + 0x1c0, s_In, sizeof(s_In));
    std::memcpy(s_Component.data() + 0x200, s_Out, sizeof(s_Out));
    std::memcpy(s_Component.data() + 0x240, s_Cached, sizeof(s_Cached));

    float s_Rows[3][3];
    ActorMotionCode::Positions(s_Component.data(), s_Rows);
    CHECK(s_Rows[0][0] == 1.f && s_Rows[0][1] == 2.f && s_Rows[0][2] == 3.f);
    CHECK(s_Rows[1][0] == 4.f && s_Rows[1][1] == 5.f && s_Rows[1][2] == 6.f);
    CHECK(s_Rows[2][0] == 7.f && s_Rows[2][1] == 8.f && s_Rows[2][2] == 9.f);
}

// The order hold relies on the current order being at +0x68 and on the function's first 14 bytes
// being whole instructions the stub can run elsewhere: a build with another layout must not match.
TEST(ActorMotion_ThePatternFindsTheOrderUpdateAndRejectsAnotherLayout) {
    const auto s_Code = Bytes(c_UpdateOrder3001);
    CHECK(ActorMotionCode::MatchesAt(s_Code, ActorMotionCode::c_UpdateCurrentOrderPattern));
    CHECK(std::equal(ActorMotionCode::c_UpdateCurrentOrderEntry.begin(), ActorMotionCode::c_UpdateCurrentOrderEntry.end(), s_Code.begin()));

    // Another distance to the function's end is the same function.
    auto s_OtherEnd = s_Code;
    s_OtherEnd[25] = 0x60;
    CHECK(ActorMotionCode::MatchesAt(s_OtherEnd, ActorMotionCode::c_UpdateCurrentOrderPattern));

    auto s_OtherOrder = s_Code;
    s_OtherOrder[17] = 0x70; // mov rcx,[rcx+0x70]
    CHECK(!ActorMotionCode::MatchesAt(s_OtherOrder, ActorMotionCode::c_UpdateCurrentOrderPattern));
    auto s_OtherEntry = s_Code;
    s_OtherEntry[5] = 0x40; // sub rsp,0x40
    CHECK(!ActorMotionCode::MatchesAt(s_OtherEntry, ActorMotionCode::c_UpdateCurrentOrderPattern));
}

// The detour: an absolute jump of exactly the 14 entry bytes it replaces, to a stub that asks,
// then either returns or runs those 14 bytes and jumps on behind them.
TEST(ActorMotion_TheOrderHoldStubAsksThenSkipsOrResumesBehindTheEntry) {
    const auto s_Jump = ActorMotionCode::AbsoluteJump(0x1122334455667788ull);
    CHECK(s_Jump.size() == ActorMotionCode::c_UpdateCurrentOrderEntry.size());
    CHECK(s_Jump[0] == 0xFF && s_Jump[1] == 0x25 && s_Jump[2] == 0 && s_Jump[3] == 0 && s_Jump[4] == 0 && s_Jump[5] == 0);
    CHECK(s_Jump[6] == 0x88 && s_Jump[13] == 0x11);

    const auto s_Stub = ActorMotionCode::OrderHoldStub(0x0102030405060708ull, 0x1112131415161718ull);
    CHECK(s_Stub.size() == 0x43);
    uint64_t s_Skip = 0, s_Resume = 0;
    std::memcpy(&s_Skip, s_Stub.data() + 0x0D, 8);
    std::memcpy(&s_Resume, s_Stub.data() + 0x3A, 8);
    CHECK(s_Skip == 0x0102030405060708ull && s_Resume == 0x1112131415161718ull);
    // Asked through rax, with the arguments saved before and restored after.
    CHECK(s_Stub[0x0B] == 0x48 && s_Stub[0x0C] == 0xB8 && s_Stub[0x15] == 0xFF && s_Stub[0x16] == 0xD0);
    CHECK(s_Stub[0] == 0x51 && s_Stub[0x21] == 0x59);         // push rcx ... pop rcx
    CHECK(s_Stub[4] == 0x30 && s_Stub[0x20] == 0x30);         // sub rsp,0x30 ... add rsp,0x30
    CHECK(s_Stub[7] == 0x11 && s_Stub[0x19] == 0x10);         // movss to the stack ... and back
    // "Skip" leads to the lone ret at the end; otherwise the entry bytes, then the way back.
    CHECK(s_Stub[0x22] == 0x84 && s_Stub[0x23] == 0xC0 && s_Stub[0x24] == 0x75);
    CHECK(0x26 + s_Stub[0x25] == 0x42 && s_Stub[0x42] == 0xC3);
    CHECK(std::equal(ActorMotionCode::c_UpdateCurrentOrderEntry.begin(), ActorMotionCode::c_UpdateCurrentOrderEntry.end(), s_Stub.begin() + 0x26));
    CHECK(s_Stub[0x34] == 0xFF && s_Stub[0x35] == 0x25);
}

TEST(ActorMotion_WithoutAUsableComponentOnlyTheSpatialIsPlaced) {
    // Elements of one array: three objects the optimizer can't fold into one.
    static int s_Objects[3] = { 1, 2, 3 };
    int& s_Actor = s_Objects[0];
    int& s_Other = s_Objects[1];
    int& s_Component = s_Objects[2];
    const Matrix s_Wanted {};

    const auto Run = [&](const void* p_Component, const void* p_Owner, bool p_SetterKnown, int& p_Spatial, int& p_Rotation) {
        p_Spatial = p_Rotation = 0;
        return ActorMotionCode::Place(s_Wanted, &s_Actor, p_Component, p_Owner, p_SetterKnown, [&](const Matrix&) { ++p_Spatial; },
            [&](const Matrix&) { ++p_Rotation; });
    };

    int s_Spatial = 0, s_Rotation = 0;
    CHECK(Run(nullptr, nullptr, true, s_Spatial, s_Rotation) == ActorMotionCode::Rotation::NoComponent);
    CHECK(s_Spatial == 1 && s_Rotation == 0);
    CHECK(Run(&s_Component, &s_Actor, false, s_Spatial, s_Rotation) == ActorMotionCode::Rotation::NoSetter);
    CHECK(s_Spatial == 1 && s_Rotation == 0);
    // A component that isn't this actor's (torn down, or another layout): never handed to the game.
    CHECK(Run(&s_Component, &s_Other, true, s_Spatial, s_Rotation) == ActorMotionCode::Rotation::NotItsOwner);
    CHECK(s_Spatial == 1 && s_Rotation == 0);
}

// The two functions the game ends a character's movement with: found by patterns that confirm the
// queue count (+0xb0) and the current order (+0x68), whatever the distance of their first jump.
TEST(ActorMotion_ThePatternsFindTheGamesOrderEndersAndRejectAnotherLayout) {
    const auto s_Clear = Bytes(c_ClearQueued3001);
    const auto s_Stop = Bytes(c_StopCurrent3001);
    CHECK(ActorMotionCode::MatchesAt(s_Clear, ActorMotionCode::c_ClearQueuedOrdersPattern));
    CHECK(ActorMotionCode::MatchesAt(s_Stop, ActorMotionCode::c_StopCurrentOrderPattern));
    CHECK(!ActorMotionCode::MatchesAt(s_Clear, ActorMotionCode::c_StopCurrentOrderPattern));

    auto s_OtherJump = s_Clear;
    s_OtherJump[18] = 0x10;
    CHECK(ActorMotionCode::MatchesAt(s_OtherJump, ActorMotionCode::c_ClearQueuedOrdersPattern));
    auto s_OtherQueue = s_Clear;
    s_OtherQueue[8] = 0xB8; // cmp dword ptr [rcx+0xb8]
    CHECK(!ActorMotionCode::MatchesAt(s_OtherQueue, ActorMotionCode::c_ClearQueuedOrdersPattern));
    auto s_OtherOrder = s_Stop;
    s_OtherOrder[15] = 0x70; // mov rcx,[rcx+0x70]
    CHECK(!ActorMotionCode::MatchesAt(s_OtherOrder, ActorMotionCode::c_StopCurrentOrderPattern));
}

// Ending a character's movement the game's way: queued orders first, the pending byte cleared,
// then the current order; nothing is called for a character that has no order.
TEST(ActorMotion_EndingOrdersClearsTheQueueThenStopsTheCurrentOne) {
    std::vector<std::byte> s_Component(0x100, std::byte { 0 });
    std::vector<std::string> s_Calls;
    const auto Run = [&] {
        return ActorMotionCode::EndOrders(s_Component.data(), [&] { s_Calls.push_back("queue"); },
            [&] { s_Calls.push_back(s_Component[0x90] == std::byte { 0 } ? "current" : "current, pending not cleared"); });
    };

    CHECK(ActorMotionCode::CurrentOrder(s_Component.data()) == nullptr);
    CHECK(!Run());
    CHECK(s_Calls.empty());

    const void* s_Current = &s_Calls;
    std::memcpy(s_Component.data() + 0x68, &s_Current, sizeof(s_Current));
    s_Component[0x90] = std::byte { 1 };
    CHECK(ActorMotionCode::CurrentOrder(s_Component.data()) == s_Current);
    CHECK(Run());
    CHECK((s_Calls == std::vector<std::string> { "queue", "current" }));

    // Only queued orders count as well.
    std::memset(s_Component.data() + 0x68, 0, 8);
    const uint32_t s_Queued = 2;
    std::memcpy(s_Component.data() + 0xb0, &s_Queued, sizeof(s_Queued));
    s_Calls.clear();
    CHECK(Run());
    CHECK(s_Calls.size() == 2);
}

// A held order is ended once its character is no puppet any more, and only if it is still the
// order that was held: resumed, it would put the character back where it was held.
TEST(ActorMotion_AHeldOrderIsEndedOnceAtTheHandBackIfItIsStillTheHeldOne) {
    ActorMotionCode::HeldOrders s_Held;
    int s_Guard = 0, s_Other = 0, s_Walk = 0, s_Stand = 0;

    CHECK(!s_Held.Release(&s_Guard, &s_Walk)); // never held
    s_Held.Hold(&s_Guard, &s_Walk);
    s_Held.Hold(&s_Guard, &s_Walk); // held again the next frame
    CHECK(s_Held.Release(&s_Guard, &s_Walk));
    CHECK(!s_Held.Release(&s_Guard, &s_Walk)); // once only
    CHECK(s_Held.Empty());

    // The game gave it another order in the meantime: that one is left alone.
    s_Held.Hold(&s_Other, &s_Walk);
    CHECK(!s_Held.Release(&s_Other, &s_Stand));
    CHECK(s_Held.Empty());

    // Held without an order: nothing to end.
    s_Held.Hold(&s_Guard, nullptr);
    CHECK(!s_Held.Release(&s_Guard, nullptr));

    // A scene change forgets every held character.
    s_Held.Hold(&s_Guard, &s_Walk);
    s_Held.Hold(&s_Other, &s_Stand);
    s_Held.Clear();
    CHECK(s_Held.Empty());
    CHECK(!s_Held.Release(&s_Guard, &s_Walk));
}
