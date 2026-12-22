#pragma once

#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>

#include "coop/BodyHandling.h"
#include "coop/MissionWorld.h"
#include "coop/Session.h"

#include "FactoryLifetime.h"
#include "BodyStorage.h"
#include "GlowSettings.h"
#include "LocalPairGates.h"
#include "Log.h"
#include "PartnerPuppet.h"
#include "PoseHook.h"
#include "SceneKeys.h"
#include "WorldScript.h"
#include "StorySync.h"
#include "MissionPresence.h"
#include "SceneHold.h"
#include "MissionGraph.h"
#include "MissionValues.h"

#include "Glacier/EntityFactory.h"
#include "Glacier/Enums.h"
#include "Glacier/ZEntity.h"
#include "Glacier/ZMath.h"
#include "Glacier/ZResource.h"

class ZActor;
class ZHitman5;
class ZGlobalOutfitKit;
class ZTemplateEntityFactory;
class IItem;
class IItemBase;

// IGameWorld backed by the running game through ZHMModSDK. Game thread only,
// except the toast list which the render thread reads under m_ToastMutex.
class SdkWorld final : public coop::IGameWorld, public coop::IMissionWorld {
public:
    // coop::IGameWorld
    bool IsInScene() const override { return m_InScene; }
    bool LogEnabled(coop::LogLevel p_Level) const override { return CoopLog::On(p_Level); }
    void Log(coop::LogLevel p_Level, const char* p_Category, const std::string& p_Text) override { CoopLog::Write(p_Level, p_Category, p_Text); }
    coop::SceneDesc CurrentScene() const override { return m_Scene; }
    bool GetLocalAvatar(coop::Transform& p_Out) const override;
    bool GetLocalOutfit(coop::OutfitDesc& p_Out) const override;
    void ShowRemoteAvatar(const coop::Transform& p_Xf, const std::optional<coop::Transform>& p_AnimatedRoot = {}) override;
    void HideRemoteAvatar() override;
    void SetRemoteOutfit(const coop::OutfitDesc& p_Outfit) override;
    bool GetLocalPose(const coop::Transform& p_Frame, coop::Pose& p_Out, std::optional<coop::Vec3>& p_GripOffset) override;
    void ShowRemotePose(const coop::Pose& p_Pose) override;
    bool GetLocalSkeleton(std::vector<int16_t>& p_Out) override;
    void SetRemoteSkeleton(const std::vector<int16_t>& p_Parents) override;
    coop::PairMove LocalPairMove() override { return m_PairMove; }
    void HoldLocalPair(uint64_t p_Id) override;
    void LocalPairWaitsForFinish(bool p_Waits) override;
    void LocalPairReadGrace(double p_Grace) override { m_PairReadGrace = p_Grace; }
    bool SampleLocalPair(coop::Transform& p_Xf, coop::Pose& p_Pose, uint8_t& p_Flags) override;
    bool ShowRemoteVictim(uint64_t p_Id, const coop::Transform& p_Xf, const coop::Pose& p_Pose, uint8_t p_Flags) override;
    void ReleaseRemoteVictim() override;
    void ListNpcs(std::vector<coop::NpcState>& p_Out) const override;
    bool IsStoryTalkTarget(uint64_t p_Id) const override { return m_StoryTalkTargets.contains(p_Id); }
    bool IsLocalStoryTalkActive(uint64_t p_Id) const override { return m_ActiveStoryTalks.contains(p_Id); }
    std::optional<uint8_t> StoryTalkOwner(uint64_t p_Id) const override {
        if (const auto s_It = m_TalkOwners.find(p_Id); s_It != m_TalkOwners.end())
            return s_It->second;
        return {};
    }
    coop::NpcPlacement SetNpcTransform(uint64_t p_Id, const coop::Transform& p_Xf, std::optional<coop::Quat> p_Root = {}) override;
    void SetNpcPuppet(uint64_t p_Id, bool p_Puppet) override;
    bool IsLocallyPaused() const override;
    void SetPartnerPaused(bool p_Paused) override;
    void RestartMission() override;
    // A restart we made for the partner: not told back to them (see HitmanCoop's scene load).
    bool TakeRestartForPartner() {
        const bool s_Was = m_RestartForPartner;
        m_RestartForPartner = false;
        return s_Was;
    }
    bool m_RestartForPartner = false;
    // The partner's restart, made from the frame update once our mission is playing and nothing of
    // ours holds it paused (see UpdateRestart).
    void UpdateRestart(bool p_Playing);
    double m_RestartAskedAt = -1.0;
    void ShowNpcPose(uint64_t p_Id, const coop::Pose& p_Pose) override;
    void ClearNpcPose(uint64_t p_Id) override;
    void WatchNpcPoses(const std::vector<uint64_t>& p_Ids) override;
    bool GetNpcPose(uint64_t p_Id, const coop::Transform& p_Frame, coop::Pose& p_Out) override;
    // Puppets asked for before the mission has run a few seconds (their AI must have set itself
    // up first, like the stand-in's), applied once it has.
    std::unordered_map<uint64_t, bool> m_PendingPuppets;
    // NPCs the session made puppets (run by the partner's game), so letting go of the partner's
    // victim leaves one of them a puppet.
    std::unordered_set<uint64_t> m_SessionPuppets;
    // Alert levels we raised for the partner's alerts (see ApplyPeerAlerts): let down again once
    // their alert ends, and never told back as ours.
    std::unordered_map<uint64_t, int32_t> m_RaisedForPeer;
    double m_PeerAlertsAt = -100.0;
    double m_SceneReadyAt = 0.0;
    void ApplyPendingPuppets();
    std::vector<PoseHook::Bone> m_NpcPoseBones;
    void KillNpc(uint64_t p_Id) override;
    bool ApplyNpcOutcome(uint64_t p_Id, bool p_Dead, const std::optional<coop::Transform>& p_Placement) override;
    void OnPeerMissionEvent(const std::string& p_Name, const std::string& p_Json) override;
    void OnPeerWorldEvent(const std::string& p_Name, const std::string& p_Data) override;
    void OnPeerWorldState(const std::string& p_Name, const std::string& p_Data) override;
    void BeginWorldSync(bool p_Host) override;
    void EndWorldSync() override;
    void CollectWorldSnapshot(coop::WorldSnapshot& p_Out) const override;
    void ClearRemoteOutfit() override;
    void CollectItemChanges(std::vector<coop::ItemChange>& p_Out) override;
    void ApplyPeerItem(const coop::ItemChange& p_Change) override;
    void ResetItems() override;
    void CollectBodyChanges(coop::BodyUpdates& p_Out, const std::function<bool(uint64_t)>& p_OwnsNpc = {}) override;
    bool GetLocalBodyPose(uint64_t p_Id, const coop::Transform& p_Avatar, bool p_HaveGrip, coop::DragLimb p_Limb, coop::Pose& p_Pose, bool& p_AtGrip) override;
    void ApplyPeerBody(const coop::BodyChange& p_Change, const coop::Pose& p_Pose = {}, bool p_Snapshot = false) override;
    void ShowPeerBody(const coop::BodyChange& p_Change, const coop::Transform& p_Avatar, const coop::Pose& p_Pose) override;
    void ShowPeerWorldBody(const coop::BodyFrame& p_Frame) override;
    void ResetBodySync() override;
    void CollectAlerts(std::vector<coop::NpcAlert>& p_Out) override;
    void ApplyPeerAlerts(const std::vector<coop::NpcAlert>& p_Alerts) override;
    size_t m_PeerAlertCount = 0; // NPCs kept alert for the partner (test channel)
    void Notify(const std::string& p_Text) override;
    void NotifyTrouble(const std::string& p_Text) override;
    void KnockOutNpc(uint64_t p_Id) override;
    void OnPeerChat(const std::string& p_Text, bool p_Quick) override;
    void OnPeerMark(uint64_t p_Id, const coop::Vec3& p_Pos, uint8_t p_Kind) override;

    // Notifications come in kinds, each its own colour; the same line again within a few seconds
    // counts up instead of stacking.
    enum class ToastKind { Info, Partner, Chat, Warning };
    void NotifyAs(ToastKind p_Kind, const std::string& p_Text);

