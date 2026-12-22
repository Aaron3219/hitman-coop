#include "TestFramework.h"
#include "coop/NpcPolicy.h"

using namespace coop::npcs;

// The NPC policy's ranks (docs/sync-design.md, 4.8), one at a time, each against the ones below it.

namespace {
const OwnerConfig c_Cfg {};

// The client standing next to the NPC, the host far away: proximity alone hands it to the client.
OwnerInputs NearClient() {
    OwnerInputs in;
    in.toHost = 100.f;
    in.toClient = 5.f;
    return in;
}
}

TEST(NpcPolicy_ADeadOrKnockedOutNpcIsNotDecided) {
    OwnerInputs in = NearClient();
    in.aliveAndConscious = false;
    const auto d = ChooseNpcOwner(in, c_Cfg);
    CHECK(d.owner == c_Host && d.reason == Reason::NotDecided);
}

TEST(NpcPolicy_ContactWinsOverEverything) {
    OwnerInputs in = NearClient();
    in.hostContact = true;
    in.chasingClient = true;
    in.story = c_Client;
    in.busy = in.held = true;
    const auto d = ChooseNpcOwner(in, c_Cfg);
    CHECK(d.owner == c_Host && d.reason == Reason::Contact);
}

TEST(NpcPolicy_AChaseOfTheClientWinsOverTheStory) {
    OwnerInputs in;
    in.toHost = 1.f;
    in.toClient = 100.f;
    in.chasingClient = true;
    in.story = c_Host;
    const auto d = ChooseNpcOwner(in, c_Cfg);
    CHECK(d.owner == c_Client && d.reason == Reason::Chase);
}

TEST(NpcPolicy_TheStoryWinsOverBusyHoldAndDistance) {
    OwnerInputs in;
    in.toHost = 1.f;
    in.toClient = 100.f;
    in.busy = in.held = true;
    in.story = c_Client;
    auto d = ChooseNpcOwner(in, c_Cfg);
    CHECK(d.owner == c_Client && d.reason == Reason::Story);

    // A story that keeps it where it is (both games run the scene): it stays, and nothing below decides.
    OwnerInputs same = NearClient();
    same.current = c_Host;
    same.story = c_Host;
    d = ChooseNpcOwner(same, c_Cfg);
    CHECK(d.owner == c_Host && d.reason == Reason::Story);
}

TEST(NpcPolicy_ABusyNpcStaysWhereItIs) {
    OwnerInputs in = NearClient();
    in.busy = true;
    const auto d = ChooseNpcOwner(in, c_Cfg);
    CHECK(d.owner == c_Host && d.reason == Reason::Busy);
}

TEST(NpcPolicy_AnNpcThatJustChangedHandsStays) {
    OwnerInputs in = NearClient();
    in.held = true;
    const auto d = ChooseNpcOwner(in, c_Cfg);
    CHECK(d.owner == c_Host && d.reason == Reason::Hold);
}

TEST(NpcPolicy_ATalkToTargetGoesToTheNearerPlayerWithinItsRange) {
    OwnerInputs in;
    in.talkTarget = true;
    in.toHost = 6.f;
    in.toClient = 3.f;
    auto d = ChooseNpcOwner(in, c_Cfg);
    CHECK(d.owner == c_Client && d.reason == Reason::Talk);

    in.toClient = 5.f; // within the margin: it stays
    d = ChooseNpcOwner(in, c_Cfg);
    CHECK(d.owner == c_Host && d.reason == Reason::Talk);

    in.current = c_Client;
    in.toHost = 2.f;
    in.toClient = 7.f;
    d = ChooseNpcOwner(in, c_Cfg);
    CHECK(d.owner == c_Host && d.reason == Reason::Talk);
}

TEST(NpcPolicy_ATalkToTargetFarFromBothFallsToProximity) {
    OwnerInputs in = NearClient();
    in.talkTarget = true;
    in.toClient = 20.f; // past the Talk To range, within the claim range
    const auto d = ChooseNpcOwner(in, c_Cfg);
    CHECK(d.reason == Reason::Proximity && d.owner == c_Client);
}

TEST(NpcPolicy_TheHostLeadsByProximity) {
    // Near the client and far from the host: the client's.
    auto d = ChooseNpcOwner(NearClient(), c_Cfg);
    CHECK(d.owner == c_Client && d.reason == Reason::Proximity);

    // Within the host's keep range: the host's, wherever the client stands.
    OwnerInputs in = NearClient();
    in.toHost = 39.f;
    d = ChooseNpcOwner(in, c_Cfg);
    CHECK(d.owner == c_Host);

    // Not nearer the client by the margin: stays the host's.
    in.toHost = 41.f;
    in.toClient = 34.f;
    d = ChooseNpcOwner(in, c_Cfg);
    CHECK(d.owner == c_Host);

    // The client's NPC comes back past the release range, or once the host's 47 comes close.
    OwnerInputs back;
    back.current = c_Client;
    back.toHost = 100.f;
    back.toClient = 37.f;
    CHECK(ChooseNpcOwner(back, c_Cfg).owner == c_Host);
    back.toClient = 10.f;
    back.toHost = 31.f;
    CHECK(ChooseNpcOwner(back, c_Cfg).owner == c_Host);
    back.toHost = 33.f;
    CHECK(ChooseNpcOwner(back, c_Cfg).owner == c_Client);
}
