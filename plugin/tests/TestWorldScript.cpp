#include "ActNotice.h"
#include "MissionGraph.h"
#include "MissionPresence.h"
#include "TestFramework.h"
#include "WorldScript.h"
#include "StorySync.h"

#include <chrono>
#include <functional>
#include <set>
#include <string>
#include <thread>

using namespace WorldScript;

TEST(Script_WiringSurvivesBlueprintReleaseAndFactoryReordering) {
    struct Member {
        uint64_t entityId;
        std::string entityName;
        struct Parent { int externalSceneIndex = -1, entityIndex = -1; } logicalParent;
    };
    struct Link {
        int fromID, toID;
        std::string fromPinName, toPinName;
    };
    struct Blueprint {
        int rootEntityIndex = 0;
        std::vector<Member> subEntities;
        std::vector<Link> pinConnections, inputPinForwardings, outputPinForwardings;
    };
    MissionGraph::WiringCatalog s_Catalog;
    {
        Blueprint s_Source;
        s_Source.subEntities = { { 7, "FX_Footsteps" }, { 9, "Flag", { -1, 0 } } };
        s_Source.pinConnections = { { 0, 1, "OnCompleted", "SetTrue" }, { -1, 3, "Bad", "Bad" } };
        s_Source.inputPinForwardings = { { 0, 1, "Activate", "SetTrue" } };
        s_Source.outputPinForwardings = { { 1, 0, "OnStart", "Started" } };
        s_Catalog.Capture(123, s_Source);
    }
    const auto s_Data = s_Catalog.Find(123);
    REQUIRE(s_Data);
    REQUIRE(s_Data->pinConnections.size() == 1);
    REQUIRE(s_Data->inputPinForwardings.size() == 1);
    REQUIRE(s_Data->outputPinForwardings.size() == 1);
    REQUIRE(s_Data->subEntities.size() == 2);
    CHECK(s_Data->pinConnections.front().fromPinName == "OnCompleted");
    CHECK(s_Data->pinConnections.front().toPinName == "SetTrue");
    CHECK(s_Data->inputPinForwardings.front().fromPinName == "Activate");
    CHECK(s_Data->outputPinForwardings.front().toID == s_Data->rootEntityIndex);
    CHECK(s_Data->subEntities[1].footprint);
    const auto s_Order = s_Data->FactoryIndices(2, [](int i) { return i == 0 ? 9ull : 7ull; });
    REQUIRE(s_Order.size() == 2);
    CHECK(s_Order[0] == 1 && s_Order[1] == 0);
    // An entity the game leaves out (another platform's, the editor's) keeps its slot under no id. The
    // rest of the template still holds: Dartmoor's own main brick has 1,715 of these among 44,348.
    constexpr uint64_t c_None = MissionGraph::Wiring::c_NoEntity;
    const auto s_FirstGone = s_Data->FactoryIndices(2, [](int i) { return i == 0 ? c_None : 9ull; });
    CHECK(s_FirstGone == std::vector<int>({ -1, 1 }));
    const auto s_MovedAndGone = s_Data->FactoryIndices(2, [](int i) { return i == 0 ? 9ull : c_None; });
    CHECK(s_MovedAndGone == std::vector<int>({ -1, 0 }));
    CHECK(s_Data->FactoryIndices(2, [](int i) { return i == 0 ? c_None : 8ull; }).empty()); // another template
    CHECK(s_Data->FactoryIndices(1, [](int) { return 7ull; }).empty());
    CHECK(s_Data->FactoryIndices(2, [](int) { return 7ull; }).empty());
    CHECK(s_Data->FactoryIndices(2, [](int i) { return i == 0 ? 7ull : 8ull; }).empty());
    s_Catalog.Capture(123, Blueprint {});
    CHECK(!s_Catalog.Find(123));
    CHECK(s_Data->pinConnections.front().toID == 1);
}

TEST(Script_CameraTargetsReplayTheCompletionInput) {
    int s_Scan, s_Hack;
    SetWatched({
        { .object = &s_Scan, .key = 1, .shared = true, .source = Source::CameraScan },
        { .object = &s_Hack, .key = 2, .shared = true, .source = Source::CameraHack }
    });

    OnPin(&s_Scan, PinId("Out"), Value_None, 0, nullptr, false);
    OnPin(&s_Scan, PinId("In"), Value_None, 0, nullptr, true);
    OnPin(&s_Hack, PinId("Out01"), Value_None, 0, nullptr, false);
    OnPin(&s_Hack, PinId("Out06"), Value_None, 0, nullptr, false);
    std::vector<Fired> s_Sent;
    REQUIRE(Take(s_Sent) && s_Sent.size() == 2);
    CHECK(s_Sent[0].pin == PinId("Out") && s_Sent[1].pin == PinId("Out06"));

    SetWatched({
        { .object = &s_Scan, .key = 1, .shared = true, .source = Source::CameraScan },
        { .object = &s_Hack, .key = 2, .shared = true, .source = Source::CameraHack }
    });
    std::string s_Name;
    uint32_t s_Target = 0;
    CHECK(PrepareReplay(s_Sent[0], s_Name, s_Target) == Replay::Input && s_Target == PinId("In"));
    CHECK(PrepareReplay(s_Sent[1], s_Name, s_Target) == Replay::Input && s_Target == PinId("In"));
    Clear();
}

TEST(Script_PeekingInputStaysLocal) {
    int s_Peeking;
    CHECK(MissionGraph::LocalPlayerOnly(MissionGraph::c_PeepingHelper));
    CHECK(MissionGraph::LocalPlayerOnly(MissionGraph::c_Peephole));
    SetWatched({ { .object = &s_Peeking, .key = 1, .source = Source::LocalPresentation } });
    CHECK(!BlocksReplay(&s_Peeking, PinId("Enter")));
    {
        ReplayScope s_Replay;
        CHECK(BlocksReplay(&s_Peeking, PinId("Enter")));
        CHECK(BlocksReplay(&s_Peeking, PinId("Leave")));
        CHECK(!BlocksReplay(&s_Peeking, PinId("Completed")));
    }
    std::string s_Name;
    uint32_t s_Target = 0;
    CHECK(PrepareReplay({ 1, PinId("Completed") }, s_Name, s_Target) == Replay::Skip);
    Clear();
}

TEST(Script_FocusedInteractionsKeepTheLocalHeroAndCamera) {
    int s_Camera, s_Terminal, s_Progress;
    CHECK(MissionGraph::LocalPlayerOnly(MissionGraph::c_FocusedInteraction));
    CHECK(MissionGraph::LocalPlayerOnly(MissionGraph::c_DubaiMapTerminal));
    CHECK(MissionGraph::LocalPlayerOnly(MissionGraph::c_DubaiServerTerminal));
    CHECK(MissionGraph::LocalPlayerOnly(MissionGraph::c_IngramPhotoSetpiece));
    SetWatched({
        { .object = &s_Camera, .key = 1, .source = Source::LocalPresentation },
        { .object = &s_Terminal, .key = 2, .source = Source::LocalPresentation },
        { .object = &s_Progress, .key = 3, .shared = true, .source = Source::ProgressFlag }
    });
    const ReplayScope s_Replay;
    CHECK(BlocksReplay(&s_Terminal, PinId("EnterSafeZone")));
    CHECK(BlocksReplay(&s_Terminal, PinId("EnterSafeZoneNoAnim")));
    CHECK(BlocksReplay(&s_Terminal, PinId("Teleport")));
    CHECK(BlocksReplay(&s_Terminal, PinId("TeleportTo")));
    CHECK(BlocksReplay(&s_Camera, PinId("OverrideCamera")));
    CHECK(!BlocksReplay(&s_Progress, PinId("SetTrue")));
    CHECK(Restorable({ 3, PinId("OnTrue") }));
    CHECK(!Restorable({ 2, PinId("Activated") }));
    Clear();
}

TEST(Script_AnActionThatStartsHeroPlaybackThroughARelayStaysLocal) {
    using MissionGraph::Flow;
    const Flow s_Nodes[] { Flow::Action, Flow::Relay, Flow::Relay, Flow::LocalPresentation, Flow::Action, Flow::Other, Flow::Predicate };
    const MissionGraph::Connection s_Links[] { { 0, 1 }, { 1, 2 }, { 2, 1 }, { 2, 3 }, { 4, 5 }, { 6, 2 } };
    const auto s_Local = MissionGraph::LocalSources(s_Nodes, s_Links);
    CHECK(s_Local[0]);
    CHECK(!s_Local[4]);
    CHECK(s_Local[6]);

    int s_Sequence, s_WorldAnimation;
    SetWatched({
        { .object = &s_Sequence, .key = 1, .source = Source::LocalPresentation },
        { .object = &s_WorldAnimation, .key = 2, .shared = true }
    });
    CHECK(!BlocksReplay(&s_Sequence, PinId("Start")));
    {
        const ReplayScope s_Replay;
        CHECK(BlocksReplay(&s_Sequence, PinId("Start")));
        CHECK(!BlocksReplay(&s_WorldAnimation, PinId("Start")));
    }
    Clear();
}

TEST(Script_PresenceRecognizesPairedFocusAndRoleplayOccupancy) {
    using namespace MissionPresence;
    const auto entered = OccupancyEdge("OnEntered", "SetTrue");
    const auto left = OccupancyEdge("OnLeft", "SetFalse");
    const auto entering = OccupancyEdge("OnEntering", "SetTrue");
    const auto leaving = OccupancyEdge("OnLeaving", "SetFalse");
    CHECK(OccupancyPair(entered | left));
    CHECK(OccupancyPair(entering | leaving));
    CHECK(!OccupancyPair(entered | leaving));
    CHECK(!OccupancyPair(entering | left));
    CHECK(!OccupancyEdge("OnEntering", "BlendIn"));
    CHECK(!OccupancyEdge("OnLeft", "Poll"));
}