    // Marks: an NPC (followed as it moves) or a place, by our player or the partner, shown on
    // both screens for a while (Settings: how long, and how many each).
    void SetMarkRules(double p_Seconds, int p_Max) { m_MarkSeconds = p_Seconds; m_MaxMarks = p_Max; }
    double MarkSeconds() const { return m_MarkSeconds; }
    // What our player is aiming at (the screen centre): the NPC nearest the line of sight, or the
    // floor where that line meets it. False if neither.
    bool PickAimed(uint64_t& p_Id, coop::Vec3& p_Pos, std::string& p_Label);
    void AddMark(uint64_t p_Id, const coop::Vec3& p_Pos, bool p_Ours, const std::string& p_Label, bool p_Danger = false);
    // Our own mark on that NPC (or, for a place, within a few metres of it), if one is up: how
    // long ago it was made and whether it warns of danger.
    bool OurMarkOn(uint64_t p_Id, const coop::Vec3& p_Pos, double& p_Age, bool& p_Danger) const;
    // That one mark of ours or the partner's taken away.
    void RemoveMark(bool p_Ours, uint64_t p_Id, const coop::Vec3& p_Pos);
    // Once a frame: a marked NPC that went down takes its mark with it (and both are told).
    void UpdateMarks();
    void SetViewSize(float p_Width, float p_Height) { m_ViewWidth = p_Width; m_ViewHeight = p_Height; }
    // The partner's disguise as the game names it ("Kitchen Assistant"), or "their suit".
    std::string PartnerDisguise() const;
    // Our partner's pause holds ours this long at most (an AFK partner can't freeze our game).
    static constexpr double c_PauseHoldMax = 120.0;
    void UpdatePauseCap();
    // Soft system sounds for the partner's chat, marks and alerts.
    void SetSounds(bool p_On) { m_Sounds = p_On; }
    // The partner asked where we are (or we asked): their name tag and arrow pulse a few seconds.
    void Pulse() { m_PulseUntil = m_Now + 5.0; }
    // Distances said in feet instead of metres.
    void SetFeet(bool p_On) { m_Feet = p_On; }
    std::string Distance(float p_Metres) const;
    // Which partner notifications show (the chat log and history keep everything).
    void SetToastFilter(bool p_KillFeed, bool p_Challenges, bool p_Alerts, bool p_Chat) {
        m_ToastKillFeed = p_KillFeed;
        m_ToastChallenges = p_Challenges;
        m_ToastAlerts = p_Alerts;
        m_ToastChat = p_Chat;
    }
    // The partner's pause holds ours unless it is only their map or notebook and we said so.
    void SetPartnerMenuIgnored(bool p_Ignored) { m_PartnerMenuIgnored = p_Ignored; }
    // Mission events of ours first (ready checks, countdowns ...): true when it handled one.
    std::function<bool(const std::string&, const std::string&)> m_EventHook;
    // The partner's signal (Signal_*) over their head, and since when.
    int m_PartnerSignal = -1;
    double m_PartnerSignalAt = -100.0;
    // Living mission targets, for the radar's target assist.
    bool m_ListTargets = false;

    // What the overlay draws, gathered on the game thread each frame for the render thread.
    struct Overlay {
        bool inMission = false;
        bool hidden = false;        // a game menu or a cutscene: nothing drawn over it
        bool partnerShown = false;
        coop::Vec3 partnerHead;
        coop::Vec3 partnerFeet;
        float partnerDistance = 0.f;
        float partnerHeight = 0.f;  // metres above our 47 (below: negative)
        std::string partnerDisguise;
        // The partner's silhouette while our Instinct is held: their stand-in's bones in the world,
        // each with its parent's index (-1 for the root).
        bool instinct = false;
        bool gameGlow = false;      // the game's own Instinct glow shows the partner: nothing drawn over it
        std::vector<coop::Vec3> partnerBones;
        std::vector<int32_t> partnerParents;
        bool pulse = false;         // "where are you?": the partner's tag stands out
        int signal = -1;            // the partner's signal over their head (Signal_*), -1: none
        float signalAge = 0.f;
        float markSeconds = 20.f;
        std::vector<coop::Vec3> targets; // target assist (radar), if on
        coop::Vec3 camera;
        coop::Vec3 cameraForward;
        coop::Vec3 cameraRight;     // the screen's right, in the world (the radar's sideways)
        coop::Vec3 local;
        struct Marker {
            coop::Vec3 pos;
            coop::Vec3 ground;      // where it is on the ground (the radar)
            std::string label;
            bool ours = false;
            bool danger = false;
            bool target = false;
            float age = 0.f;
            float distance = 0.f;
        };
        std::vector<Marker> marks;
    };
    Overlay BuildOverlay() const;

    // Our 47 just behind the partner's stand-in, facing their way. False (and why) if it can't.
    bool RegroupToPartner(std::string& p_Why);
    // Off: the partner's pause menu doesn't pause our game (they are told it is open).
    void SetPauseTogether(bool p_On);
    // Whether our game should be held for the partner now (their pause, and our settings).
    bool WantPartnerHold() const { return m_PartnerWantsPause && m_PauseTogether && !m_PauseCapped && !m_PartnerMenuIgnored; }
    bool PartnerHoldsPause() const { return m_PartnerWantsPause; }
    double PartnerPausedFor() const { return m_PartnerWantsPause && m_PartnerPauseSince >= 0.0 ? m_Now - m_PartnerPauseSince : 0.0; }

    struct ChatLine {
        std::string text;
        bool ours = false;
        bool quick = false;
        double time = 0.0;
    };
    void AddChat(const std::string& p_Text, bool p_Ours, bool p_Quick);
    std::deque<ChatLine> CopyChat() const;
    void ClearChat();
    // The partner's lines so far (all of them, not just those kept): what is new since the Chat tab was seen.
    size_t PartnerChatCount() const;
    size_t m_PartnerChatCount = 0; // under m_ToastMutex

    // Called by the plugin.
    void OnSceneLoading(const coop::SceneDesc& p_Scene);
    // Before the game's scene clear runs: the mod lets go of the scene (LetGoOfScene) and arms the
    // stand-in's delete inside that clear (SceneClearHook, StandInRetire.h).
    void BeginSceneClear(const void* p_Scene);
    // Once the game's clear has run (the next frame, scene load or clear, whichever comes first):
    // what became of the stand-in, and the retire mitigation if it was kept. Does nothing twice.
    void FinishSceneClear();
    void ForgetItemEntity(const ZEntityRef& p_Entity);
    // Test channel: enabled runtime ids whose actor slot is empty (tools/gametest's restart check).
    void TraceActorSlots(const char* p_Phase) const;

    // Polls whether the local 47 now exists. Returns true on the frame the mission becomes playable.
    bool UpdateSceneState();

    bool IsPartnerActor(const void* p_Character) const;
    void SetPartnerName(const std::string& p_Name) { m_PartnerName = p_Name; }
    // The partner's silhouette in Instinct: the game's own glow on their stand-in (a type of
    // ERenderGlowTypes; 0 off), shown only while our Instinct is held, like the game's targets.
    // -1: automatic (the game's own glow, allies type, once its colour is the partner's; the mod's
    // drawn silhouette until then or when the game's settings can't be found). 0: always drawn.
    // 1..29: that glow type of the game's (tests).
    void SetPartnerGlow(int p_Type) { m_PartnerGlow = p_Type; m_PartnerGlowAt = -100.0; }
    int PartnerGlow() const { return m_PartnerGlow < 0 ? (m_GlowColoured > 0 ? 2 : 0) : m_PartnerGlow; }
    void UpdatePartnerGlow(bool p_Show = true);
    bool InstinctHeld() const;
    // Instinct set to toggle in the game's options: each press turns it on or off ([partner] instinct_toggle).
    void SetInstinctToggle(bool p_Toggle) { m_InstinctToggle = p_Toggle; }
    bool m_InstinctToggle = false;
    mutable bool m_InstinctOn = false, m_InstinctWasDown = false;
    // Test: every property of the scene's entities whose name mentions glow, instinct or outline.
    std::string DescribeGlowProperties() const;
    // The game's own Instinct colours (its render settings entities, m_Glow<Type>Color...): which
    // class holds them, how many are loaded, and the colours of the types co-op may take over.
    std::string DescribeGlowSettings() const;
    // The "allies" glow type (no mission uses it) recoloured in the game's render settings, so the
    // partner glows in the game's own Instinct, in the partner colour. Number of settings changed.
    // UpdatePartnerGlow keeps it up (see GlowSettings.h); this one (test channel) searches the
    // whole scene again first, through the same check.
    int ApplyPartnerGlowColour();
    void SetPartnerGlowColour(float p_R, float p_G, float p_B) { m_GlowColour[0] = p_R; m_GlowColour[1] = p_G; m_GlowColour[2] = p_B; m_GlowColoured = 0; m_GlowSettings.ApplyNow(); }
    int GlowColoured() const { return m_GlowColoured; }
    // Test: the stand-in's raw pose (each bone's rotation, position and parent) and world matrix.
    std::string DumpStandInPose() const;
    void UpdatePeerAlerts();

