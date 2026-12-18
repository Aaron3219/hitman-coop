#include "MissionGraph.h"
#include "StoryAuthority.h"
#include "MissionPresence.h"
#include "TestFramework.h"
#include "WorldScript.h"

#include <chrono>
#include <functional>
#include <thread>

using namespace WorldScript;

TEST(Script_PartialFactoryKeepsOnlyUniqueMatchedEndpoints) {
    MissionGraph::Wiring w;
    w.subEntities = {{11, false}, {22, false}, {33, false}, {44, false}, {44, false}};
    const uint64_t live[] = {33, 99, 11, 44, 99};
    auto slots = w.MatchedSlots(5, [&](int i) { return live[i]; });
    CHECK((slots == std::vector<int>{2, -1, 0, -1, -1}));
    CHECK(w.MatchedSlots(2, [](int) { return 11ull; }).empty());
    CHECK(w.MatchedSlots(0, [](int) { return 0ull; }).empty());
}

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
    CHECK(PrepareReplay(s_Sent.front(), s_Name, s_Target) == Replay::Skip);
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

TEST(Story_AlternatePromptsShareOneGrantAndStaleResultsCannotFinishANewTalk) {
    StoryAuthority::Actor s_Host, s_Client;
    CHECK(s_Host.Begin(10, true, 0));
    CHECK(!s_Host.Begin(11, false, 1));
    CHECK(!s_Host.Begin(11, true, 0));
    CHECK(s_Client.Accept(10, true, 1));
    CHECK(!s_Client.Accept(10, true, 1));
    CHECK(!s_Host.End(11, 1));
    CHECK(s_Host.End(10, 1));
    CHECK(!s_Host.Begin(11, true, 0));
    CHECK(s_Host.Begin(11, false, 1));
    CHECK(!s_Host.End(10, 1));
    CHECK(s_Host.End(11, 2));
    CHECK(s_Host.Begin(10, true, 2));
    CHECK(s_Client.End(10, 1));
    CHECK(s_Client.Accept(10, true, 3));
    CHECK(!s_Client.Accept(11, false, 2));
}

TEST(Story_DecisionsAreRoleCheckedAndCannotAddressAnUnrelatedActor) {
    using StoryAuthority::Message;
    CHECK(Message::Parse("R 123 456 0 7", true).has_value());
    CHECK(!Message::Parse("R 123 456 0 7", false));
    CHECK(Message::Parse("G 123 456 1 7", false).has_value());
    CHECK(!Message::Parse("G 123 456 1 7", true));
    CHECK(!Message::Parse("G 123 456 1", false));
    CHECK(!Message::Parse("R 123 456 0 0", true));
    CHECK(!Message::Parse("D 123 456 0", true));
    CHECK(!Message::Parse("D 123 0 2", true));
    CHECK(!Message::Parse("C 123 456 2 trailing", false));
    CHECK(!Message::Parse("R 123 -1 0", true));
    CHECK(!Message::Parse("X 123 456 1", true));
    CHECK(Message::Parse("S 123 456 3", false).has_value());
    CHECK(!Message::Parse("S 123 456 3", true));
    StoryAuthority::Actor s_Client;
    CHECK(s_Client.SyncIdle(3));
    CHECK(s_Client.serial == 3 && !s_Client.prompt);
    CHECK(s_Client.Accept(123, true, 4));
    CHECK(!s_Client.SyncIdle(3));
    CHECK(s_Client.serial == 4 && s_Client.prompt == 123);
}

TEST(Story_StaleSerialRecoveryDropsThePendingPress) {
    StoryAuthority::Actor s_Client;
    REQUIRE(s_Client.SyncIdle(1));
    s_Client.press = { 42, 7, 10.0, 2.f };
    CHECK(!s_Client.SyncIdle(0)); // older resync cannot clear a live press
    CHECK(s_Client.press.key == 42 && s_Client.press.token == 7);
    CHECK(s_Client.SyncIdle(2)); // host rejected the stale serial as idle
    CHECK(s_Client.serial == 2);
    CHECK(!s_Client.press.key);
    // The next press can be recorded immediately, before the two second press window.
    s_Client.press = { 42, 8, 10.1, 2.f };
    CHECK(s_Client.press.Valid(42, 8, 10.2, 2.f, true));
}

TEST(Story_MissedGrantCancellationAllowsFirstGuestRetry) {
    StoryAuthority::Actor host, guest;
    REQUIRE(host.Begin(10, false, 0));
    REQUIRE(host.End(10, 1));
    guest.press = { 10, 7, 1.0, 1.f };
    REQUIRE(guest.ObserveIdleCancellation(1));
    CHECK(!guest.press.key);
    guest.press = { 11, 8, 1.1, 1.f };
    CHECK(!guest.ObserveIdleCancellation(1));
    CHECK(guest.press.key == 11);
    REQUIRE(host.Begin(11, true, guest.serial));
    REQUIRE(guest.Accept(11, true, host.serial));
    CHECK(!guest.ObserveIdleCancellation(1));
    CHECK(!guest.ObserveIdleCancellation(3));
    CHECK(guest.prompt == 11 && guest.serial == 2);
}

