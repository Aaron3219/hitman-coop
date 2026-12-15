#include "HeroMovement.h"
#include "TestFramework.h"

#include <array>
#include <cstdint>
#include <cstring>

namespace {
    constexpr uint32_t c_Slot = 0xAA0;
    constexpr uint32_t c_StateFlags = 0xE28; // the hero's EHeroGameState word, next to it
    constexpr size_t c_HeroSize = 0x1238;

    struct alignas(16) Fake {
        uint8_t hero[c_HeroSize] {};
        uint8_t takedown[0x100] {}; // a movement object, as the hero allocates one for each kind
        uint8_t locomotion[0x100] {};

        Fake() {
            Movement(takedown, 15);   // eMovementTakeDown
            Movement(locomotion, 36); // eMovementLocomotion
        }
        void Movement(uint8_t* p_Move, int32_t p_Type) {
            const void* s_Owner = hero;
            std::memcpy(p_Move + HeroMovement::c_OwnerAt, &s_Owner, sizeof(s_Owner));
            std::memcpy(p_Move + HeroMovement::c_TypeAt, &p_Type, sizeof(p_Type));
        }
        void Current(const void* p_Move) { std::memcpy(hero + c_Slot, &p_Move, sizeof(p_Move)); }
        void StateFlags(uint64_t p_Flags) { std::memcpy(hero + c_StateFlags, &p_Flags, sizeof(p_Flags)); }
    };

    bool Read(const void* p_From, void* p_To, size_t p_Size) {
        std::memcpy(p_To, p_From, p_Size);
        return true;
    }
}

namespace {
    using HeroMovement::LedgeAction;
    using LedgeMove = std::array<uint8_t, 0x740>;

    void SelectLedgeTarget(LedgeMove& p_Move, const void* p_Target) {
        std::memcpy(p_Move.data() + 0x50, &p_Target, sizeof(p_Target));
        p_Move[0x0D] = p_Move[0x70] = 1;
    }
}

TEST(HeroMovement_PartnerHasNoWindowOrLedgePromptOrQueuedInput) {
    int partner {};
    for (auto action : { LedgeAction::Push, LedgeAction::Pull, LedgeAction::Kick }) {
        LedgeMove move {};
        SelectLedgeTarget(move, &partner);
        move[0x6C0] = action == LedgeAction::Push ? 1 : 0xAB; // unrelated data on pull and kick
        auto expected = move;
        expected[0x0D] = expected[0x70] = 0;
        if (action == LedgeAction::Push)
            expected[0x6C0] = 0;
        HeroMovement::SuppressPartnerAction(move.data(), &partner, action);
        CHECK(move == expected);
    }
}

TEST(HeroMovement_PushRechecksTheTargetWhenConsumingInput) {
    int partner {}, npc {};
    LedgeMove move {};
    SelectLedgeTarget(move, &npc);
    move[0x6C0] = 1;
    const auto original = move;
    HeroMovement::SuppressPartnerAction(move.data(), &partner, LedgeAction::Push);
    CHECK(move == original);

    SelectLedgeTarget(move, &partner);
    HeroMovement::SuppressPartnerAction(move.data(), &partner, LedgeAction::Push);
    CHECK(!move[0x6C0] && !move[0x0D]);

    SelectLedgeTarget(move, &npc);
    move[0x6C0] = 1;
    HeroMovement::SuppressPartnerAction(move.data(), &partner, LedgeAction::Push);
    CHECK(move == original);
}

TEST(HeroMovement_LedgeFilterLeavesActiveMovesAndFormerPartnersAlone) {
    int partner {}, newPartner {};
    for (auto action : { LedgeAction::Push, LedgeAction::Pull, LedgeAction::Kick }) {
        LedgeMove move {};
        SelectLedgeTarget(move, &partner);
        move[0x6C0] = 1;
        auto expected = move;
        HeroMovement::SuppressPartnerAction(move.data(), nullptr, action);
        CHECK(move == expected);
        HeroMovement::SuppressPartnerAction(move.data(), &newPartner, action);
        CHECK(move == expected);
        move[0x0C] = expected[0x0C] = 1;
        HeroMovement::SuppressPartnerAction(move.data(), &partner, action);
        CHECK(move == expected);
    }
}

// The cause of no takedown ever being seen: the mask was read from the hero's state flags, whose
// bit 15 means "fired last frame" and bit 35 "surrendering". It is the current movement's type.
TEST(HeroMovement_TheMaskIsTheCurrentMovementsTypeNotTheStateFlags) {
    Fake f;
    f.StateFlags((uint64_t { 1 } << 41) | (uint64_t { 1 } << 35)); // eHGS_MvTakedown, eHGS_MvSurrendering
    f.Current(f.takedown);
    CHECK(HeroMovement::Mask(f.hero, c_Slot, Read) == uint64_t { 1 } << 15);

    f.StateFlags(uint64_t { 1 } << 15); // "fired last frame": not a takedown
    f.Current(f.locomotion);
    CHECK(HeroMovement::Mask(f.hero, c_Slot, Read) == uint64_t { 1 } << 36);
}

// Every kind of movement object exists for the whole mission and keeps its last victim: only the
// current one may name a victim, or a finished takedown's NPC starts a pair later on.
TEST(HeroMovement_OnlyTheCurrentMovementCounts) {
    Fake f;
    f.Current(f.locomotion);
    CHECK(HeroMovement::Current(f.hero, c_Slot, Read) == f.locomotion);
    CHECK(HeroMovement::Current(f.hero, c_Slot, Read) != f.takedown);
    CHECK(HeroMovement::IsCurrent(f.hero, c_Slot, f.locomotion, Read));
    CHECK(!HeroMovement::IsCurrent(f.hero, c_Slot, f.takedown, Read));
}

TEST(HeroMovement_NothingWithoutAMovementOfThisHero) {
    Fake f;
    CHECK(HeroMovement::Mask(f.hero, c_Slot, Read) == 0); // none current

    Fake g;
    f.Current(g.takedown); // another character's movement
    CHECK(HeroMovement::Mask(f.hero, c_Slot, Read) == 0);

    f.Current(f.takedown);
    CHECK(HeroMovement::Mask(f.hero, 0, Read) == 0); // the slot wasn't found
    CHECK(HeroMovement::Mask(nullptr, c_Slot, Read) == 0);
    CHECK(HeroMovement::Mask(f.hero, c_Slot, [](const void*, void*, size_t) { return false; }) == 0);

    f.Movement(f.takedown, 64);
    CHECK(HeroMovement::Mask(f.hero, c_Slot, Read) == 0);
    f.Movement(f.takedown, -1);
    CHECK(HeroMovement::Mask(f.hero, c_Slot, Read) == 0);
}

// ZHeroVictimMovementConditionEntity: mov r9,[rax+slot]; cmp edx,0Ah; je; test r9,r9.
TEST(HeroMovement_TheSlotComesFromTheGamesOwnVictimCheck) {
    uint8_t s_Code[] = { 0x4C, 0x8B, 0x88, 0xA0, 0x0A, 0x00, 0x00, 0x83, 0xFA, 0x0A, 0x74, 0x51, 0x4D, 0x85, 0xC9 };
    CHECK(HeroMovement::SlotFromCode(s_Code, c_HeroSize) == 0xAA0);

    s_Code[3] = 0xA3; // not pointer-aligned
    CHECK(HeroMovement::SlotFromCode(s_Code, c_HeroSize) == 0);
    s_Code[3] = 0xA0;
    s_Code[4] = 0x7A; // past the hero
    CHECK(HeroMovement::SlotFromCode(s_Code, c_HeroSize) == 0);
}