TEST(Script_PresenceRemoteOccupancyDoesNotEchoOrReleaseTheOtherPlayer) {
    MissionPresence::State seat;
    CHECK(seat.SetPeer(true));
    CHECK(!seat.TakeLocal(seat.LocalOccupancy(true, std::nullopt)));
    CHECK(seat.SetPeer(false));
    CHECK(!seat.Active());
    CHECK(seat.SetPeer(true));
    CHECK(seat.TakeLocal(seat.LocalOccupancy(true, true)));
    CHECK(!seat.SetPeer(false));
    CHECK(seat.Active());
    CHECK(!seat.SetPeer(true));
    CHECK(seat.TakeLocal(seat.LocalOccupancy(true, false)));
    CHECK(seat.Active());
    CHECK(!seat.TakeLocal(seat.LocalOccupancy(true, std::nullopt)));
    CHECK(seat.SetPeer(false));
    CHECK(!seat.Active());
}

TEST(Script_PresenceRemainsSatisfiedAsEitherPlayerEntersAndLeaves) {
    MissionPresence::State s_Zone;
    CHECK(s_Zone.SetPeer(true));
    CHECK(s_Zone.Active() && !s_Zone.TakeLocal(false));
    CHECK(s_Zone.TakeLocal(true));
    CHECK(!s_Zone.SetPeer(false));
    CHECK(s_Zone.Active());
    CHECK(s_Zone.TakeLocal(false));
    CHECK(!s_Zone.Active());
    CHECK(!s_Zone.TakeLocal(false));
}

TEST(Script_FootprintZonesStayLocalBesideSharedMissionZones) {
    struct Parent {
        int32_t externalSceneIndex;
        int32_t entityIndex;
    };
    struct Entity {
        std::string_view entityName;
        Parent logicalParent { -1, -1 };
    };
    const std::array<Entity, 9> s_Entities {{
        { "FX_Footsteps_01" }, { "FX_Footsteps" }, { "FX_Footprints" }, { "Investigation" },
        { "Outside", { -1, 0 } },                  // Dartmoor, polled by ShouldDoFootsteps
        { "VolumeTriggerCharacter 1", { -1, 0 } }, // writes Inside through OnTrue/OnFalse
        { "VolumeTriggerCharacter", { -1, 1 } },
        { "Include_Areas", { -1, 2 } },
        { "Outside", { -1, 3 } },
    }};
    for (size_t i = 4; i < 8; ++i)
        CHECK(MissionGraph::InFootprintGroup(s_Entities, s_Entities[i].logicalParent));
    CHECK(!MissionGraph::InFootprintGroup(s_Entities, s_Entities[8].logicalParent));
    CHECK(!MissionGraph::InFootprintGroup(s_Entities, s_Entities[0].logicalParent));
    CHECK(!MissionGraph::InFootprintGroup(s_Entities, Parent { 0, 0 }));
    CHECK(!MissionGraph::InFootprintGroup(s_Entities, Parent { -1, 9 }));
}

TEST(Script_DartmoorWindowStopsBothShoesEvenWithStaleOutdoorState) {
    using MissionGraph::DartmoorFootprintUpdate;
    MissionPresence::State s_Outside;
    s_Outside.SetPeer(true);
    s_Outside.TakeLocal(true);
    CHECK(DartmoorFootprintUpdate(-0.48f, s_Outside.local, true, {}) == true);

    // The local trigger missed the exit. Fernsby's office floor is at z=4.
    CHECK(DartmoorFootprintUpdate(4.f, s_Outside.local, true, true) == false);
    // A native write arriving after the climb must be corrected again.
    CHECK(DartmoorFootprintUpdate(4.f, s_Outside.local, true, false) == false);
    for (int i = 0; i < 50; ++i)
        CHECK(!DartmoorFootprintUpdate(4.f, s_Outside.local, false, false).has_value());
    // The flag was already cleared, but the walking operation still needs refreshing.
    CHECK(DartmoorFootprintUpdate(4.f, false, false, true) == false);

    s_Outside.TakeLocal(false);
    CHECK(s_Outside.Active());
    CHECK(DartmoorFootprintUpdate(0.f, s_Outside.local, true, true) == false);
    s_Outside.TakeLocal(true);
    CHECK(DartmoorFootprintUpdate(-0.48f, s_Outside.local, false, false) == true);
    CHECK(!DartmoorFootprintUpdate(-0.48f, true, true, true).has_value());
}

TEST(Script_DartmoorUnknownTriggerNeverEnablesFootprints) {
    using MissionGraph::DartmoorFootprintUpdate;
    CHECK(DartmoorFootprintUpdate(4.f, {}, true, {}) == false);
    CHECK(!DartmoorFootprintUpdate(0.f, {}, false, false).has_value());
    CHECK(!DartmoorFootprintUpdate(0.f, {}, true, {}).has_value());
}

TEST(Script_ConversationStartsWithoutWaitingForNearbyPromptState) {
    int s_Prompt, s_Speaker;
    SetHero(0, 0, 0, &s_Prompt);
    SetWatched({
        { .object = &s_Prompt, .key = 1, .shared = true, .hasPos = true },
        { .object = &s_Speaker, .key = 2, .shared = true, .source = Source::Conversation }
    });
    OnPin(&s_Prompt, PinId("OtherOutput"), Value_None, 0, nullptr, false);
    OnPin(&s_Speaker, PinId("OnStart"), Value_None, 0, nullptr, false);
    std::vector<Fired> s_Sent;
    REQUIRE(Take(s_Sent) && !s_Sent.empty());
    CHECK(s_Sent.front().key == 2);
    CHECK(!Restorable(s_Sent.front()));

    SetWatched({ { .object = &s_Speaker, .key = 2, .shared = true, .source = Source::Conversation } });
    std::string s_Name;
    uint32_t s_Target = 0;
    CHECK(PrepareReplay(s_Sent.front(), s_Name, s_Target) == Replay::Input && s_Target == PinId("Start"));
    CHECK(PrepareReplay(s_Sent.front(), s_Name, s_Target) == Replay::Input);
    CommitReplay(s_Sent.front());
    CHECK(PrepareReplay(s_Sent.front(), s_Name, s_Target) == Replay::Repeat);
    Clear();
}

TEST(Script_OnlySharedActionOutcomesTravel) {
    int s_Local, s_Shared;
    SetWatched({
        { .object = &s_Local, .key = 1, .source = Source::Action },
        { .object = &s_Shared, .key = 2, .shared = true, .source = Source::Action }
    });

    std::string s_Name;
    uint32_t s_Target = 0;
    for (const uint32_t s_Pin : { PinId("Started"), PinId("PromptExecuted"), PinId("SwipeActivated"), PinId("NamedAnimationMarker") }) {
        OnPin(&s_Shared, s_Pin, Value_None, 0, nullptr, false);
        CHECK(PrepareReplay({ 2, s_Pin }, s_Name, s_Target) == Replay::Skip);
        CHECK(!Restorable({ 2, s_Pin }));
    }

    OnPin(&s_Local, PinId("Completed"), Value_None, 0, nullptr, false);
    OnPin(&s_Shared, PinId("Completed"), Value_None, 0, nullptr, false);
    std::vector<Fired> s_Sent;
    REQUIRE(Take(s_Sent) && s_Sent.size() == 1);
    CHECK(s_Sent[0].key == 2 && s_Sent[0].pin == PinId("Completed"));
    CHECK(Restorable(s_Sent[0]));
    CHECK(PrepareReplay({ 1, PinId("Completed") }, s_Name, s_Target) == Replay::Skip);
    Clear();
}

TEST(Script_EachLineAndNarrationHasItsOwnLiveCue) {
    int s_Line1, s_Line2, s_Narration;
    const std::vector<Watched> s_Watched {
        { .object = &s_Line1, .key = 1, .shared = true, .source = Source::Conversation },
        { .object = &s_Line2, .key = 2, .shared = true, .source = Source::Conversation },
        { .object = &s_Narration, .key = 3, .shared = true, .source = Source::Narrator }
    };
    SetWatched(s_Watched);
    OnPin(&s_Line1, PinId("OnStart"), Value_None, 0, nullptr, false);
    OnPin(&s_Line1, PinId("OnCompleted"), Value_None, 0, nullptr, false);
    OnPin(&s_Line2, PinId("OnStart"), Value_None, 0, nullptr, false);
    OnPin(&s_Narration, PinId("OnUnlocked"), Value_None, 0, nullptr, false);
    std::vector<Fired> s_Sent;
    REQUIRE(Take(s_Sent) && s_Sent.size() == 3);

    SetWatched(s_Watched);
    std::string s_Name;
    uint32_t s_Target = 0;
    for (size_t i = 0; i < s_Sent.size(); ++i) {
        CHECK(s_Sent[i].key == i + 1);
        CHECK(IsVoice(s_Sent[i]) && !Restorable(s_Sent[i]));
        CHECK(PrepareReplay(s_Sent[i], s_Name, s_Target) == Replay::Input);
        CHECK(s_Target == (i == 2 ? PinId("Trigger") : PinId("Start")));
    }
    Clear();
}