TEST(Story_DroppedGrantRetryCanBeRegrantedWithNewSerial) {
    StoryAuthority::Actor s_Host, s_Client;
    REQUIRE(s_Host.Begin(10, true, 0)); // grant serial 1 is lost before the guest sees it
    CHECK(s_Host.IsRetryOfGrant(true, 0));
    CHECK(!s_Host.IsRetryOfGrant(true, 1));
    CHECK(!s_Host.IsRetryOfGrant(false, 0));
    REQUIRE(s_Host.End(10, 1));
    REQUIRE(s_Host.Begin(11, true, s_Host.serial)); // retried press may target a sibling prompt
    CHECK(s_Host.serial == 2);
    CHECK(s_Client.serial == 0);
    CHECK(s_Client.Accept(11, true, s_Host.serial));
    CHECK(s_Client.prompt == 11 && s_Client.serial == 2);
    CHECK(!s_Client.Accept(11, true, 2));
}

TEST(Story_LateHostResultIsAcceptedAfterReportTimeout) {
    StoryAuthority::Actor s_Client;
    REQUIRE(s_Client.Accept(10, true, 1));
    REQUIRE(s_Client.End(10, 1)); // report timed out and ended the prompt
    CHECK(s_Client.AcceptsLateResult(1));
    CHECK(!s_Client.AcceptsLateResult(0));
    CHECK(!s_Client.AcceptsLateResult(2));
    REQUIRE(s_Client.Begin(11, true, 1));
    CHECK(!s_Client.AcceptsLateResult(1)); // an active new grant rejects old results
}

TEST(Story_TalkWithoutPresenceBindingStillBlocksWhileGrantedOrAtDestination) {
    StoryAuthority::Actor a;
    REQUIRE(a.Begin(20, true, 0));
    CHECK(StoryAuthority::ShouldBlockTalk(true, true, a.Blocks(20, true, false), false));
    CHECK(!StoryAuthority::ShouldBlockTalk(true, false, a.Blocks(20, true, false), false));
    CHECK(a.Commit(20, 1, [] { return true; }));
    CHECK(StoryAuthority::ShouldBlockTalk(true, true, a.Blocks(21, false, true), false));
    CHECK(!StoryAuthority::ShouldBlockTalk(true, true, a.Blocks(21, false, false), false));
}

TEST(Story_NestedPromptDependenciesProtectOnlyTheirOwnGates) {
    int prompt, pred, state, flag, other;
    StoryAuthority::Dependencies graph;
    graph.Link(&prompt, &pred);
    graph.Link(&pred, &state);
    graph.Link(&pred, &flag);
    graph.Link(&state, &pred);
    StoryAuthority::Protection active;
    graph.Protect(&prompt, { { &state, 7 } }, active);
    CHECK(active.Protects(&other, 7));
    CHECK(active.Protects(&flag, 0));
    CHECK(!active.Protects(&other, 8));
    CHECK(!active.Protects(&other, 0));
}

TEST(Story_ControllerWriterMustSelectOnePublicMember) {
    int member, other;
    MissionGraph::Effects e;
    e.Add(&member, true);
    CHECK(e.SingleState() == &member);
    CHECK(!e.SingleWriter());
    e.Add(&other, true);
    CHECK(!e.SingleState());
    MissionGraph::Effects unknown;
    unknown.Add(&member, true);
    unknown.Add(nullptr, true);
    CHECK(!unknown.SingleState());
}

TEST(Story_OverlappingCastsReserveOnlyTheirSharedParticipants) {
    StoryAuthority::Cast a, b, separate;
    a.Include(0);
    b.Include(0);
    CHECK(!a.Overlaps(b));
    a.Include(10);
    a.Include(11);
    b.Include(11);
    b.Include(12);
    separate.Include(15);
    CHECK(a.Overlaps(b));
    CHECK(!a.Overlaps(separate));
    CHECK(!a.Contains(12));
}

TEST(Story_PromptSnapshotRequiresAValidActorAndKey) {
    using StoryAuthority::ConsumedPrompt;
    const ConsumedPrompt p { 11, 42 };
    const auto decoded = ConsumedPrompt::Parse(p.Encode());
    REQUIRE(decoded);
    CHECK(decoded->actor == 11 && decoded->key == 42);
    CHECK(!ConsumedPrompt::Parse("U 11 -1"));
    CHECK(!ConsumedPrompt::Parse("U 0 42"));
    CHECK(!ConsumedPrompt::Parse("U 11 42 extra"));
}

TEST(Story_ProgressOutlivesMovementButNeverReopensConsumedPrompts) {
    StoryAuthority::Actor a;
    a.Consume(11);
    a.ObserveContinuation(1., true);
    a.ObserveContinuation(6., false);
    CHECK(a.Directs(false));
    a.ObserveContinuation(7., true);
    a.ObserveContinuation(8., false);
    CHECK(a.Directs(false));
    a.ObserveContinuation(14., false);
    CHECK(!a.Directs(false));
    CHECK(a.Blocks(11, true, false));
    CHECK(!a.Blocks(12, true, false));
}