    // For the test channel.
    bool HasPartner() const { return static_cast<bool>(m_Partner) && !m_PartnerHidden; }
    bool PartnerSpawnFailed() const { return m_PartnerSpawnFailed; }
    // For diagnostics: the stand-in's state, and why it isn't shown if it isn't.
    std::string DescribeStandIn() const;
    std::string ItemOwnersTest() const;
    size_t LastNpcCount() const { return m_NpcsById.size(); }
    bool GetPartnerPosition(coop::Vec3& p_Out) const;
    coop::Vec3 PartnerWanted() const { return m_PartnerWanted; }
    std::string DescribeNotAliveNpcs() const;
    std::string DescribePartner() const;
    std::string DumpRemoteBones(size_t p_Count) const; // test: the partner's pose as last given
    // Test channel: the stand-in's actor disabled or enabled the way level scripts do it
    // (ZActorPickerEffectState), or its geometry shown.
    std::string StandInTest(const std::string& p_What);
    // Test channel: look for references to destroyed items.
    void UpdateInteractionWatch();
    // Test channel: the next stand-in spawns without its behaviour tree (1), its HTN domain (2) or both (3).
    void SetBrainless(int p_Mask) { m_Brainless = p_Mask; }
    int m_Brainless = 0;
    // Test channel: animation data of 47, the stand-in and one NPC.
    std::string DumpBones(size_t p_Bytes) const;
    std::string DumpAnimators();
    // Test channel: KillActor on the nearest NPC with a given damage event and death behaviour,
    // then what state it ended in.
    std::string TakedownTest(int p_DamageEvent, int p_DeathBehavior);
    std::string DescribeNearestNpc() const;
    std::string DescribeVictim() const;
    std::string KnockOutTest(uint32_t p_DeathType, uint32_t p_DeathContext, uint64_t p_Npc = 0);
    // Test channel: the stand-in copies the local 47's skeleton pose every frame.
    void SetMirror(bool p_On) { m_Mirror = p_On; m_PoseIdentity = false; }
    // Test: the partner's victim (the bot echoing our own takedown) is played by the nearest other
    // NPC whose skeleton fits, since our own victim is busy being ours.
    void SetVictimTest(bool p_On) { m_VictimTest = p_On; }
    // Test: 0 applies both the partner's victim transform and pose, 1 the pose only, 2 the move only.
    void SetVictimTestApply(int p_Mode) { m_VictimTestApply = p_Mode; }
    // Test: stops sending our victim, as walking away from the body would.
    void SetVictimSend(bool p_On) { m_VictimSendOff = !p_On; }
    void AddPartnerGuards() { GuardPartnerAi(true); }
    void SetGuardOnSpawn(bool p_On) { m_GuardOnSpawn = p_On; }
    // Test: the stand-in wears 47's own suit when the partner does (crashed before the AI guards).
    void SetHeroSuitStandIn(bool p_On) { m_HeroSuitStandIn = p_On; }
    bool m_HeroSuitStandIn = false;
    // Test: the nearest item as if the partner took it (true), or put it back (false).
    std::string ItemTest(bool p_Take);
    std::string DoorTest();
    std::string RigScanTest();
    std::string DoorToggleTest();
    std::string DoorState();
    std::string GoToDoorTest();

    // Doors (sent along with items, see coop::ItemFlag_Door), by their scene key.
    struct Door {
        ZEntityRef ref;
        bool open = false;
        bool known = false;
    };
    std::unordered_map<uint64_t, Door> m_Doors;
    bool m_DoorsFound = false;
    MissionValues m_MissionValues;
    // Values and states only one player's game means (the mission scan's private prefabs: a hero or
    // camera sequence's own, the shoe prints; where 47 sits or stands): not mission state.
    std::unordered_set<const void*> m_PrivateObjects;
    // Whatever an input steps from what it holds (the mission scan, CatalogueRules::StepsValue).
    std::unordered_set<const void*> m_SteppedObjects;
    // While mission sync runs (MissionSyncTakes): the values it keeps equal, by entity, and the guest's
    // actions waiting to go as acts.
    std::unordered_set<const void*> m_StreamedObjects;
    bool m_ActsNumbered = false;
    std::vector<coop::MissionAct> m_HeldActs;
    // Milestones reached here that the host could not take yet, and when to ask again. Kept as they were told:
    // by then mission sync may have put the value back to the host's.
    struct MilestoneToAsk {
        WorldScript::Fired pin;
        double at = 0.0;
    };
    std::unordered_map<uint64_t, MilestoneToAsk> m_MilestonesToAsk; // by key
    void ProposeAction(const WorldScript::Fired& p_Fired);
    double m_DoorsSearchAt = 0.0;
    void FindDoors();
    // Called on the resource loader thread before the factory discards the blueprint.
    void CaptureBlueprint(uint64_t p_Resource, const STemplateEntityBlueprint& p_Data);
    void CollectDoorChanges(std::vector<coop::ItemChange>& p_Out);
    void ApplyPeerDoor(const coop::ItemChange& p_Change);
    struct ScenePlacement {
        ZEntityBlueprintFactoryBase* blueprint = nullptr;
        ZEntityRef parent;
        ZEntityBlueprintFactoryBase* parentFactory = nullptr;
        uint64_t parentBlueprint = 0;
        uint64_t member = 0;
        bool localPlayerOnly = false;
        bool keyedByName = false;
    };
    void ForEachSceneEntity(const std::function<void(uint64_t, const ZEntityRef&, const ScenePlacement&)>& p_Do) const;
    // The same in parts: the scene's loaded parts (its bricks, and its root when that isn't one)
    // with their keys, and the entities of one part.
    void ForEachScenePart(const std::function<void(const ZEntityRef&, uint64_t)>& p_Do) const;
    void ForEachEntityInPart(const ZEntityRef& p_Part, uint64_t p_Key,
        const std::function<void(uint64_t, const ZEntityRef&, const ScenePlacement&)>& p_Do) const;

    // Motion authored by our player and the state of our copy of the partner's body.
    struct Body {
        ZActor* actor = nullptr;
        coop::BodyHandling handling;
        coop::BodyFrame latestPose;
        uint64_t capturedAt = 0;
        double stillSince = -1.0;
        void* posedAnimator = nullptr;
        std::optional<coop::Transform> posedModel;
        const void* posedGeometry = nullptr;
        coop::Transform submittedRoot, submittedHip;
        std::optional<coop::Transform> evaluatedRoot;
        coop::Vec3 jointCorrection;
        double nextJointReport = 0.0;
        double storedAt = -1.0, nextStorageSample = 0.0;
        uint32_t storedCount = 0;
        bool authored = false;
        bool pairedFall = false;
        bool afterDrag = false; // follow a direct release through the reliable landing
        // What it wears: 47 taking its clothes changes it (the partner is told, see BodyOutfit).
        bool outfitKnown = false;
        const void* kit = nullptr;
        int32_t charset = -1;
        int32_t variation = -1;
        bool peerHidden = false; // put away in the partner's game: no drag, no knock-out icon here
        double suspendedAt = -1.0; // ragdoll paused for a peer's container animation
        // Still in its clothes (ZActor's m_bHasClothOutfit), watched on every scan: however the
        // game strips a body, this goes off, and the partner is told.
        bool clothKnown = false;
        bool cloth = true;
    };
    std::unordered_map<uint64_t, Body> m_Bodies;
    std::unordered_map<uint64_t, coop::BodyFrame> m_WorldBodies;
    std::unordered_map<uint64_t, coop::BodyChange> m_BodyDisposals;
    bool m_ApplyingPeerBodyHide = false;
    mutable std::unordered_map<uint64_t, ZActor*> m_DisabledBodies;
    struct BodyContainer {
        ZEntityRef ref;
        void* native = nullptr;
    };
    std::unordered_map<uint64_t, BodyContainer> m_BodyContainers;
    void CollectStoredBodies(coop::BodyUpdates& p_Out);
    void CollectWorldBody(Body& p_Body, void* p_Animator, const coop::BodyChange& p_Change, coop::BodyUpdates& p_Out);
    void PresentBodyPose(Body& p_Body, void* p_Animator, const coop::Transform* p_Attachment, const coop::Pose& p_Pose,
        const coop::Pose* p_From = nullptr);
    void PresentContainerBody(Body& p_Body, const coop::BodyFrame& p_Frame, bool p_Start);
    static void ResumeBodyPhysics(Body& p_Body);
    static void ClearPresentedBody(Body& p_Body);
    struct PendingBody {
        coop::BodyFrame frame;
        double until;
        bool snapshot;
        double retryAt;
        double since;
    };
    std::unordered_map<uint64_t, PendingBody> m_PendingBodies;
    std::vector<PoseHook::Bone> m_BodyPoseScratch;
    coop::Pose m_LoosePoseScratch;
    std::vector<void*> m_LooseBodySources;
    // Bodies whose motion is authored by the partner, until our own player takes hold.
    std::unordered_set<uint64_t> m_DownForPartner;

