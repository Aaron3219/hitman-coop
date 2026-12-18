#pragma once

#include <cmath>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "coop/Session.h"

// Stands in for HITMAN: a player, an optional partner stand-in, and NPCs walking circles.
class FakeWorld final : public coop::IGameWorld {
public:
    explicit FakeWorld(std::string p_Name) : name(std::move(p_Name)) {}

    bool IsInScene() const override { return inScene; }
    coop::SceneDesc CurrentScene() const override { return scene; }

    // The session's log lines ("category: text"), the last 4000 kept (the bot runs for hours).
    bool LogEnabled(coop::LogLevel p_Level) const override { return p_Level <= logLevel; }
    void Log(coop::LogLevel p_Level, const char* p_Category, const std::string& p_Text) override {
        logLines.push_back(std::string(coop::LogLevelName(p_Level)) + " " + p_Category + ": " + p_Text);

        if (logLines.size() > 4000)
            logLines.erase(logLines.begin(), logLines.begin() + 1000);
    }

    bool GetLocalAvatar(coop::Transform& p_Out) const override {
        if (!inScene || !avatarAvailable)
            return false;

        p_Out = player;
        return true;
    }

    bool GetLocalOutfit(coop::OutfitDesc& p_Out) const override {
        if (!inScene || outfit.repositoryId.empty())
            return false;

        p_Out = outfit;
        return true;
    }

    void ShowRemoteAvatar(const coop::Transform& p_Xf, const std::optional<coop::Transform>& p_AnimatedRoot = {}) override {
        if (!remoteShown)
            ++remoteSpawns;

        remoteShown = true;
        remoteXf = p_Xf;
        remoteAnimatedRoot = p_AnimatedRoot;
    }

    void HideRemoteAvatar() override {
        remoteShown = false;
        remoteAnimatedRoot.reset();
        remoteEquipment = {};
        ++remoteHides;
    }

    coop::Equipment GetLocalEquipment(const coop::Transform&) const override { return localEquipment; }
    void ShowRemoteEquipment(const coop::Transform&, const coop::Equipment& p_Equipment) override { remoteEquipment = p_Equipment; }

    bool GetLocalPose(const coop::Transform&, coop::Pose& p_Out, std::optional<coop::Vec3>& p_GripOffset) override {
        if (!inScene || pose.rotations.empty())
            return false;

        p_Out = pose;
        p_GripOffset = localGripOffset;
        return true;
    }

    void ShowRemotePose(const coop::Pose& p_Pose) override {
        remotePose = p_Pose;
        ++remotePoses;
    }

    // Our 47's move holds `victim` (id 0: none); once the move lets go, the held NPC is read from
    // the NPC list (no pose).
    coop::PairMove LocalPairMove() override { return { inScene ? victim.id : 0, victimTakedown, heldBody, inScene ? finishable : 0 }; }
    void HoldLocalPair(uint64_t p_Id) override {
        heldPair = p_Id;
        heldPairWaits = false;
        ++pairHolds;
    }
    void LocalPairWaitsForFinish(bool p_Waits) override { heldPairWaits = p_Waits; }
    void LocalPairReadGrace(double p_Grace) override { pairReadGrace = p_Grace; }

    bool SampleLocalPair(coop::Transform& p_Xf, coop::Pose& p_Pose, uint8_t& p_Flags) override {
        if (!inScene || !heldPair)
            return false;

        if (victim.id == heldPair) {
            p_Xf = victim.xf;
            p_Pose = victim.pose;
            p_Flags = victim.flags;
            return true;
        }

        const auto s_It = npcs.find(heldPair);
        if (s_It == npcs.end())
            return false;
        p_Xf = s_It->second.xf;
        p_Pose = {};
        p_Flags = s_It->second.flags;
        return true;
    }

