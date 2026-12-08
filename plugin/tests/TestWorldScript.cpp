#include "MissionGraph.h"
#include "TestFramework.h"
#include "WorldScript.h"

using namespace WorldScript;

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
    SetWatched({ { .object = &s_Peeking, .key = 1, .source = Source::LocalPeeking } });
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
        { .object = &s_Camera, .key = 1, .source = Source::LocalPeeking },
        { .object = &s_Terminal, .key = 2, .source = Source::LocalPeeking },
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
    CHECK(PrepareReplay(s_Sent.front(), s_Name, s_Target) == Replay::Skip);
    Clear();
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
    CHECK(PrepareReplay({ 2, PinId("OnCurrent") }, s_Name, s_Target) == Replay::Input && s_Target == PinId("SetCurrent"));
    CHECK(PrepareReplay({ 1, PinId("OnCurrent") }, s_Name, s_Target) == Replay::Skip);
    CHECK(PrepareReplay({ 3, PinId("OnTrue") }, s_Name, s_Target) == Replay::Input && s_Target == PinId("SetTrue"));
    CHECK(PrepareReplay({ 3, PinId("OnTrue") }, s_Name, s_Target) == Replay::Skip);
    Clear();
}