    // A held body follows the rendered hands through the native constraint.
    // PullBody remains for unsupported rigs and for settling after release.
    struct MovedBody {
        ZActor* actor = nullptr;
        coop::Transform want;
        double since = 0.0;        // when this stage began
        double lastHeld = -100.0;  // the partner's stream last placed it (a drag)
        enum Stage { Held, Settling, Waiting } stage = Held; // Waiting: a retry after a pull that stalled
        bool hiddenMove = false;   // moved out of sight (no one near): shown once it lies there
        bool blockedDrag = false;  // our drag prompt was blocked for the partner's grip
        bool drag = false;
        bool dumping = false;
        bool overEdge = false;
        bool placedInFall = false;
        BodyStorage::NativeDrag native;
        coop::Quat gripRotation {};
        double lastContact = -100.0;
        double retryGripAt = 0.0;
        std::deque<coop::Vec3> path;
        coop::Vec3 prev {}, vel {};
        bool hasPrev = false;
        float startOff = 0.f;
        coop::Vec3 startPos {}; // where it lay when the pull began (how far it really went)
        // The partner's drag: where their body is heading (their stream's speed), so ours follows
        // where it is going instead of trailing behind and being yanked.
        coop::Vec3 wantPrev {}, wantVel {};
        double wantAt = -1.0;
        // Unsticking: the best it got to, when it last got nearer, hops tried.
        float bestOff = 1e9f;
        double progressAt = 0.0, hopUntil = -1.0;
        int hops = 0, tries = 0;
    };
    std::unordered_map<uint64_t, MovedBody> m_MovedBodies;
    // Test: mode 2 disables the movement controller.
    int m_BodyMoveMode = 0;
    uint32_t m_BodyMovesOk = 0, m_BodyMovesFailed = 0, m_BodyHops = 0, m_BodyRetries = 0;
    double m_LastBodyPull = 0.0;
    double m_NextUnitCheck = 0.0;
    // Where on the body the pushes go (metres above its root) and on how many of its bones: tunable
    // from the test channel ("bodymove lever 0.3", "bodymove bones 12").
    float m_PullLever = 0.15f;
    uint32_t m_PullBoneCount = 12;
    bool CanMoveBodies() const;
    float PullBody(MovedBody& p_Body, float p_Dt);
    void HoldBody(uint64_t p_Id, ZActor* p_Actor, const coop::Transform& p_Xf, bool p_Dumping = false, bool p_OverEdge = false);
    void LetGoBody(uint64_t p_Id);
    void DriveNativeDrag(uint64_t id, MovedBody& move, coop::DragLimb limb);
    void ReleaseNativeDrag(uint64_t p_Id, MovedBody& p_Move);
    void ReleaseNativeDrags();
    // Unseen to our AI (the switch the stand-in has): a body that lies elsewhere in the partner's
    // game, or is put away there, raises no alarm here.
    void MakeBodyUnseen(uint64_t p_Id, ZActor* p_Actor);
    void ClearBodyUnseen(uint64_t p_Id);
    // The shared id of one of the level's NPCs (0 if it isn't one, or is the stand-in).
    uint64_t NpcIdOf(ZActor* p_Actor) const;
    // A hit (an SHitInfo) dealt by our own 47: its weapon owner, read through the game's type info.
    bool HitByOurPlayer(const void* p_HitInfo) const;
    // Our 47 or the partner's stand-in within p_Range of p_Pos (someone would see a body move).
    bool SomeoneNear(const coop::Vec3& p_Pos, float p_Range) const;
    void MoveBodyTo(uint64_t p_Id, ZActor* p_Actor, const coop::Transform& p_Xf, bool p_Hidden = true);
    void UpdateMovedBodies();
    void ForgetMovedBody(uint64_t p_Id);
    void HideBodyForPartner(uint64_t p_Id, ZActor* p_Actor);
    std::string DescribeMovedBodies() const;
    // Items the partner moved, held where they said for a moment (see ApplyPeerItem).
    struct PinnedItem {
        coop::Transform xf;
        double until = 0.0;
    };
    std::unordered_map<uint64_t, PinnedItem> m_PinnedItems;
    void HoldPinnedItems();
    uint64_t m_BodyDragTestId = 0;
    double m_BodyDragTestUntil = 0.0;
    void UpdateBodyDragTest();
    struct BodyProbe {
        bool active = false;
        uint64_t id = 0;
        ZActor* actor = nullptr;
        int method = 0;
        int frame = 0;
        coop::Transform from, to;
    } m_Probe;
    void UpdateBodyProbe();
    std::unordered_map<uint64_t, ZEntityRef> m_BodyUnseen; // the mod's: deleted by RetireHelpers before each clear
    void RememberBodyOutfit(Body& p_Body, ZActor* p_Actor);
    bool TryApplyPeerBody(const coop::BodyChange& p_Change, const coop::Pose& p_Pose, bool p_Snapshot);
    void RetryPeerBodies();
    std::string BodyTest(const std::string& p_Arg);
    // Team events the world wants sent to the partner (name, text), taken each frame while synced.
    std::vector<std::pair<std::string, std::string>> TakeOutgoingEvents();
    void NoteItemPickup(const std::string& p_Json);
    void NoteBodyHidden(const std::string& p_Json);
    void UpdateMissionSync(bool p_Synced);
    // A body's outfit changed in the partner's game (47 took its clothes): "id repositoryId charset
    // variation nude". Kept and tried again for a while when that body isn't down here yet.
    void ApplyPeerBodyOutfit(const std::string& p_Text);
    bool ApplyPeerBodyOutfitNow(const std::string& p_Text);
    std::vector<std::pair<double, std::string>> m_PendingBodyOutfits; // (until, text)
    void RetryPeerBodyOutfits();
    // An item the partner dropped that our game doesn't have (from their loadout, or one they
    // threw): a copy of it put where theirs lies. "id repositoryId x y z qx qy qz qw".
    bool SpawnPeerItem(const coop::ItemChange& p_Change);
    std::string ItemSyncTest() const;
    // The game set an actor's outfit (ZActor_SetOutfit, hooked): a body's, told to the partner.
    void OnActorOutfitSet(ZActor* p_Actor, ZGlobalOutfitKit* p_Kit, int32_t p_Charset, int32_t p_Variation, bool p_Nude);
    coop::Equipment GetLocalEquipment(const coop::Transform& p_Avatar) const override;
    void ShowRemoteEquipment(const coop::Transform& p_Avatar, const coop::Equipment& p_Equipment) override;
    std::string HeldItemsTest() const;
    std::string StandInItemTest(const std::string& p_Arg);
    // Where each puppet was last put (see SetNpcTransform), for the pose hook's world pins.
    struct NpcPin {
        void* animator = nullptr;
        void* innerAnimator = nullptr;
        coop::Transform xf;
        std::optional<coop::Quat> animatedRoot;
        double at = -100.0;
        // Test channel (probe motion puppets): how far the game had the body from where the last
        // placement put it, read just before the next one.
        coop::Vec3 placed;
        bool hasPlaced = false;
        uint32_t frames = 0, undone = 0;
        float worst = 0.f;
        coop::Vec3 worstBody, worstPlaced;
        float worstRows[3][3] = {};
        bool worstRowsRead = false;
        bool worstHadOrder = false; // a movement order was current when the body was found furthest off
    };
    std::unordered_map<uint64_t, NpcPin> m_NpcPins;
    bool m_PuppetReadout = false; // test channel: placements keep the readout above once probe motion puppets asked
    std::unordered_map<uint64_t, void*> m_NpcPoseAnimators;
    std::vector<PoseHook::Pin> m_PinScratch;
    mutable double m_NextRootSources = 0.0;
    float m_PinTestYaw = 0.f; // test: puppets are put down turned by this many degrees
    // The script sync (WorldScript.h): the level's interactions by their place in the scene.
    std::unordered_map<uint64_t, ZEntityRef> m_ScriptRefs;
    struct VoiceEmitter {
        ZEntityRef entity;
        bool narration;
        int32_t handle = -1;
        bool replayed = false; // a partner's cue started it here; the log tells whether it plays
    };
    std::unordered_map<uint64_t, VoiceEmitter> m_VoiceEmitters;
    uint32_t m_VoiceHandleOffset = 0;
    std::unordered_map<uint64_t, ZEntityRef> m_ObservedStages;
    std::unordered_map<const void*, uint64_t> m_ItemSpawnerKeys;
    std::unordered_map<uint64_t, ZEntityRef> m_ItemSpawners;
    std::unordered_set<uint64_t> m_SpawnerPickups;
    std::unordered_map<uint64_t, coop::ItemChange> m_WorldItems;
    std::unordered_map<uint64_t, std::string> m_WorldBodyOutfits;
    std::unordered_map<uint64_t, coop::ItemChange> m_PendingItems;
    // When the partner told of an item that is not where it should be yet, for CarryingOut: the first time, while
    // it is under way.
    std::unordered_map<uint64_t, double> m_ItemToldAt;
    bool ItemUnderWay(uint64_t p_Id) const;
    std::unordered_map<uint64_t, const void*> m_HiddenItemObjects;
    void RememberItemChange(const coop::ItemChange& p_Change);
    bool TryApplyPeerItem(const coop::ItemChange& p_Change);
    double m_NextOfflineNpcScan = 0.0;
    std::vector<WorldScript::Fired> m_ScriptState;
    void RememberScriptPin(const WorldScript::Fired& p_Pin);
    struct MissionStory {
        uint64_t key;
        ZEntityRef root, tracked, hintTracked;
    };
    std::vector<MissionStory> m_MissionStories;
    struct StoryScene {
        ZEntityRef playing, screenplay, butlerReply;
    };
    std::vector<StoryScene> m_StoryScenes;
    struct StoryTalk {
        uint64_t key;
        ZEntityRef root, activated, busy;
        bool once;
        struct Outcome {
            StorySync::Command command;
            ZEntityRef value;
            const char* property;
            bool initial = false;
        };
        std::vector<Outcome> outcomes;
        StorySync::Interaction state;
        double pendingUntil = 0, started = 0, stopped = 0;
        bool reported = false, hidden = false, localRunning = false;
    };
    std::vector<StoryTalk> m_StoryTalks;
    std::unordered_map<uint64_t, size_t> m_TalkIndex;
    std::vector<StorySync::Talk> m_IncomingTalks;
    std::vector<StorySync::Entry> m_IncomingValues;
    std::vector<std::pair<std::string, std::string>> m_StoryEvents;
    double m_NextStorySnapshot = 0;
    void UpdateTalks(bool p_Snapshot);
    void UpdateSharedValues(bool p_Snapshot);
    void ResetTalkSync();
    struct StoryActivity {
        ZEntityRef state;
        const char* property;
    };
    std::unordered_map<uint64_t, StoryActivity> m_StoryActivity;
    std::unordered_set<uint64_t> m_StoryActors;
    std::unordered_set<uint64_t> m_StoryTalkTargets;
    std::unordered_set<uint64_t> m_ActiveStoryTalks;
    std::unordered_map<uint64_t, uint8_t> m_TalkOwners;
    double m_NextStoryActorScan = 0.0;
    void UpdateStoryActors();
    uint64_t m_SelectedStory = 0;
    std::optional<uint64_t> m_PeerStory;
    double m_PeerStoryUntil = 0.0;
    double m_NextStoryApply = 0.0;
    bool m_WorldHost = true;
    void UpdateStorySelection();
    uint64_t m_IngramPhotoOfferKey = 0;
    uint64_t m_IngramPhotoTakenKey = 0;
    uint64_t m_IngramPhotoSpawnerKey = 0;
    std::unordered_set<uint64_t> m_HiddenQuestSpawners;
    std::vector<WorldScript::Fired> m_ScriptFired;
    struct MissionFlag {
        ZEntityRef value;
        ZEntityRef source;
        uint32_t pin = 0;
        bool active = false;
        const char* property = "m_bValue";
        bool sendsValue = false;
        bool publishOnSync = false;
        uint64_t key = 0;
        WorldScript::Source kind = WorldScript::Source::Action;
        std::optional<bool> published;
    };
    std::unordered_map<uint64_t, size_t> m_SharedFlags;
    struct MissionOutput {
        uint32_t pin;
        std::vector<std::pair<ZEntityRef, bool>> effects; // native value and whether it is a state
    };
    std::unordered_map<uint64_t, std::vector<MissionOutput>> m_MissionOutputs;
    const MissionOutput* MissionOutputFor(const WorldScript::Fired& p_Pin) const;
    std::vector<MissionFlag> m_MissionFlags;
    double m_NextMissionFlagScan = 0.0;
    struct PresenceInput {
        ZEntityRef target;
        uint32_t pin;
        bool entered;
    };
    struct PresenceBinding {
        void* condition = nullptr;
        ZEntityRef occupancy;
        double refreshAt = 0;
        MissionPresence::Kind kind = MissionPresence::Kind::Volume;
        MissionPresence::State state;
        std::vector<PresenceInput> inputs;
        std::vector<ZEntityRef> readers; // told to look again when the partner's answer changes ours (MissionGraph::StepReaders)
    };
    std::unordered_map<uint64_t, PresenceBinding> m_Presence;
    std::vector<std::pair<uint64_t, bool>> m_PendingPresence;
    bool m_PresenceSynced = false;
    void UpdateMissionPresence();
    struct FootprintEffects {
        void* ground = nullptr;
        ZEntityRef shoeFlag, movingSteps;
        std::optional<bool> lastAllowed;
        bool reported = false;
    } m_Footprints;
    void UpdateFootprints(float p_FeetZ);
    // Why a pin is replayed here. Each has its own rules: what counts as a repeat, which game may do
    // it, and who is told.
    enum class PinFrom {
        Partner,  // it happened in the partner's game
        Snapshot, // it had happened before this game joined: only what can be restored
        Request,  // host: the guest's game asks for it (Coop_ActionRequest)
        Act,      // host: the same as an act of mission sync, which answers it
        Answer,   // guest: the host did our act, and now it happens here
    };
    struct PendingMissionAction {
        double until = 0.0;
        double retryAt = 0.0;
        WorldScript::Fired pin;
        std::string questItem;
        uint64_t questSpawner = 0;
        bool requested = false;
        PinFrom from = PinFrom::Partner;
    };
    std::deque<PendingMissionAction> m_PendingMissionActions;
    struct PendingVoice {
        WorldScript::VoiceCue cue;
        double until;
        const char* waiting = "not tried yet"; // why the last try did not apply it (the voice log)
    };
    const char* m_VoiceWait = nullptr; // set by ApplyPeerScriptPin when a voice cue has to wait
    std::deque<PendingVoice> m_PendingVoices;
    std::vector<WorldScript::VoiceCue> m_OutgoingVoices;
    TResourcePtr<ZTemplateEntityFactory> m_ItemRepository;
    std::unordered_map<std::string, uint64_t> m_LocalQuestItems;
    std::unordered_map<std::string, uint64_t> m_ToldQuestItems;
    std::unordered_map<std::string, uint64_t> m_PeerQuestItems;
    bool m_QuestInventoryScanned = false;
    bool LoadItemRepository();
    bool IsQuestItem(const ZRepositoryID& p_Id) const;
    void RecordQuestPickup(std::string p_Id, uint64_t p_Spawner);
    uint64_t FindQuestSpawner(const ZRepositoryID& p_Id, uint64_t p_Key) const;
    void HidePeerQuestItem(const ZRepositoryID& p_Id, uint64_t p_Spawner);
    void CompletePeerQuestPickup(const PendingMissionAction& p_Action);
    bool ApplyPeerQuestItem(PendingMissionAction& p_Action);
    void UpdateScriptSync();
    // What became of a pin the partner's game told us of.
    enum class PinReplay {
        NotYet,   // not possible yet: to be tried again
        NotForUs, // nothing to do here: not shared, a repeat, or this game does it itself
        AlreadySo, // asked for, and all it does is so here already
        Refused,  // signalled, and the game threw it out
        Ran,
    };
    // Not to be tried again. One the game threw out is, unless it is an act: what ran of its wiring
    // does not run a second time.
    static bool Settled(PinReplay p_Result, PinFrom p_From) {
        return p_Result == PinReplay::NotForUs || p_Result == PinReplay::AlreadySo || p_Result == PinReplay::Ran ||
            (p_Result == PinReplay::Refused && (p_From == PinFrom::Act || p_From == PinFrom::Answer));
    }
    // p_VoiceSpeaker: the pin is a voice line's, spoken by this NPC (0: the line's own speaker).
    PinReplay ApplyPeerScriptPin(const WorldScript::Fired& p_Pin, PinFrom p_From, std::optional<uint64_t> p_VoiceSpeaker = std::nullopt);
    void QueuePeerMissionAction(const std::string& p_Name, const std::string& p_Data, bool p_Restoring);
    void UpdatePeerVoices();
    void UpdatePeerMissionActions();
    double m_NextNpcTable = 0.0;
    void NoteNpcTable();
    void FlushNpcPins();
    void ClearNpcMotion(uint64_t p_Id);
    // May the partner's stream drive it here (a puppet) / may its pose be read and sent to them.
    // The two differ by the NPC under our 47's subdue prompt: run by our AI, still streamed.
    bool CanDriveNpc(ZActor* p_Actor) const;
    bool CanSampleNpc(ZActor* p_Actor) const;
    struct StandInItem {
        uint64_t id = 0;
        std::string repositoryId;
        ZEntityRef entity;
        std::optional<uint32_t> ticket;
        double retryAt = 0.0;
        bool shown = false;
    };
    void UpdateStandInItems();
    void RequestStandInItem(StandInItem& p_Model);
    void OnStandInItemCreated(uint32_t p_Ticket, TEntityRef<IItemBase> p_Item);
    double m_StandInChangedAt = -100.0;
    coop::Transform m_EquipmentAvatar;
    coop::Equipment m_PartnerEquipment;
    std::optional<coop::Equipment> m_TestEquipment;
    std::vector<StandInItem> m_StandInItems;
    std::vector<std::pair<uint32_t, ZEntityRef>> m_ReadyStandInItems;
    std::unordered_set<const void*> m_StandInItemRefs;
    mutable double m_NextEquipmentRead = 0.0;
    mutable std::vector<ZEntityRef> m_EquipmentFallback;
    uint64_t m_ItemTestId = 0;
    coop::Transform m_ItemTestXf;
    // True for an event about an NPC we killed only to mirror the partner's game.
    // p_EvenTargets: also a target's (which still count here, but aren't sent back to the partner).
    bool IsPartnerKillEvent(const std::string& p_EventJson, bool p_EvenTargets = false) const;
    // The NPCs, up and about, that one of the game's own events names (by repository id): our
    // game's AI is doing something with them. At most p_Max.
    std::vector<uint64_t> NpcsNamedIn(const std::string& p_EventJson, size_t p_Max = 6) const;
    // Calm NPCs in earshot of something our 47 threw since the last call.
    std::vector<uint64_t> TakeNoiseClaims();
    // Our 47 fired a weapon: the shot and where it lands are noises (see TakeNoiseClaims).
    void OnOwnShot();
    // "3 of 35 NPCs ..." for the diagnostics.
    std::string DescribeNpcIds() const;
    std::string ScriptTest(const std::string& p_Arg);
    // Test channel: look at and poke one placed mission entity (see ProbeTest in SdkWorld.cpp).
    std::string ProbeTest(const std::string& p_Arg);
    // Test channel: the loaded mission's value and state types, with one example of each.
    std::string DescribeMissionValueTypes() const;