    bool ShowRemoteVictim(uint64_t p_Id, const coop::Transform& p_Xf, const coop::Pose& p_Pose, uint8_t p_Flags) override {
        if (!npcs.empty() && !npcs.contains(p_Id))
            return false; // not loaded here
        // A frame without a pose keeps the last one (as the game's copy does).
        const bool s_Keep = p_Pose.rotations.empty() && remoteVictim.id == p_Id;
        remoteVictim = { p_Id, p_Xf, s_Keep ? remoteVictim.pose : p_Pose, p_Flags };
        ++remoteVictimPoses;
        return true;
    }

    void ReleaseRemoteVictim() override {
        remoteVictim = {};
        ++remoteVictimReleases;
    }

    void SetRemoteOutfit(const coop::OutfitDesc& p_Outfit) override {
        remoteOutfit = p_Outfit;
        ++remoteOutfitChanges;
    }

    void ListNpcs(std::vector<coop::NpcState>& p_Out) const override {
        if (!inScene)
            return;

        for (const auto& [s_Id, s_Npc] : npcs)
            p_Out.push_back(s_Npc);
    }

    std::unordered_set<uint64_t> talkTargets;
    std::unordered_set<uint64_t> directed;
    std::unordered_set<uint64_t> unstable;
    uint64_t driftDuringPlacement = 0;
    mutable uint64_t preparing = 0;
    bool CanResumeNpc(uint64_t p_Id) const override {
        preparing = p_Id;
        return !unstable.contains(p_Id);
    }
    std::unordered_set<uint64_t> activeTalks;
    bool HostDirectsStoryActor(uint64_t p_Id) const override { return directed.contains(p_Id); }
    bool IsStoryTalkTarget(uint64_t p_Id) const override { return talkTargets.contains(p_Id); }
    bool IsLocalStoryTalkActive(uint64_t p_Id) const override { return activeTalks.contains(p_Id); }

    coop::NpcPlacement SetNpcTransform(uint64_t p_Id, const coop::Transform& p_Xf, std::optional<coop::Transform> p_Root = {}) override {
        if (driftDuringPlacement == p_Id && preparing == p_Id)
            unstable.insert(p_Id);
        if (unplaceable.count(p_Id))
            return coop::NpcPlacement::Rejected;

        if (auto s_It = npcs.find(p_Id); s_It != npcs.end()) {
            s_It->second.xf = p_Xf;
            if (p_Root) {
                npcRoots[p_Id] = p_Root->rot;
                npcRootPositions[p_Id] = p_Root->pos;
            }
            else {
                npcRoots.erase(p_Id);
                npcRootPositions.erase(p_Id);
            }
            npcPhase[p_Id] = PhaseFromPosition(p_Id, p_Xf.pos);
            ++npcCorrections;
            return coop::NpcPlacement::Applied;
        }
        return coop::NpcPlacement::Missing;
    }

    std::unordered_map<uint64_t, coop::Quat> npcRoots;
    std::unordered_map<uint64_t, coop::Vec3> npcRootPositions;

    void SetNpcPuppet(uint64_t p_Id, bool p_Puppet) override {
        if (p_Puppet)
            puppets.insert(p_Id);
        else
            puppets.erase(p_Id);
    }

    void ShowNpcPose(uint64_t p_Id, const coop::Pose& p_Pose) override { shownNpcPoses[p_Id] = p_Pose; }
    void ClearNpcPose(uint64_t p_Id) override { shownNpcPoses.erase(p_Id); }
    void WatchNpcPoses(const std::vector<uint64_t>& p_Ids) override { watchedNpcs = p_Ids; }

    bool GetNpcPose(uint64_t p_Id, const coop::Transform&, coop::Pose& p_Out) override {
        const auto s_It = npcPoses.find(p_Id);

        if (s_It == npcPoses.end())
            return false;

        p_Out = s_It->second;
        return true;
    }

    // NPCs the game gave no Kill event for here (a puppet that only reads as dead).
    std::unordered_set<uint64_t> noKillEvent;
    bool KilledHere(uint64_t p_Id) const override { return !noKillEvent.count(p_Id); }