// A partner's line replayed here: its start and end are the partner's (the output hook dispatches
// them to this game's scene inside a ReplayScope), until the line ends.
TEST(Script_APartnersLinesStartAndEndAreThePartners) {
    int s_Peer, s_Local, s_Narrator;
    SetWatched({
        { .object = &s_Peer, .key = 1, .shared = true, .source = Source::Conversation },
        { .object = &s_Local, .key = 2, .shared = true, .source = Source::Conversation },
        { .object = &s_Narrator, .key = 3, .shared = true, .source = Source::Narrator }
    });
    StartPeerVoice(&s_Peer, false);
    CHECK(PeerVoiceOutput(&s_Peer, PinId("OnStart")) == LineOutput::Partners);
    CHECK(PeerVoiceOutput(&s_Local, PinId("OnCompleted")) == LineOutput::Ours);
    CHECK(PeerVoiceOutput(&s_Peer, PinId("AudioDone")) == LineOutput::Ours);
    CHECK(PeerVoiceOutput(&s_Peer, PinId("OnCompleted")) == LineOutput::Partners);
    CHECK(PeerVoiceOutput(&s_Peer, PinId("OnStart")) == LineOutput::Ours);

    StartPeerVoice(&s_Narrator, true);
    CHECK(PeerVoiceOutput(&s_Narrator, PinId("OnUnlocked")) == LineOutput::Partners);
    CHECK(PeerVoiceOutput(&s_Narrator, PinId("AudioDone")) == LineOutput::Partners);
    CHECK(PeerVoiceOutput(&s_Narrator, PinId("AudioDone")) == LineOutput::Ours);
    Clear();
}

// The game's own scene starting a line that already plays here from the partner's cue (both
// games run the scene, or this game's scene moved on from the partner's previous line): the line
// is not started twice, and its end still reaches this game's scene, which runs it too (the
// line's start and end are both games' scenes' from then on, LineOutput::Shared).
TEST(Script_ALinePlayingFromThePartnersCueIsNotStartedAgain) {
    int s_Line, s_Narrator;
    SetWatched({
        { .object = &s_Line, .key = 1, .shared = true, .source = Source::Conversation },
        { .object = &s_Narrator, .key = 2, .shared = true, .source = Source::Narrator }
    });

    // The cue's own Start goes through: the replay hasn't taken yet.
    StartPeerVoice(&s_Line, false);
    CHECK(!RepeatsPeerVoice(&s_Line, PinId("Start")));
    TagPeerVoice(&s_Line, 3);
    CHECK(RepeatsPeerVoice(&s_Line, PinId("Start")));
    CHECK(!RepeatsPeerVoice(&s_Line, PinId("Stop")));
    CHECK(!RepeatsPeerVoice(&s_Line, PinId("Trigger")));
    {
        const ReplayScope s_Scope;
        CHECK(RepeatsPeerVoice(&s_Line, PinId("Start")));
    }
    // Its Start was this game's own scene's, dropped: from now on the line is both games' scenes'.
    CHECK(PeerVoiceActive(&s_Line));
    CHECK(PeerVoiceOutput(&s_Line, PinId("OnStart")) == LineOutput::Shared);
    CHECK(RepeatsPeerVoice(&s_Line, PinId("Start")));
    CHECK(PeerVoiceOutput(&s_Line, PinId("OnCompleted")) == LineOutput::Shared);
    CHECK(!RepeatsPeerVoice(&s_Line, PinId("Start")));

    // A replay the game refused (no handle) leaves the line to this game's own Start.
    StartPeerVoice(&s_Line, false);
    TagPeerVoice(&s_Line, -1);
    CHECK(!RepeatsPeerVoice(&s_Line, PinId("Start")));
    StopPeerVoice(&s_Line);

    // Narration has no handle: it is playing once its start was seen.
    StartPeerVoice(&s_Narrator, true);
    CHECK(!RepeatsPeerVoice(&s_Narrator, PinId("Trigger")));
    CHECK(PeerVoiceOutput(&s_Narrator, PinId("OnUnlocked")) == LineOutput::Partners);
    CHECK(RepeatsPeerVoice(&s_Narrator, PinId("Trigger")));
    CHECK(!RepeatsPeerVoice(&s_Narrator, PinId("Start")));
    CHECK(PeerVoiceOutput(&s_Narrator, PinId("AudioDone")) == LineOutput::Shared);
    CHECK(!RepeatsPeerVoice(&s_Narrator, PinId("Trigger")));
    Clear();
}

namespace {
int32_t g_RepeatHandle = -1;
int32_t ReadRepeatHandle(void*) { return g_RepeatHandle; }
}

// A line whose handle is no longer the replay's has ended or was started again here: this game's
// own Start then goes through.
TEST(Script_ALineNoLongerHoldingTheReplaysHandleCanBeStartedAgain) {
    int s_Line;
    SetWatched({ { .object = &s_Line, .key = 1, .shared = true, .source = Source::Conversation } });
    SetLineHandleReader(&ReadRepeatHandle);
    g_RepeatHandle = 3;
    StartPeerVoice(&s_Line, false);
    TagPeerVoice(&s_Line, 3);
    CHECK(RepeatsPeerVoice(&s_Line, PinId("Start")));
    g_RepeatHandle = -1;
    CHECK(!RepeatsPeerVoice(&s_Line, PinId("Start")));
    SetLineHandleReader(nullptr);
    Clear();
}

TEST(Script_APeerLineSaysWhetherItsStartAndEndWereSeen) {
    int s_Line, s_Narrator, s_Other;
    SetWatched({
        { .object = &s_Line, .key = 1, .shared = true, .source = Source::Conversation },
        { .object = &s_Narrator, .key = 2, .shared = true, .source = Source::Narrator }
    });
    CHECK(PeerVoiceState(&s_Line) == PeerVoicePhase::None);
    CHECK(PeerVoiceState(&s_Other) == PeerVoicePhase::None);

    StartPeerVoice(&s_Line, false);
    CHECK(PeerVoiceState(&s_Line) == PeerVoicePhase::Waiting);
    CHECK(PeerVoiceOutput(&s_Line, PinId("OnUnlocked")) == LineOutput::Ours);
    CHECK(PeerVoiceState(&s_Line) == PeerVoicePhase::Waiting);
    CHECK(PeerVoiceOutput(&s_Line, PinId("OnStart")) == LineOutput::Partners);
    CHECK(PeerVoiceState(&s_Line) == PeerVoicePhase::Started);
    CHECK(PeerVoiceOutput(&s_Line, PinId("OnAborted")) == LineOutput::Partners);
    CHECK(PeerVoiceState(&s_Line) == PeerVoicePhase::None);

    StartPeerVoice(&s_Narrator, true);
    CHECK(PeerVoiceOutput(&s_Narrator, PinId("OnUnlocked")) == LineOutput::Partners);
    CHECK(PeerVoiceState(&s_Narrator) == PeerVoicePhase::Started);
    StopPeerVoice(&s_Narrator);
    CHECK(PeerVoiceState(&s_Narrator) == PeerVoicePhase::None);
    Clear();
}

// Both games run some scenes on their own (an interaction both replay): the partner's cue for a
// line can land just before this game's scene starts the same line. This game's start then owns
// the line again, so its scene gets the line's end and goes on.
TEST(Script_ThisGamesOwnStartTakesOverAPartnersReplayedLine) {
    int s_Line;
    SetWatched({ { .object = &s_Line, .key = 1, .shared = true, .source = Source::Conversation } });

    StartPeerVoice(&s_Line, false);
    CHECK(PeerVoiceOutput(&s_Line, PinId("OnStart")) == LineOutput::Partners);
    CHECK(!TellsLineStart(&s_Line, 7));
    CHECK(!PeerVoiceActive(&s_Line));
    CHECK(PeerVoiceOutput(&s_Line, PinId("OnCompleted")) == LineOutput::Ours);

    CHECK(TellsLineStart(&s_Line, 7));
    Clear();
}

namespace {
int32_t g_LineHandle = -1;
int32_t ReadTestHandle(void*) { return g_LineHandle; }
}

// This game's own start gives the line a new voice handle before its outputs fire: the line's
// outputs reach this game's scene from that moment, not a frame later.
TEST(Script_ALineWithANewHandleIsThisGamesOwnAtOnce) {
    int s_Line;
    SetWatched({ { .object = &s_Line, .key = 1, .shared = true, .source = Source::Conversation } });
    SetLineHandleReader(&ReadTestHandle);

    g_LineHandle = -1;
    StartPeerVoice(&s_Line, false);
    g_LineHandle = 3;
    TagPeerVoice(&s_Line, 3);
    CHECK(PeerVoiceOutput(&s_Line, PinId("OnStart")) == LineOutput::Partners);

    g_LineHandle = 4;
    CHECK(PeerVoiceOutput(&s_Line, PinId("OnStart")) == LineOutput::Ours);
    CHECK(!PeerVoiceActive(&s_Line));
    CHECK(PeerVoiceOutput(&s_Line, PinId("OnCompleted")) == LineOutput::Ours);
    // The poll that sees the new handle a frame later doesn't tell the partner about it.
    CHECK(!TellsLineStart(&s_Line, 4));
    CHECK(TellsLineStart(&s_Line, 4));

    // A replay whose handle couldn't be read is held by its window alone.
    StartPeerVoice(&s_Line, false);
    TagPeerVoice(&s_Line, -1);
    CHECK(PeerVoiceOutput(&s_Line, PinId("OnStart")) == LineOutput::Partners);
    StopPeerVoice(&s_Line);

    SetLineHandleReader(nullptr);
    Clear();
}