    // Mission sync (coop::IMissionWorld), over m_MissionValues.
    bool MissionCatalogue(std::vector<coop::catalogue::BrickDigest>& p_Bricks, std::vector<coop::MissionCatalogueEntry>& p_Entries) override;
    bool ReadMissionValues(std::vector<coop::state::Value>& p_Values) override;
    coop::ApplyOutcome ApplyMissionValue(size_t p_Entry, const coop::state::Value& p_Value, coop::state::Value& p_ReadBack) override;
    // Mission sync takes over what it keeps equal: the older value sharing (Coop_StoryState) leaves
    // those alone, and a guest's actions go as acts instead of Coop_ActionRequest.
    void MissionSyncTakes(const std::vector<bool>& p_Entries, bool p_Acts) override;
    void TakeActs(std::vector<coop::MissionAct>& p_Acts) override;
    bool CarryingOut() override;
    coop::ActResult PerformAct(const coop::MissionAct& p_Act) override;
    void ResolveAct(const coop::MissionAct& p_Act, coop::ActVerdict p_Verdict) override;

    // Test channel: how the host's values were applied.
    std::string DescribeApplies() const { return m_MissionValues.DescribeApplies(); }
    // Test channel: every value shared by the older way: its key, kind, class, value, and whether mission sync has it.
    std::string DescribeSharedValues() const;
    std::string PinTest(const std::string& p_Arg);
    std::string GotoTest(const std::string& p_Arg);
    std::string PickupTest(const std::string& p_Arg);
    // The Kill or Pacify event of the partner's victim came: its repository id (which later events
    // name it by) is kept, for an NPC with a name of its own. A crowd's "John Doe" is waited for
    // once only: kept by name, every later John Doe of ours was taken for the partner's.
    void AddPartnerKillKey(const std::string& p_Key, const std::string& p_EventJson);
    void NotePartnerVictim(ZActor* p_Actor);
    bool SharedName(const std::string& p_Name) const;
    std::vector<std::pair<std::string, double>> m_PendingSharedKills; // (name, until)
    // A Pacify (true) or Kill (false) event from our game: that NPC is knocked out, or no longer
    // just knocked out. IsPacified() doesn't say so.
    void NotePacified(const std::string& p_EventJson, bool p_Pacified);
    bool KilledHere(uint64_t p_Id) const override;
    // The game's Kill events of the last seconds, by the victim's name (the event has no id).
    std::unordered_map<std::string, double> m_KillEventsByName;
    // Test channel: every bone of the stand-in gets an identity rotation, to see the override.
    void SetPoseIdentity(bool p_On) { m_PoseIdentity = p_On; m_Mirror = p_On; }
    // Once a frame on the game thread: points the pose hook at the local 47 and the stand-in.
    void UpdatePoses();
    void RefreshNpcControl();
    std::string BodyMoveTest(const std::string& p_Arg);
    std::string BodyProbeStart(const std::string& p_Arg);
    void SetBodyMoveMode(int p_Mode) { m_BodyMoveMode = p_Mode; }
    std::string DescribeVictims() const;
    // Test: puts our 47 that far behind the nearest standing NPC, facing the same way (ready to subdue).
    std::string StepBehindNearestNpc(float p_Distance, bool p_Loneliest = false);
    // 2 s of grace: a network gap must not hand the stand-in to its own AI (it walked off, then snapped back).
    bool PartnerPosed() const { return m_Now - m_RemotePoseTime < 2.0; }
    std::string DescribeActorAi() const;
    // Test channel trace: notifications and stand-in lifecycle, so a crash can be placed in time.
    void SetTrace(std::function<void(const std::string&)> p_Trace) { m_Trace = std::move(p_Trace); }
    // Test channel: "partner off" never spawns the stand-in, to tell its effects apart from the rest.
    void SetPartnerEnabled(bool p_Enabled) { m_PartnerEnabled = p_Enabled; }
    // Test channel: our 47's outfit can't be named (as on some players' PCs).
    void SetOutfitUnknownTest(bool p_On) { m_OutfitUnknownTest = p_On; }
    // Test channel: walk the stand-in with the game's AI instead of teleporting it.
    void SetPuppetMode(bool p_On) { m_PuppetMode = p_On; }
    PartnerPuppet& Puppet() { return m_Puppet; }
    // Test channel: log every frame of the stand-in's tracking to a CSV for a while.
    void StartTrackLog(const std::string& p_Path, double p_Seconds) { m_TrackPath = p_Path; m_TrackUntil = m_Now + p_Seconds; m_TrackStart = m_Now; }
    // Test channel: every frame until the time is up, each listed NPC's movement order and position
    // (ActorMotion::DescribeOrders), one line per NPC: what an NPC does once it is handed back.
    void StartNpcTrace(const std::string& p_Path, std::vector<uint64_t> p_Ids, double p_Seconds) {
        m_NpcTracePath = p_Path;
        m_NpcTraceIds = std::move(p_Ids);
        m_NpcTraceStart = m_Now;
        m_NpcTraceUntil = m_Now + p_Seconds;
    }
    void RecordNpcTrace();
    // The active camera's position and axes as JSON, for aiming test screenshots.
    std::string DescribeCamera() const;

