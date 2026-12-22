#include "SceneHold.h"
#include "SceneHoldCode.h"
#include "ActorMotionCode.h"
#include "TestFramework.h"

#include <cstring>
#include <sstream>
#include <string>

#include <utility>
#include <vector>

namespace {
    // What the "game's method" was told, in order.
    std::vector<std::pair<uintptr_t, uintptr_t>> g_Told;

    // The game passes the condition as a reference to a temporary: what is read is what it points at.
    uintptr_t Told(void*, uintptr_t p_Condition, uintptr_t p_Value, uintptr_t) {
        g_Told.emplace_back(*reinterpret_cast<const uint64_t*>(p_Condition), p_Value);
        return 1;
    }

    // An object with a table of methods, as the game's listener has: the hook swaps one slot.
    struct Listener {
        void** table;
    };

    using Method = uintptr_t (*)(void*, uintptr_t, uintptr_t, uintptr_t);

    struct Fixture {
        void* methods[8] {};
        Listener held { methods }, other { methods };

        Fixture() {
            g_Told.clear();
            for (auto& s_Method : methods)
                s_Method = reinterpret_cast<void*>(&Told);
            REQUIRE(SceneHold::Install(&held, 5));
        }
        ~Fixture() { SceneHold::Uninstall(); }

        void Tell(Listener& p_Listener, uintptr_t p_Condition, uintptr_t p_Value) {
            // A temporary in the caller's frame, gone (and overwritten) once the call returns.
            volatile uint64_t s_Reference[4] = { p_Condition, p_Condition ^ 0xFF, 0, 0 };
            reinterpret_cast<Method>(p_Listener.table[5])(&p_Listener, reinterpret_cast<uintptr_t>(&s_Reference[0]), p_Value, 0);
            for (auto& s_Word : s_Reference)
                s_Word = 0xDEAD;
        }
    };
}

TEST(SceneHold_AHeldListenerIsNotToldAndAnotherIs) {
    Fixture f;
    SceneHold::Hold(&f.held, true);
    f.Tell(f.held, 0xA, 1);
    f.Tell(f.other, 0xA, 1);
    REQUIRE(g_Told.size() == 1);
    CHECK(g_Told[0] == std::make_pair(uintptr_t(0xA), uintptr_t(1)));
}

TEST(SceneHold_ReplayTellsItTheLatestValuePerConditionInTheOrderTheyLastChanged) {
    Fixture f;
    SceneHold::Hold(&f.held, true);
    f.Tell(f.held, 0xA, 1);
    f.Tell(f.held, 0xB, 1);
    f.Tell(f.held, 0xA, 0); // the first condition changed again, after the second
    CHECK(g_Told.empty());

    SceneHold::Call s_Kept[4];
    REQUIRE(SceneHold::Withheld(&f.held, s_Kept, 4) == 2);
    CHECK(s_Kept[0].pointed[0] == 0xB);
    CHECK(s_Kept[1].pointed[0] == 0xA);

    CHECK(SceneHold::Replay(&f.held) == 2);
    REQUIRE(g_Told.size() == 2);
    CHECK(g_Told[0] == std::make_pair(uintptr_t(0xB), uintptr_t(1)));
    CHECK(g_Told[1] == std::make_pair(uintptr_t(0xA), uintptr_t(0)));
}

TEST(SceneHold_AfterReplayItIsToldAgainAndNothingIsKept) {
    Fixture f;
    SceneHold::Hold(&f.held, true);
    f.Tell(f.held, 0xA, 1);
    CHECK(SceneHold::Replay(&f.held) == 1);
    CHECK(SceneHold::Replay(&f.held) == -1); // no longer held
    f.Tell(f.held, 0xA, 0);
    REQUIRE(g_Told.size() == 2);
    CHECK(g_Told[1] == std::make_pair(uintptr_t(0xA), uintptr_t(0)));
}

TEST(SceneHold_LettingGoWithoutReplayForgetsWhatWasKept) {
    Fixture f;
    SceneHold::Hold(&f.held, true);
    f.Tell(f.held, 0xA, 1);
    SceneHold::Hold(&f.held, false);
    SceneHold::Hold(&f.held, true);
    SceneHold::Call s_Kept[4];
    CHECK(SceneHold::Withheld(&f.held, s_Kept, 4) == 0);
    CHECK(SceneHold::Replay(&f.held) == 0);
    CHECK(g_Told.empty());
}