    void KillNpc(uint64_t p_Id) override {
        ++killCalls[p_Id];

        if (auto s_It = npcs.find(p_Id); s_It != npcs.end())
            s_It->second.flags &= ~coop::NpcFlag_Alive;
    }

    bool ApplyNpcOutcome(uint64_t p_Id, bool p_Dead, const std::optional<coop::Transform>& p_Placement) override {
        ++(p_Dead ? deathOutcomes : knockoutOutcomes)[p_Id];
        const auto s_Actor = npcs.find(p_Id);
        if (s_Actor == npcs.end())
            return false;
        if (!s_Actor->second.Alive() || (!p_Dead && (s_Actor->second.flags & coop::NpcFlag_Pacified)))
            return true;
        outcomePlacement = p_Placement;
        return IGameWorld::ApplyNpcOutcome(p_Id, p_Dead, p_Placement);
    }

    std::optional<coop::Transform> outcomePlacement;
    std::map<uint64_t, int> deathOutcomes, knockoutOutcomes; // every outcome the session applied, even to one down already

    void CollectItemChanges(std::vector<coop::ItemChange>& p_Out) override {
        p_Out.insert(p_Out.end(), itemChanges.begin(), itemChanges.end());
        itemChanges.clear();
    }

    void ApplyPeerItem(const coop::ItemChange& p_Change) override { peerItems.push_back(p_Change); }
    void ResetItems() override { ++itemResets; }
    void CollectWorldSnapshot(coop::WorldSnapshot& p_Out) const override { p_Out = worldSnapshot; }
    void OnPeerWorldState(const std::string& p_Name, const std::string& p_Data) override { restoredEvents.push_back(p_Name + ":" + p_Data); }
    void CollectBodyChanges(coop::BodyUpdates& p_Out, const std::function<bool(uint64_t)>& p_OwnsNpc) override {
        p_Out.changes.swap(bodyChanges);
        p_Out.held = heldBodies;
        p_Out.moving = movingBodies;
        if (unclaimedBody && p_OwnsNpc(unclaimedBody->change.id)) {
            p_Out.changes.push_back(std::move(*unclaimedBody));
            unclaimedBody.reset();
        }
    }
    bool GetLocalBodyPose(uint64_t, const coop::Transform&, bool p_HaveGrip, coop::DragLimb, coop::Pose& p_Out, bool& p_AtGrip) override {
        p_Out = localBodyPose;
        p_AtGrip = p_HaveGrip && localBodyAtGrip;
        return !p_Out.rotations.empty();
    }
    std::optional<coop::Transform> remoteAnimatedRoot;
    std::optional<coop::Vec3> localGripOffset;
    bool avatarAvailable = true;
    bool localBodyAtGrip = false;
    void ApplyPeerBody(const coop::BodyChange& p_Change, const coop::Pose& p_Pose, bool) override {
        peerBodies.push_back(p_Change);
        if (!p_Pose.rotations.empty())
            peerBodyKeyframes.push_back({ p_Change, p_Pose });
    }
    void ShowPeerBody(const coop::BodyChange& p_Change, const coop::Transform& p_Avatar, const coop::Pose& p_Pose) override {
        peerBodyFrames.push_back({ p_Change, p_Pose, p_Avatar });
    }
    void ShowPeerWorldBody(const coop::BodyFrame& p_Frame) override { peerLooseBodies.push_back(p_Frame); }
    void CollectAlerts(std::vector<coop::NpcAlert>& p_Out) override { p_Out = alerts; }
    bool GetLocalSkeleton(std::vector<int16_t>& p_Out) override {
        p_Out = skeleton;
        return !skeleton.empty();
    }
    void SetRemoteSkeleton(const std::vector<int16_t>& p_Parents) override {
        remoteSkeleton = p_Parents;
        ++remoteSkeletons;
    }
    void ApplyPeerAlerts(const std::vector<coop::NpcAlert>& p_Alerts) override { peerAlerts = p_Alerts; }