// A replay that never started is the partner's no longer: a start after its window is this game's.
TEST(Script_AStartAfterAnUnstartedReplaysWindowIsTold) {
    int s_Line;
    SetWatched({ { .object = &s_Line, .key = 1, .shared = true, .source = Source::Conversation } });
    StartPeerVoice(&s_Line, false);
    std::this_thread::sleep_for(std::chrono::milliseconds(1600));
    CHECK(TellsLineStart(&s_Line, 7));
    CHECK(TellsLineStart(&s_Line, 7));
    Clear();
}

TEST(Script_VoiceCueCarriesTheActorResolvedByTheSendingGame) {
    const VoiceCue s_Cue { { 27, PinId("OnStart") }, 0xA3B4D83CFE87D100 };
    VoiceCue s_Decoded;
    REQUIRE(DecodeVoice(EncodeVoice(s_Cue), s_Decoded));
    CHECK(s_Decoded.pin.key == s_Cue.pin.key && s_Decoded.pin.pin == s_Cue.pin.pin && s_Decoded.speaker == s_Cue.speaker);

    CHECK(!DecodeVoice(Encode(s_Cue.pin), s_Decoded));
    CHECK(!DecodeVoice(Encode(s_Cue.pin) + " -1", s_Decoded));
    CHECK(!DecodeVoice(EncodeVoice(s_Cue) + " extra", s_Decoded));
    CHECK(!DecodeVoice(EncodeVoice({ { 27, PinId("OnStart"), Value_Bool, 1 }, s_Cue.speaker }), s_Decoded));
}

TEST(Script_DialogueEffectsAndStoryRevealRestoreNativeState) {
    int s_Value, s_Stage, s_Reveal;
    const std::vector<Watched> s_Watched {
        { .object = &s_Value, .key = 1, .shared = true, .source = Source::MissionValue },
        { .object = &s_Stage, .key = 2, .shared = true, .source = Source::StoryState },
        { .object = &s_Reveal, .key = 3, .shared = true, .source = Source::StoryReveal }
    };
    SetWatched(s_Watched);
    OnPin(&s_Value, PinId("OnTrue"), Value_None, 0, nullptr, false);
    OnPin(&s_Value, PinId("OnFalse"), Value_None, 0, nullptr, false);
    OnPin(&s_Stage, PinId("OnCurrent"), Value_None, 0, nullptr, false);
    OnPin(&s_Reveal, PinId("OnTrue"), Value_None, 0, nullptr, false);
    std::vector<Fired> s_Sent;
    REQUIRE(Take(s_Sent) && s_Sent.size() == 4);
    CHECK(s_Sent[0].pin == PinId("OnValue") && s_Sent[0].kind == Value_Bool && s_Sent[0].bits == 1);
    CHECK(s_Sent[1].pin == PinId("OnValue") && s_Sent[1].kind == Value_Bool && s_Sent[1].bits == 0);

    SetWatched(s_Watched);
    std::string s_Name;
    uint32_t s_Target = 0;
    CHECK(!Restorable({ 1, PinId("OnValue"), Value_None }));
    CHECK(PrepareReplay({ 1, PinId("OnValue"), Value_None }, s_Name, s_Target) == Replay::Skip);
    const uint32_t s_Inputs[] { PinId("SetTrue"), PinId("SetFalse"), PinId("SetCurrent"), PinId("Unlock") };
    for (size_t i = 0; i < s_Sent.size(); ++i) {
        CHECK(Restorable(s_Sent[i]) && !IsVoice(s_Sent[i]));
        CHECK(PrepareReplay(s_Sent[i], s_Name, s_Target) == Replay::Input && s_Target == s_Inputs[i]);
    }
    CHECK(PrepareReplay(s_Sent[1], s_Name, s_Target) == Replay::Input && s_Target == PinId("SetFalse"));
    Clear();
}

TEST(Script_ConversationCompletionFollowsTemplateForwardsToTheNativeValue) {
    using namespace MissionGraph;
    int s_Line, s_Conversation, s_Wrapper, s_Bool;
    const Pin s_LineDone { &s_Line, PinId("OnFinished"), Side::Output };
    const Pin s_ConversationDone { &s_Conversation, PinId("OnDone"), Side::Output };
    const Pin s_GreetingsDone { &s_Wrapper, PinId("GreetingsDone"), Side::Output };
    const Pin s_PromptEnabled { &s_Bool, PinId("SetTrue"), Side::Input };
    OutcomeGraph s_Graph;
    s_Graph.CompleteAt(s_LineDone);
    s_Graph.Connect(s_LineDone, s_ConversationDone);
    s_Graph.Connect(s_ConversationDone, s_GreetingsDone);
    s_Graph.Connect(s_GreetingsDone, s_PromptEnabled);
    s_Graph.Writes(s_PromptEnabled, &s_Bool);
    CHECK(s_Graph.Values() == std::unordered_set<const void*>{ &s_Bool });
}

TEST(Script_OnlyTheHostGrantReleasesTheRequestedActivation) {
    int s_Root, s_Press, s_Activated, s_Done, s_Reset, s_Unrelated;
    SetWatched({
        { .object = &s_Root, .key = 1, .shared = true, .source = Source::StoryScene },
        { .object = &s_Activated, .key = 2, .source = Source::LocalStoryActivation }
    });
    BindTalks({ { 1, &s_Root, &s_Activated, &s_Press, &s_Done, &s_Reset } });
    CHECK(!GateTalk(&s_Activated, PinId("SetTrue"), true));
    EnableTalks(true, true);
    CHECK(GateTalk(&s_Press, PinId("Completed"), false));
    CHECK(GateTalk(&s_Activated, PinId("SetTrue"), true));
    CHECK(GateTalk(&s_Activated, PinId("SetValue"), true, true));
    CHECK(!GateTalk(&s_Activated, PinId("SetValue"), true, false));
    CHECK(!GateTalk(&s_Activated, PinId("SetFalse"), true));
    CHECK(!GateTalk(&s_Unrelated, PinId("SetTrue"), true));
    {
        const TalkGrant s_Only(&s_Activated);
        CHECK(!GateTalk(&s_Activated, PinId("SetTrue"), true));
    }
    {
        const ReplayScope s_Replay;
        CHECK(GateTalk(&s_Press, PinId("Completed"), false));
    }
    const auto s_Requests = TakeTalks();
    REQUIRE(s_Requests.size() == 3);
    for (const auto& s_Event : s_Requests)
        CHECK(s_Event.key == 1 && s_Event.signal == TalkSignal::Request);
    CHECK(!GateTalk(&s_Done, PinId("Out02"), false));
    CHECK(!GateTalk(&s_Reset, PinId("In"), true));
    const auto s_Finished = TakeTalks();
    REQUIRE(s_Finished.size() == 2);
    CHECK(s_Finished[0].signal == TalkSignal::Done && s_Finished[1].signal == TalkSignal::Reset);
    SetShared(false);
    CHECK(!GateTalk(&s_Press, PinId("Completed"), false));
    SetShared(true);
    Clear();
    CHECK(!GateTalk(&s_Press, PinId("Completed"), false));
}

TEST(Script_ConcurrentRequestsHaveOneOwnerAndOldFinishesCannotConsumeANewAttempt) {
    using namespace StorySync;
    for (auto s_First : { Phase::Guest, Phase::Host }) {
        const auto s_Other = s_First == Phase::Guest ? Phase::Host : Phase::Guest;
        Interaction s_Host, s_Replica;
        CHECK(s_Host.Grant(s_First, 0));
        CHECK(!s_Host.Grant(s_Other, 0));
        CHECK(!s_Host.Finish(s_Other, 1, true));
        const Talk s_Grant { 42, s_Host.revision, s_Host.phase };
        CHECK(s_Replica.Apply(s_Grant));
        CHECK(!s_Replica.Apply(s_Grant));
        REQUIRE(s_Host.Finish(s_First, 1, false));
        CHECK(!s_Host.Grant(s_Other, 0));
        CHECK(s_Host.Grant(s_Other, 2));
        CHECK(!s_Host.Finish(s_Other, 1, true));
        CHECK(s_Host.Finish(s_Other, 3, true));
        CHECK(!s_Host.Finish(s_Other, 3, true));
        CHECK(!s_Host.Grant(s_First, 4));
        const Talk s_Snapshot { 42, s_Host.revision, s_Host.phase };
        CHECK(s_Replica.Apply(s_Snapshot));
        CHECK(!s_Replica.Apply(s_Grant));
        CHECK(s_Replica.phase == Phase::Used && s_Snapshot.command == Command::None);
    }
}