TEST(SceneHold_AnArgumentThatIsNoAddressIsKeptAndReplayedAsItIs) {
    Fixture f;
    g_Told.clear();
    f.methods[5] = nullptr; // rebuilt below: this listener's method takes the bare value
    SceneHold::Uninstall();
    static std::vector<uintptr_t> s_Bare;
    s_Bare.clear();
    for (auto& s_Method : f.methods)
        s_Method = reinterpret_cast<void*>(+[](void*, uintptr_t p_A, uintptr_t, uintptr_t) -> uintptr_t {
            s_Bare.push_back(p_A);
            return 1;
        });
    REQUIRE(SceneHold::Install(&f.held, 5));
    SceneHold::Hold(&f.held, true);
    reinterpret_cast<Method>(f.held.table[5])(&f.held, 0x10, 1, 0); // not a readable address
    CHECK(s_Bare.empty());
    CHECK(SceneHold::Replay(&f.held) == 1);
    REQUIRE(s_Bare.size() == 1);
    CHECK(s_Bare[0] == 0x10);
}

namespace {
    // ZDramaController's listener method, the first 48 bytes in 3.300.1 (+0x40f8f0).
    std::vector<uint8_t> ControllerListener3001() {
        std::vector<uint8_t> s_Out;
        std::istringstream s_In("48 8B 42 08 48 3B 41 30 75 0D 48 83 C1 E8 44 88 41 61 E9 B9 FD FF FF 48 3B 41 40 75 0D 48 83 C1 E8 "
                                "44 88 41 60 E9 A6 FD FF FF C3 CC CC CC CC CC");
        std::string s_Token;
        while (s_In >> s_Token)
            s_Out.push_back(static_cast<uint8_t>(std::stoul(s_Token, nullptr, 16)));
        return s_Out;
    }
}

// The hold is installed from the game's own code: the pattern finds the controller's method,
// confirming the offsets it compares and writes, whatever the distance of its two jumps.
TEST(SceneHold_ThePatternFindsTheControllersMethodAndRejectsAnotherLayout) {
    const auto s_Code = ControllerListener3001();
    CHECK(ActorMotionCode::MatchesAt(s_Code, SceneHoldCode::c_ControllerListenerPattern));
    auto s_OtherJump = s_Code;
    s_OtherJump[19] = 0x10;
    CHECK(ActorMotionCode::MatchesAt(s_OtherJump, SceneHoldCode::c_ControllerListenerPattern));
    auto s_OtherCondition = s_Code;
    s_OtherCondition[7] = 0x38; // cmp rax,[rcx+0x38]
    CHECK(!ActorMotionCode::MatchesAt(s_OtherCondition, SceneHoldCode::c_ControllerListenerPattern));
    auto s_OtherFlag = s_Code;
    s_OtherFlag[17] = 0x62; // mov [rcx+0x62],r8b
    CHECK(!ActorMotionCode::MatchesAt(s_OtherFlag, SceneHoldCode::c_ControllerListenerPattern));
}

// The table entry to swap is the one 8-byte entry holding the method's address.
TEST(SceneHold_TheTableEntryIsFoundWhereTheMethodsAddressIs) {
    std::vector<uint8_t> s_Section(64, 0x5A);
    const uint64_t s_Method = 0x14040F8F0ull;
    std::memcpy(s_Section.data() + 40, &s_Method, sizeof(s_Method));
    std::memcpy(s_Section.data() + 13, &s_Method, sizeof(s_Method)); // not on an entry's boundary
    const auto s_Found = SceneHoldCode::FindPointers(s_Section, s_Method);
    REQUIRE(s_Found.size() == 1);
    CHECK(s_Found[0] == 40);
}

// Holding everything from a mission's load: every listener is held from its first call, without
// being named; letting one go replays what it missed and leaves it free; letting all go frees the
// rest. A scene change frees everything but keeps the mode, which is set before a load.
TEST(SceneHold_HoldingEverythingHoldsEachListenerUntilItIsLetGo) {
    Fixture f;
    REQUIRE(SceneHold::InstallScenes(&f.methods[5])); // as found at startup: kept across scene changes
    SceneHold::HoldAll(true);
    f.Tell(f.held, 0xA, 1);
    f.Tell(f.other, 0xB, 1);
    CHECK(g_Told.empty());
    CHECK(SceneHold::Counts().held == 2);

    CHECK(SceneHold::Replay(&f.held) == 1);
    REQUIRE(g_Told.size() == 1);
    CHECK(g_Told[0] == std::make_pair(uintptr_t(0xA), uintptr_t(1)));
    f.Tell(f.held, 0xA, 0); // let go: told from now on
    CHECK(g_Told.size() == 2);

    CHECK(SceneHold::ReplayAll() == 1);
    CHECK(g_Told.size() == 3);
    CHECK(SceneHold::Counts().held == 0);

    SceneHold::ClearScene();
    CHECK(SceneHold::HoldingAll());
    f.Tell(f.held, 0xC, 1); // the old scene's teardown: let through
    CHECK(g_Told.size() == 4);
    SceneHold::SceneDeleted();
    f.Tell(f.held, 0xD, 1); // the next scene: held again
    CHECK(g_Told.size() == 4);
    SceneHold::HoldAll(false);
    CHECK(SceneHold::ReplayAll() == 1);
    CHECK(g_Told.size() == 5);
}