    void OnPeerMissionEvent(const std::string& p_Name, const std::string& p_Json) override {
        peerEvents.push_back(p_Name + ":" + p_Json);
    }

    bool shareScripts = true;
    bool authority = false;
    bool SharesScripts() const override { return shareScripts; }
    void BeginWorldSync(bool, bool p_Authority) override { authority = p_Authority; }
    void EndWorldSync() override { authority = false; }

    bool talkBeforeAuthority = false;
    void OnPeerWorldEvent(const std::string& p_Name, const std::string& p_Data) override {
        if (p_Name == "Coop_Talk" && !authority)
            talkBeforeAuthority = true;
        peerWorldEvents.push_back(p_Name + ":" + p_Data);
    }

    void Notify(const std::string& p_Text) override { notes.push_back(p_Text); }
    bool IsLocallyPaused() const override { return paused; }
    void SetPartnerPaused(bool p_Paused) override { heldPaused = p_Paused; }
    void RestartMission() override { ++restarts; }
    void KnockOutNpc(uint64_t p_Id) override {
        ++knockOuts[p_Id];

        if (auto s_It = npcs.find(p_Id); s_It != npcs.end())
            s_It->second.flags |= coop::NpcFlag_Pacified;
    }
    void OnPeerChat(const std::string& p_Text, bool p_Quick) override { chat.push_back((p_Quick ? "!" : "") + p_Text); }
    void OnPeerMark(uint64_t p_Id, const coop::Vec3& p_Pos, uint8_t p_Kind) override {
        marks.push_back({ p_Id, p_Pos });
        markKinds.push_back(p_Kind);
    }

    // Test helpers.
    void LoadScene(const coop::SceneDesc& p_Scene, int p_NpcCount, float p_PhaseOffset) {
        inScene = true;
        scene = p_Scene;
        npcs.clear();
        npcPhase.clear();

        for (int i = 0; i < p_NpcCount; ++i) {
            const uint64_t s_Id = 0x1000 + i;
            npcPhase[s_Id] = p_PhaseOffset;
            coop::NpcState s_Npc;
            s_Npc.id = s_Id;
            s_Npc.flags = coop::NpcFlag_Alive;
            s_Npc.xf.pos = NpcPosition(s_Id, p_PhaseOffset);
            npcs[s_Id] = s_Npc;
        }
    }

    void UnloadScene() {
        inScene = false;
        scene = {};
        npcs.clear();
    }

    // Every NPC walks its own circle at 1.2 m/s.
    void StepNpcs(float p_Dt) {
        for (auto& [s_Id, s_Npc] : npcs) {
            if (!s_Npc.Alive() || puppets.count(s_Id))
                continue;

            float& s_Phase = npcPhase[s_Id];
            s_Phase += p_Dt * 1.2f / Radius(s_Id);
            s_Npc.xf.pos = NpcPosition(s_Id, s_Phase);
        }
    }

    static float Radius(uint64_t p_Id) { return 5.f + static_cast<float>(p_Id % 7); }

    static coop::Vec3 Center(uint64_t p_Id) {
        const float s_I = static_cast<float>(p_Id - 0x1000);
        return { 40.f * std::fmod(s_I, 5.f), 0.f, 40.f * std::floor(s_I / 5.f) };
    }

    static coop::Vec3 NpcPosition(uint64_t p_Id, float p_Phase) {
        const coop::Vec3 s_C = Center(p_Id);
        const float s_R = Radius(p_Id);
        return { s_C.x + s_R * std::cos(p_Phase), 0.f, s_C.z + s_R * std::sin(p_Phase) };
    }

    static float PhaseFromPosition(uint64_t p_Id, coop::Vec3 p_Pos) {
        const coop::Vec3 s_C = Center(p_Id);
        return std::atan2(p_Pos.z - s_C.z, p_Pos.x - s_C.x);
    }