TEST(Story_SharedReachabilityDoesNotConsumeAnUnplayedAlternative) {
    StoryAuthority::InteractionCoordinator c;
    REQUIRE(c.Begin(10, false, 0));
    c.ObserveDone(3);
    REQUIRE(c.Commit(10, 1, [] { return true; }));
    c.ConfirmChoice(10);
    CHECK(c.Blocks(10, true, false));
    // Both prompts can reach D, but only 11 can also reach E.
    CHECK(!c.Blocks(11, true, false));
    REQUIRE(c.Begin(11, true, 1));
}

TEST(Story_ResetAfterDoneWinsEvenWhenDrainedFirstOrDuringVerification) {
    int scene, root;
    SetWatched({ { .object = &scene, .key = 42, .shared = true, .source = Source::StoryScene } });
    SetTalkAuthority(true);
    BindTalkReset(&root, nullptr, 10);
    for (int order = 0; order < 3; ++order) {
        StoryAuthority::InteractionCoordinator c;
        REQUIRE(c.Begin(10, false, 0));
        ArmTalk(42, 1);
        OnPin(&scene, PinId("OnStart"), Value_None, 0, nullptr, false);
        if (order == 0)
            ObserveTalkReset(&root, PinId("Reset"), true);
        OnPin(&scene, PinId("OnDone"), Value_None, 0, nullptr, false);
        if (order == 1)
            ObserveTalkReset(&root, PinId("Reset"), true);
        for (auto [key, sequence] : TakeTalkResets())
            c.ObserveReset(key, sequence);
        const auto done = TakeTalkCompletions();
        REQUIRE(done.size() == 1 && done.front().ForGrant(42, 1));
        c.ObserveDone(done.front().sequence);
        if (order == 2) {
            ObserveTalkReset(&root, PinId("Reset"), true);
            for (auto [key, sequence] : TakeTalkResets())
                c.ObserveReset(key, sequence);
        }
        REQUIRE(c.Commit(10, 1, [] { return true; }));
        c.ConfirmChoice(10);
        CHECK(c.Blocks(10, true, false) == (order == 0));
    }
    SetWatched({});
}

TEST(Story_GrantReservesCastAndWaitsForEveryDriver) {
    using namespace StoryAuthority;
    InteractionCoordinator c;
    Cast cast;
    cast.Include(1);
    cast.Include(2);
    REQUIRE(c.Request(10, true, 0, 77, cast, 2.));
    CHECK(c.Reserves(2));
    CHECK(!c.Request(11, false, 0, 0, cast, 2.1));
    CHECK(c.Advance(2.2, true, [](uint64_t id) { return id == 1; }) == GrantDecision::Waiting);
    CHECK(!c.prompt && c.serial == 0);
    CHECK(c.Advance(2.5, true, [](uint64_t) { return true; }) == GrantDecision::Granted);
    CHECK(c.prompt == 10 && c.serial == 1 && c.Reserves(2));
    REQUIRE(c.End(10, 1));
    CHECK(!c.Reserves(2));
    REQUIRE(c.Request(12, false, 1, 0, cast, 3.));
    CHECK(c.Advance(5., true, [](uint64_t) { return true; }) == GrantDecision::Refused);
    CHECK(!c.Reserves(1) && c.serial == 1);
    REQUIRE(c.Request(12, false, 1, 0, cast, 6.));
    CHECK(c.Advance(6.1, false, [](uint64_t) { return true; }) == GrantDecision::Refused);
    CHECK(c.serial == 1 && !c.prompt);
}

TEST(Story_RejectionOnlyClearsTheMatchingGuestPress) {
    using namespace StoryAuthority;
    CHECK(!Message::Parse("N 10 5 0 42", true));
    CHECK(!Message::Parse("N 10 5 0 0", false));
    const auto rejected = Message::Parse("N 10 5 0 42", false);
    REQUIRE(rejected);
    InteractionCoordinator c;
    c.press = { 10, 43, 2., 1.f };
    CHECK(!c.RejectPress(10, rejected->token));
    CHECK(!c.RejectPress(11, 43));
    CHECK(c.RejectPress(10, 43));
    CHECK(!c.press.key);
}

TEST(Story_LeavingEscortStateDoesNotRewindProgress) {
    StoryAuthority::Actor a;
    REQUIRE(a.Begin(10, true, 0));
    REQUIRE(a.Commit(10, 1, [] { return true; }));
    a.Consume(10);
    a.Consume(11); // another introduction leading to the same transition
    CHECK(a.Directs(false));
    CHECK(a.Blocks(10, true, false));
    CHECK(a.Blocks(11, true, false));
    CHECK(!a.Blocks(12, true, false));
    CHECK(!a.Begin(11, false, 1));
    REQUIRE(a.Begin(12, true, 1));
    REQUIRE(a.End(12, 2));
    CHECK(a.Directs(false));
    CHECK(a.Blocks(11, true, false));
    a.ResetPrompt(11);
    CHECK(!a.Blocks(11, true, false));
    CHECK(a.Blocks(10, true, false));
    a.ResetPrompt(10);
    CHECK(!a.Directs(false));
}