TEST(Script_StateReconciliationIsIdempotentAndDoesNotReplayVoiceOrInactiveStages) {
    using namespace StorySync;
    CHECK(Sample(Source::MissionValue, false) == Value::False);
    CHECK(!Sample(Source::StoryState, false));
    CHECK(!Sample(Source::ProgressFlag, false));
    CHECK(!Sample(Source::Conversation, true));
    CHECK(!Sample(Source::Action, true));
    CHECK(Correction(Source::MissionValue, true, Value::False) == PinId("SetFalse"));
    CHECK(Correction(Source::MissionValue, false, Value::False) == 0);
    CHECK(Correction(Source::StoryState, false, Value::Current) == PinId("SetCurrent"));
    CHECK(Correction(Source::StoryState, true, Value::Current) == 0);
    CHECK(Correction(Source::StoryState, false, Value::True) == 0);
    CHECK(Correction(Source::StoryReveal, false, Value::Revealed) == PinId("Unlock"));
    CHECK(Correction(Source::ProgressFlag, false, Value::Completed) == PinId("SetTrue"));
    CHECK(Correction(Source::ProgressFlag, std::nullopt, Value::Completed) == 0);
    CHECK(Correction(Source::LocalStoryActivation, false, Value::True) == 0);
    CHECK(Correction(Source::Conversation, false, Value::True) == 0);
    Interaction s_Alias;
    CHECK(s_Alias.SetConsumed(true));
    CHECK(!s_Alias.Grant(Phase::Host, 1));
    CHECK(!s_Alias.SetConsumed(true));
    CHECK(s_Alias.SetConsumed(false));
    CHECK(!s_Alias.Grant(Phase::Guest, 0));
    CHECK(s_Alias.Grant(Phase::Guest, 2));
    CHECK(!s_Alias.SetConsumed(true));
}

TEST(Script_StoryPacketsRejectBadDirectionsAndPartialOrOversizeSnapshots) {
    using namespace StorySync;
    const auto s_Request = StorySync::Encode(Talk { 23, 11, Phase::Ready, Command::Request });
    const auto s_State = StorySync::Encode(Talk { 23, 12, Phase::Guest });
    CHECK(StorySync::Decode(s_Request, true).has_value());
    CHECK(!StorySync::Decode(s_Request, false));
    CHECK(!StorySync::Decode(s_State, true));
    CHECK(StorySync::Decode(s_State, false)->revision == 12);
    CHECK(!StorySync::Decode(s_State + "x", false));
    CHECK(!StorySync::Decode(s_State.substr(1), false));
    CHECK(!StorySync::Decode(StorySync::Encode(Talk { 0, 0, Phase::Ready }), false));
    std::vector<Entry> s_Entries(c_EntriesPerPacket, Entry { 77, Value::Current });
    s_Entries.front() = { 0xA12300456789ABCD, Value::False };
    const auto s_Packet = EncodeValues(s_Entries);
    CHECK(s_Packet.size() <= coop::kMaxEventJson);
    const auto s_Back = DecodeValues(s_Packet);
    REQUIRE(s_Back.size() == s_Entries.size());
    CHECK(s_Back.front().key == s_Entries.front().key && s_Back.front().value == Value::False);
    CHECK(s_Back.back().value == Value::Current);
    CHECK(DecodeValues(s_Packet.substr(1)).empty());
    CHECK(DecodeValues(s_Packet + s_Packet).empty());
    auto s_Invalid = s_Packet;
    s_Invalid.back() = 99;
    CHECK(DecodeValues(s_Invalid).empty());
    s_Entries.push_back({ 44, Value::True });
    CHECK(EncodeValues(s_Entries).empty());
}

TEST(Script_EquivalentPromptsResolveTheSameControllerThroughDifferentSetters) {
    using namespace MissionGraph;
    int a, b, c, proxy1, proxy2, stage, later, scratch;
    const Pin s_A { &a, PinId("OnDone"), Side::Output }, s_B { &b, PinId("OnDone"), Side::Output };
    const Pin s_C { &c, PinId("Success"), Side::Output };
    const Pin s_One { &proxy1, PinId("SetTrue"), Side::Input }, s_Two { &proxy2, PinId("SetTrue"), Side::Input };
    const Pin s_Reset { &scratch, PinId("SetFalse"), Side::Input }, s_Next { &later, PinId("SetCurrent"), Side::Input };
    OutcomeGraph g;
    g.Connect(s_A, s_One);
    g.Connect(s_B, s_Two);
    g.Connect(s_B, s_Reset);
    g.Connect(s_C, s_Next);
    g.Writes(s_One, &stage);
    g.Writes(s_Two, &stage);
    g.Writes(s_Reset, &scratch);
    g.Writes(s_Next, &later);
    CHECK(g.ValuesFrom({ s_A }, true) == g.ValuesFrom({ s_B }, true));
    CHECK(g.ValuesFrom({ s_B }, true).contains(&stage));
    CHECK(!g.ValuesFrom({ s_C }, true).contains(&stage));
    CHECK(g.ValuesFrom({ s_B }).contains(&scratch));
    CHECK(StorySync::SameTarget(&a, &a, &proxy1, &proxy2));
    CHECK(!StorySync::SameTarget(&a, &b, &proxy1, &proxy1));
    CHECK(StorySync::SameTarget(nullptr, nullptr, &proxy1, &proxy1));
    CHECK(!StorySync::SameTarget(nullptr, nullptr, nullptr, nullptr));
}

TEST(Script_GuestDefersOnlyMissionOutputsAndCanApplyTheApprovalOnce) {
    int a, b;
    SetWatched({
        { .object = &a, .key = 7, .shared = true, .missionOutputs = { PinId("Completed") } },
        { .object = &b, .key = 8, .missionOutputs = { PinId("Completed") } }
    });
    EnableTalks(true, true);
    CHECK(RequestAction(&a, PinId("Completed"), Value_None, 0));
    CHECK(!RequestAction(&a, PinId("Activated"), Value_None, 0));
    CHECK(!RequestAction(&b, PinId("Completed"), Value_None, 0));
    std::vector<Fired> s_Pending;
    REQUIRE(Take(s_Pending) && s_Pending.size() == 1);
    std::string s_Name;
    uint32_t s_Pin;
    CHECK(PrepareReplay(s_Pending[0], s_Name, s_Pin) == Replay::Output);
    {
        const ReplayScope s_Replay;
        CHECK(!RequestAction(&a, PinId("Completed"), Value_None, 0));
        CommitReplay(s_Pending[0]);
    }
    CHECK(PrepareReplay(s_Pending[0], s_Name, s_Pin) == Replay::Repeat);
    // An act the host has answered runs, however soon after the one before.
    CHECK(PrepareReplay(s_Pending[0], s_Name, s_Pin, true) == Replay::Output);
    EnableTalks(true, false);
    CHECK(!RequestAction(&a, PinId("Completed"), Value_None, 0));
    Clear();
}

TEST(Script_UnmanagedTalkToKeepsTheRequestLocalAndSharesTheFinishedConversation) {
    int s_Activation, s_Conversation, s_Camera;
    const std::vector<Watched> s_Watched {
        { .object = &s_Activation, .key = 1, .source = Source::LocalStoryActivation },
        { .object = &s_Conversation, .key = 2, .shared = true, .source = Source::StoryScene },
        { .object = &s_Camera, .key = 3, .source = Source::LocalPresentation }
    };
    SetWatched(s_Watched);
    CHECK(!BlocksReplay(&s_Activation, PinId("SetTrue")));
    OnPin(&s_Activation, PinId("OnTrue"), Value_None, 0, nullptr, false);
    OnPin(&s_Conversation, PinId("OnStart"), Value_None, 0, nullptr, false);
    OnPin(&s_Conversation, PinId("OnAborted"), Value_None, 0, nullptr, false);
    OnPin(&s_Conversation, PinId("OnDone"), Value_None, 0, nullptr, false);

    std::vector<Fired> s_Sent;
    REQUIRE(Take(s_Sent) && s_Sent.size() == 2);
    const auto& s_Start = s_Sent.front();
    const auto& s_Done = s_Sent.back();
    CHECK(s_Start.key == 2 && s_Start.pin == PinId("OnStart"));
    CHECK(!Restorable(s_Start) && !IsVoice(s_Start));
    CHECK(s_Done.key == 2 && s_Done.pin == PinId("OnDone"));
    CHECK(!Restorable(s_Done) && !IsVoice(s_Done));

    SetWatched(s_Watched);
    std::string s_Name;
    uint32_t s_Target = 0;
    CHECK(PrepareReplay(s_Start, s_Name, s_Target) == Replay::Output && s_Target == s_Start.pin);
    CHECK(PrepareReplay(s_Done, s_Name, s_Target) == Replay::Output && s_Target == s_Done.pin);
    {
        ReplayScope s_Replay;
        CHECK(BlocksReplay(&s_Activation, PinId("SetTrue")));
        CHECK(!BlocksReplay(&s_Activation, PinId("SetFalse")));
        CHECK(BlocksReplay(&s_Camera, PinId("Start")));
        CHECK(!BlocksReplay(&s_Conversation, s_Done.pin));
    }
    CommitReplay(s_Done);
    CHECK(PrepareReplay(s_Done, s_Name, s_Target) == Replay::Repeat);
    Clear();
}

TEST(Script_ProgressCanFollowTheCompletionOfALocalSequence) {
    using MissionGraph::Flow;
    CHECK(MissionGraph::FollowsOutcome(Flow::LocalPresentation, Flow::Relay, true, false, true));
    CHECK(!MissionGraph::FollowsOutcome(Flow::LocalPresentation, Flow::Relay, true, false, false));
    CHECK(MissionGraph::FollowsOutcome(Flow::Action, Flow::Predicate, true, false, true));
    CHECK(!MissionGraph::FollowsOutcome(Flow::Action, Flow::LocalPresentation, true, false, true));
    CHECK(!MissionGraph::FollowsOutcome(Flow::Action, Flow::Predicate, false, true, true));
}

