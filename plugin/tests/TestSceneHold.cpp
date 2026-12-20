#include "SceneHold.h"
#include "TestFramework.h"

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