TEST(Story_ResetOnlyRearmsTheBoundPrompt) {
    int root, fork, other;
    SetWatched({});
    SetTalkAuthority(true);
    BindTalkReset(&root, &fork, 42);
    ObserveTalkReset(&other, PinId("Reset"), true);
    ObserveTalkReset(&root, PinId("Reset"), false);
    ObserveTalkReset(&fork, PinId("In"), false);
    CHECK(TakeTalkResets().empty());
    ObserveTalkReset(&root, PinId("Reset"), true);
    ObserveTalkReset(&fork, PinId("In"), true);
    ObserveTalkReset(&fork, PinId("Out01"), false);
    const auto resets = TakeTalkResets();
    CHECK(resets.size() == 1 && resets.contains(42));
    CHECK(TakeTalkResets().empty());
    SetWatched({});
}

TEST(Story_CancelAndFailedReplayReleaseDirectionButKeepSerial) {
    StoryAuthority::Actor a;
    REQUIRE(a.Begin(10, true, 0));
    CHECK(a.Directs(true));
    CHECK(a.Directs(false)); // active grant always directs
    CHECK(a.End(10, 1));
    CHECK(!a.Directs(true));
    CHECK(!a.Directs(false));
    CHECK(!a.Begin(10, true, 0));
    REQUIRE(a.Begin(10, true, 1));
    CHECK(!a.Commit(10, 2, [] { return false; }));
    CHECK(!a.Directs(true));
    CHECK(!a.Directs(false));
    CHECK(!a.completed);
    REQUIRE(a.Begin(10, true, 2));
    CHECK(a.Commit(10, 3, [] { return true; }));
    CHECK(!a.Commit(10, 3, [] { return true; }));
    CHECK(a.Directs(true));
    CHECK(!a.Directs(false)); // destination absent or finished, proximity can decide again
}

TEST(Story_OnlyFreshMatchingPressCanActivate) {
    StoryAuthority::Press p { 42, 7, 10.0, 2.f };
    CHECK(p.Valid(42, 7, 10.2, 2.f, true));
    CHECK(!p.Valid(42, 6, 10.2, 2.f, true));
    CHECK(!p.Valid(41, 7, 10.2, 2.f, true));
    CHECK(!p.Valid(42, 7, 13.0, 2.f, true));
    CHECK(!p.Valid(42, 7, 10.2, 4.f, true));
    CHECK(!p.Valid(42, 7, 10.2, 2.f, false));
    CHECK(!StoryAuthority::Press{}.Valid(42, 7, 0., 0.f, true));
}

TEST(Story_CommitWaitsForWholeSnapshotAndRecoversAfterLoss) {
    StoryAuthority::GateReceiver r;
    CHECK(!r.Take("1 0 2\nD 10 20 1\n"));
    CHECK(r.Take("1 1 2\nstate\n") == "D 10 20 1\nstate\n");
    CHECK(!r.Take("2 0 3\nold\n"));
    CHECK(!r.Take("2 2 3\nend\n"));
    CHECK(r.Take("3 0 1\nfresh\n") == "fresh\n");
    CHECK(!r.Take("2 1 3\nlate\n"));
    CHECK(!r.Take("4 0 0\ninvalid\n"));
}

TEST(Story_MissingReportRetriesAreBounded) {
    StoryAuthority::Report r;
    r.Start(true, 10.);
    CHECK(r.Waiting(10.2));
    CHECK(!r.Retry(10.2));
    CHECK(r.Retry(11.));
    CHECK(!r.Retry(11.1));
    CHECK(!r.Waiting(14.));
}

TEST(Story_ReplicaReconcilesAReenteredStateWithoutReplayingOldDestinations) {
    StoryAuthority::States s_States;
    CHECK(s_States.Select(1, 10));
    CHECK(!s_States.Select(1, 10));
    CHECK(s_States.Select(2, 20));
    CHECK(s_States.Select(1, 11));
    CHECK(!s_States.Wanted(1, 10));
    CHECK(s_States.Wanted(1, 11));
    CHECK(s_States.Wanted(2, 20));
    CHECK(s_States.Select(1, 10));
    CHECK(!s_States.Wanted(1, 11));
}

TEST(Story_ActiveGrantBlocksBothAlternativesUntilCancelOrNativeProgress) {
    StoryAuthority::Actor s_Actor;
    REQUIRE(s_Actor.Begin(20, true, 0));
    CHECK(s_Actor.Blocks(20, true, false));
    CHECK(s_Actor.Blocks(21, true, false));
    CHECK(s_Actor.Blocks(21, false, false));
    CHECK(!s_Actor.Blocks(20, false, false));
    CHECK(s_Actor.Blocks(20, false, false, true));
    CHECK(s_Actor.Blocks(20, true, false, true));
    REQUIRE(s_Actor.End(20, 1));
    CHECK(!s_Actor.Blocks(20, false, false, true));
    CHECK(!s_Actor.Blocks(21, false, false));
    CHECK(s_Actor.Blocks(21, false, true));
    CHECK(!s_Actor.Blocks(21, false, false));
}