TEST(Script_RejectedInputCanBeRetriedBeforeItIsCommitted) {
    int s_Objective;
    SetWatched({ { .object = &s_Objective, .key = 1, .shared = true, .source = Source::Objective } });
    const Fired s_Completed { 1, PinId("SetCompleted") };
    std::string s_Name;
    uint32_t s_Target = 0;
    REQUIRE(PrepareReplay(s_Completed, s_Name, s_Target) == Replay::Input);
    {
        ReplayScope s_Replay;
        OnPin(&s_Objective, s_Target, Value_None, 0, nullptr, true);
    }
    CHECK(PrepareReplay(s_Completed, s_Name, s_Target) == Replay::Input);
    CommitReplay(s_Completed);
    CHECK(PrepareReplay(s_Completed, s_Name, s_Target) == Replay::Repeat);
    Clear();
}

TEST(Script_CompletionFollowsRelayAndSetterForwardsWithoutPlaybackFlags) {
    using namespace MissionGraph;
    int s_TalkTo, s_Fork, s_Wrapper, s_Setter, s_Value, s_PrepareEscort, s_WrongSide;
    const Pin s_TalkDone { &s_TalkTo, PinId("OnDone"), Side::Output };
    const Pin s_TalkStarted { &s_TalkTo, PinId("OnStart"), Side::Output };
    const Pin s_RelayIn { &s_Fork, PinId("In"), Side::Input };
    const Pin s_RelayOut { &s_Fork, PinId("Out02"), Side::Output };
    const Pin s_Reset { &s_Wrapper, PinId("SetFalse"), Side::Input };
    const Pin s_NativeReset { &s_Setter, PinId("SetFalse"), Side::Input };
    const Pin s_RuntimeState { &s_PrepareEscort, PinId("SetCurrent"), Side::Input };
    const Pin s_Unrelated { &s_WrongSide, PinId("SetTrue"), Side::Input };
    CHECK(SceneCompleted(s_TalkDone.id));
    CHECK(!SceneCompleted(s_TalkStarted.id));
    CHECK(!SceneCompleted(PinId("OnAborted")));
    CHECK(!ActionCompleted(PinId("Started")));

    OutcomeGraph s_Graph;
    s_Graph.CompleteAt(s_TalkDone);
    s_Graph.Connect(s_TalkDone, s_RelayIn);
    s_Graph.Connect(s_RelayIn, s_RelayOut);
    s_Graph.Connect(s_RelayOut, s_RelayIn);
    s_Graph.Connect(s_RelayOut, s_Reset);
    s_Graph.Connect(s_Reset, s_NativeReset);
    s_Graph.Writes(s_NativeReset, &s_Value);
    s_Graph.Connect(s_TalkStarted, s_RuntimeState);
    s_Graph.Writes(s_RuntimeState, &s_PrepareEscort);
    s_Graph.Connect({ &s_Wrapper, s_Reset.id, Side::Output }, s_Unrelated);
    s_Graph.Writes(s_Unrelated, &s_WrongSide);
    CHECK(s_Graph.Values() == std::unordered_set<const void*>{ &s_Value });
}

TEST(Script_StoryDoesNotReturnToTheStaffAfterTheEscort) {
    int s_StaffEscort, s_StaffDone, s_StoryFlag;
    SetWatched({
        { .object = &s_StaffEscort, .key = 1, .shared = true, .source = Source::StoryState, .storyTrack = StoryTrack::StaffEscort, .storyStage = 1 },
        { .object = &s_StaffDone, .key = 2, .shared = true, .source = Source::StoryState, .storyTrack = StoryTrack::StaffEscort, .storyStage = 2 },
        { .object = &s_StoryFlag, .key = 3, .shared = true, .source = Source::ProgressFlag }
    });
    std::string s_Name;
    uint32_t s_Target = 0;
    const Fired s_Escort { 1, PinId("OnCurrent") }, s_Done { 2, PinId("OnCurrent") }, s_Flag { 3, PinId("OnTrue") };
    CHECK(PrepareReplay(s_Done, s_Name, s_Target) == Replay::Input && s_Target == PinId("SetCurrent"));
    CHECK(PrepareReplay(s_Escort, s_Name, s_Target) == Replay::Input);
    CommitReplay(s_Done);
    CHECK(PrepareReplay(s_Escort, s_Name, s_Target) == Replay::Skip);
    CHECK(PrepareReplay(s_Flag, s_Name, s_Target) == Replay::Input && s_Target == PinId("SetTrue"));
    CHECK(PrepareReplay(s_Flag, s_Name, s_Target) == Replay::Input);
    CommitReplay(s_Flag);
    CHECK(PrepareReplay(s_Flag, s_Name, s_Target) == Replay::Repeat);
    Clear();
}

// The guest reached a milestone, and the host did not take it: reached again, it is asked for again. It
// was a repeat for the rest of the mission before, and only the host could still reach it.
TEST(Script_AMilestoneTheHostDidNotTakeIsToldWhenReachedAgain) {
    int s_Flag;
    SetWatched({ { .object = &s_Flag, .key = 3, .shared = true, .source = Source::ProgressFlag } });
    const auto s_Reach = [&] {
        OnPin(&s_Flag, PinId("OnTrue"), Value_None, 0, nullptr, false);
        std::vector<Fired> s_Told;
        Take(s_Told);
        return s_Told.size();
    };
    CHECK(s_Reach() == 1);
    CHECK(s_Reach() == 0); // a repeat
    Undone({ 3, PinId("OnTrue") });
    CHECK(s_Reach() == 1);
    Undone({ 4, PinId("OnTrue") }); // never seen: nothing to take back
    Clear();
}

TEST(ActNotice_EveryReasonHasItsWords) {
    using coop::ActVerdict;
    std::set<std::string> s_Texts;
    for (const auto v : { ActVerdict::Impossible, ActVerdict::Busy, ActVerdict::AlreadySo, ActVerdict::TooMany, ActVerdict::Ended })
        s_Texts.insert(ActNotice(v));
    CHECK(s_Texts.size() == 5 && !s_Texts.contains(""));
}

// A partner's line ends in this game's scene too. Mission state hangs off line ends: in Dartmoor,
// Diana's narration's AudioDone sets "47 has ID'd Alexa" and similar flags, and an actor one-liner's
// OnCompleted/OnAborted return its template to Wait/Idle. The output hook dispatches a partner's
// line's start and end inside a ReplayScope (HitmanCoop.cpp, OnSignalOutputPin): they reach this
// game's scene, and what they set off here counts as the partner's, so none of it is told back.
TEST(Script_ProgressHungOffAPartnersLineRunsInTheReceiversGame) {
    int s_Line, s_Flag;
    SetWatched({
        { .object = &s_Line, .key = 1, .shared = true, .source = Source::Conversation },
        { .object = &s_Flag, .key = 2, .shared = true, .source = Source::ProgressFlag }
    });

    // Receiver: the cue for that line is replayed and committed (SdkWorld.cpp, ApplyPeerScriptPin).
    const Fired s_Cue { 1, PinId("OnStart") };
    std::string s_Name;
    uint32_t s_Target = 0;
    REQUIRE(PrepareReplay(s_Cue, s_Name, s_Target) == Replay::Input && s_Target == PinId("Start"));
    StartPeerVoice(&s_Line, false);
    TagPeerVoice(&s_Line, 5);
    CommitReplay(s_Cue);

    // The line plays out (or is culled, which fires both pins inside Start): each output is the
    // partner's, dispatched with what it sets off in a ReplayScope.
    for (const uint32_t s_Pin : { PinId("OnStart"), PinId("OnCompleted") }) {
        REQUIRE(PeerVoiceOutput(&s_Line, s_Pin) == LineOutput::Partners);
        const ReplayScope s_Scope;
        OnPin(&s_Line, s_Pin, Value_None, 0, nullptr, false);
        OnPin(&s_Flag, PinId("OnTrue"), Value_None, 0, nullptr, false);
    }
    std::vector<Fired> s_Echo;
    CHECK_MSG(!Take(s_Echo), "what a partner's line set off in the receiver's game was told back to the partner");
    // The partner's own message for the flag it set is then the same flag.
    CHECK(PrepareReplay({ 2, PinId("OnTrue") }, s_Name, s_Target) == Replay::Repeat);

    // The line ended: the same line started by the receiver's own scene is the receiver's.
    CHECK(PeerVoiceOutput(&s_Line, PinId("OnStart")) == LineOutput::Ours);
    CHECK(PeerVoiceOutput(&s_Line, PinId("OnCompleted")) == LineOutput::Ours);
    Clear();
}

// ZActor::Speak only queues a line (HITMAN3.exe+0x155f91..0x156031); OnStart fires when playback
// begins, which can be well after the replayed Start. A replay the game took (it has a voice
// handle) stays the partner's until it ends, however long the speaker takes: its late start is
// not sent back to the partner as this game's, and its end is still the partner's.
TEST(Script_APartnersLineThatStartsLateStaysThePartners) {
    int s_Line;
    SetWatched({ { .object = &s_Line, .key = 1, .shared = true, .source = Source::Conversation } });
    const Fired s_Cue { 1, PinId("OnStart") };
    std::string s_Name;
    uint32_t s_Target = 0;
    REQUIRE(PrepareReplay(s_Cue, s_Name, s_Target) == Replay::Input);
    StartPeerVoice(&s_Line, false);
    TagPeerVoice(&s_Line, 5);
    CommitReplay(s_Cue);

    std::this_thread::sleep_for(std::chrono::milliseconds(1600));

    CHECK(PeerVoiceActive(&s_Line));
    const bool s_Partners = PeerVoiceOutput(&s_Line, PinId("OnStart")) == LineOutput::Partners;
    if (s_Partners) {
        const ReplayScope s_Scope;
        OnPin(&s_Line, PinId("OnStart"), Value_None, 0, nullptr, false);
    }
    else {
        OnPin(&s_Line, PinId("OnStart"), Value_None, 0, nullptr, false);
    }
    std::vector<Fired> s_Echo;
    CHECK_MSG(!Take(s_Echo), "the partner's line, started late, was queued to be sent back to the partner as ours");
    CHECK(s_Partners);
    CHECK(PeerVoiceOutput(&s_Line, PinId("OnCompleted")) == LineOutput::Partners);
    Clear();
}