    std::string name;
    bool inScene = false;
    coop::SceneDesc scene;
    coop::Transform player;
    coop::OutfitDesc outfit { "fd56a934-f402-4b02-bdf7-9bf3d6ed9a2b", 0, 0 };

    bool remoteShown = false;
    coop::Transform remoteXf;
    coop::OutfitDesc remoteOutfit;
    coop::Pose pose;
    coop::Equipment localEquipment;
    coop::Equipment remoteEquipment;
    coop::Pose remotePose;
    int remotePoses = 0;

    struct Victim {
        uint64_t id = 0;
        coop::Transform xf;
        coop::Pose pose;
        uint8_t flags = 0;
    };
    Victim victim;       // the NPC our 47's move holds (id 0: none)
    bool victimTakedown = false; // the move is a takedown (not a plain fight)
    uint64_t heldBody = 0;       // the body our 47 drags or dumps
    uint64_t heldPair = 0;       // the NPC the session streams as our victim
    int pairHolds = 0;
    uint64_t finishable = 0;     // the NPC our 47 could finish now (dazed by a fight)
    bool heldPairWaits = false;  // the session's pair only waits for a finish
    double pairReadGrace = coop::PairTimings {}.readGrace; // as the session last told it
    Victim remoteVictim; // the partner's, as last shown
    int remoteVictimPoses = 0;
    std::vector<coop::ItemChange> itemChanges; // ours, waiting to be collected
    std::vector<coop::ItemChange> peerItems;   // the partner's, as applied
    std::vector<coop::BodyFrame> bodyChanges;
    std::optional<coop::BodyFrame> unclaimedBody;
    std::vector<coop::BodyChange> heldBodies;
    std::vector<coop::BodyFrame> movingBodies;
    std::vector<coop::BodyChange> peerBodies;
    std::vector<coop::BodyFrame> peerBodyKeyframes;
    std::vector<coop::BodyFrame> peerLooseBodies;
    coop::Pose localBodyPose;
    struct BodyFrame {
        coop::BodyChange change;
        coop::Pose pose;
        coop::Transform avatar;
    };
    std::vector<BodyFrame> peerBodyFrames;
    coop::WorldSnapshot worldSnapshot;
    std::vector<std::string> restoredEvents;
    int itemResets = 0;
    std::vector<coop::NpcAlert> alerts;     // ours
    std::set<uint64_t> puppets;             // NPCs the partner runs (AI off here)
    std::set<uint64_t> unplaceable;         // SetNpcTransform does nothing for these
    coop::LogLevel logLevel = coop::LogLevel::Debug;
    std::vector<std::string> logLines;
    bool paused = false;                    // our player has a pause menu open
    bool heldPaused = false;                // held paused for the partner
    int restarts = 0;                       // restarted for the partner
    std::map<uint64_t, int> knockOuts;      // knocked out for the partner
    std::vector<std::string> chat;          // the partner's lines ("!" first: a quick message)
    std::vector<std::pair<uint64_t, coop::Vec3>> marks;
    std::vector<uint8_t> markKinds;
    std::map<uint64_t, coop::Pose> npcPoses;      // our NPCs' poses, as GetNpcPose gives them
    std::map<uint64_t, coop::Pose> shownNpcPoses; // the partner's NPCs' poses, as shown here
    std::vector<uint64_t> watchedNpcs;
    std::vector<int16_t> skeleton;          // ours
    std::vector<int16_t> remoteSkeleton;    // the partner's, as last received
    int remoteSkeletons = 0;
    std::vector<coop::NpcAlert> peerAlerts; // the partner's, as last applied
    int remoteVictimReleases = 0;
    int remoteSpawns = 0;
    int remoteHides = 0;
    int remoteOutfitChanges = 0;

    std::map<uint64_t, coop::NpcState> npcs;
    std::map<uint64_t, float> npcPhase;
    std::map<uint64_t, int> killCalls;
    int npcCorrections = 0;

    std::vector<std::string> notes;
    std::vector<std::string> peerEvents;
    std::vector<std::string> peerWorldEvents;
};
