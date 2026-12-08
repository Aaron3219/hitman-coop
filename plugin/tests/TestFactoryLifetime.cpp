#include "FactoryLifetime.h"
#include "TestFramework.h"

#include <string>
#include <vector>

// The game's scene clear reads a left-over instance's type data from its template, so a template
// may only go once nothing built from it is alive, however many scenes have come and gone.
TEST(FactoryLifetime_RefusesReleaseWhileAnInstanceLives) {
    FactoryLifetime::Ledger s_Ledger;
    CHECK(s_Ledger.CanRelease());

    s_Ledger.Built();
    s_Ledger.Built();
    CHECK(!s_Ledger.CanRelease());

    s_Ledger.Deleted();
    CHECK(!s_Ledger.CanRelease());
    CHECK(s_Ledger.Live() == 1);

    s_Ledger.Deleted();
    CHECK(s_Ledger.CanRelease());

    // A stray delete once all are gone does not go below zero, so the next instance still counts.
    s_Ledger.Deleted();
    s_Ledger.Built();
    CHECK(!s_Ledger.CanRelease());
}

TEST(FactoryLifetime_ReleasesOnlyAfterTheHelpersAreDeleted) {
    FactoryLifetime::Ledger s_Ledger;
    s_Ledger.Built();
    s_Ledger.Built();
    std::vector<std::string> s_Calls;

    const auto s_Result = FactoryLifetime::DeleteThenRelease(
        s_Ledger,
        [&] {
            s_Calls.push_back("delete");
            s_Ledger.Deleted();
            s_Ledger.Deleted();
            return 2;
        },
        [&] { s_Calls.push_back("release"); });

    CHECK(s_Calls == (std::vector<std::string> { "delete", "release" }));
    CHECK(s_Result.deleted == 2);
    CHECK(s_Result.alive == 0);
    CHECK(s_Result.released);
}

// A helper that was only switched off and forgotten is still in the scene: its template stays
// (a leak the unmount check may trip on, never a use-after-free).
TEST(FactoryLifetime_KeepsTheTemplatesWhileAForgottenHelperLives) {
    FactoryLifetime::Ledger s_Ledger;
    s_Ledger.Built();
    s_Ledger.Built();
    bool s_Released = false;

    const auto s_Result = FactoryLifetime::DeleteThenRelease(
        s_Ledger,
        [&] {
            s_Ledger.Deleted();
            return 1;
        },
        [&] { s_Released = true; });

    CHECK(!s_Released);
    CHECK(!s_Result.released);
    CHECK(s_Result.alive == 1);
}

// Templates loaded but never used (the spawn failed) go at the same clear.
TEST(FactoryLifetime_ReleasesUnusedTemplatesAtOnce) {
    FactoryLifetime::Ledger s_Ledger;
    bool s_Released = false;

    const auto s_Result = FactoryLifetime::DeleteThenRelease(s_Ledger, [] { return 0; }, [&] { s_Released = true; });

    CHECK(s_Released);
    CHECK(s_Result.released);
}