// A line that a partner's line starts in this game (its end reaches this scene inside a
// ReplayScope, and the scene starts the next line) is the partner's too: the partner starts that
// line itself, so its start is not told back, and its own end is dispatched as the partner's.
// Otherwise a conversation could bounce between the games, each replaying the other's next line.
TEST(Script_ALineStartedByAPartnersLineIsThePartners) {
    int s_First, s_Next, s_Own, s_Narrator;
    SetWatched({
        { .object = &s_First, .key = 1, .shared = true, .source = Source::Conversation },
        { .object = &s_Next, .key = 2, .shared = true, .source = Source::Conversation },
        { .object = &s_Own, .key = 3, .shared = true, .source = Source::Conversation },
        { .object = &s_Narrator, .key = 4, .shared = true, .source = Source::Narrator }
    });
    StartPeerVoice(&s_First, false);
    TagPeerVoice(&s_First, 3);
    REQUIRE(PeerVoiceOutput(&s_First, PinId("OnCompleted")) == LineOutput::Partners);
    {
        const ReplayScope s_Scope;
        ChainPeerVoice(&s_Next, PinId("Stop"));
        CHECK(!PeerVoiceActive(&s_Next));
        ChainPeerVoice(&s_Next, PinId("Start"));
        ChainPeerVoice(&s_Narrator, PinId("Trigger"));
    }
    // Outside a replay, a Start is this game's own.
    ChainPeerVoice(&s_Own, PinId("Start"));
    CHECK(!PeerVoiceActive(&s_Own));
    CHECK(TellsLineStart(&s_Own, 9));

    // The handle polling sees the line's new handle a frame later: not told, and still the partner's.
    CHECK(!TellsLineStart(&s_Next, 8));
    CHECK(!TellsLineStart(&s_Next, 8));
    CHECK(PeerVoiceActive(&s_Next));
    REQUIRE(PeerVoiceOutput(&s_Next, PinId("OnStart")) == LineOutput::Partners);
    {
        const ReplayScope s_Scope;
        OnPin(&s_Next, PinId("OnStart"), Value_None, 0, nullptr, false);
    }
    std::vector<Fired> s_Echo;
    CHECK_MSG(!Take(s_Echo), "a line the partner's line started here was sent back to the partner");
    CHECK(PeerVoiceOutput(&s_Next, PinId("OnCompleted")) == LineOutput::Partners);
    CHECK(TellsLineStart(&s_Next, 10));

    CHECK(PeerVoiceOutput(&s_Narrator, PinId("OnUnlocked")) == LineOutput::Partners);
    CHECK(PeerVoiceOutput(&s_Narrator, PinId("AudioDone")) == LineOutput::Partners);

    // The partner's own cue, armed just before its replayed Start, is left as it is: refused (no
    // handle), the line's next own start takes it over instead of being adopted as chained.
    StartPeerVoice(&s_Own, false);
    {
        const ReplayScope s_Scope;
        ChainPeerVoice(&s_Own, PinId("Start"));
    }
    TagPeerVoice(&s_Own, -1);
    CHECK(!TellsLineStart(&s_Own, 9));
    CHECK(!PeerVoiceActive(&s_Own));
    Clear();
}

namespace {
struct FakeDispatch {
    int calls = 0;
    bool replaying = false;
    bool operator()() {
        ++calls;
        replaying = Replaying();
        return true;
    }
};
}

// The output hook's decision: a partner's line's start and end are dispatched to this game's
// scene (not swallowed), inside a ReplayScope; this game's own, and a line both games' scenes run,
// are left to the hook's usual path.
TEST(Script_APartnersLineEndIsDispatchedInsideAReplay) {
    int s_Line, s_Both;
    SetWatched({
        { .object = &s_Line, .key = 1, .shared = true, .source = Source::Conversation },
        { .object = &s_Both, .key = 2, .shared = true, .source = Source::Conversation }
    });
    FakeDispatch s_Game;
    CHECK(!DispatchPeerVoiceOutput(&s_Line, PinId("OnCompleted"), std::ref(s_Game)));
    CHECK(s_Game.calls == 0);

    StartPeerVoice(&s_Line, false);
    TagPeerVoice(&s_Line, 3);
    for (const uint32_t s_Pin : { PinId("OnStart"), PinId("OnCompleted") }) {
        const auto s_Result = DispatchPeerVoiceOutput(&s_Line, s_Pin, std::ref(s_Game));
        CHECK_MSG(s_Result.has_value() && *s_Result, "a partner's line's start or end was swallowed or left out of the game's dispatch");
        CHECK(s_Game.replaying);
    }
    CHECK(s_Game.calls == 2);
    CHECK(!Replaying());

    // This game's own scene started it too (its Start dropped as a repeat): its end is that
    // scene's as well, so steps for this game's player (camera, hero sequence) are not blocked.
    StartPeerVoice(&s_Both, false);
    TagPeerVoice(&s_Both, 4);
    REQUIRE(RepeatsPeerVoice(&s_Both, PinId("Start")));
    CHECK(PeerVoiceOutput(&s_Both, PinId("OnStart")) == LineOutput::Shared);
    CHECK(!DispatchPeerVoiceOutput(&s_Both, PinId("OnCompleted"), std::ref(s_Game)));
    CHECK(s_Game.calls == 2);
    CHECK(!PeerVoiceActive(&s_Both));

    // A partner's replayed action starting it again is no reason to call it this game's own.
    StartPeerVoice(&s_Both, false);
    TagPeerVoice(&s_Both, 5);
    {
        const ReplayScope s_Scope;
        REQUIRE(RepeatsPeerVoice(&s_Both, PinId("Start")));
    }
    CHECK(PeerVoiceOutput(&s_Both, PinId("OnCompleted")) == LineOutput::Partners);
    Clear();
}

// The two games reach a line within moments of each other: only then is this game's own Start a
// repeat of the partner's. A replay with no voice handle known here is the partner's only until
// its start is due; a late start is then this game's.
TEST(Script_TheRepeatGuardAndAnUnknownHandlesReplayEnd) {
    int s_Tagged, s_Unknown;
    SetWatched({
        { .object = &s_Tagged, .key = 1, .shared = true, .source = Source::Conversation },
        { .object = &s_Unknown, .key = 2, .shared = true, .source = Source::Conversation }
    });
    SetLineHandleReader(&ReadRepeatHandle);
    g_RepeatHandle = 4;
    StartPeerVoice(&s_Tagged, false);
    TagPeerVoice(&s_Tagged, 4);
    StartPeerVoice(&s_Unknown, false);
    TagPeerVoice(&s_Unknown, -1);
    {
        const ReplayScope s_Scope;
        CHECK(RepeatsPeerVoice(&s_Tagged, PinId("Start")));
    }

    std::this_thread::sleep_for(std::chrono::milliseconds(3100));

    // Later, this game's own Start is new; one a partner's replayed action set off while the cue's
    // playback still holds the line is still the same start.
    {
        const ReplayScope s_Scope;
        CHECK(RepeatsPeerVoice(&s_Tagged, PinId("Start")));
    }
    CHECK(!RepeatsPeerVoice(&s_Tagged, PinId("Start")));
    SetLineHandleReader(nullptr);
    CHECK(PeerVoiceActive(&s_Tagged));
    CHECK(PeerVoiceOutput(&s_Tagged, PinId("OnStart")) == LineOutput::Partners);

    CHECK(!PeerVoiceActive(&s_Unknown));
    CHECK(PeerVoiceOutput(&s_Unknown, PinId("OnStart")) == LineOutput::Ours);
    CHECK(TellsLineStart(&s_Unknown, 6));
    Clear();
}

