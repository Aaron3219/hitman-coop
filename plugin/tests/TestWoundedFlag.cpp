#include "WoundedFlag.h"
#include "TestFramework.h"

#include <cstdint>
#include <cstring>

namespace {
    // The game's wounded-actor query (ZActorControlQueryCameraNearestWoundedActor's filter):
    // mov rax,[rax+10B8h]; test rax,rax; jz; mov rax,[rax+50h]; cmp byte [rax+104h],0; jz.
    constexpr uint8_t c_Code[] = { 0x48, 0x8B, 0x80, 0xB8, 0x10, 0x00, 0x00, 0x48, 0x85, 0xC0, 0x74, 0x20,
        0x48, 0x8B, 0x40, 0x50, 0x80, 0xB8, 0x04, 0x01, 0x00, 0x00, 0x00, 0x74 };

    struct alignas(16) Fake {
        uint8_t actor[0x1200] {};
        uint8_t animated[0x100] {};
        uint8_t state[0x200] {};

        Fake() {
            Link(actor + 0x10B8, animated);
            Link(animated + 0x50, state);
        }
        static void Link(uint8_t* p_At, const void* p_To) { std::memcpy(p_At, &p_To, sizeof(p_To)); }
    };

    bool Read(const void* p_From, void* p_To, size_t p_Size) {
        std::memcpy(p_To, p_From, p_Size);
        return true;
    }
}

TEST(WoundedFlag_TheFieldsComeFromTheGamesOwnQuery) {
    const auto s_Fields = WoundedFlag::FromCode(c_Code);
    CHECK(s_Fields.animated == 0x10B8 && s_Fields.state == 0x50 && s_Fields.flag == 0x104);

    uint8_t s_Odd[sizeof(c_Code)];
    std::memcpy(s_Odd, c_Code, sizeof(c_Code));
    s_Odd[3] = 0xB9; // not pointer-aligned
    CHECK(!WoundedFlag::FromCode(s_Odd));
    std::memcpy(s_Odd, c_Code, sizeof(c_Code));
    s_Odd[15] = 0xF8; // a disp8 is signed: -8, not +0xF8
    CHECK(!WoundedFlag::FromCode(s_Odd));
}

// A fist fight leaves the NPC dazed on the ground: the game's coup de grace takes it while this
// flag is set (it isn't pacified yet). The pair holds it for that finish.
TEST(WoundedFlag_ReadsTheFlagTheCoupDeGraceTests) {
    const auto s_Fields = WoundedFlag::FromCode(c_Code);
    Fake f;
    CHECK(!WoundedFlag::IsSet(f.actor, s_Fields, Read));
    f.state[0x104] = 1;
    CHECK(WoundedFlag::IsSet(f.actor, s_Fields, Read));

    Fake::Link(f.animated + 0x50, nullptr); // the game doesn't check this one: we do
    CHECK(!WoundedFlag::IsSet(f.actor, s_Fields, Read));
    CHECK(!WoundedFlag::IsSet(nullptr, s_Fields, Read));
    CHECK(!WoundedFlag::IsSet(f.actor, WoundedFlag::Fields {}, Read));
    CHECK(!WoundedFlag::IsSet(f.actor, s_Fields, [](const void*, void*, size_t) { return false; }));
}