    struct Toast {
        std::string text;
        double time;
        ToastKind kind = ToastKind::Info;
        int count = 1;
    };

    std::deque<Toast> CopyToasts() const;
    // Every notification of the session (the last 100), for the CO-OP window.
    std::deque<Toast> CopyHistory() const;
    void SetClock(double p_Now) { m_Now = p_Now; }

    static bool IsMissionScene(const std::string& p_Scene);
    static coop::Transform ToTransform(const SMatrix& p_Matrix);
    static SMatrix ToMatrix(const coop::Transform& p_Xf);

private:
    SceneKeys::Conversations m_Conversations;
    MissionGraph::WiringCatalog m_Wiring;
    // Everything the mod holds of the scene, the stand-in included (it is only forgotten here).
    void LetGoOfScene();
    // The clear BeginSceneClear armed, until FinishSceneClear: shared with the callback inside it.
    struct SceneClearing;
    std::shared_ptr<SceneClearing> m_Clearing;

    std::vector<std::pair<std::string, std::string>> m_OutgoingEvents;
    // Queued for the partner (at most 256 waiting: the oldest go first while nobody takes them).
    void Tell(const char* p_Name, std::string p_Text);
    bool m_ApplyingBodyOutfit = false; // our own ZActor_SetOutfit call, not told back
    enum class Spawn { Done, Waiting, Failed };