// Sender side, around a join or reconnect: OnPin records a line as told when it queues it, then
// UpdateScriptSync drops the cue while the games are not in sync. The caller hands such a cue back
// (Unsent): it no longer counts as told, and once the games are in sync again it is told if the
// line still plays (its voice handle is still set; a line's handle goes back to -1 when it ends),
// once, even though the handle polling sees the same start again.
TEST(Script_ALineTheSenderCouldNotTellIsToldWhenSeenAgain) {
    int s_Line, s_Ended, s_Echo;
    SetWatched({
        { .object = &s_Line, .key = 1, .shared = true, .source = Source::Conversation },
        { .object = &s_Ended, .key = 2, .shared = true, .source = Source::Conversation },
        { .object = &s_Echo, .key = 3, .shared = true, .source = Source::Conversation }
    });
    SetLineHandleReader(&ReadRepeatHandle);
    g_RepeatHandle = 2;
    OnPin(&s_Line, PinId("OnStart"), Value_None, 0, nullptr, false);
    std::vector<Fired> s_Dropped;
    REQUIRE(Take(s_Dropped) && s_Dropped.size() == 1 && IsVoice(s_Dropped[0]));
    CHECK(!Restorable(s_Dropped[0]));
    Unsent(s_Dropped[0]);

    // In sync again, the line still plays: told once, not again when the polling sees its start.
    TellHeld();
    std::vector<Fired> s_Sent;
    CHECK_MSG(Take(s_Sent) && s_Sent.size() == 1 && s_Sent[0].key == 1 && s_Sent[0].pin == PinId("OnStart"),
        "a line dropped while the games were not in sync never reaches the partner");
    OnPin(&s_Line, PinId("OnStart"), Value_None, 0, nullptr, false);
    TellHeld();
    std::vector<Fired> s_Twice;
    CHECK(!Take(s_Twice));

    // A line that ended before the games were in sync again is not told late, but its next start is.
    OnPin(&s_Ended, PinId("OnStart"), Value_None, 0, nullptr, false);
    s_Dropped.clear();
    REQUIRE(Take(s_Dropped) && s_Dropped.size() == 1);
    Unsent(s_Dropped[0]);
    g_RepeatHandle = -1;
    TellHeld();
    std::vector<Fired> s_Late;
    CHECK(!Take(s_Late));
    OnPin(&s_Ended, PinId("OnStart"), Value_None, 0, nullptr, false);
    CHECK(Take(s_Late) && s_Late.size() == 1);

    // The partner's own cue for the line, applied here meanwhile, still makes our start an echo.
    g_RepeatHandle = 4;
    OnPin(&s_Echo, PinId("OnStart"), Value_None, 0, nullptr, false);
    s_Dropped.clear();
    REQUIRE(Take(s_Dropped) && s_Dropped.size() == 1);
    CommitReplay({ 3, PinId("OnStart") });
    Unsent(s_Dropped[0]);
    OnPin(&s_Echo, PinId("OnStart"), Value_None, 0, nullptr, false);
    TellHeld();
    std::vector<Fired> s_Echoed;
    CHECK(!Take(s_Echoed));
    SetLineHandleReader(nullptr);
    Clear();
}

// Narration has no voice handle: one dropped while the games were not in sync is told once they
// are, unless its AudioDone was seen meanwhile.
TEST(Script_ANarrationTheSenderCouldNotTellIsToldWhilePlaying) {
    int s_Playing, s_Done;
    SetWatched({
        { .object = &s_Playing, .key = 1, .shared = true, .source = Source::Narrator },
        { .object = &s_Done, .key = 2, .shared = true, .source = Source::Narrator }
    });
    OnPin(&s_Playing, PinId("OnUnlocked"), Value_None, 0, nullptr, false);
    OnPin(&s_Done, PinId("OnUnlocked"), Value_None, 0, nullptr, false);
    std::vector<Fired> s_Dropped;
    REQUIRE(Take(s_Dropped) && s_Dropped.size() == 2);
    for (const auto& s_Fired : s_Dropped)
        Unsent(s_Fired);
    OnPin(&s_Done, PinId("AudioDone"), Value_None, 0, nullptr, false);

    TellHeld();
    std::vector<Fired> s_Sent;
    CHECK(Take(s_Sent) && s_Sent.size() == 1 && s_Sent[0].key == 1 && s_Sent[0].pin == PinId("OnUnlocked"));
    Clear();
}

// A narration this game plays already (its own, held while out of sync, or the partner's) is not
// started again by the partner's cue for it; once its AudioDone was seen it can be.
TEST(Script_ANarrationPlayingHereIsNotReplayedOverItself) {
    int s_Narration;
    SetWatched({ { .object = &s_Narration, .key = 1, .shared = true, .source = Source::Narrator } });
    OnPin(&s_Narration, PinId("OnUnlocked"), Value_None, 0, nullptr, false);
    std::vector<Fired> s_Dropped;
    REQUIRE(Take(s_Dropped) && s_Dropped.size() == 1);
    Unsent(s_Dropped[0]);

    std::string s_Name;
    uint32_t s_Target = 0;
    CHECK(PrepareReplay({ 1, PinId("OnUnlocked") }, s_Name, s_Target) == Replay::Skip);
    OnPin(&s_Narration, PinId("AudioDone"), Value_None, 0, nullptr, false);
    CHECK(PrepareReplay({ 1, PinId("OnUnlocked") }, s_Name, s_Target) == Replay::Input);
    Clear();
}

namespace {
int32_t ReadUnknownHandle(void*) { return c_HandleUnknown; }
void* g_StillPlaying = nullptr;
int32_t ReadEndedHandle(void* p_Line) { return p_Line == g_StillPlaying ? 7 : -1; }
}

// On a game build where the voice handle can't be read, a held line counts as playing for a while.
TEST(Script_AHeldLineWithAnUnknownHandleIsToldSoon) {
    int s_Line;
    SetWatched({ { .object = &s_Line, .key = 1, .shared = true, .source = Source::Conversation } });
    SetLineHandleReader(&ReadUnknownHandle);
    OnPin(&s_Line, PinId("OnStart"), Value_None, 0, nullptr, false);
    std::vector<Fired> s_Dropped;
    REQUIRE(Take(s_Dropped) && s_Dropped.size() == 1);
    Unsent(s_Dropped[0]);
    TellHeld();
    std::vector<Fired> s_Sent;
    CHECK(Take(s_Sent) && s_Sent.size() == 1);
    SetLineHandleReader(nullptr);
    Clear();
}

// A long time out of sync fills the held list with lines that ended long ago: they make room, so a
// line still playing from early on and a narration started last are both told.
TEST(Script_EndedHeldLinesMakeRoomForNewOnes) {
    constexpr int c_Lines = 70;
    int s_Lines[c_Lines];
    int s_Narration;
    g_StillPlaying = &s_Lines[0];
    std::vector<Watched> s_Watched;
    for (int i = 0; i < c_Lines; ++i)
        s_Watched.push_back({ .object = &s_Lines[i], .key = static_cast<uint64_t>(i + 1), .shared = true, .source = Source::Conversation });
    s_Watched.push_back({ .object = &s_Narration, .key = 1000, .shared = true, .source = Source::Narrator });
    SetWatched(s_Watched);
    SetLineHandleReader(&ReadEndedHandle);

    for (int i = 0; i < c_Lines; ++i)
        OnPin(&s_Lines[i], PinId("OnStart"), Value_None, 0, nullptr, false);
    OnPin(&s_Narration, PinId("OnUnlocked"), Value_None, 0, nullptr, false);
    std::vector<Fired> s_Dropped;
    REQUIRE(Take(s_Dropped) && s_Dropped.size() == c_Lines + 1);
    for (const auto& s_Fired : s_Dropped)
        Unsent(s_Fired);

    TellHeld();
    std::vector<Fired> s_Sent;
    CHECK_MSG(Take(s_Sent) && s_Sent.size() == 2 && s_Sent[0].key == 1 && s_Sent[1].key == 1000,
        "a line still playing, or a narration started after many lines while out of sync, was not held");
    g_StillPlaying = nullptr;
    SetLineHandleReader(nullptr);
    Clear();
}

// A partner's disguise changed the answer of "47 is Investigator", and the step reading it kept its
// old one: the objective stayed until the step was told to look again.
TEST(StepReaders_TheNearestReaderOnTheWayToAStepIsTold) {
    int disguise, area, silent, wrapper, step, otherStep, scene, sceneOp;
    MissionGraph::StepReaders g;
    g.Step(&step);
    g.Step(&otherStep);
    g.Reads(&step, &disguise);
    g.Reads(&step, &disguise); // named twice
    g.Reads(&wrapper, &area);  // an operation in between, which tells its own readers
    g.Reads(&step, &wrapper);
    g.Reads(&sceneOp, &disguise); // a scene's own condition reads the disguise too
    g.Reads(&scene, &sceneOp);
    g.Reads(&silent, &area); // cannot be told: the reader above it is
    g.Reads(&otherStep, &silent);
    const auto Can = [&](const void* p) { return p != &silent; };
    CHECK(g.Nearest(&disguise, Can) == std::vector<const void*> { &step });
    CHECK((g.Nearest(&area, Can) == std::vector<const void*> { &wrapper, &otherStep }));
    CHECK(g.Nearest(&step, Can).empty());
    CHECK(g.Nearest(&scene, Can).empty());
}

// The partner goes from one disguise to another: one answer falls, one rises. Whoever takes either must
// not be asked while neither holds, so what ends up false comes last. A key's own changes keep their
// order: a partner who ran through an area in one go entered it before leaving it.
TEST(Presence_WhatEndsUpFalseComesLast) {
    using Changes = std::vector<std::pair<uint64_t, bool>>;
    Changes a { { 1, false }, { 2, true } };
    CHECK(MissionPresence::FallsLast(a) == 1 && (a == Changes { { 2, true }, { 1, false } }));
    Changes b { { 3, true }, { 3, false }, { 1, false }, { 1, true }, { 2, true } };
    CHECK(MissionPresence::FallsLast(b) == 4 && (b == Changes { { 3, true }, { 1, false }, { 1, true }, { 2, true }, { 3, false } }));
    Changes c { { 1, false }, { 1, false } };
    CHECK(MissionPresence::FallsLast(c) == 1 && c.size() == 2);
    Changes d;
    CHECK(MissionPresence::FallsLast(d) == 0);
}

TEST(StepReaders_AReaderThatReadsItselfEnds) {
    int a, b, step;
    MissionGraph::StepReaders g;
    g.Reads(&b, &a);
    g.Reads(&a, &b);
    CHECK(g.Nearest(&a, [](const void*) { return true; }).empty()); // leads to no step
    g.Step(&step);
    g.Reads(&step, &b);
    CHECK(g.Nearest(&a, [](const void*) { return false; }).empty());
    CHECK(g.Nearest(&a, [](const void*) { return true; }) == std::vector<const void*> { &b });
}