TEST(Script_AuthorityDefersNativePressUntilGranted) {
    int s_Request;
    SetWatched({ { .object = &s_Request, .key = 7, .source = Source::LocalStoryActivation } });
    CHECK(!BlocksReplay(&s_Request, PinId("SetTrue")));
    SetTalkAuthority(true);
    CHECK(!BlocksReplay(&s_Request, PinId("SetTrue")));
    SetTalkResolved(&s_Request, true);
    CHECK(BlocksReplay(&s_Request, PinId("SetTrue")));
    CHECK(BlocksReplay(&s_Request, PinId("SetTrue")));
    CHECK(!BlocksReplay(&s_Request, PinId("SetFalse")));
    CHECK(TakeTalkRequests() == std::vector<uint64_t>{ 7 });
    {
        TalkGrant s_Grant(&s_Request);
        CHECK(!BlocksReplay(&s_Request, PinId("SetTrue")));
    }
    CHECK(BlocksReplay(&s_Request, PinId("SetTrue")));
    SetTalkAuthority(false);
    CHECK(TakeTalkRequests().empty());
    CHECK(!BlocksReplay(&s_Request, PinId("SetTrue")));
    Clear();
}

TEST(Script_TalkActivationKeyOnlyNamesConversationRequests) {
    int s_Request, s_Action;
    SetWatched({
        { .object = &s_Request, .key = 11, .source = Source::LocalStoryActivation },
        { .object = &s_Action, .key = 12, .source = Source::Action }
    });
    CHECK(TalkActivationKey(&s_Request) == 11);
    CHECK(TalkActivationKey(&s_Action) == 0);
    CHECK(TalkActivationKey(nullptr) == 0);
    Clear();
}

TEST(Script_AuthorityDefersNativeSetValuePressButNotItsReset) {
    int s_Request;
    SetWatched({ { .object = &s_Request, .key = 9, .source = Source::LocalStoryActivation } });
    SetTalkAuthority(true);
    SetTalkResolved(&s_Request, true);
    CHECK(!BlocksReplay(&s_Request, PinId("SetValue"), false));
    CHECK(TakeTalkRequests().empty());
    CHECK(BlocksReplay(&s_Request, PinId("SetValue"), true));
    CHECK(TakeTalkRequests() == std::vector<uint64_t>{ 9 });
    SetPeerTalkBlocked(&s_Request, true);
    CHECK(!BlocksReplay(&s_Request, PinId("SetValue"), false));
    CHECK(BlocksReplay(&s_Request, PinId("SetValue"), true));
    {
        ReplayScope s_Replay;
        CHECK(BlocksReplay(&s_Request, PinId("SetValue"), true));
        CHECK(!BlocksReplay(&s_Request, PinId("SetValue"), false));
    }
    {
        TalkGrant s_Grant(&s_Request);
        CHECK(!BlocksReplay(&s_Request, PinId("SetValue"), true));
    }
    CHECK(TalkActivationInput(PinId("Activate")));
    CHECK(TalkActivationInput(PinId("Trigger")));
    CHECK(TalkActivationInput(PinId("Start")));
    CHECK(TalkActivationInput(PinId("SetCurrent")));
    CHECK(TalkActivationInput(PinId("SetValue"), true));
    CHECK(!TalkActivationInput(PinId("SetValue"), false));
    CHECK(!TalkActivationInput(PinId("SetFalse")));
    Clear();
}

TEST(Script_TalkAuthorityDoesNotBlockWhenScriptSharingIsOff) {
    int s_Request;
    SetWatched({ { .object = &s_Request, .key = 13, .source = Source::LocalStoryActivation } });
    SetTalkAuthority(true);
    SetTalkResolved(&s_Request, true);
    SetShared(false);
    CHECK(!BlocksReplay(&s_Request, PinId("SetTrue")));
    CHECK(TakeTalkRequests().empty());
    SetShared(true);
    CHECK(BlocksReplay(&s_Request, PinId("SetTrue")));
    CHECK(TakeTalkRequests() == std::vector<uint64_t>{ 13 });
    Clear();
}

TEST(Story_OnlyPassiveMissionOutcomesUsePropertyFallback) {
    using StoryAuthority::CanWriteOutcomeProperty;
    CHECK(CanWriteOutcomeProperty(true, true, false));
    CHECK(!CanWriteOutcomeProperty(false, true, false)); // derived condition
    CHECK(!CanWriteOutcomeProperty(true, false, false)); // prerequisite only
    CHECK(!CanWriteOutcomeProperty(true, true, true));   // native input dispatched
}

TEST(Story_GateCorrectionIsBoundedAndStopsForAnUnwritableValue) {
    StoryAuthority::GateCorrection s_Missing;
    CHECK(s_Missing.Due(false, 10.0));
    CHECK(s_Missing.Begin(10.0));
    s_Missing.Missing();
    CHECK(s_Missing.Failed());
    CHECK(!s_Missing.Due(false, 100.0));
    // A new host result may be writable where the old one was not.
    CHECK(s_Missing.Due(true, 100.0));
    CHECK(s_Missing.Begin(100.0));
    CHECK(s_Missing.ApplyResult(true));
    CHECK(!s_Missing.Failed());

    StoryAuthority::GateCorrection s_Unchanged;
    CHECK(s_Unchanged.Due(true, 0.0));
    for (unsigned s_I = 0; s_I < 6; ++s_I) {
        CHECK(s_Unchanged.Due(true, s_I * 0.5));
        CHECK(s_Unchanged.Begin(s_I * 0.5) == (s_I == 0));
        CHECK(!s_Unchanged.ApplyResult(false));
        CHECK(s_Unchanged.Failed() == (s_I == 5));
    }
    CHECK(!s_Unchanged.Due(true, 100.0));
    // A new host value resets the attempt budget.
    CHECK(s_Unchanged.Due(false, 100.0));
    CHECK(s_Unchanged.Begin(100.0));
    CHECK(!s_Unchanged.Failed());
    // Returning to the earlier controller member after a refusal re-enters.
    s_Unchanged = {};
    CHECK(s_Unchanged.Due(true, 200.0));
    CHECK(s_Unchanged.Begin(200.0));
    CHECK(!s_Unchanged.Failed());
}