    Spawn SpawnPartner(const coop::Transform& p_Xf);
    static const TEntityRef<ZGlobalOutfitKit>* FindOutfitKit(const std::string& p_RepositoryId);
    coop::OutfitDesc StandInOutfit(const coop::OutfitDesc& p_Wanted);
    ZTemplateEntityFactory* PartnerTemplate(bool& p_Failed);
    void ApplyPartnerOutfit();
    ZActor* FindNpc(uint64_t p_Id) const;
    ZActor* NearestNpc(float* p_Distance) const;
    std::string OutfitKitToRepositoryId(ZGlobalOutfitKit* p_Kit) const;

    bool m_InScene = false;
    bool m_SceneLoading = false;
    coop::SceneDesc m_Scene;

    ZEntityRef m_Partner;
    ZActor* m_PartnerActor = nullptr;
    bool m_PartnerSpawnFailed = false;
    bool m_PartnerHidden = false;
    bool m_PartnerEnabled = true;
    bool m_OutfitUnknownTest = false;
    // Without poses from the partner (an older game build the hook can't attach to), the
    // stand-in walks by the game's AI instead.
    bool m_PuppetMode = true;
    bool m_PuppetFailed = false;
    double m_PuppetRequestStart = -1.0;
    TResourcePtr<ZTemplateEntityFactory> m_VrAnimatorFactory;
    ZEntityRef m_VrAnimator;
    ZActor* m_TakedownVictim = nullptr;
    bool m_Mirror = false;
    bool m_VictimTest = false;
    int m_VictimTestApply = 0;
    bool m_VictimSendOff = false;
    bool m_PoseIdentity = false;
    bool m_PoseHookFailed = false;
    std::vector<PoseHook::Bone> m_PoseScratch;
    std::vector<PoseHook::Bone> m_LocalBones;
    std::vector<PoseHook::Bone> m_RemoteBones;
    // Our 47's paired move as read this frame (the session decides the pair, see VictimPair.h),
    // and the NPC the session holds as our victim: sampled, and run by our game, until the pair's end.
    void ReadLocalPairMove();
    void RefreshSubdueTarget(const ZHitman5* p_Player);
    coop::PairMove m_PairMove;
    int32_t m_LastHeroMovement = -1; // logged on change
    uint64_t m_LastPairCandidate = 0;
    uint64_t m_LastFinishable = 0;
    bool m_LocalPairWaits = false; // the session's pair only waits for a finish (LocalPairWaitsForFinish)
    ZActor* m_LocalVictim = nullptr;
    uint64_t m_LocalVictimId = 0;
    bool m_LocalVictimFinal = false; // its poses come from the outer (final) animator, else the inner
    bool m_LocalVictimPosed = false; // a pose was captured this pair: the animator is kept
    uint64_t m_SubdueTargetId = 0;
    double m_SubdueTargetUntil = 0.0;
    LocalPairGates::RecentCandidates m_RecentCandidates; // NPCs 47's move named lately: not driven by the partner
    double m_PairReadGrace = coop::PairTimings {}.readGrace; // the session's (LocalPairReadGrace)
    std::optional<coop::Transform> m_RemoteVictimFrame;
    std::vector<PoseHook::Bone> m_VictimBones;
    // The partner's victim, posed and placed as on their screen.
    ZActor* m_RemoteVictim = nullptr;
    uint64_t m_RemoteVictimId = 0;
    uint8_t m_RemoteVictimFlags = 0;
    void* m_RemoteVictimAnimator = nullptr;
    void* m_RemoteVictimInnerAnimator = nullptr;
    PoseHook::ExtraCounts m_RemoteVictimOuterCounts, m_RemoteVictimInnerCounts; // of its animators until now (logged at release)
    std::vector<PoseHook::Bone> m_RemoteVictimBones;
    uint64_t m_VictimPosesShown = 0;
    int m_RemoteVictimRig = 0; // 0: not checked yet, 1: its skeleton fits the pose, -1: it doesn't
    int m_RemoteVictimRigDiffer = 0;
    std::unordered_set<ZActor*> m_RigRejected; // test only
    coop::Transform m_PartnerSentXf; // where the partner said they are, before the stand-in follows
    std::optional<coop::Transform> m_PartnerAnimatedRoot;
    bool m_HasPartnerSentXf = false;

    // Scene items (see coop::ItemChange). Ours: what our 47 holds, and ones it let go of, followed
    // while they move. The partner's: hidden here while they hold them.
    struct TrackedItem {
        bool ours = false;
        double followUntil = 0.0;
        coop::Transform sent;
        coop::Vec3 from {};  // where our 47 let go of it
        coop::Vec3 last {};  // where it was at the last look
        bool landed = false; // thrown, and come down: its noise was told (see TakeNoiseClaims)
    };
    // Where things our 47 threw are flying and landing: NPCs in earshot are ours to run.
    std::vector<coop::Vec3> m_NoiseSpots;
    // Each NPC's repository id (the game's own events name NPCs by it), and back.
    mutable std::unordered_map<std::string, uint64_t> m_NpcByRepo;
    mutable double m_NpcByRepoAt = -100.0;
    mutable size_t m_NpcByRepoFor = 0;
    mutable const char* m_RepoProperty = nullptr;
    void RefreshNpcRepoIds() const;
    std::unordered_map<uint64_t, TrackedItem> m_Items;
    std::unordered_set<uint64_t> m_PeerHeldItems;
    double m_NextItemScan = 0.0;
    class ZHM5Item* FindItem(uint64_t p_Id, ZEntityRef& p_Ref) const;
    // Every item placed in the scene, by its place in the scene (as doors are, see
    // ForEachSceneEntity): an item's own entity id repeats for each copy of its template (the
    // tools on the table at the start of Freeform Training share theirs), and those weren't synced
    // at all. Found once a mission, with the doors.
    std::unordered_map<const void*, uint64_t> m_ItemKeys;
    std::unordered_set<uint64_t> m_SceneItemKeys;
    bool m_ItemKeysReady = false;
    uint64_t ItemKeyOf(const ZEntityRef& p_Ref) const;
    template <class F>
    void ForEachItem(F&& p_Do) const;
    uint64_t WorldItemId(const ZEntityRef& p_Ref) const;
    // Placed items within reach of our 47 at the last scan: one gone from the world since (picked
    // up into a stack, used up) was taken by us.
    std::unordered_map<uint64_t, std::string> m_NearItems;
    // Items we put into the shared world, until someone picks them up or they are consumed.
    std::unordered_set<uint64_t> m_LocalDrops;
    // Copies of the partner's such items, by the partner's id for them.
    struct ItemCopy {
        std::optional<uint32_t> ticket;
        ZEntityRef item;
        coop::ItemChange placement;
        double askedAt = 0.0;
        bool hidden = false;
        bool released = false;
    };
    std::unordered_map<uint64_t, ItemCopy> m_Copies;
    void OnCopyCreated(uint32_t p_Ticket, TEntityRef<IItemBase> p_Item);
    std::unordered_map<const void*, uint64_t> m_CopyByItem;
    void UpdateCopies();
    void UpdateWorldCopy(ItemCopy& p_Copy, bool p_VisibilityChanged);
    std::vector<std::pair<uint32_t, ZEntityRef>> m_ReadyWorldItems;
    std::string ItemRepository(const class ZHM5Item* p_Item) const;

    // The stand-in's skeleton against the partner's pose, after each outfit change.
    void CheckPartnerSkeleton();