// What a teardown tells is let through and nothing of it is kept, so nothing of the old scene is
// replayed into the next one.
TEST(SceneHold_NothingTheTeardownTellsIsKept) {
    Fixture f;
    REQUIRE(SceneHold::InstallScenes(&f.methods[5]));
    SceneHold::HoldAll(true);
    f.Tell(f.held, 0xA, 1);
    SceneHold::ClearScene();
    f.Tell(f.other, 0xB, 0);
    CHECK(SceneHold::Counts().held == 0);
    SceneHold::SceneDeleted();
    CHECK(SceneHold::ReplayAll() == 0);
    CHECK((g_Told == std::vector<std::pair<uintptr_t, uintptr_t>> { { 0xB, 0 } }));
}

// As installed at startup, without the probe: a call goes straight through when nothing is held,
// and nothing is recorded.
TEST(SceneHold_AtStartupACallGoesStraightThroughAndIsNotRecorded) {
    Fixture f;
    SceneHold::Uninstall();
    REQUIRE(SceneHold::InstallScenes(&f.methods[5]));
    f.Tell(f.held, 0xA, 1);
    REQUIRE(g_Told.size() == 1);
    SceneHold::Call s_Recent[4];
    CHECK(SceneHold::Recent(s_Recent, 4) == 0);
    CHECK(SceneHold::Counts().held == 0);
}

// With the controllers' entry in, the probe cannot move the hook to another entry: one entry for
// the session, so a call inside the hook always reaches the method of the entry it came through.
TEST(SceneHold_WithTheControllersEntryInNoOtherEntryIsHooked) {
    Fixture f;
    REQUIRE(SceneHold::InstallScenes(&f.methods[5]));
    void* s_OtherMethods[8] {};
    for (auto& s_Method : s_OtherMethods)
        s_Method = reinterpret_cast<void*>(&Told);
    Listener s_OtherClass { s_OtherMethods };
    CHECK(!SceneHold::Install(&s_OtherClass, 6));
    CHECK(s_OtherMethods[6] == reinterpret_cast<void*>(&Told));
    SceneHold::Hold(&f.held, true);
    f.Tell(f.held, 0xA, 1);
    CHECK(g_Told.empty()); // still hooked
}

// While holding everything, a listener let go without a replay stays free.
TEST(SceneHold_ALetGoListenerStaysFreeWhileHoldingEverything) {
    Fixture f;
    REQUIRE(SceneHold::InstallScenes(&f.methods[5]));
    SceneHold::HoldAll(true);
    f.Tell(f.held, 0xA, 1);
    CHECK(g_Told.empty());
    SceneHold::Hold(&f.held, false);
    f.Tell(f.held, 0xB, 1);
    REQUIRE(g_Told.size() == 1);
    CHECK(g_Told[0] == std::make_pair(uintptr_t(0xB), uintptr_t(1)));
}

// A held listener whose object is gone (its table no longer the hooked one) is let go without a call.
TEST(SceneHold_AListenerThatIsNoLongerOfTheClassIsLetGoWithoutACall) {
    Fixture f;
    SceneHold::Hold(&f.held, true);
    f.Tell(f.held, 0xA, 1);
    void* s_Elsewhere[8] {};
    f.held.table = s_Elsewhere; // its memory now holds another object
    CHECK(SceneHold::Replay(&f.held) == 0);
    CHECK(g_Told.empty());
    CHECK(SceneHold::Counts().held == 0);
}

// Holding everything only works with the controllers' entry in, and Uninstall ends it.
TEST(SceneHold_HoldingEverythingNeedsTheControllersEntryAndEndsWithUninstall) {
    Fixture f; // hooked by hand, as the probe does
    SceneHold::HoldAll(true);
    CHECK(!SceneHold::HoldingAll());
    REQUIRE(SceneHold::InstallScenes(&f.methods[5]));
    SceneHold::HoldAll(true);
    CHECK(SceneHold::HoldingAll());
    SceneHold::Uninstall();
    CHECK(!SceneHold::HoldingAll());
}

// Two entries holding the method: the startup install would not know which to take.
TEST(SceneHold_TwoEntriesHoldingTheMethodAreBothFound) {
    std::vector<uint8_t> s_Section(32, 0);
    const uint64_t s_Method = 0x14040F8F0ull;
    std::memcpy(s_Section.data() + 8, &s_Method, sizeof(s_Method));
    std::memcpy(s_Section.data() + 24, &s_Method, sizeof(s_Method));
    CHECK(SceneHoldCode::FindPointers(s_Section, s_Method).size() == 2);
}