TEST(Script_GrantCompletionIsSeparateFromReplayAndAudio) {
    int s_Scene;
    SetWatched({ { .object = &s_Scene, .key = 42, .shared = true, .source = Source::StoryScene } });
    SetTalkAuthority(true);
    {
        ReplayScope s_Scope;
        OnPin(&s_Scene, PinId("OnDone"), Value_None, 0, nullptr, false);
    }
    OnPin(&s_Scene, PinId("AudioDone"), Value_None, 0, nullptr, false);
    CHECK(TakeTalkCompletions().empty());
    OnPin(&s_Scene, PinId("OnDone"), Value_None, 0, nullptr, false);
    const auto s_Retry = TalkCompletionCursor();
    OnPin(&s_Scene, PinId("OnDone"), Value_None, 0, nullptr, false);
    const auto s_Events = TakeTalkCompletions();
    REQUIRE(s_Events.size() == 2);
    CHECK(!s_Events[0].Matches(42, s_Retry));
    CHECK(s_Events[0].Matches(42, s_Retry - 1));
    CHECK(s_Events[1].Matches(42, s_Retry));
    CHECK(!s_Events[1].Matches(43, s_Retry));
    Clear();
}

TEST(Script_PeerTalkStopsAnotherPressOnlyForItsOwnPrompt) {
    int s_Request, s_Other;
    const std::vector<Watched> s_Watched {
        { .object = &s_Request, .key = 1, .source = Source::LocalStoryActivation },
        { .object = &s_Other, .key = 2, .source = Source::LocalStoryActivation }
    };
    SetWatched(s_Watched);
    SetPeerTalkBlocked(&s_Request, true);
    CHECK(BlocksReplay(&s_Request, PinId("SetTrue")));
    CHECK(!BlocksReplay(&s_Request, PinId("SetFalse")));
    CHECK(!BlocksReplay(&s_Other, PinId("SetTrue")));
    SetPeerTalkBlocked(&s_Request, false);
    CHECK(!BlocksReplay(&s_Request, PinId("SetTrue")));
    SetPeerTalkBlocked(&s_Request, true);
    SetWatched(s_Watched);
    CHECK(!BlocksReplay(&s_Request, PinId("SetTrue")));
    Clear();
}

TEST(Script_PromptAvailabilityTracksPlaybackTerminationAndReset) {
    MissionPresence::State s_Prompt;
    CHECK(s_Prompt.TakeLocal(MissionPresence::TalkBlocked(true, false, false)));
    CHECK(!s_Prompt.TakeLocal(MissionPresence::TalkBlocked(false, true, false)));
    CHECK(!s_Prompt.TakeLocal(MissionPresence::TalkBlocked(false, false, true)));
    CHECK(s_Prompt.TakeLocal(MissionPresence::TalkBlocked(false, false, false)));
    CHECK(!s_Prompt.Active());
    CHECK(s_Prompt.SetPeer(true));
    CHECK(!s_Prompt.TakeLocal(MissionPresence::TalkBlocked(false, false, false)));
    CHECK(s_Prompt.SetPeer(false));
    CHECK(!s_Prompt.Active());
}

TEST(Script_PromptStateIncludesExitsOutsideItsEnableConditions) {
    int s_Wait, s_Active, s_Finished, s_Other;
    std::unordered_set<const void*> s_Gates { &s_Wait };
    const std::array<const void*, 3> s_States { &s_Wait, &s_Active, &s_Finished };
    const std::array<const void*, 1> s_Unrelated { &s_Other };
    MissionGraph::IncludeControllerStates(s_Gates, s_States);
    MissionGraph::IncludeControllerStates(s_Gates, s_Unrelated);
    CHECK(s_Gates.contains(&s_Active));
    CHECK(s_Gates.contains(&s_Finished));
    CHECK(!s_Gates.contains(&s_Other));
}