    // Makes the stand-in deaf, blind and unseen to the AI (see SdkWorld.cpp).
    void GuardPartnerAi(bool p_Unseen);
    bool m_GuardOnSpawn = true; // test: off with "noguards", added later with "guards"
    ZEntityRef m_PartnerAi;
    ZEntityRef m_PartnerUnseen;
    // Before every scene clear: the stand-in's helpers are deleted, then the templates they were
    // built from released if nothing built from them is left (FactoryLifetime.h).
    void RetireHelpers();
    // Every item copy the mod destroys goes through here, so the interaction manager can be
    // checked for entries still naming its entities: right after, a frame later and 2 s later.
    void DestroyItemWatched(const TEntityRef<IItemBase>& p_Item, const char* p_Why);
    struct DestroyedItem {
        std::unordered_set<const void*> tree;
        std::string why;
        double at = 0.0;
        int checks = 0;
    };
    std::vector<DestroyedItem> m_DestroyedItems;
    bool m_InteractionWatchTold = false;
    // The templates the stand-in's AI modifier and perceptibility switches are built from, and how
    // many of those helpers are alive: a template goes only once none is (FactoryLifetime.h).
    struct QnFactories {
        TResourcePtr<ZTemplateEntityBlueprintFactory> blueprint;
        TResourcePtr<ZTemplateEntityFactory> factory;
    };
    std::optional<QnFactories> m_AiFactories;
    std::optional<QnFactories> m_UnseenFactories;
    FactoryLifetime::Ledger m_AiBuilt;
    FactoryLifetime::Ledger m_UnseenBuilt;
    // Body perceptibility switches already switched off and let go of (ClearBodyUnseen), waiting
    // for the next RetireHelpers.
    std::vector<ZEntityRef> m_SpentUnseen;
    // Counted in p_Built when the game built it.
    static ZEntityRef SpawnQn(const char* p_Json, const char* p_Name, ZEntityRef p_Parent, std::optional<QnFactories>& p_Keep,
        FactoryLifetime::Ledger& p_Built);
    // Switched off, deleted and counted out of p_Built. Every helper built by SpawnQn ends here:
    // one only forgotten keeps its template loaded for the rest of the session.
    static void DeleteHelper(ZEntityRef& p_Helper, FactoryLifetime::Ledger& p_Built);
    int m_PartnerRig = 0; // 0: skeletons not compared yet, 1: compared (m_BoneMap)
    std::vector<int32_t> m_RigParents; // the stand-in's skeleton
    std::vector<int32_t> m_BoneMap;    // its bone -> the partner's 47 bone (empty: the same)
    double m_PartnerRigCheckAt = 0.0;
    // Hidden until its skeleton is matched and posed: a new body (joining, or a disguise change,
    // which rebuilds it) first shows in its raw arms-out pose, and the old match no longer fits.
    bool m_RigHidden = false;
    // Since when it waits for a match. Never more than a few seconds: a player saw no partner at
    // all, so after that it is shown as it is.
    double m_RigHiddenSince = -1.0;
    double m_PartnerRigReadyAt = 0.0;
    const void* m_RigBody = nullptr;     // the animated actor and animator the match was made for
    const void* m_RigAnimator = nullptr;
    const void* m_RigSkeleton = nullptr;  // its animator's rig (+0x50), which a new outfit replaces
    uint32_t m_RigBones = 0;              // and its bone count when matched
    int m_SkeletonRematches = 0;          // since spawn or the last outfit: more than a few, stop watching
    // The partner's 47's skeleton (its poses are in that layout), as they sent it. Matched against
    // ours only when they haven't: our 47's isn't theirs when they wear another outfit (a
    // disguise's has 231 bones, the suit's 233), and that twisted the stand-in's arms up.
    std::vector<int32_t> m_RemoteParents;
    double m_LayoutMismatchSince = -1.0;
    // Ours, sent to them; found again when our rig changes.
    std::vector<int16_t> m_LocalParents;
    const void* m_LocalParentsRig = nullptr;
    uint32_t m_LocalParentsBones = 0;
    void ResetPartnerRig(double p_CheckIn);
    std::unordered_set<std::string> m_PartnerKills; // actor names and repository ids, for this mission
    void KillForPartner(ZActor* p_Actor, EDamageEvent p_Event, EDeathBehavior p_Behavior);
    bool PacifyForPartner(ZActor* p_Actor);
    // Knocks out (alive) or kills the partner's victim here, as it is on their screen.
    bool PutDown(ZActor* p_Actor, uint64_t p_Id, uint8_t p_Flags);
    // Its AI held still while the partner has it: standing beside our 47's takedown, it saw that
    // and raised the alarm, though the partner was taking it down at the same moment.
    bool m_RemoteVictimStilled = false;
    double m_RemotePoseTime = -100.0;
    double m_PartnerShownTime = 0.0;
    std::string m_TrackPath;
    double m_TrackUntil = 0.0;
    double m_TrackStart = 0.0;
    coop::Vec3 m_PartnerWanted {};
    double m_PartnerWantedTime = 0.0;
    float m_PartnerSpeed = 0.f;
    coop::Vec3 m_PartnerVelocity {};
    PartnerPuppet m_Puppet;
    // Held for the whole game, so the template stays loaded and is only requested once.
    // (ZResourcePtr has no safe copy-assignment, so it is never reassigned.)
    TResourcePtr<ZTemplateEntityFactory> m_PartnerTemplate;
    bool m_PartnerTemplateRequested = false;
    double m_PartnerTemplateRequestTime = 0.0;
    bool m_HasPartnerOutfit = false;
    double m_PartnerOutfitWaitStart = -1.0;
    double m_NextPartnerOutfitTry = -1.0;
    // What the stand-in waits for before it can be spawned (logged and told if it takes long), or
    // why it couldn't be; and the outfit it wears.
    Spawn WaitFor(const char* p_What);
    const char* m_SpawnWait = nullptr;
    double m_SpawnWaitSince = -1.0;
    int m_SpawnWaitTold = 0; // 1: logged, 2: told too
    std::string m_SpawnFailure;
    std::string m_StandInWears;
    bool m_StandInShownLogged = false;
    bool m_ToldCivilianStandIn = false;
    bool m_HasCivilianOutfit = false;
    double m_CivilianSearchAt = -100.0;
    bool m_CivilianNoneTold = false;
    coop::OutfitDesc m_CivilianOutfit;
    coop::OutfitDesc m_PartnerOutfit;
    std::string m_PartnerName = "Partner";
    int m_PartnerGlow = -1;
    double m_PartnerGlowAt = -100.0;
    int m_PartnerGlowSet = -1;
    float m_GlowColour[3] { 0.71f, 0.40f, 1.0f };
    int m_GlowColoured = 0;          // render settings recoloured in this scene
    GlowSettings::Cache m_GlowSettings; // the render settings found in this scene
    void UpdateGlowSettings();
    void CheckGlowSettings();
    void SearchGlowSettings(const GlowSettings::Plan& p_Plan);
    int RecolourGlowSettings();
    mutable std::vector<int32_t> m_SilhouetteParents;
    mutable const void* m_SilhouetteParentsOf = nullptr;
    mutable std::string m_SilhouetteWhy, m_SilhouetteTold; // why the partner's silhouette is or isn't drawn (the log)
    void* m_PartnerGlowOn = nullptr;

    mutable std::unordered_map<uint64_t, ZActor*> m_NpcsById;
    mutable std::unordered_map<uint64_t, int> m_IdCountScratch; // kept to avoid reallocating every scan
    // What the NPC list leaves out (told in the log when it changes, at most every 10 s): actors
    // sharing an id (never synced), and disabled ones (not in the mission yet).
    mutable size_t m_ListLogged[3] = { SIZE_MAX, SIZE_MAX, SIZE_MAX };
    mutable double m_NextListLog = 0.0;
    mutable std::unordered_map<ZGlobalOutfitKit*, std::string> m_OutfitIdCache;
    mutable std::unordered_set<ZGlobalOutfitKit*> m_OutfitIdTold; // traced once: named another way, or not at all

    // "Viktor Novikov (guard)", or just "a guard" for the crowd's "John Doe".
    static std::string NpcLabel(const ZActor* p_Actor);
    struct MarkState {
        uint64_t id = 0;
        coop::Vec3 pos;
        double time = 0.0;
        bool ours = false;
        std::string label;
        bool danger = false;
        bool target = false;
        bool down = false; // marked already down (a body): not cleared for being down
    };
    bool m_Sounds = true;
    bool m_Feet = false;
    bool m_ToastKillFeed = true, m_ToastChallenges = true, m_ToastAlerts = true, m_ToastChat = true;
    bool m_PartnerMenuIgnored = false;
    double m_MarkSeconds = 20.0;
    int m_MaxMarks = 1;
    double m_PulseUntil = 0.0;
    double m_PartnerPauseSince = -1.0;
    bool m_PauseCapped = false;
    std::deque<Toast> m_History; // under m_ToastMutex
    std::vector<MarkState> m_Marks;
    float m_ViewWidth = 0.f;
    float m_ViewHeight = 0.f;
    bool m_PauseTogether = true;
    bool m_PartnerWantsPause = false;
    std::deque<ChatLine> m_Chat; // under m_ToastMutex

    double m_Now = 0.0;
    std::string m_NpcTracePath;
    std::vector<uint64_t> m_NpcTraceIds;
    double m_NpcTraceStart = 0.0, m_NpcTraceUntil = 0.0;
    std::function<void(const std::string&)> m_Trace;
    mutable std::mutex m_ToastMutex;
    std::deque<Toast> m_Toasts;
};
