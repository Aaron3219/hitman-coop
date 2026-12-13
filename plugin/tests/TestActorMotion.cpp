#include "ActorMotionCode.h"
#include "TestFramework.h"

#include <cstdint>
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