TEST(Script_TalkToKeepsTheRequestLocalAndSharesTheFinishedConversation) {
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
    CHECK(PrepareReplay(s_Done, s_Name, s_Target) == Replay::Skip);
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
    CHECK(PrepareReplay(s_Completed, s_Name, s_Target) == Replay::Skip);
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
    CHECK(PrepareReplay(s_Flag, s_Name, s_Target) == Replay::Skip);
    Clear();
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
    CHECK(PrepareReplay({ 2, PinId("OnTrue") }, s_Name, s_Target) == Replay::Skip);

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

TEST(Story_GrantReceiptPreventsRetryReplacingAcceptedConversation) {
    StoryAuthority::Actor a;
    REQUIRE(a.Begin(10, true, 0));
    CHECK(!a.Acknowledge(11, 1));
    CHECK(!a.Acknowledge(10, 2));
    CHECK(a.Acknowledge(10, 1));
    CHECK(!a.IsRetryOfGrant(true, 0));
    CHECK(StoryAuthority::Message::Parse("A 10 5 1", true).has_value());
    CHECK(!StoryAuthority::Message::Parse("A 10 5 1", false));
    CHECK(a.End(10, 1));
    CHECK(!a.Acknowledge(10, 1));
}

TEST(Story_PresenceWriterPreservesInvertedTarget) {
    CHECK(!StoryAuthority::WriterValue(PinId("SetFalse"), PinId("SetTrue")));
    CHECK(StoryAuthority::WriterValue(PinId("SetTrue"), PinId("SetTrue")));
}

TEST(Story_TransientGateRefusalRecoversOnLaterSnapshot) {
    StoryAuthority::GateCorrection gate;
    for (int i = 0; i < 6; ++i) {
        REQUIRE(gate.Due(true, i));
        gate.Begin(i);
        gate.ApplyResult(false);
    }
    gate.Refresh(6);
    CHECK(!gate.Due(true, 6));
    gate.Refresh(20);
    CHECK(gate.Due(true, 20));
    gate.Missing();
    gate.Refresh(40);
    CHECK(!gate.Due(true, 40));
}

TEST(Story_IndirectBranchesRemainScopedToTheirOwnPrompt) {
    using namespace MissionGraph;
    int a, b, relay, first, second, unrelated;
    Pin start { &a, 1, Side::Output }, other { &b, 1, Side::Output };
    Pin via { &relay, 2, Side::Input }, left { &first, 3, Side::Input }, right { &second, 3, Side::Input };
    OutcomeGraph graph;
    graph.Connect(start, via);
    graph.Connect(via, via);
    graph.Connect(via, left);
    graph.Connect(via, right);
    graph.Writes(left, &first);
    graph.Writes(right, &second);
    graph.Writes(other, &unrelated);
    auto values = graph.ValuesFrom(start);
    CHECK(values.size() == 2 && values.contains(&first) && values.contains(&second));
}

TEST(Story_GroupWritersCannotCorrectIndividualFlags) {
    using namespace MissionGraph;
    int a, b;
    Effects group;
    group.Add(&a);
    CHECK(group.SingleWriter() == &a);
    group.Add(&b);
    CHECK(!group.SingleWriter());
    Effects mixed;
    mixed.Add(&a);
    mixed.Add(nullptr); // unresolved or private sibling
    CHECK(!mixed.SingleWriter());
    Effects state;
    state.Add(&b, true);
    CHECK(!state.SingleWriter());
}

TEST(Story_OneSetterCanWriteSeveralDistinctPublicValues) {
    using namespace MissionGraph;
    int prompt, setter, first, second;
    OutcomeGraph graph;
    Pin input { &setter, PinId("SetTrue"), Side::Input };
    graph.Connect({ &prompt, PinId("OnDone"), Side::Output }, input);
    graph.Writes(input, &first);
    graph.Writes(input, &second);
    graph.Writes(input, &first);
    const auto values = graph.PromptValues(&prompt, graph.CompletionOutputs());
    CHECK(values.size() == 2 && values.contains(&first) && values.contains(&second));
}

TEST(Story_ConditionalPromptOutputsFollowUpstreamCompletionOnly) {
    using namespace MissionGraph;
    int prompt, dialogue, poll, flag, other, unrelated;
    OutcomeGraph graph;
    Pin done { &dialogue, PinId("OnDone"), Side::Output };
    Pin check { &poll, PinId("Poll"), Side::Input };
    Pin forwarded { &prompt, PinId("CustomResult"), Side::Output };
    Pin write { &flag, PinId("SetTrue"), Side::Input };
    graph.CompleteAt(done);
    graph.Connect(done, check);
    graph.Connect(check, forwarded);
    graph.Connect(forwarded, write);
    graph.Writes(write, &flag);
    graph.Connect({&prompt, PinId("OnStart"), Side::Output}, {&other, 2, Side::Input});
    graph.Writes({&other, 2, Side::Input}, &other);
    graph.CompleteAt({&unrelated, 1, Side::Output});
    graph.Writes({&unrelated, 1, Side::Output}, &unrelated);
    auto reached = graph.CompletionOutputs();
    auto values = graph.PromptValues(&prompt, reached);
    CHECK(values.size() == 1 && values.contains(&flag));
    CHECK(graph.PromptValues(&other, reached).empty());
}

TEST(Story_NativePressAndCompletionBelongToOneAttempt) {
    int scene, press, activation;
    SetWatched({ { .object = &scene, .key = 42, .source = Source::StoryScene },
        { .object = &activation, .key = 13, .source = Source::LocalStoryActivation } });
    BindTalkPress(&press, &activation);
    SetTalkResolved(&activation, true);
    CHECK(!InterceptTalkPress(&press));
    SetTalkAuthority(true);
    uint64_t s_Key = 0;
    REQUIRE(InterceptTalkPress(&press, &s_Key));
    CHECK(s_Key == 13);
    CHECK(TakeTalkRequests() == std::vector<uint64_t>{13});
    ArmTalk(42, 3);
    OnPin(&scene, PinId("OnDone"), Value_None, 0, nullptr, false);
    auto early = TakeTalkCompletions();
    REQUIRE(early.size() == 1);
    CHECK(!early.front().ForGrant(42, 3));
    OnPin(&scene, PinId("OnStart"), Value_None, 0, nullptr, false);
    OnPin(&scene, PinId("OnDone"), Value_None, 0, nullptr, false);
    const auto done = TakeTalkCompletions();
    REQUIRE(done.size() == 1);
    CHECK(done.front().ForGrant(42, 3));
    CHECK(!done.front().ForGrant(42, 4));
    ArmTalk(42, 4);
    ObserveTalkPlaying(42, 3);
    OnPin(&scene, PinId("OnDone"), Value_None, 0, nullptr, false);
    auto stale = TakeTalkCompletions();
    REQUIRE(stale.size() == 1);
    CHECK(!stale.front().ForGrant(42, 4));
    ObserveTalkPlaying(42, 4);
    OnPin(&scene, PinId("OnDone"), Value_None, 0, nullptr, false);
    auto current = TakeTalkCompletions();
    REQUIRE(current.size() == 1);
    CHECK(current.front().ForGrant(42, 4));
    Clear();
}

TEST(Story_CleanDoneAllowsIdempotentWritesAndUntakenBranches) {
    using namespace StoryAuthority;
    // The branch wrote an already-true flag or bypassed its public outputs.
    CHECK(VerifyOutcome(false, true, false, true) == Outcome::Complete);
    CHECK(VerifyOutcome(true, true, false, true) == Outcome::Failed);
}

TEST(Story_DestinationRequiresOneObservedTransitionAcrossControllers) {
    using namespace StoryAuthority;
    DestinationChange change;
    change.Observe(0, true, true);
    change.Observe(1, std::nullopt, true);
    change.Observe(2, false, false);
    CHECK(!change.Unique());
    change.Observe(3, false, true);
    CHECK(change.Unique() == 3);
    change.Observe(4, false, true);
    CHECK(!change.Unique());
    DestinationChange reversed;
    reversed.Observe(0, false, true);
    reversed.Observe(1, true, true);
    CHECK(reversed.Unique() == 0);
}

TEST(Story_ShortHostTalkRecoversMissedGrantExactlyOnce) {
    using namespace StoryAuthority;
    Actor host, client;
    REQUIRE(host.Begin(10, false, 0));
    // The original H was dropped. Native completion precedes the first retry.
    REQUIRE(host.Commit(10, 1, [] { return true; }));
    auto result = host.Result(10);
    CHECK(result.Encode(5) == "H 10 5 1\nD 10 5 1");
    int forks = 0;
    for (int i = 0; i < 2; ++i) {
        std::istringstream batch(result.Encode(5));
        std::string line;
        while (std::getline(batch, line)) {
            const auto event = Message::Parse(line, false);
            REQUIRE(event.has_value());
            if (event->command == 'H')
                client.Accept(event->request, false, event->serial);
            else if (event->command == 'D')
                client.Commit(event->request, event->serial, [&] { ++forks; return true; });
        }
    }
    CHECK(forks == 1);
    CHECK(!client.prompt && client.completed);
    REQUIRE(host.Begin(11, false, 1));
    result.Acknowledge(11, 2);
    CHECK(result.Encode(5) == "H 10 5 1\nD 10 5 1");
    result.Acknowledge(10, 1);
    CHECK(result.Encode(5) == "D 10 5 1");
    CHECK(!host.Commit(11, 2, [] { return false; }));
    CHECK(host.Result(11).Encode(5) == "C 11 5 2");
    REQUIRE(host.Begin(12, true, 2));
    REQUIRE(host.Acknowledge(12, 3));
    REQUIRE(host.Commit(12, 3, [] { return true; }));
    CHECK(host.Result(12).Encode(5) == "D 12 5 3");
}

TEST(Story_CompletionWaitsForNativeCleanupAndAllowsDelayedOutcomes) {
    using namespace StoryAuthority;
    CHECK(VerifyOutcome(true, true, true, false) == Outcome::Waiting);
    CHECK(VerifyOutcome(false, true, false, false) == Outcome::Waiting);
    CHECK(VerifyOutcome(true, true, true, true) == Outcome::Failed);
    CHECK(VerifyOutcome(false, true, true, false) == Outcome::Complete);
    CHECK(VerifyOutcome(false, false, false, false) == Outcome::Complete);
    CHECK(VerifyOutcome(true, false, false, true) == Outcome::Failed);
}

TEST(Story_InFlightCorrectionsSkipOnlyRelatedControllers) {
    StoryAuthority::Protection p;
    int a, b;
    p.Include(&a, 42);
    CHECK(p.Protects(&b, 42));
    CHECK(!p.Protects(&b, 43));
    p.Include(&a, 0);
    CHECK(p.Protects(&a, 0));
    CHECK(!p.Protects(&b, 0));
}
