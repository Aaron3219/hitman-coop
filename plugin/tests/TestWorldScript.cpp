#include "MissionGraph.h"
#include "MissionPresence.h"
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

TEST(Script_PeerPlaybackDoesNotAdvanceTheLocalDialogueGraph) {
    int s_Peer, s_Local, s_Narrator;
    SetWatched({
        { .object = &s_Peer, .key = 1, .shared = true, .source = Source::Conversation },
        { .object = &s_Local, .key = 2, .shared = true, .source = Source::Conversation },
        { .object = &s_Narrator, .key = 3, .shared = true, .source = Source::Narrator }
    });
    StartPeerVoice(&s_Peer, false);
    CHECK(BlocksPeerVoiceOutput(&s_Peer, PinId("OnStart")));
    CHECK(!BlocksPeerVoiceOutput(&s_Local, PinId("OnCompleted")));
    CHECK(!BlocksPeerVoiceOutput(&s_Peer, PinId("AudioDone")));
    CHECK(BlocksPeerVoiceOutput(&s_Peer, PinId("OnCompleted")));
    CHECK(!BlocksPeerVoiceOutput(&s_Peer, PinId("OnStart")));

    StartPeerVoice(&s_Narrator, true);
    CHECK(BlocksPeerVoiceOutput(&s_Narrator, PinId("OnUnlocked")));
    CHECK(BlocksPeerVoiceOutput(&s_Narrator, PinId("AudioDone")));
    CHECK(!BlocksPeerVoiceOutput(&s_Narrator, PinId("AudioDone")));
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
