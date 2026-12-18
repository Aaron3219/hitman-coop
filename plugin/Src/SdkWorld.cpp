#include "SdkWorld.h"
#include "ActorLifecycle.h"
#include "ActorLists.h"
#include "ActorRegistry.h"
#include "SceneClearHook.h"
#include "ActorMotion.h"
#include "ActorMotionCode.h"
#include "StandInRetire.h"

#include "CrashGuards.h"
#include "BlackBox.h"
#include "WorldScript.h"
#include "MissionGraph.h"
#include "Log.h"
#include "GamePause.h"
#include "RigScan.h"
#include "Hooks.h"
#include "BoneProbe.h"
#include "StandInItems.h"
#include "BodyStorage.h"
#include "LocalPairGates.h"
#include "FactoryLifetime.h"
#include "InteractionWatch.h"
#include "SceneKeys.h"

#include "coop/GameEvents.h"
#include "coop/Math.h"

#include <algorithm>
#include <bit>
#include <iterator>
#include <map>
#include <cmath>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <malloc.h>
#include <random>
#include <sstream>
#include <utility>

#include "Functions.h"
#include "Globals.h"
#include "IModSDK.h"
#include "Logging.h"

#include <Glacier/Pins.h>
#include <Glacier/ZInput.h>
#include <Glacier/CompileReflection.h>
#include <Glacier/EntityFactory.h>
#include <Glacier/SExternalReferences.h>
#include <Glacier/ZActor.h>
#include <Glacier/ZLinkedEntity.h>
#include <Glacier/ZAction.h>
#include <Glacier/ZItem.h>
#include <Glacier/ZInventory.h>
#include <Glacier/ZPhysics.h>
#if !COOP_LEGACY_SDK // not in the 3.240 SDK: item copies are left out of the legacy build
#include <Glacier/EDynamicEntityType.h>
#include <Glacier/ZWorldInventory.h>
#endif
#include <Glacier/ZCameraEntity.h>
#include <Glacier/ZCollision.h>
#include <Glacier/ZApplicationEngineWin32.h>
#include <Glacier/ZContentKitManager.h>
#include <Glacier/ZDelegate.h>
#include <Glacier/SColorRGB.h>
#include <Glacier/SColorRGBA.h>
#include <Glacier/ZTypeRegistry.h>
#include <Glacier/ZEntityManager.h>
#include <Glacier/ZHitman5.h>
#include <Glacier/ZModule.h>
#include <Glacier/ZOutfit.h>
#include <Glacier/ZResource.h>
#include <Glacier/ZRepository.h>
#include <Glacier/ZScene.h>
#include <Glacier/ZSpatialEntity.h>

#include <DirectXMath.h>

namespace {
// Knocked out NPCs, from the game's Pacify events: IsPacified() stays false for a knocked out NPC
// in 3.280.0 (and no actor state bit changes either). By actor, not by name: every crowd NPC is a
// "John Doe", and one knocked out made all of them count as down (the partner's game then knocked
// them all out too).
std::unordered_set<const void*> g_Pacified;
// Knocked out NPCs the partner killed: the game won't kill one twice, so they are dead by the mod's
// word (reported dead, their AI kept off so they never wake up).
std::unordered_set<const void*> g_KilledDown;
}

static constexpr size_t c_MaxToasts = 6;
static constexpr size_t c_MaxHistory = 100;


coop::Transform SdkWorld::ToTransform(const SMatrix& p_Matrix) {
    coop::Transform s_Xf;
    s_Xf.pos = { p_Matrix.Trans.x, p_Matrix.Trans.y, p_Matrix.Trans.z };

    // Strip any scale before extracting the rotation.
    DirectX::XMVECTOR s_Scale, s_Rot, s_Pos;

    if (DirectX::XMMatrixDecompose(&s_Scale, &s_Rot, &s_Pos, p_Matrix.DX())) {
        DirectX::XMFLOAT4 s_Q;
        DirectX::XMStoreFloat4(&s_Q, s_Rot);
        s_Xf.rot = coop::Normalize({ s_Q.x, s_Q.y, s_Q.z, s_Q.w });
    }

    return s_Xf;
}

SMatrix SdkWorld::ToMatrix(const coop::Transform& p_Xf) {
    const DirectX::XMVECTOR s_Q = DirectX::XMVectorSet(p_Xf.rot.x, p_Xf.rot.y, p_Xf.rot.z, p_Xf.rot.w);
    SMatrix s_Matrix(DirectX::XMMatrixRotationQuaternion(s_Q));
    s_Matrix.Trans = float4(p_Xf.pos.x, p_Xf.pos.y, p_Xf.pos.z, 1.f);
    return s_Matrix;
}

bool SdkWorld::IsMissionScene(const std::string& p_Scene) {
    std::string s_Lower = p_Scene;
    std::transform(s_Lower.begin(), s_Lower.end(), s_Lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });

    return !s_Lower.empty() && s_Lower.find("/scenes/frontend/") == std::string::npos &&
        s_Lower.find("boot.entity") == std::string::npos;
}

void SdkWorld::OnSceneLoading(const coop::SceneDesc& p_Scene) {
    ReleaseNativeDrags();
    // Left-over stand-ins were seen activated again within their mission (on its restarts). Another
    // mission's actors may be built where they were, so they are no longer stopped then.
    if (p_Scene.scene != m_Scene.scene)
        CrashGuards::ForgetRetiredActors();

    m_Scene = p_Scene;
    m_SceneLoading = IsMissionScene(p_Scene.scene);
    m_InScene = false;
    m_GlowColoured = 0;
    m_GlowSettings.Clear();
}

void SdkWorld::TraceActorSlots(const char* p_Phase) const {
    const auto* s_Manager = Globals::ActorManager;
    if (!s_Manager)
        return;

    // A runtime id on the enabled list whose actor slot is empty is what a left-over actor
    // published on activation (the crashes at +0x43d823 and +0x306e4e on 3.300.0).
    const auto& s_Enabled = s_Manager->m_aEnabledActorIds;
    const std::span s_Ids(s_Enabled.data(), std::min(s_Enabled.size(), s_Enabled.capacity()));
    const auto& s_Actors = s_Manager->m_aActors;
    const auto s_Missing = ActorRegistry::Check(s_Ids, std::size(s_Actors),
        [&](size_t p_Id) { return s_Actors[p_Id].m_pInterfaceRef != nullptr; });
    CoopLog::Fmt(coop::LogLevel::Debug, "lifetime", "%s: actor slots, enabled IDs %zu empty %u (first %d) invalid %u", p_Phase, s_Ids.size(),
        s_Missing.empty, s_Missing.firstEmpty, s_Missing.invalid);
}

struct SdkWorld::SceneClearing {
    StandInRetire::Clear clear;
    ZEntityRef standIn;
    ZActor* actor = nullptr;
};

namespace {
    bool CanDeleteEntities() {
        return Globals::EntityManager && Functions::ZEntityManager_DeleteEntity && Functions::ZEntityManager_DeleteEntity->Exists();
    }
}

void SdkWorld::BeginSceneClear(const void* p_Scene) {
    // A clear no frame followed (two in a row) is settled first.
    FinishSceneClear();

    // Taken before LetGoOfScene forgets them.
    const bool s_HasStandIn = m_Partner && m_PartnerActor;
    auto s_Clearing = std::make_shared<SceneClearing>(SceneClearing { StandInRetire::Clear(s_HasStandIn), m_Partner, m_PartnerActor });
    // Guard activation while the actor still has its original runtime id. A successful
    // in-clear delete removes this entry; an unsupported or skipped hook leaves it armed.
    if (s_HasStandIn)
        CrashGuards::RetireActor(m_PartnerActor);
    LetGoOfScene();

    // Runs inside the game's clear, after the detour returned: without the session lock, so it
    // uses only what it holds itself and the game's globals.
    SceneClearHook::SetAfterSceneDeleted(p_Scene, [s_Clearing] {
        ActorLifecycle::Mark("the game's clear deleted the scene's entities", true);
        ZActor* const s_Actor = s_Clearing->actor;
        s_Clearing->clear.SceneDeleted(
            [&] {
                if (!CanDeleteEntities())
                    return false;
                CoopLog::Fmt(coop::LogLevel::Debug, "lifetime", "stand-in %p: deleting it with the scene's entities", static_cast<void*>(s_Actor));
                Functions::ZEntityManager_DeleteEntity->Call(Globals::EntityManager, s_Clearing->standIn, {});
                CrashGuards::ForgetActor(s_Actor);
                return true;
            });
    });
    m_Clearing = std::move(s_Clearing);
}

void SdkWorld::FinishSceneClear() {
    if (!m_Clearing)
        return;

    SceneClearHook::SetAfterSceneDeleted(nullptr, {});
    const auto s_Clearing = std::move(m_Clearing);
    const auto s_Result = s_Clearing->clear.Finish();
    ActorLifecycle::Mark("the game's clear ran", true);

    if (s_Result.outcome == StandInRetire::Outcome::Deleted) {
        CoopLog::Fmt(coop::LogLevel::Info, "lifetime", "deleted the stand-in with the scene's entities");
    }
    else if (s_Result.outcome == StandInRetire::Outcome::Kept) {
        CoopLog::Fmt(coop::LogLevel::Warn, "lifetime", "kept the stand-in through the scene clear: %s", s_Result.why.c_str());
    }
}

void SdkWorld::LetGoOfScene() {
    ReleaseNativeDrags();
    PoseHook::ClearBodyPoses();
    m_LocalParentsRig = nullptr;
    m_LocalParentsBones = 0;
    // The scene does not own the stand-in's helpers: left alive, Restart Mission switched them on
    // again against the torn-down actor (crashes at +0x322f55 and +0x322e91, 3.280.0), and the next
    // clear read their released templates (+0xf196c3, 3.300.0). So they go before the game's clear.
    RetireHelpers();

    m_DestroyedItems.clear();

    // Copies of the partner's items, and the stand-in's, are the scene's: freed with it.
    m_Copies.clear();
    m_CopyByItem.clear();
    m_LocalDrops.clear();
    m_ReadyWorldItems.clear();
    m_NearItems.clear();
    m_ItemKeys.clear();
    m_SceneItemKeys.clear();
    m_ItemKeysReady = false;
    m_PendingBodyOutfits.clear();
    m_PendingSharedKills.clear();
    m_PartnerEquipment = {};
    m_TestEquipment.reset();
    m_StandInItems.clear();
    m_StandInItemRefs.clear();
    m_ReadyStandInItems.clear();
    m_EquipmentFallback = {};
    m_NextEquipmentRead = 0.0;
    WorldScript::Clear();
    MissionPresence::ClearScene();
    SceneHold::ClearScene();
    m_Presence.clear();
    m_Footprints = {};
    m_PendingPresence.clear();
    m_PresenceSynced = false;
    m_ScriptRefs.clear();
    m_VoiceEmitters.clear();
    m_ObservedStages.clear();
    m_StoryScenes.clear();
    ResetStoryAuthority();
    m_StoryGates.clear();
    m_ValueWriters.clear();
    m_StoryTalks.clear();
    m_StoryActivity.clear();
    m_StoryActors.clear();
    m_StoryTalkTargets.clear();
    m_ActiveStoryTalks.clear();
    m_NextStoryActorScan = 0.0;
    m_ItemSpawnerKeys.clear();
    m_HiddenQuestSpawners.clear();
    m_MissionFlags.clear();
    m_NextMissionFlagScan = 0.0;
    m_ScriptFired.clear();
    m_PendingMissionActions.clear();
    m_PendingVoices.clear();
    m_OutgoingVoices.clear();
    m_LocalQuestItems.clear();
    m_ToldQuestItems.clear();
    m_PeerQuestItems.clear();
    m_QuestInventoryScanned = false;
    m_StoryProbe.id = 0;
    m_StoryProbe.previous.clear();
    m_NpcPins.clear();
    m_NpcPoseAnimators.clear();
    m_NoiseSpots.clear();

    if (m_Trace)
        m_Trace("scene: cleared");

    // The stand-in itself is deleted inside the game's clear (ClearScene).
    m_Partner = {};
    m_PartnerAi = {};
    m_PartnerUnseen = {};
    BodyStorage::SetLedgePartner(nullptr, nullptr);
    m_PartnerActor = nullptr;
    m_RigBody = m_RigAnimator = m_RigSkeleton = nullptr;
    GamePause::Forget();
    CrashGuards::ClearPuppets();
    m_PendingPuppets.clear();
    m_SessionPuppets.clear();
    m_RaisedForPeer.clear();
    m_KillEventsByName.clear();
    m_RemoteVictimStilled = false;
    PoseHook::SetWatched({});
    PoseHook::SetRootSources({});
    m_NextRootSources = 0.0;
    m_RigBones = 0;
    m_RigHidden = false;
    CrashGuards::SetKnowledge(nullptr);
    m_TakedownVictim = nullptr;
    PoseHook::SetSource(nullptr);
    PoseHook::SetTarget(nullptr);
    PoseHook::SetFinalTarget(nullptr);
    PoseHook::ClearTargetPose();
    PoseHook::SetVictimSource(nullptr, nullptr);
    PoseHook::ClearExtraPoses();
    m_PairMove = {};
    m_LocalVictim = nullptr;
    m_LocalVictimId = 0;
    m_LocalVictimFinal = false;
    m_LocalVictimPosed = false;
    m_SubdueTargetId = 0;
    m_SubdueSelection = {};
    m_RecentCandidates.Reset();
    m_RemoteVictim = nullptr;
    m_RemoteVictimId = 0;
    m_RemoteVictimFrame.reset();
    m_RigRejected.clear();
    m_PartnerKills.clear();
    g_Pacified.clear();
    g_KilledDown.clear();
    m_Marks.clear();
    m_PartnerWantsPause = false;
    m_RestartAskedAt = -1.0;
    m_HasPartnerSentXf = false;
    m_PartnerAnimatedRoot.reset();
    m_Items.clear();
    m_PinnedItems.clear();
    m_PeerHeldItems.clear();
    m_Bodies.clear();
    m_WorldBodies.clear();
    m_BodyDisposals.clear();
    m_DisabledBodies.clear();
    m_BodyContainers.clear();
    m_PendingBodies.clear();
    m_ItemSpawners.clear();
    m_SpawnerPickups.clear();
    m_PendingItems.clear();
    m_HiddenItemObjects.clear();
    m_WorldItems.clear();
    m_WorldBodyOutfits.clear();
    m_ScriptState.clear();
    m_MissionStories.clear();
    m_SelectedStory = 0;
    m_PeerStory.reset();
    m_NextStoryApply = 0.0;
    m_IngramPhotoOfferKey = m_IngramPhotoTakenKey = m_IngramPhotoSpawnerKey = 0;
    m_NextOfflineNpcScan = 0.0;
    m_MovedBodies.clear();
    m_DownForPartner.clear();
    m_BodyDragTestId = 0;
    // The scene owns the copies the stand-in carries and frees them with the stand-in (the slots
    // were reset above, keeping only what the partner holds: asked for again in the next mission).
    m_Doors.clear();
    m_DoorsFound = false;
    m_DoorsSearchAt = 0.0;
    m_PuppetFailed = false;
    m_PuppetRequestStart = -1.0;
    m_PartnerSpawnFailed = false;
    m_SpawnFailure.clear();
    m_SpawnWait = nullptr;
    m_StandInWears.clear();
    ClearRemoteOutfit();
    m_ToldCivilianStandIn = false;
    m_OutfitIdCache.clear(); // kits are the scene's, and their memory is reused
    m_OutgoingEvents.clear();
    m_OutfitIdTold.clear();
    m_RigHiddenSince = -1.0;
    m_PartnerHidden = false;
    m_PartnerOutfitWaitStart = -1.0;
    m_HasCivilianOutfit = false;
    m_CivilianSearchAt = -100.0;
    m_CivilianNoneTold = false;
    m_InScene = false;
    m_GlowColoured = 0;
    m_GlowSettings.Clear();
    m_NpcsById.clear();
    // m_Scene and m_SceneLoading stay: the next scene's LoadScene may already have run.
}

void SdkWorld::UpdatePeerAlerts() {
    // The partner's alert lists stopped coming (they left, or the link dropped): what we raised for
    // them is let down as if their alerts had ended.
    if (!m_RaisedForPeer.empty() && m_Now - m_PeerAlertsAt > 2.0)
        ApplyPeerAlerts({});
}

// Instinct held right now (the game's own input actions: keyboard and mouse, and the controller's
// button, which is also reload).
// A property's name, its type's name and size, read under a guard: properties without a named
// info block (aliases) point their "name" anywhere (the scan read through one and the game went down).
static bool ReadPropertyNames(const SPropertyData* p_Prop, char* p_Name, size_t p_NameSize, char* p_Type, size_t p_TypeSize, uint16_t& p_Size) {
    __try {
        const char* s_Name = p_Prop->GetPropertyInfo()->m_pszPropertyName;
        size_t i = 0;

        for (; s_Name && i + 1 < p_NameSize && s_Name[i]; ++i)
            p_Name[i] = s_Name[i];

        p_Name[i] = 0;
        p_Type[0] = 0;
        p_Size = 0;

        if (const IType* s_Type = p_Prop->m_pPropertyInfo->m_Type ? p_Prop->m_pPropertyInfo->m_Type->GetTypeInfo() : nullptr) {
            p_Size = s_Type->m_nTypeSize;
            size_t k = 0;

            for (; s_Type->pszTypeName && k + 1 < p_TypeSize && s_Type->pszTypeName[k]; ++k)
                p_Type[k] = s_Type->pszTypeName[k];

            p_Type[k] = 0;
        }

        return i > 0;
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static bool ReadFloats(const void* p_At, float* p_Out, int p_Count) {
    __try {
        for (int k = 0; k < p_Count; ++k)
            p_Out[k] = static_cast<const float*>(p_At)[k];

        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

std::string SdkWorld::DescribeGlowProperties() const {
    std::string s_Out;
    std::unordered_set<std::string> s_Seen;
    int s_Lines = 0;

    ForEachSceneEntity([&](uint64_t p_Key, const ZEntityRef& p_Ref, const ScenePlacement&) {
        if (s_Lines >= 300 || !p_Ref.m_pObj)
            return;

        ZEntityType* s_Type = p_Ref->GetType();

        if (!s_Type || !s_Type->m_pPropertyData)
            return;

        for (uint32_t i = 0; i < s_Type->m_pPropertyData->size() && s_Lines < 300; ++i) {
            const SPropertyData& s_Prop = (*s_Type->m_pPropertyData)[i];
            char s_NameBuf[128], s_TypeBuf[96];
            uint16_t s_Size = 0;

            if (!s_Prop.m_pPropertyInfo || !ReadPropertyNames(&s_Prop, s_NameBuf, sizeof(s_NameBuf), s_TypeBuf, sizeof(s_TypeBuf), s_Size))
                continue;

            std::string s_Name = s_NameBuf;
            std::string s_Lower = s_Name;
            std::transform(s_Lower.begin(), s_Lower.end(), s_Lower.begin(), [](char c) { return static_cast<char>(std::tolower(static_cast<unsigned char>(c))); });

            const bool s_Glowy = s_Lower.find("glow") != std::string::npos || s_Lower.find("instinct") != std::string::npos ||
                s_Lower.find("outline") != std::string::npos || s_Lower.find("highlight") != std::string::npos ||
                (s_Lower.find("colo") != std::string::npos && (s_Lower.find("npc") != std::string::npos || s_Lower.find("target") != std::string::npos ||
                    s_Lower.find("enem") != std::string::npos || s_Lower.find("civil") != std::string::npos));

            // Each name once; the per-actor glow selectors (hundreds of them) aren't what we look for.
            if (!s_Glowy || s_Name == "m_eGlowType" || s_Name == "m_eInstinctGlow" || s_Name == "m_bSetGlowTypeWhenChanged" || !s_Seen.insert(s_Name).second)
                continue;

            char s_Line[400];
            std::snprintf(s_Line, sizeof(s_Line), "%016llx %s (%s, %u bytes)", static_cast<unsigned long long>(p_Key), s_Name.c_str(), s_TypeBuf, s_Size);
            s_Out += s_Line;

            // Small values, as floats (colours are 3 or 4 of them), without a getter's side effects.
            float s_F[4];

            if (s_Size && s_Size <= 16 && s_Size % 4 == 0 && !(s_Prop.m_pPropertyInfo->m_Flags & E_HAS_GETTER_SETTER) &&
                ReadFloats(reinterpret_cast<const void*>(reinterpret_cast<uintptr_t>(p_Ref.m_pObj) + s_Prop.m_nPropertyOffset), s_F, s_Size / 4)) {
                s_Out += " =";

                for (int k = 0; k < s_Size / 4; ++k) {
                    std::snprintf(s_Line, sizeof(s_Line), " %.3f", s_F[k]);
                    s_Out += s_Line;
                }
            }

            s_Out += "\n";
            ++s_Lines;
        }
    });

    return s_Out.empty() ? "none found" : s_Out;
}

namespace {
const char* const c_GlowNames[] = { "Allies", "VSOpponent", "Camera", "Civilian", "ContractTarget", "Traversal" };

// Copies a property's bytes under a guard (render settings are plain data, but a stale entity isn't).
bool CopyGuarded(const void* p_From, void* p_To, size_t p_Size) {
    __try {
        std::memcpy(p_To, p_From, p_Size);
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// The property's entry in an entity's type (by name), or null.
const SPropertyData* FindPropertyData(const ZEntityRef& p_Ref, const char* p_Name) {
    const auto* s_Entity = p_Ref.GetEntity();
    const auto* s_Type = s_Entity ? s_Entity->GetType() : nullptr;

    if (!s_Type || !s_Type->m_pPropertyData)
        return nullptr;

    const uint32_t s_Id = Hash::Crc32(p_Name, std::strlen(p_Name));

    for (uint32_t i = 0; i < s_Type->m_pPropertyData->size(); ++i)
        if ((*s_Type->m_pPropertyData)[i].m_nPropertyID == s_Id)
            return &(*s_Type->m_pPropertyData)[i];

    return nullptr;
}

bool TypeOfPropertyGuarded(const SPropertyData* p_Prop, char* p_Name, size_t p_NameSize, uint16_t& p_Size) {
    __try {
        p_Name[0] = 0;
        p_Size = 0;
        const IType* s_Type = p_Prop->m_pPropertyInfo && p_Prop->m_pPropertyInfo->m_Type ? p_Prop->m_pPropertyInfo->m_Type->GetTypeInfo() : nullptr;

        if (!s_Type || !s_Type->pszTypeName)
            return false;

        size_t i = 0;

        for (; i + 1 < p_NameSize && s_Type->pszTypeName[i]; ++i)
            p_Name[i] = s_Type->pszTypeName[i];

        p_Name[i] = 0;
        p_Size = s_Type->m_nTypeSize;
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

std::string TypeOfProperty(const SPropertyData* p_Prop) {
    char s_Name[96];
    uint16_t s_Size = 0;

    if (!p_Prop || !TypeOfPropertyGuarded(p_Prop, s_Name, sizeof(s_Name), s_Size))
        return "?";

    return std::string(s_Name) + "/" + std::to_string(s_Size);
}

bool ClassHasPropertyGuarded(const IClassType* p_Class, const char* p_Property) {
    __try {
        for (uint16_t i = 0; i < p_Class->m_nProperties; ++i) {
            const char* s_Name = p_Class->m_pProperties[i].m_pszPropertyName;

            if (s_Name && std::strcmp(s_Name, p_Property) == 0)
                return true;
        }
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {
    }

    return false;
}

// The classes that declare a property (from the type registry), for the report.
std::string ClassDeclaring(const char* p_Property) {
    if (!Globals::TypeRegistry || !*Globals::TypeRegistry)
        return "?";

    std::string s_Found;

    for (const auto& s_Pair : (*Globals::TypeRegistry)->m_types) {
        const STypeID* s_Id = s_Pair.second;
        const IType* s_Type = s_Id ? s_Id->GetTypeInfo() : nullptr;

        if (!s_Type || !s_Type->IsClass() || !s_Type->pszTypeName)
            continue;

        if (ClassHasPropertyGuarded(reinterpret_cast<const IClassType*>(s_Type), p_Property)) {
            s_Found += s_Found.empty() ? "" : ",";
            s_Found += s_Type->pszTypeName;
        }
    }

    return s_Found.empty() ? "none" : s_Found;
}
}

// Every entity carrying the game's glow colours: the scene's bricks, and every entity the entity
// manager knows by id.
static void ForEachGlowSettings(const SdkWorld& p_World, const std::function<void(uint64_t, const ZEntityRef&)>& p_Do) {
    std::unordered_set<const void*> s_Seen;
    auto s_Check = [&](uint64_t p_Key, const ZEntityRef& p_Ref) {
        if (p_Ref.m_pObj && FindPropertyData(p_Ref, "m_GlowAlliesColor") && s_Seen.insert(p_Ref.m_pObj).second)
            p_Do(p_Key, p_Ref);
    };

    p_World.ForEachSceneEntity([&](uint64_t p_Key, const ZEntityRef& p_Ref, const SdkWorld::ScenePlacement&) {
        s_Check(p_Key, p_Ref);
    });

    if (Globals::EntityManager) {
        for (const auto& s_Pair : Globals::EntityManager->m_Entities)
            s_Check(s_Pair.first, s_Pair.second);
    }
}

std::string SdkWorld::DescribeGlowSettings() const {
    std::string s_Out = "declared by " + ClassDeclaring("m_GlowAlliesColor") + ";";
    int s_Count = 0;

    ForEachGlowSettings(*this, [&](uint64_t p_Key, const ZEntityRef& p_Ref) {
        if (++s_Count > 6)
            return;

        char s_Line[256];
        std::snprintf(s_Line, sizeof(s_Line), " [%016llx]", static_cast<unsigned long long>(p_Key));
        s_Out += s_Line;

        for (const char* s_Glow : c_GlowNames) {
            for (const char* s_Part : { "Color", "OutlineColor" }) {
                const std::string s_Name = std::string("m_Glow") + s_Glow + s_Part;
                const SPropertyData* s_Prop = FindPropertyData(p_Ref, s_Name.c_str());

                if (!s_Prop)
                    continue;

                float s_F[4] {};
                const bool s_Read = CopyGuarded(reinterpret_cast<const uint8_t*>(p_Ref.m_pObj) + s_Prop->m_nPropertyOffset, s_F, sizeof(s_F));
                std::snprintf(s_Line, sizeof(s_Line), " %s%s=%s(%.2f %.2f %.2f %.2f)%s", s_Glow, s_Part[0] == 'O' ? "Out" : "",
                    TypeOfProperty(s_Prop).c_str(), s_F[0], s_F[1], s_F[2], s_F[3], s_Read ? "" : "!");
                s_Out += s_Line;
            }

            const std::string s_Width = std::string("m_fGlow") + s_Glow + "OutlineWidth";

            if (const SPropertyData* s_Prop = FindPropertyData(p_Ref, s_Width.c_str())) {
                float s_W = 0;
                CopyGuarded(reinterpret_cast<const uint8_t*>(p_Ref.m_pObj) + s_Prop->m_nPropertyOffset, &s_W, 4);
                std::snprintf(s_Line, sizeof(s_Line), " w=%.2f", s_W);
                s_Out += s_Line;
            }
        }
    });

    // The fade distances (near, far) and vignettes of the partner's type and the targets'.
    ForEachGlowSettings(*this, [&](uint64_t, const ZEntityRef& p_Ref) {
        for (const char* s_Name : { "m_vGlowAlliesFadeNearFar", "m_vGlowContractFadeNearFar", "m_vGlowAlliesVignetteRadii", "m_vGlowContractVignetteRadii" }) {
            if (const SPropertyData* s_Prop = FindPropertyData(p_Ref, s_Name)) {
                float s_F[2] {};
                CopyGuarded(reinterpret_cast<const uint8_t*>(p_Ref.m_pObj) + s_Prop->m_nPropertyOffset, s_F, sizeof(s_F));
                char s_Line[160];
                std::snprintf(s_Line, sizeof(s_Line), " %s=%s(%.1f %.1f)", s_Name + 7, TypeOfProperty(s_Prop).c_str(), s_F[0], s_F[1]);
                s_Out += s_Line;
            }
        }
    });

    s_Out += " total " + std::to_string(s_Count) + "; remembered " + std::to_string(m_GlowSettings.Entries().size()) + " of " +
        std::to_string(m_GlowSettings.Parts()) + " scene parts" + (m_GlowSettings.ManagerCheckable() ? "" : ", entity list not looked up");
    return s_Out;
}

// The allies type of one render settings entity made the partner colour, seen as far as the
// targets. True if anything was set.
static bool RecolourAllies(const ZEntityRef& p_Ref, const float (&p_Colour)[3]) {
    const float r = p_Colour[0], g = p_Colour[1], b = p_Colour[2];
    ZEntityRef s_Ref = p_Ref;
    bool s_Any = false;

    // Fill and outline, awake and unconscious (a knocked-out partner glows the same).
    for (const char* s_Name : { "m_GlowAlliesColor", "m_GlowAlliesOutlineColor", "m_GlowAlliesUnconsciousColor", "m_GlowAlliesUnconsciousOutlineColor" }) {
        const SPropertyData* s_Prop = FindPropertyData(p_Ref, s_Name);

        if (!s_Prop)
            continue;

        const std::string s_TypeName = TypeOfProperty(s_Prop);
        const bool s_Outline = std::strstr(s_Name, "Outline") != nullptr;
        // The fill is the soft body colour, the outline the bright rim (as the game's targets).
        // The game's own fills are faint (alpha 0.2 to 0.4), the outlines solid: the same here.
        const float k = s_Outline ? 1.0f : 0.8f;
        const float s_Alpha = s_Outline ? 1.0f : 0.3f;

        if (s_TypeName.rfind("SColorRGBA", 0) == 0)
            s_Any |= s_Ref.SetProperty(Hash::Crc32(s_Name, std::strlen(s_Name)), SColorRGBA { r * k, g * k, b * k, s_Alpha });
        else if (s_TypeName.rfind("SColorRGB", 0) == 0)
            s_Any |= s_Ref.SetProperty(Hash::Crc32(s_Name, std::strlen(s_Name)), SColorRGB { r * k, g * k, b * k });
    }

    // Seen as far, and through as much, as the game's targets: their fade distances, screen-edge
    // vignette, fade speed and outline width (the allies type's own fade it out at range).
    static constexpr const char* c_Copy[][2] = {
        { "m_vGlowContractFadeNearFar", "m_vGlowAlliesFadeNearFar" },
        { "m_vGlowContractVignetteRadii", "m_vGlowAlliesVignetteRadii" },
        { "m_nGlowContractFadeSpeed", "m_nGlowAlliesFadeSpeed" },
        { "m_fGlowContractTargetOutlineWidth", "m_fGlowAlliesOutlineWidth" },
    };

    for (const auto& s_Pair : c_Copy) {
        const SPropertyData* s_From = FindPropertyData(p_Ref, s_Pair[0]);
        const SPropertyData* s_To = FindPropertyData(p_Ref, s_Pair[1]);

        if (!s_From || !s_To || s_From->m_nPropertyOffset == s_To->m_nPropertyOffset)
            continue;

        const std::string s_Type = TypeOfProperty(s_From);
        const size_t s_Slash = s_Type.rfind('/');
        const size_t s_Size = s_Slash == std::string::npos ? 0 : static_cast<size_t>(std::atoi(s_Type.c_str() + s_Slash + 1));

        if (s_Type == "?" || s_Type != TypeOfProperty(s_To) || s_Size == 0 || s_Size > 16 ||
            (s_From->GetPropertyInfo() && (s_From->GetPropertyInfo()->m_propertyInfo.m_Flags & EPropertyInfoFlags::E_HAS_GETTER_SETTER)) ||
            (s_To->GetPropertyInfo() && (s_To->GetPropertyInfo()->m_propertyInfo.m_Flags & EPropertyInfoFlags::E_HAS_GETTER_SETTER)))
            continue;

        uint8_t* s_Base = reinterpret_cast<uint8_t*>(p_Ref.m_pObj);
        uint8_t s_Bytes[16];

        if (CopyGuarded(s_Base + s_From->m_nPropertyOffset, s_Bytes, s_Size))
            s_Any |= CopyGuarded(s_Bytes, s_Base + s_To->m_nPropertyOffset, s_Size);
    }

    return s_Any;
}

static ZEntityRef EntityAt(const void* p_Entity) {
    return ZEntityRef(static_cast<ZEntityType**>(const_cast<void*>(p_Entity)));
}

// The entity manager's list has this entity under this id (it leaves the list when deleted).
static bool ListedByManager(uint64_t p_Id, const void* p_Entity) {
    if (!Globals::EntityManager)
        return false;

    const auto& s_Entities = Globals::EntityManager->m_Entities;
    const auto s_It = s_Entities.find(p_Id);
    return s_It != s_Entities.end() && s_It->second.m_pObj == p_Entity;
}

void SdkWorld::SearchGlowSettings(const GlowSettings::Plan& p_Plan) {
    // Whether an entity carries the colours is a search of its type's properties: asked once per
    // type (the entities of one template share theirs), not once per entity.
    static const uint32_t s_ColourId = Hash::Crc32("m_GlowAlliesColor", std::strlen("m_GlowAlliesColor"));
    GlowSettings::TypeMemo s_Types;
    const auto s_Carries = [&](const ZEntityRef& p_Ref) {
        const ZEntityImpl* s_Entity = p_Ref.GetEntity();
        const ZEntityType* s_Type = s_Entity ? s_Entity->GetType() : nullptr;
        return s_Types.Carries(s_Type, [&] { return s_Type->FindProperty(s_ColourId) != nullptr; });
    };

    for (const GlowSettings::Part& s_Part : p_Plan.search) {
        ForEachEntityInPart(EntityAt(s_Part.entity), s_Part.key, [&](uint64_t p_Key, const ZEntityRef& p_Ref, const ScenePlacement&) {
            if (p_Ref.m_pObj && s_Carries(p_Ref))
                m_GlowSettings.Add({ p_Ref.m_pObj, p_Key, s_Part, false });
        });
    }

    if (!p_Plan.searchManager || !Globals::EntityManager)
        return;

    for (const auto& s_Pair : Globals::EntityManager->m_Entities) {
        if (!s_Pair.second.m_pObj || !s_Carries(s_Pair.second) || !m_GlowSettings.Add({ s_Pair.second.m_pObj, s_Pair.first, {}, true }))
            continue;

        // Looked up by its id before each use (RecolourGlowSettings): only if the list finds its own.
        if (m_GlowSettings.ManagerCheckable() && !ListedByManager(s_Pair.first, s_Pair.second.m_pObj)) {
            m_GlowSettings.ManagerUncheckable();
            BlackBox::Note("glow", "render settings %016llx not found by id in the entity manager's list: listed again before each recolour",
                static_cast<unsigned long long>(s_Pair.first));
        }
    }
}

int SdkWorld::RecolourGlowSettings() {
    int s_Changed = 0;
    std::vector<const void*> s_Gone;

    for (const GlowSettings::Found& s_Found : m_GlowSettings.Entries()) {
        // One from a scene part lives as long as its part is loaded (GlowSettings::Cache::Update
        // drops it with its part). One from the entity manager's list is used only while it is
        // listed there under its id; when it can't be looked up, it was found again just now.
        if (s_Found.fromManager && m_GlowSettings.ManagerCheckable() && !ListedByManager(s_Found.id, s_Found.entity)) {
            s_Gone.push_back(s_Found.entity);
            continue;
        }

        s_Changed += RecolourAllies(EntityAt(s_Found.entity), m_GlowColour);
    }

    for (const void* s_Entity : s_Gone)
        m_GlowSettings.Drop(s_Entity);

    return s_Changed;
}

int SdkWorld::ApplyPartnerGlowColour() {
    // Test channel: the whole scene searched again, then recoloured. Through the same check as
    // every frame's, so what went with a part unloaded since the last one is forgotten first.
    m_GlowSettings.SearchAll();
    CheckGlowSettings();
    return m_GlowColoured;
}

void SdkWorld::UpdateGlowSettings() {
    if (m_InScene && m_GlowSettings.Due(m_Now))
        CheckGlowSettings();
}

void SdkWorld::CheckGlowSettings() {
    // A few pointers compared once a second; searches only when the scene starts or a part loads.
    // The only way to the entries: Update forgets the unloaded parts' before they are used.
    std::vector<GlowSettings::Part> s_Loaded;
    ForEachScenePart([&](const ZEntityRef& p_Part, uint64_t p_Key) { s_Loaded.push_back({ p_Part.m_pObj, p_Key }); });
    const auto s_ManagerSize = Globals::EntityManager ? std::optional(Globals::EntityManager->m_Entities.size()) : std::nullopt;
    const GlowSettings::Plan s_Plan = m_GlowSettings.Update(m_Now, s_Loaded, s_ManagerSize);

    if (s_Plan.Searches()) {
        LARGE_INTEGER s_Start, s_End, s_Freq;
        const size_t s_Before = m_GlowSettings.Entries().size();
        QueryPerformanceCounter(&s_Start);
        SearchGlowSettings(s_Plan);
        QueryPerformanceCounter(&s_End);
        QueryPerformanceFrequency(&s_Freq);
        const double s_Ms = static_cast<double>(s_End.QuadPart - s_Start.QuadPart) * 1000.0 / static_cast<double>(s_Freq.QuadPart);
        CoopLog::Fmt(coop::LogLevel::Debug, "partner", "instinct colours: searched %zu of %zu scene parts%s in %.1f ms (%zu parts gone): %zu render settings, %zu new",
            s_Plan.search.size(), s_Loaded.size(), s_Plan.searchManager ? " and the entity list" : "", s_Ms, s_Plan.removed,
            m_GlowSettings.Entries().size(), m_GlowSettings.Entries().size() - s_Before);
    }

    if (!s_Plan.apply)
        return;

    const int s_Count = RecolourGlowSettings();

    if (s_Count != m_GlowColoured && m_Trace)
        m_Trace("instinct colours: " + std::to_string(s_Count) + " render settings recoloured");

    m_GlowColoured = s_Count;
}


std::string SdkWorld::DumpStandInPose() const {
    std::vector<PoseHook::Bone> s_Pose;
    float s_Rows[4][3];

    if (!PoseHook::TargetWorldPose(s_Pose, s_Rows))
        return "no pose";

    const std::vector<int32_t>& s_Parents = m_RigParents.empty() ? m_SilhouetteParents : m_RigParents;
    std::string s_Out;
    char s_Line[256];

    for (int r = 0; r < 4; ++r) {
        std::snprintf(s_Line, sizeof(s_Line), "W %.4f %.4f %.4f|", s_Rows[r][0], s_Rows[r][1], s_Rows[r][2]);
        s_Out += s_Line;
    }

    for (size_t i = 0; i < s_Pose.size(); ++i) {
        const auto& b = s_Pose[i];
        std::snprintf(s_Line, sizeof(s_Line), "B %zu %d %.5f %.5f %.5f %.5f %.5f %.5f %.5f %.5f|", i, i < s_Parents.size() ? s_Parents[i] : -9,
            b.rot[0], b.rot[1], b.rot[2], b.rot[3], b.pos[0], b.pos[1], b.pos[2], b.pos[3]);
        s_Out += s_Line;
    }

    return s_Out;
}

bool SdkWorld::InstinctHeld() const {
    static ZInputAction s_Kbm("eIAKBMInstinct");
    static ZInputAction s_Pad("eIAGCReloadInstinct_Hold");

    if (!Functions::ZInputAction_Digital->Exists())
        return false;

    const bool s_Down = Functions::ZInputAction_Digital->Call(&s_Kbm, -1) || Functions::ZInputAction_Digital->Call(&s_Pad, -1);

    if (!m_InstinctToggle)
        return s_Down;

    if (s_Down && !m_InstinctWasDown)
        m_InstinctOn = !m_InstinctOn;

    m_InstinctWasDown = s_Down;
    return m_InstinctOn;
}

void SdkWorld::UpdatePartnerGlow(bool p_Show) {
    if (m_Trace && m_SilhouetteWhy != m_SilhouetteTold) {
        m_SilhouetteTold = m_SilhouetteWhy;
        m_Trace("partner silhouette: " + m_SilhouetteWhy);
    }

    // The game's own Instinct colours: the allies type made the partner colour in the render
    // settings found when the scene starts, and in those of scene parts that stream in later.
    UpdateGlowSettings();

    if (!m_PartnerActor || m_PartnerHidden)
        return;

    // Only while our Instinct is on, as the game shows its targets; nothing otherwise.
    const int s_Want = p_Show && PartnerGlow() > 0 && InstinctHeld() ? PartnerGlow() : 0;
    const bool s_Same = s_Want == m_PartnerGlowSet && m_PartnerGlowOn == m_PartnerActor;

    // Set again every second while on (the game resets an actor's glow when its state changes).
    if (s_Same && (s_Want == 0 || m_Now - m_PartnerGlowAt < 1.0))
        return;

    m_PartnerGlowAt = m_Now;
    m_PartnerGlowOn = m_PartnerActor;
    m_PartnerGlowSet = s_Want;
    m_PartnerActor->m_rCharacter.m_entityRef.SignalInputPin(static_cast<uint32_t>(ZHMPin::SetGlowType),
        ZObjectRef::From(static_cast<ERenderGlowTypes>(std::clamp(s_Want, 0, 29))));
}

bool SdkWorld::UpdateSceneState() {
    if (!m_SceneLoading || m_InScene)
        return false;

    if (!Globals::Hitman5Module->m_pEntitySceneContext->m_pScene || !*Globals::ApplicationEngineWin32 ||
        !(*Globals::ApplicationEngineWin32)->m_bSceneLoaded)
        return false;

    auto s_Player = SDK()->GetLocalPlayer();

    if (!s_Player || !s_Player.m_entityRef.QueryInterface<ZSpatialEntity>())
        return false;

    m_InScene = true;
    m_SceneReadyAt = m_Now;
    LoadItemRepository();

    return true;
}

bool SdkWorld::GetLocalAvatar(coop::Transform& p_Out) const {
    if (!m_InScene)
        return false;

    auto s_Player = SDK()->GetLocalPlayer();

    if (!s_Player)
        return false;

    const auto* s_Spatial = s_Player.m_entityRef.QueryInterface<ZSpatialEntity>();

    if (!s_Spatial)
        return false;

    p_Out = ToTransform(s_Spatial->GetObjectToWorldMatrix());
    return true;
}

namespace {
std::string RepositoryIdText(const ZRepositoryID& p_Id) {
    const ZString s_Str = p_Id.ToString();
    std::string s_Text(s_Str.c_str(), s_Str.size());
    return s_Text.empty() || s_Text == "00000000-0000-0000-0000-000000000000" ? std::string() : s_Text;
}
}

// The kit's repository id: from the game's outfit repository, else the kit's own id, else its
// parent's. Players saw no partner at all, on both PCs, with nothing in either log: an outfit that
// couldn't be named was never sent, and the stand-in waited for it for good.
std::string SdkWorld::OutfitKitToRepositoryId(ZGlobalOutfitKit* p_Kit) const {
    if (const auto s_It = m_OutfitIdCache.find(p_Kit); s_It != m_OutfitIdCache.end())
        return s_It->second;

    std::string s_Id;

    for (const auto& s_Pair : Globals::ContentKitManager->m_repositoryGlobalOutfitKits) {
        if (s_Pair.second.m_pInterfaceRef == p_Kit) {
            s_Id = RepositoryIdText(s_Pair.first);
            break;
        }
    }

    const char* s_From = "repository";

    if (s_Id.empty() && p_Kit) {
        s_Id = RepositoryIdText(p_Kit->m_sId);
        s_From = "the kit's own id";
    }

    if (s_Id.empty() && p_Kit && p_Kit->m_pParentOutfit.m_pInterfaceRef) {
        s_Id = RepositoryIdText(p_Kit->m_pParentOutfit.m_pInterfaceRef->m_sId);
        s_From = "its parent kit";
    }

    if (m_Trace && (s_Id.empty() || std::string(s_From) != "repository") && m_OutfitIdTold.insert(p_Kit).second)
        m_Trace("outfit: " + std::string(p_Kit && p_Kit->m_sTitle.size() ? p_Kit->m_sTitle.c_str() : "a kit") +
            (s_Id.empty() ? " can't be named" : " named by " + std::string(s_From) + ": " + s_Id));

    // Not kept when not found: it may be known a moment later.
    if (!s_Id.empty())
        m_OutfitIdCache[p_Kit] = s_Id;

    return s_Id;
}

bool SdkWorld::GetLocalOutfit(coop::OutfitDesc& p_Out) const {
    if (!m_InScene || m_OutfitUnknownTest)
        return false;

    auto s_Player = SDK()->GetLocalPlayer();

    if (!s_Player || !s_Player.m_pInterfaceRef)
        return false;

    ZHitman5* s_Hitman = s_Player.m_pInterfaceRef;
    ZGlobalOutfitKit* s_Kit = s_Hitman->m_rOutfitKit.m_pInterfaceRef;

    if (s_Kit) {
        p_Out.repositoryId = OutfitKitToRepositoryId(s_Kit);
        p_Out.charset = s_Hitman->m_nOutfitCharset;
        p_Out.variation = s_Hitman->m_nOutfitVariation;

        if (!p_Out.repositoryId.empty() && p_Out.charset >= 0 && p_Out.variation >= 0)
            return true;
    }

    p_Out = { RepositoryIdText(s_Hitman->m_InitialOutfitId), 0, 0 };
    return !p_Out.repositoryId.empty();
}

ZTemplateEntityFactory* SdkWorld::PartnerTemplate(bool& p_Failed) {
    // The same generic NPC template the SDK's Assets mod uses to spawn actors. Missions with NPCs
    // already have it loaded; scenes without any (like the first-time ICA Facility intro) don't,
    // so it is requested the way the SDK's Player and Outfits mods load theirs.
    constexpr auto s_TemplateId = ResId<"[assembly:/templates/gameplay/ai2/actors.template?/npcactor.entitytemplate].pc_entitytype">;

    if (!m_PartnerTemplateRequested) {
        m_PartnerTemplateRequested = true;
        m_PartnerTemplateRequestTime = m_Now;
        Globals::ResourceManager->LoadResource(m_PartnerTemplate, s_TemplateId);
    }

    if (m_PartnerTemplate.m_nResourceIndex.val < 0) {
        p_Failed = true;
        return nullptr;
    }

    const auto s_Status = m_PartnerTemplate.GetResourceInfo().status;

    if (s_Status == RESOURCE_STATUS_VALID && m_PartnerTemplate)
        return m_PartnerTemplate.GetResource();

    if (s_Status == RESOURCE_STATUS_FAILED || m_Now - m_PartnerTemplateRequestTime > 20.0)
        p_Failed = true;

    return nullptr;
}

namespace {
// The partner's stand-in is an NPC to the game, and like any NPC it saw our crimes, panicked,
// counted as a witness and blew our disguise. These two engine entities stop that: an AI modifier
// making it deaf and blind to everything (and unkillable), and a perceptibility switch so other
// NPCs don't perceive it either. Both are pointed at the stand-in after it spawns.
constexpr const char* c_PartnerAiJson = "{\"tempHash\":\"00C0FFEE4A0D0001\",\"tbluHash\":\"00C0FFEE4A0D0002\",\"rootEntity\":\"feedc00f00000001\",\"entities\":{\"feedc00f00000001\":{\"parent\":null,\"name\":\"HitmanCoopPartnerAi\",\"factory\":\"[modules:/zaimodifieractor.class].pc_entitytype\",\"blueprint\":\"[modules:/zaimodifieractor.class].pc_entityblueprint\",\"properties\":{\"m_nScope\":{\"type\":\"EAIModifierScope\",\"value\":\"AIMS_Override\"},\"m_bIgnoreLowNoise\":{\"type\":\"bool\",\"value\":true},\"m_bIgnoreSillyHitman\":{\"type\":\"bool\",\"value\":true},\"m_bIgnoreAnnoyingHitman\":{\"type\":\"bool\",\"value\":true},\"m_bIgnoreDistractions\":{\"type\":\"bool\",\"value\":true},\"m_bIgnoreAccidents\":{\"type\":\"bool\",\"value\":true},\"m_bIgnoreDeadBodies\":{\"type\":\"bool\",\"value\":true},\"m_bDisableDeadBodySensor\":{\"type\":\"bool\",\"value\":true},\"m_bIgnoreWeapons\":{\"type\":\"bool\",\"value\":true},\"m_bIgnoreTrespassing\":{\"type\":\"bool\",\"value\":true},\"m_bIgnoreLockdown\":{\"type\":\"bool\",\"value\":true},\"m_bDisableHelpCivilian\":{\"type\":\"bool\",\"value\":true},\"m_bNeverSpectate\":{\"type\":\"bool\",\"value\":true},\"m_bDeafAndBlind\":{\"type\":\"bool\",\"value\":true},\"m_bBlockDeadlyThrow\":{\"type\":\"bool\",\"value\":true},\"m_bBlockMelee\":{\"type\":\"bool\",\"value\":true},\"m_bBlockDeath\":{\"type\":\"bool\",\"value\":true},\"m_bSuppressSocialGreeting\":{\"type\":\"bool\",\"value\":true}}}},\"propertyOverrides\":[],\"overrideDeletes\":[],\"pinConnectionOverrides\":[],\"pinConnectionOverrideDeletes\":[],\"externalScenes\":[],\"subType\":\"template\",\"quickEntityVersion\":3.1,\"extraFactoryDependencies\":[],\"extraBlueprintDependencies\":[],\"comments\":[]}";
constexpr const char* c_PartnerUnseenJson = "{\"tempHash\":\"00C0FFEE4A0D0003\",\"tbluHash\":\"00C0FFEE4A0D0004\",\"rootEntity\":\"feedc00f00000002\",\"entities\":{\"feedc00f00000002\":{\"parent\":null,\"name\":\"HitmanCoopPartnerUnseen\",\"factory\":\"[modules:/zactoraiperceptibilitydisable.class].pc_entitytype\",\"blueprint\":\"[modules:/zactoraiperceptibilitydisable.class].pc_entityblueprint\",\"properties\":{\"m_rEnableCondition\":{\"type\":\"SEntityTemplateReference\",\"value\":\"feedc00f00000003\"}}},\"feedc00f00000003\":{\"parent\":\"feedc00f00000002\",\"name\":\"Always\",\"factory\":\"[modules:/zvaluebool.class].pc_entitytype\",\"blueprint\":\"[modules:/zvaluebool.class].pc_entityblueprint\",\"properties\":{\"m_bValue\":{\"type\":\"bool\",\"value\":true}}}},\"propertyOverrides\":[],\"overrideDeletes\":[],\"pinConnectionOverrides\":[],\"pinConnectionOverrideDeletes\":[],\"externalScenes\":[],\"subType\":\"template\",\"quickEntityVersion\":3.1,\"extraFactoryDependencies\":[],\"extraBlueprintDependencies\":[],\"comments\":[]}";

}

ZEntityRef SdkWorld::SpawnQn(const char* p_Json, const char* p_Name, ZEntityRef p_Parent, std::optional<QnFactories>& p_Keep,
    FactoryLifetime::Ledger& p_Built) {
    if (!p_Keep) {
        auto& s_Resources = p_Keep.emplace();
        if (!SDK()->LoadQnEntity(ZString(std::string_view(p_Json)), s_Resources.blueprint, s_Resources.factory) ||
            !s_Resources.blueprint || !s_Resources.factory) {
            p_Keep.reset();
            return {};
        }
    }

    ZEntityRef s_Entity;
    Functions::ZEntityManager_NewEntity->Call(Globals::EntityManager, s_Entity, ZString(std::string_view(p_Name)), p_Keep->factory, p_Parent, {}, -1);

    if (s_Entity)
        p_Built.Built();

    return s_Entity;
}

void SdkWorld::DeleteHelper(ZEntityRef& p_Helper, FactoryLifetime::Ledger& p_Built) {
    if (p_Helper) {
        Functions::ZEntityManager_DeleteEntity->Call(Globals::EntityManager, p_Helper, {});
        p_Built.Deleted();
    }

    p_Helper = {};
}

namespace {
}

void SdkWorld::GuardPartnerAi(bool p_Unseen) {
    const auto s_Scene = Globals::Hitman5Module->m_pEntitySceneContext->m_pScene;

    if (!m_Partner || !s_Scene)
        return;

    std::string s_Done;

    // Pointed at the stand-in through the engine's property setter, so its change handlers run.
    // (Writing the field directly crashed the game a few seconds later.)
    if (!m_PartnerAi) {
        if (ZEntityRef s_Ai = SpawnQn(c_PartnerAiJson, "HitmanCoopPartnerAi", s_Scene.m_entityRef, m_AiFactories, m_AiBuilt)) {
            if (s_Ai.SetProperty("m_pActor", TEntityRef<IActor>(m_Partner))) {
                s_Ai.GetEntity()->Activate(0);
                // As IOI's own templates do it (a role's OnGetIActor into SetIActor, then Set): the
                // property alone left the modifier without its actor, and the stand-in still noticed
                // a knock-out beside it at once (0.6.0 test).
                const TEntityRef<IActor> s_Actor(m_Partner);
                STypeID* s_Type = (*Globals::TypeRegistry)->GetTypeID(ZString("TEntityRef<IActor>"));

                if (s_Type && s_Type->GetTypeInfo() && s_Type->GetTypeInfo()->m_nTypeSize == sizeof(s_Actor)) {
                    ZObjectRef s_Value;
                    s_Value.Assign(s_Type, const_cast<TEntityRef<IActor>*>(&s_Actor));
                    s_Ai.SignalInputPin(ZString("SetIActor"), s_Value);
                    s_Done += " (actor passed)";
                }

                s_Ai.SignalInputPin(ZString("Set"));
                m_PartnerAi = s_Ai;
                s_Done += " deaf-and-blind";
            }
            else {
                DeleteHelper(s_Ai, m_AiBuilt);
                s_Done += " (deaf-and-blind: m_pActor not set)";
            }
        }
    }

    if (p_Unseen && !m_PartnerUnseen) {
        if (ZEntityRef s_Unseen = SpawnQn(c_PartnerUnseenJson, "HitmanCoopPartnerUnseen", s_Scene.m_entityRef, m_UnseenFactories, m_UnseenBuilt)) {
            if (s_Unseen.SetProperty("m_rActor", TEntityRef<ZActor>(m_Partner))) {
                s_Unseen.GetEntity()->Activate(0);
                m_PartnerUnseen = s_Unseen;
                s_Done += " unseen";
            }
            else {
                DeleteHelper(s_Unseen, m_UnseenBuilt);
                s_Done += " (unseen: m_rActor not set)";
            }
        }
    }

    Logger::Info("[HitmanCoop] Partner stand-in AI guards:{}", s_Done.empty() ? " none (could not be created)" : s_Done);

    if (m_Trace)
        m_Trace("partner: AI guards:" + (s_Done.empty() ? std::string(" none") : s_Done));
}

// Logged once it takes 10 s, and told once at 20 s: a player saw no partner at all, with nothing
// saying why.
SdkWorld::Spawn SdkWorld::WaitFor(const char* p_What) {
    if (m_SpawnWait != p_What) {
        m_SpawnWait = p_What;
        m_SpawnWaitSince = m_Now;
        m_SpawnWaitTold = 0;
    }

    if (m_SpawnWaitTold == 0 && m_Now - m_SpawnWaitSince > 10.0) {
        m_SpawnWaitTold = 1;
        Logger::Warn("[HitmanCoop] Partner stand-in still waiting after 10 s: {}.", p_What);

        if (m_Trace)
            m_Trace(std::string("partner: still waiting after 10 s for ") + p_What);
    }

    if (m_SpawnWaitTold == 1 && m_Now - m_SpawnWaitSince > 20.0) {
        m_SpawnWaitTold = 2;
        Notify(std::string("Your partner appears as soon as the mission is ready (waiting for ") + p_What + ").");
    }

    return Spawn::Waiting;
}

SdkWorld::Spawn SdkWorld::SpawnPartner(const coop::Transform& p_Xf) {
    // A stand-in the mod couldn't delete inside the game's scene clear is never spawned
    // (StandInRetire.h): kept through a clear, it crashed the next load of its mission.
    if (const std::string s_Blocker = StandInRetire::SpawnBlocker(SceneClearHook::Installed(), CanDeleteEntities()); !s_Blocker.empty()) {
        Logger::Error("[HitmanCoop] The partner stand-in is not spawned: {}.", s_Blocker);
        CoopLog::Fmt(coop::LogLevel::Error, "lifetime", "no stand-in: %s", s_Blocker.c_str());
        NotifyAs(ToastKind::Warning, "Your partner can't be shown on this game version. Co-op still works: follow their marker and radar dot.");
        m_SpawnFailure = s_Blocker;
        return Spawn::Failed;
    }

    const auto s_Scene = Globals::Hitman5Module->m_pEntitySceneContext->m_pScene;

    if (!s_Scene)
        return WaitFor("the mission's scene");

    // The actor needs its outfit before it is activated, or it has no body to draw (this is the
    // order the SDK's Assets mod uses). The partner's outfit arrives right after joining; if it
    // hasn't, wear our own for now.
    if (!m_HasPartnerOutfit) {
        if (m_PartnerOutfitWaitStart < 0.0)
            m_PartnerOutfitWaitStart = m_Now;

        if (m_Now - m_PartnerOutfitWaitStart < 3.0)
            return WaitFor("your partner's outfit");
    }

    coop::OutfitDesc s_Outfit = m_PartnerOutfit;

    // Neither theirs nor ours known: an NPC outfit of the mission (see StandInOutfit) rather than
    // no partner at all.
    if (!m_HasPartnerOutfit && !GetLocalOutfit(s_Outfit))
        s_Outfit = {};

    const coop::OutfitDesc s_Wear = StandInOutfit(s_Outfit);

    if (s_Wear.repositoryId.empty() || !FindOutfitKit(s_Wear.repositoryId))
        return WaitFor("an outfit to dress the stand-in in (neither your partner's nor yours is known)");

    // An NPC in one of 47's suits crashes the game when it sees a kill: rather no stand-in yet
    // (a scene without NPCs, like an intro) than that. StandInOutfit looks again next frame.
    if (const auto* s_Kit = FindOutfitKit(s_Wear.repositoryId); s_Kit && s_Kit->m_pInterfaceRef &&
        s_Kit->m_pInterfaceRef->m_bIsHitmanSuit && !m_HeroSuitStandIn)
        return WaitFor("an NPC outfit to dress the stand-in in (your partner wears one of 47's suits)");

    bool s_TemplateFailed = false;
    ZTemplateEntityFactory* s_Template = PartnerTemplate(s_TemplateFailed);

    if (!s_Template) {
        if (!s_TemplateFailed)
            return WaitFor("the game's NPC template to load");

        Logger::Error("[HitmanCoop] The NPC actor template could not be loaded; cannot show partner.");
        NotifyAs(ToastKind::Warning, "Your partner can't be shown in this mission. Co-op still works: follow their marker and radar dot.");
        m_SpawnFailure = "the game's NPC template could not be loaded";
        return Spawn::Failed;
    }

    ZEntityRef s_Entity;
    SExternalReferences s_ExternalRefs;

    Functions::ZEntityManager_NewEntity->Call(
        Globals::EntityManager, s_Entity, "HitmanCoopPartner", m_PartnerTemplate, s_Scene.m_entityRef, s_ExternalRefs, -1
    );

    if (!s_Entity) {
        Logger::Error("[HitmanCoop] Could not spawn the partner actor.");
        NotifyAs(ToastKind::Warning, "Your partner can't be shown in this mission. Co-op still works: follow their marker and radar dot.");
        m_SpawnFailure = "the game refused to spawn it";
        return Spawn::Failed;
    }

    auto* s_Actor = s_Entity.QueryInterface<ZActor>();

    if (!s_Actor) {
        Logger::Error("[HitmanCoop] The partner actor spawned without an actor interface.");
        NotifyAs(ToastKind::Warning, "Your partner can't be shown in this mission. Co-op still works: follow their marker and radar dot.");
        m_SpawnFailure = "it spawned without an actor";
        return Spawn::Failed;
    }

    s_Actor->m_sActorName = ZString(m_PartnerName);
    s_Actor->m_bStartEnabled = true;
    s_Actor->m_nOutfitCharset = s_Wear.charset;
    s_Actor->m_nOutfitVariation = s_Wear.variation;
    s_Actor->m_OutfitRepositoryID = ZRepositoryID(ZString(s_Wear.repositoryId));
    s_Actor->m_eRequiredVoiceVariation = EActorVoiceVariation::eAVV_Undefined;
    s_Actor->m_bDisableBumpAnimations = true; // brushed past, it doesn't stagger
    s_Actor->m_bWeaponUnholstered = false;
    s_Actor->m_bBlockDisguisePickup = true; // its clothes can't be taken

    if (m_Brainless & 1)
        s_Actor->m_pCompiledBehaviorTree.m_nResourceIndex.val = -1;

    if (m_Brainless & 2)
        s_Actor->m_DomainConfig = {};

    s_Actor->Activate(0);

    s_Entity.SetProperty("m_eRoomBehaviour", ZSpatialEntity::ERoomBehaviour::ROOM_DYNAMIC);

    if (auto* s_Spatial = s_Entity.QueryInterface<ZSpatialEntity>())
        ActorMotion::Place(s_Spatial, s_Actor, ToMatrix(p_Xf));

    m_Partner = s_Entity;
    m_PartnerActor = s_Actor;
    CrashGuards::SetActor(s_Actor);
    CrashGuards::SetKnowledge(s_Actor->m_pKnowledge);

    if (ActorLifecycle::Installed()) {
        char s_Label[48];
        std::snprintf(s_Label, sizeof(s_Label), "stand-in %p", static_cast<void*>(s_Actor));
        ActorLifecycle::Watch(s_Actor, s_Label);
    }

    ResetPartnerRig(0.5);
    m_RigHidden = false; // spawned visible; hidden on its first pose until matched
    m_RigBody = m_RigAnimator = nullptr;
    m_RigHiddenSince = -1.0;
    m_SkeletonRematches = 0;
    m_SpawnWait = nullptr;
    m_StandInWears = s_Wear.repositoryId;
    m_StandInShownLogged = false;

    if (m_GuardOnSpawn)
        GuardPartnerAi(true);
    Logger::Info("[HitmanCoop] Spawned partner stand-in (outfit {}, partner's {}).", s_Wear.repositoryId,
        m_HasPartnerOutfit ? s_Outfit.repositoryId : std::string("not here yet"));

    if (m_Trace) {
        char s_Text[128];
        m_StandInChangedAt = m_Now;
        std::snprintf(s_Text, sizeof(s_Text), "partner: spawned, actor ID %d actor %p entity %p", s_Actor->m_nActorRuntimeId, static_cast<void*>(s_Actor),
            static_cast<void*>(s_Entity.m_pObj));
        m_Trace(s_Text);
        m_Trace("partner: stand-in wears " + s_Wear.repositoryId + ", partner's outfit " +
            (m_HasPartnerOutfit ? s_Outfit.repositoryId : std::string("not here yet")));
    }

    // Swap in 47's head (and our own outfit if the partner's hasn't arrived yet).
    if (!m_HasPartnerOutfit)
        m_PartnerOutfit = s_Outfit;

    ApplyPartnerOutfit();

    if (!m_HasPartnerOutfit && !m_ToldCivilianStandIn) {
        m_ToldCivilianStandIn = true;
        Notify(m_PartnerName + " shows in a stand-by outfit until theirs loads here. Their purple marker shows who they are.");
    }

    return Spawn::Done;
}

// Test channel: AI configuration of the stand-in next to a normal NPC of the mission.
std::string SdkWorld::DescribeActorAi() const {
    const auto s_Describe = [](const char* p_Label, ZActor* p_Actor) {
        const auto* s_Inventory = p_Actor->m_pInventoryHandler;
        char s_Text[512];
        std::snprintf(s_Text, sizeof(s_Text),
            "%s: vision=%p btree=%d domain=%p character=%p knowledge=%p weaponIndex=%d grenadeIndex=%d unholstered=%d "
            "keys=%zu enforced=%zu mainWeapon=%p items=%zu weaponId=%s\n",
            p_Label, static_cast<void*>(p_Actor->m_AgentVisionConfiguration.m_pInterfaceRef),
            p_Actor->m_pCompiledBehaviorTree.m_nResourceIndex.val, static_cast<void*>(p_Actor->m_DomainConfig.m_pInterfaceRef),
            static_cast<void*>(p_Actor->m_rCharacter.m_pInterfaceRef),
            static_cast<void*>(p_Actor->m_pKnowledge), p_Actor->m_nWeaponIndex, p_Actor->m_nGrenadeIndex,
            p_Actor->m_bWeaponUnholstered ? 1 : 0, static_cast<size_t>(p_Actor->m_InventoryItemKeys.size()),
            static_cast<size_t>(p_Actor->m_aEnforcedOutfits.size()),
            s_Inventory ? static_cast<void*>(s_Inventory->m_rMainWeapon.m_pInterfaceRef) : nullptr,
            s_Inventory ? static_cast<size_t>(s_Inventory->m_aInventory.size()) : 0,
            s_Inventory ? s_Inventory->m_rWeaponID.ToString().c_str() : "-");
        return std::string(s_Text);
    };

    std::string s_Out = m_PartnerActor ? s_Describe("partner", m_PartnerActor) : "partner: none\n";
    int s_Shown = 0;

    for (const auto& s_Entry : Globals::ActorManager->m_activatedActors) {
        ZActor* s_Actor = s_Entry.m_pInterfaceRef;

        if (!s_Actor || s_Actor == m_PartnerActor || !s_Actor->m_bEnabled || !s_Actor->IsAlive())
            continue;

        s_Out += s_Describe("npc", s_Actor);

        if (++s_Shown == 8)
            break;
    }

    return s_Out;
}

std::string SdkWorld::DumpAnimators() {
    std::string s_Out;

    if (auto s_Player = SDK()->GetLocalPlayer()) {
        s_Out += BoneProbe::AnimatorTable("47 m_Animator", s_Player.m_pInterfaceRef->m_Animator);
        s_Out += BoneProbe::AnimatorTable("47 morpheme", s_Player.m_pInterfaceRef->m_pMorphemeEntity.m_entityRef);
    }

    if (m_PartnerActor)
        s_Out += BoneProbe::AnimatorTable("stand-in morpheme", m_PartnerActor->m_pMorphemeEntity.m_entityRef);

    if (m_VrAnimatorFactory.m_nResourceIndex.val < 0)
        Globals::ResourceManager->LoadResource(m_VrAnimatorFactory, ResId<"[modules:/zvrboneanimator.class].pc_entitytype">);

    const auto s_Scene = Globals::Hitman5Module->m_pEntitySceneContext->m_pScene;

    if (m_VrAnimatorFactory && s_Scene && !m_VrAnimator) {
        SExternalReferences s_ExternalRefs;
        Functions::ZEntityManager_NewEntity->Call(Globals::EntityManager, m_VrAnimator, "HitmanCoopProbeVR", m_VrAnimatorFactory,
            s_Scene.m_entityRef, s_ExternalRefs, -1);
    }

    s_Out += BoneProbe::AnimatorTable("ZVRBoneAnimator", m_VrAnimator);
    return s_Out;
}

void SdkWorld::UpdatePoses() {
    void* s_Source = nullptr;
    void* s_Target = nullptr;

    UpdateCopies();
    UpdateStandInItems();
    FlushNpcPins();
    NoteNpcTable();

    // Once a second: the AI switched off for puppets still points at the right NPCs (see
    // CrashGuards::RefreshPuppetUnits), and puppets gone from the scene are let go.
    if (m_InScene && m_Now >= m_NextUnitCheck) {
        m_NextUnitCheck = m_Now + 1.0;
        std::unordered_set<void*> s_Alive;

        for (const auto& [s_Id, s_Npc] : m_NpcsById)
            if (s_Npc)
                s_Alive.insert(s_Npc);

        if (const size_t s_Changed = CrashGuards::RefreshPuppetUnits(
                [](void* p_Set, void* p_Actor) { return static_cast<std::unordered_set<void*>*>(p_Set)->contains(p_Actor); }, &s_Alive);
            s_Changed && m_Trace)
            m_Trace("npc: " + std::to_string(s_Changed) + " puppet AI switches pointed again (an NPC's runtime id changed, or it left)");

        for (const auto s_Id : m_SessionPuppets)
            if (auto* s_Actor = FindNpc(s_Id); CanDriveNpc(s_Actor) && !CrashGuards::IsPuppet(s_Actor))
                CrashGuards::SetPuppet(s_Actor, true);
    }

    void* s_AvatarAnimator = nullptr;
    if (m_InScene) {
        if (auto s_Player = SDK()->GetLocalPlayer()) {
            s_Source = s_Player.m_pInterfaceRef->m_pMorphemeEntity.m_entityRef.QueryInterface<IBoneAnimator>();
            if (s_Source)
                s_AvatarAnimator = PoseHook::BodyAnimator(s_Player.m_pInterfaceRef);
        }

        if (m_PartnerActor && !m_PartnerHidden && m_PartnerActor->m_pAnimatedActor)
            s_Target = m_PartnerActor->m_pMorphemeEntity.m_entityRef.QueryInterface<IBoneAnimator>();
    }

    if (s_Source && !PoseHook::Installed() && !m_PoseHookFailed) {
        m_PoseHookFailed = !PoseHook::Install(s_Source);

        if (m_Trace)
            m_Trace(m_PoseHookFailed ? "pose: could not install the hook" : "pose: hook installed");
    }

    PoseHook::SetSource(s_Source);
    PoseHook::WatchAvatar(s_AvatarAnimator);

    if (m_Mirror && s_Target) {
        // Test: the stand-in copies our own 47.
        if (PoseHook::TakeSourcePose(m_PoseScratch)) {
            if (m_PoseIdentity) {
                for (auto& s_Bone : m_PoseScratch) {
                    s_Bone.rot[0] = s_Bone.rot[1] = s_Bone.rot[2] = 0.f;
                    s_Bone.rot[3] = 1.f;
                }
            }

            PoseHook::SetTargetPose(m_PoseScratch, false);
        }
    }
    else if (!PartnerPosed()) {
        // Still the target, unposed: its own pose is recorded (see CheckPartnerSkeleton).
        PoseHook::ClearTargetPose();
    }

    // The game rebuilt its body (an outfit change does, a little after the request): match again.
    if (m_PartnerActor && s_Target) {
        const void* s_Body = m_PartnerActor->m_pAnimatedActor;

        // A new outfit's skeleton streams in after the request, sometimes after our match: the old
        // match on the new skeleton twisted its arms up (seen on video). Its rig is watched too.
        const void* s_Skeleton = *reinterpret_cast<void* const*>(static_cast<const uint8_t*>(s_Target) + 0x50);
        const uint32_t s_Bones = PoseHook::TargetBoneCount();
        const bool s_SkeletonChanged = m_PartnerRig == 1 && m_SkeletonRematches < 4 &&
            ((m_RigSkeleton && s_Skeleton != m_RigSkeleton) || (m_RigBones && s_Bones != m_RigBones));
        m_SkeletonRematches += s_SkeletonChanged ? 1 : 0;

        if ((m_RigBody && s_Body != m_RigBody) || (m_RigAnimator && s_Target != m_RigAnimator) || s_SkeletonChanged) {
            ResetPartnerRig(0.3);

            if (m_Trace)
                m_Trace(s_SkeletonChanged ? "partner: new skeleton, matching it again" : "partner: new body, matching its skeleton again");
        }

        m_RigBody = s_Body;
        m_RigAnimator = s_Target;

        // Remembered as matched only once the match is made (see CheckPartnerSkeleton).
        if (m_PartnerRig != 1) {
            m_RigSkeleton = nullptr;
            m_RigBones = 0;
        }
        else if (!m_RigSkeleton) {
            m_RigSkeleton = s_Skeleton;
            m_RigBones = s_Bones;
        }
    }

    PoseHook::SetTarget(s_Target);
    PoseHook::SetFinalTarget(s_Target ? PoseHook::BodyAnimator(m_PartnerActor) : nullptr);

    if (m_PartnerActor && m_HasPartnerOutfit && m_NextPartnerOutfitTry >= 0.0 && m_Now >= m_NextPartnerOutfitTry)
        ApplyPartnerOutfit();

    ApplyPendingPuppets();
    UpdateBodyDragTest();
    RetryPeerBodies();
    UpdateMovedBodies();
    UpdateBodyProbe();
}

void SdkWorld::RefreshNpcControl() {
    if (m_InScene) {
        const auto s_Movement = ReadLocalPairMove();
        // Back to the partner's stream once the move hasn't named it for the read grace.
        for (const uint64_t s_Id : m_RecentCandidates.Update(m_Now, m_PairMove.candidate, m_PairReadGrace))
            if (auto* s_Actor = FindNpc(s_Id); m_SessionPuppets.contains(s_Id) && CanDriveNpc(s_Actor) && !CrashGuards::IsPuppet(s_Actor))
                CrashGuards::SetPuppet(s_Actor, true);
        auto* s_Player = SDK()->GetLocalPlayer().m_pInterfaceRef;
        if (m_PartnerActor)
            BodyStorage::SetLedgePartner(s_Player, m_PartnerActor);
        RefreshSubdueTarget(s_Player, s_Movement);
        UpdateStoryActors();
    }
}

namespace {
bool ActorTransform(ZActor* p_Actor, coop::Transform& p_Out);

void* AnimatorOf(ZActor* p_Actor) {
    return p_Actor ? p_Actor->m_pMorphemeEntity.m_entityRef.QueryInterface<IBoneAnimator>() : nullptr;
}

void* NpcAnimatorOf(ZActor* p_Actor) {
    if (auto* s_Final = PoseHook::BodyAnimator(p_Actor))
        return s_Final;
    return AnimatorOf(p_Actor);
}

void BonesToPose(const std::vector<PoseHook::Bone>& p_Bones, coop::Pose& p_Out) {
    p_Out.joints.reset();
    p_Out.dragContact.reset();
    p_Out.dragAnchor.reset();
    p_Out.rotations.resize(p_Bones.size());

    for (size_t i = 0; i < p_Bones.size(); ++i) {
        const auto& s_R = p_Bones[i].rot;
        p_Out.rotations[i] = { s_R[0], s_R[1], s_R[2], s_R[3] };
    }

    // (A capture that came back short, a skeleton not ready yet: no root to read, not a crash.)
    if (p_Bones.size() < 2) {
        p_Out.rootPos = p_Out.pelvisPos = {};
        return;
    }

    p_Out.rootPos = { p_Bones[0].pos[0], p_Bones[0].pos[1], p_Bones[0].pos[2] };
    p_Out.pelvisPos = { p_Bones[1].pos[0], p_Bones[1].pos[1], p_Bones[1].pos[2] };
}

void PoseToBones(const coop::Pose& p_Pose, std::vector<PoseHook::Bone>& p_Out) {
    p_Out.resize(p_Pose.rotations.size());

    for (size_t i = 0; i < p_Pose.rotations.size(); ++i) {
        const auto& s_Q = p_Pose.rotations[i];
        p_Out[i] = { { s_Q.x, s_Q.y, s_Q.z, s_Q.w }, { 0.f, 0.f, 0.f, 0.f } };
    }

    if (p_Out.size() >= 2) {
        p_Out[0].pos[0] = p_Pose.rootPos.x;
        p_Out[0].pos[1] = p_Pose.rootPos.y;
        p_Out[0].pos[2] = p_Pose.rootPos.z;
        p_Out[1].pos[0] = p_Pose.pelvisPos.x;
        p_Out[1].pos[1] = p_Pose.pelvisPos.y;
        p_Out[1].pos[2] = p_Pose.pelvisPos.z;
    }
}

// Bones whose rotations are more than ~90 degrees apart. Two NPCs with different skeleton
// layouts (same bone count) disagreed on about 100 of 231 even both standing; one pose against
// another on the same layout, far fewer.
int CountDisagreeing(const std::vector<PoseHook::Bone>& p_A, const std::vector<PoseHook::Bone>& p_B) {
    int s_Count = 0;

    for (size_t i = 0; i < p_A.size() && i < p_B.size(); ++i) {
        const auto& a = p_A[i].rot;
        const auto& b = p_B[i].rot;

        if (std::fabs(a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3]) < 0.7f)
            ++s_Count;
    }

    return s_Count + static_cast<int>(p_A.size() > p_B.size() ? p_A.size() - p_B.size() : p_B.size() - p_A.size());
}

// p_Xf moved from where p_From is to where p_To is, keeping its place relative to it.
coop::Transform Rebase(const coop::Transform& p_Xf, const coop::Transform& p_From, const coop::Transform& p_To) {
    const auto s_Inv = coop::Conjugate(p_From.rot);
    coop::Transform s_Out = p_Xf;
    s_Out.pos = p_To.pos + coop::Rotate(p_To.rot, coop::Rotate(s_Inv, p_Xf.pos - p_From.pos));
    s_Out.rot = coop::Normalize(coop::Multiply(p_To.rot, coop::Multiply(s_Inv, p_Xf.rot)));
    return s_Out;
}

bool Pacified(ZActor* p_Actor) {
    return !g_KilledDown.contains(p_Actor) && (p_Actor->IsPacified() || g_Pacified.contains(p_Actor));
}

// IsDead() is true for a knocked out NPC too (3.280.0).
bool Dead(ZActor* p_Actor) {
    return g_KilledDown.contains(p_Actor) || (p_Actor->IsDead() && !Pacified(p_Actor));
}

// Matches two skeletons' bones by their place in the hierarchy (root to root, then each parent's
// children in order), for target bone -> source bone. 47's skeleton has a bone NPC ones lack (26,
// a child of 14), and everything after it was one index off: limbs got their neighbours' poses.
std::vector<int32_t> MatchBones(const std::vector<int32_t>& p_Source, const std::vector<int32_t>& p_Target) {
    std::vector<int32_t> s_Map(p_Target.size(), -1);
    std::vector<std::vector<int32_t>> s_SourceChildren(p_Source.size());
    std::vector<size_t> s_NextChild(p_Source.size(), 0);

    for (size_t i = 1; i < p_Source.size(); ++i)
        if (p_Source[i] >= 0)
            s_SourceChildren[p_Source[i]].push_back(static_cast<int32_t>(i));

    if (p_Source.empty() || p_Target.empty())
        return s_Map;

    s_Map[0] = 0;

    for (size_t j = 1; j < p_Target.size(); ++j) {
        const int32_t s_Parent = p_Target[j] >= 0 ? s_Map[p_Target[j]] : -1;

        if (s_Parent < 0)
            continue;

        if (auto& s_Next = s_NextChild[s_Parent]; s_Next < s_SourceChildren[s_Parent].size())
            s_Map[j] = s_SourceChildren[s_Parent][s_Next++];
    }

    return s_Map;
}

bool ActorDown(ZActor* p_Actor) {
    return p_Actor->IsDead() || Pacified(p_Actor);
}

// "1 << EBaseMovementType" of the movement 47 is in now (see HeroMovement.h), what the victim
// and body lookups test.
uint64_t HeroMovements(const ZHitman5* p_Hero) {
    static const bool s_Logged = [] {
        const uint32_t s_Slot = BodyStorage::CurrentMovementSlot();
        CoopLog::Fmt(s_Slot ? coop::LogLevel::Info : coop::LogLevel::Warn, "victim",
            s_Slot ? "47's current movement found (hero +0x%x): takedowns and carried bodies are recognised"
                   : "47's current movement not found in this game version (%x): takedowns and carried bodies can't be recognised",
            s_Slot);
        return true;
    }();
    (void)s_Logged;
    return BodyStorage::CurrentMovementMask(p_Hero);
}

}

void SdkWorld::RefreshSubdueTarget(const ZHitman5* p_Player, int32_t p_Movement) {
    const bool s_Off = LocalPairGates::SubdueTargetingOff(m_LocalVictim != nullptr, m_PairMove.candidate != 0, m_LocalPairWaits);
    auto* s_Target = m_PresenceSynced && !s_Off ? BodyStorage::GetSubdueTarget(p_Player) : nullptr;
    const uint64_t s_Id = NpcIdOf(s_Target);
    coop::Transform s_Local, s_At;
    // The target selector can remain populated just outside the action's range.
    const bool s_InRange = s_Id && FindNpc(s_Id) == s_Target && s_Target != m_RemoteVictim && s_Target != m_LocalVictim &&
        s_Target->m_bEnabled && !ActorDown(s_Target) && GetLocalAvatar(s_Local) && ActorTransform(s_Target, s_At) &&
        coop::Distance(s_Local.pos, s_At.pos) <= 2.5f;
    if (!m_PresenceSynced || s_Off)
        m_SubdueSelection = {};
    const bool s_MovementAvailable = BodyStorage::CurrentMovementSlot() != 0;
    const bool s_Aligning = LocalPairGates::SubdueAligning(s_MovementAvailable, p_Movement,
        m_PairMove.takedown || m_PairMove.candidate);
    const uint64_t s_Selected = m_SubdueSelection.Update(m_Now, s_InRange ? s_Id : 0, s_Aligning);
    s_Target = s_Selected && (!m_PairMove.candidate || m_PairMove.candidate == s_Selected) ? FindNpc(s_Selected) : nullptr;
    const uint64_t s_Next = s_Target ? s_Selected : 0;
    if (s_Next == m_SubdueTargetId)
        return;
    const uint64_t s_Previous = std::exchange(m_SubdueTargetId, s_Next);
    if (auto* s_Actor = FindNpc(s_Previous); m_SessionPuppets.contains(s_Previous) && CanDriveNpc(s_Actor))
        CrashGuards::SetPuppet(s_Actor, true);
    if (m_SubdueTargetId) {
        ClearNpcMotion(m_SubdueTargetId);
        CrashGuards::SetPuppet(s_Target, false);
    }
}

namespace {
constexpr uint64_t MoveBit(EBaseMovementType p_Type) { return uint64_t { 1 } << static_cast<unsigned>(p_Type); }

// Paired moves that end with the victim down. Close combat (a fist fight, which a front takedown
// also is) and grabbing a human shield can end with it on its feet.
constexpr uint64_t c_TakedownMoves = MoveBit(EBaseMovementType::eMovementSnapNeck) |
    MoveBit(EBaseMovementType::eMovementSilentTakedown) | MoveBit(EBaseMovementType::eMovementTakeDown) |
    MoveBit(EBaseMovementType::eMovementFiberWireKill) | MoveBit(EBaseMovementType::eMovementContextKill) |
    MoveBit(EBaseMovementType::eMovementPullVictimFromWindow) | MoveBit(EBaseMovementType::eMovementPushVictimThroughWindowAndRail) |
    MoveBit(EBaseMovementType::eMovementKickVictimOverLedge) | MoveBit(EBaseMovementType::eMovementRecoveryFinisher) |
    MoveBit(EBaseMovementType::eMovementCoupDeGrace);
}

int32_t SdkWorld::ReadLocalPairMove() {
    m_PairMove = {};
    if (!m_InScene)
        return -1;
    const auto s_Player = SDK()->GetLocalPlayer();
    const uint64_t s_Movements = HeroMovements(s_Player.m_pInterfaceRef);

    // A body (down already) our 47 drags, dumps or throws: the body's own sync, not a pair. Kicking
    // the held victim itself over a ledge is still the pair's.
    ZActor* s_Body = nullptr;
    BodyStorage::Action s_Action;
    if (BodyStorage::GetPlayerBody(s_Player.m_pInterfaceRef, s_Movements, s_Body, s_Action) && s_Body && ActorDown(s_Body) &&
        !(s_Action == BodyStorage::Action::OverEdge && s_Body == m_LocalVictim))
        m_PairMove.heldBody = NpcIdOf(s_Body);

    const int32_t s_Type = BodyStorage::CurrentMovementType(s_Player.m_pInterfaceRef);
    auto* s_Victim = BodyStorage::GetPairedVictim(s_Player.m_pInterfaceRef, s_Movements);
    if (s_Victim && NpcIdOf(s_Victim) == m_PairMove.heldBody)
        s_Victim = nullptr;
    if (s_Victim && LocalPairGates::SkipDownCandidate(s_Type, s_Victim == m_LocalVictim, ActorDown(s_Victim)))
        s_Victim = nullptr;
    m_PairMove.candidate = NpcIdOf(s_Victim);
    m_PairMove.takedown = (s_Movements & c_TakedownMoves) != 0;
    // Left dazed by a fist fight: 47 can still finish it, so its pair stays open for that.
    if (m_LocalVictim && FindNpc(m_LocalVictimId) == m_LocalVictim && !ActorDown(m_LocalVictim) && BodyStorage::Wounded(m_LocalVictim))
        m_PairMove.finishable = m_LocalVictimId;

    // Each change of 47's movement, with the victim it names: in the log, a takedown shows which
    // movements it went through and from when its victim was known.
    if (s_Type != m_LastHeroMovement || m_PairMove.candidate != m_LastPairCandidate || m_PairMove.finishable != m_LastFinishable) {
        CoopLog::Fmt(coop::LogLevel::Debug, "victim", "47's movement %d -> %d: victim %016llx%s, subdue target %016llx, body %016llx, can finish %016llx",
            m_LastHeroMovement, s_Type, static_cast<unsigned long long>(m_PairMove.candidate), m_PairMove.takedown ? " (a takedown)" : "",
            static_cast<unsigned long long>(m_SubdueTargetId), static_cast<unsigned long long>(m_PairMove.heldBody),
            static_cast<unsigned long long>(m_PairMove.finishable));
        m_LastHeroMovement = s_Type;
        m_LastPairCandidate = m_PairMove.candidate;
        m_LastFinishable = m_PairMove.finishable;
    }

    // Keep sampling the held victim from its current animators (they can be replaced).
    if (m_LocalVictim && FindNpc(m_LocalVictimId) == m_LocalVictim)
        PoseHook::SetVictimSource(AnimatorOf(m_LocalVictim), PoseHook::BodyAnimator(m_LocalVictim));
    return s_Type;
}

void SdkWorld::LocalPairWaitsForFinish(bool p_Waits) {
    m_LocalPairWaits = p_Waits && m_LocalVictim;
}

void SdkWorld::HoldLocalPair(uint64_t p_Id) {
    m_LocalPairWaits = false;
    ZActor* s_Actor = p_Id ? FindNpc(p_Id) : nullptr;
    if (s_Actor == m_LocalVictim && (s_Actor ? p_Id : 0) == m_LocalVictimId)
        return;

    const uint64_t s_Previous = std::exchange(m_LocalVictimId, s_Actor ? p_Id : 0);
    m_LocalVictim = s_Actor;
    if (s_Previous)
        BlackBox::Note("victim", "local pair ended for %016llx", static_cast<unsigned long long>(s_Previous));
    if (m_LocalVictim) {
        if (m_LocalVictim == m_RemoteVictim)
            ReleaseRemoteVictim();
        ClearNpcMotion(m_LocalVictimId);
        CrashGuards::SetPuppet(m_LocalVictim, false);
        BlackBox::Note("victim", "local pair began for %016llx", static_cast<unsigned long long>(m_LocalVictimId));
    }
    m_LocalVictimPosed = false;
    PoseHook::SetVictimSource(AnimatorOf(m_LocalVictim), PoseHook::BodyAnimator(m_LocalVictim));
}

bool SdkWorld::SampleLocalPair(coop::Transform& p_Xf, coop::Pose& p_Pose, uint8_t& p_Flags) {
    p_Pose = {};
    if (!m_InScene || !m_LocalVictim || FindNpc(m_LocalVictimId) != m_LocalVictim || !ActorTransform(m_LocalVictim, p_Xf))
        return false;

    p_Flags = (Dead(m_LocalVictim) ? 0 : coop::NpcFlag_Alive) | (Pacified(m_LocalVictim) ? coop::NpcFlag_Pacified : 0);
    if (m_VictimSendOff)
        return true; // test toggle: the pair is held here, but no pose (and so nothing) is sent

    // One animator for the whole pair, so every pose has one bone count: the outer one, which has
    // the paired animation and is what the partner's game draws, else the inner (no outer one to
    // hook). Kept from the pair's first captured pose on.
    if (!m_LocalVictimPosed)
        m_LocalVictimFinal = PoseHook::BodyAnimator(m_LocalVictim) != nullptr;
    if (PoseHook::VictimPoseInFrame(p_Xf, m_VictimBones, m_LocalVictimFinal) && m_VictimBones.size() <= coop::kMaxPoseBones) {
        BonesToPose(m_VictimBones, p_Pose);
        if (!std::exchange(m_LocalVictimPosed, true))
            BlackBox::Note("victim", "local pair %016llx: poses from the %s animator, %zu bones", static_cast<unsigned long long>(m_LocalVictimId),
                m_LocalVictimFinal ? "outer" : "inner", m_VictimBones.size());
    }
    return true;
}

bool SdkWorld::ShowRemoteVictim(uint64_t p_Id, const coop::Transform& p_Xf, const coop::Pose& p_Pose, uint8_t p_Flags) {
    if (!m_InScene || m_Mirror)
        return false;

    ZActor* s_Actor = FindNpc(p_Id);

    if (m_VictimTest) {
        // Test (the bot echoing our own takedown): another NPC near the echo plays the victim,
        // since ours is busy in our own takedown. One whose skeleton doesn't fit is passed over.
        s_Actor = m_RemoteVictim;

        for (float s_Best = 30.f; const auto& [s_Id, s_Npc] : m_NpcsById) {
            if (s_Actor || !s_Npc || s_Npc == m_LocalVictim || !s_Npc->m_bEnabled || ActorDown(s_Npc) || m_RigRejected.contains(s_Npc))
                continue;

            ZEntityRef s_Ref;
            s_Npc->GetID(s_Ref);
            const auto* s_Spatial = s_Ref.QueryInterface<ZSpatialEntity>();

            if (!s_Spatial)
                continue;

            if (const float s_D = coop::Distance(ToTransform(s_Spatial->GetObjectToWorldMatrix()).pos, p_Xf.pos); s_D < s_Best) {
                s_Best = s_D;
                s_Actor = s_Npc;
                p_Id = s_Id;
            }
        }

        if (s_Actor == m_RemoteVictim)
            p_Id = m_RemoteVictimId;
    }

    if (!s_Actor || !s_Actor->m_bEnabled || s_Actor == m_LocalVictim)
        return false;

    // The reliable outcome owns the transition to local physics. A delayed or
    // duplicated animation frame can never knock out, kill or move the rigid body.
    m_RemoteVictimFlags = p_Flags;
    if (ActorDown(s_Actor)) {
        if (s_Actor == m_RemoteVictim)
            ReleaseRemoteVictim();
        return false;
    }
    if (s_Actor != m_RemoteVictim) {
        ReleaseRemoteVictim();
        ClearNpcMotion(p_Id);
        m_RemoteVictim = s_Actor;
        m_RemoteVictimId = p_Id;
        m_RemoteVictimRig = 0;
        m_RemoteVictimRigDiffer = 0;
        m_RemoteVictimStilled = false;
        m_RemoteVictimBones.clear();

        // In the partner's hands, it reacts to nothing here: a guard both players take down at
        // once otherwise saw our own takedown first and raised the alarm. Its AI comes back when
        // the partner lets go (or for the game's own knock-out, see PacifyForPartner).
        if (!ActorDown(s_Actor) && m_Now - m_SceneReadyAt > 3.0) {
            CrashGuards::SetPuppet(s_Actor, true);
            m_RemoteVictimStilled = true;

            if (m_Trace)
                m_Trace("victim: " + std::string(s_Actor->m_sActorName.c_str()) + " held still for the partner");
        }
    }

    if (!m_VictimTest) {
        // Keep the live actor, render bounds and skeleton together while it is in the pair.
        ZEntityRef s_Ref;
        s_Actor->GetID(s_Ref);
        if (auto* s_Spatial = s_Ref.QueryInterface<ZSpatialEntity>()) {
            const auto s_Actual = ToTransform(s_Spatial->GetObjectToWorldMatrix());
            if (coop::Distance(s_Actual.pos, p_Xf.pos) > 0.015f || coop::AngleBetween(s_Actual.rot, p_Xf.rot) > 0.01f)
                ActorMotion::Place(s_Spatial, s_Actor, ToMatrix(p_Xf));
        }
    }

    if (p_Pose.rotations.size() >= 2)
        PoseToBones(p_Pose, m_RemoteVictimBones);
    if (m_RemoteVictimBones.empty())
        return true;

    void* s_Animator = NpcAnimatorOf(s_Actor);
    void* s_Inner = AnimatorOf(s_Actor);
    if (s_Inner == s_Animator)
        s_Inner = nullptr;
    if (s_Inner != m_RemoteVictimInnerAnimator) {
        m_RemoteVictimInnerCounts += PoseHook::TakeExtraCounts(m_RemoteVictimInnerAnimator);
        PoseHook::ClearPoseFor(m_RemoteVictimInnerAnimator);
        m_RemoteVictimInnerAnimator = s_Inner;
    }
    if (s_Animator != m_RemoteVictimAnimator) {
        m_RemoteVictimOuterCounts += PoseHook::TakeExtraCounts(m_RemoteVictimAnimator);
        PoseHook::ClearPoseFor(m_RemoteVictimAnimator);
        m_RemoteVictimAnimator = s_Animator;
        m_RemoteVictimRig = 0;
        m_RemoteVictimFrame.reset();
    }

    // Live pairs target the same NPC on both machines. The animation hook checks the current
    // bone count on every evaluation. The echo test substitutes another NPC, so compare rigs.
    if (!m_VictimTest) {
        m_RemoteVictimRig = 1;
    }
    else if (m_RemoteVictimRig <= 0) {
        std::vector<PoseHook::Bone> s_Native;

        if (PoseHook::NativePoseOf(s_Animator, s_Native) == 0 || s_Native.empty()) {
            PoseHook::SetPoseFor(s_Animator, {});
            return true;
        }

        m_RemoteVictimRigDiffer = CountDisagreeing(m_RemoteVictimBones, s_Native);
        m_RemoteVictimRig = m_RemoteVictimRigDiffer <= 60 ? 1 : -1;

        if (m_Trace)
            m_Trace("victim: " + std::string(s_Actor->m_sActorName.c_str()) + " skeleton " + (m_RemoteVictimRig > 0 ? "fits" : "differs") +
                " (" + std::to_string(m_RemoteVictimRigDiffer) + " bones apart)");

        if (m_RemoteVictimRig < 0) {
            m_RigRejected.insert(s_Actor);
            ReleaseRemoteVictim();
            return false;
        }
    }

    // The outer (drawn) animator gets all of the pose or none of it: a pose for the other's bone
    // count once moved only its root, and the NPC stood there in its own idle animation. The inner
    // one gets the whole pose when its count matches, else its root placement, so the two stay
    // together (see PoseHook::TakeExtraCounts, logged at release).
    if (m_RemoteVictimRig > 0 && m_VictimTestApply != 2) {
        const auto* s_Frame = m_VictimTestApply == 0 ? &p_Xf : nullptr;
        if (PoseHook::SetPoseFor(s_Animator, m_RemoteVictimBones, s_Frame, true) && s_Frame)
            m_RemoteVictimFrame = p_Xf;
        if (s_Inner && !m_VictimTest)
            PoseHook::SetPoseFor(s_Inner, m_RemoteVictimBones, s_Frame);
    }
    else
        PoseHook::SetPoseFor(s_Animator, {});

    ++m_VictimPosesShown;
    return true;
}

void SdkWorld::ReleaseRemoteVictim() {
    ZActor* s_Actor = m_RemoteVictim;
    m_RemoteVictim = nullptr;
    m_RemoteVictimFrame.reset();

    if (!s_Actor || !m_InScene) {
        m_RemoteVictimOuterCounts = {};
        m_RemoteVictimInnerCounts = {};
        return;
    }

    if (m_Trace)
        m_Trace("victim: released " + std::string(s_Actor->m_sActorName.c_str()) + " flags " + std::to_string(m_RemoteVictimFlags));

    // How its pose took on each animator: one for another skeleton applies nothing there.
    auto s_Outer = std::exchange(m_RemoteVictimOuterCounts, {});
    auto s_Inner = std::exchange(m_RemoteVictimInnerCounts, {});
    s_Outer += PoseHook::TakeExtraCounts(m_RemoteVictimAnimator);
    s_Inner += PoseHook::TakeExtraCounts(m_RemoteVictimInnerAnimator);
    CoopLog::Fmt(coop::LogLevel::Info, "victim",
        "%016llx let go (flags %u), %zu-bone pose: outer animator %u bones, %u updates posed, %u for another count, %u pin failures; "
        "inner %u bones, %u posed, %u another count (root only), %u pin failures",
        static_cast<unsigned long long>(m_RemoteVictimId), m_RemoteVictimFlags, m_RemoteVictimBones.size(), s_Outer.nativeBones, s_Outer.applied,
        s_Outer.otherBones, s_Outer.pinFailed, s_Inner.nativeBones, s_Inner.applied, s_Inner.otherBones, s_Inner.pinFailed);

    if (m_RemoteVictimStilled && FindNpc(m_RemoteVictimId) == s_Actor && !m_SessionPuppets.contains(m_RemoteVictimId))
        CrashGuards::SetPuppet(s_Actor, false);

    m_RemoteVictimStilled = false;
    PoseHook::ClearPoseFor(m_RemoteVictimAnimator);
    PoseHook::ClearPoseFor(m_RemoteVictimInnerAnimator);
    m_RemoteVictimAnimator = nullptr;
    m_RemoteVictimInnerAnimator = nullptr;
}

bool SdkWorld::PutDown(ZActor* p_Actor, uint64_t p_Id, uint8_t p_Flags) {
    const bool s_Alive = (p_Flags & coop::NpcFlag_Alive) != 0;
    ClearNpcMotion(p_Id);

    if (!ActorDown(p_Actor)) {
        if (s_Alive)
            PacifyForPartner(p_Actor);
        else
            KillForPartner(p_Actor, EDamageEvent::eDE_UNDEFINED, EDeathBehavior::eDB_NO_VELOCITY);
    }

    if (!(s_Alive ? ActorDown(p_Actor) : Dead(p_Actor))) {
        if (p_Actor == m_RemoteVictim && m_RemoteVictimStilled)
            CrashGuards::SetPuppet(p_Actor, true);
        return false;
    }
    if (p_Actor == m_RemoteVictim)
        ReleaseRemoteVictim();
    m_DownForPartner.insert(p_Id);

    if (m_Trace)
        m_Trace(std::string("victim: ") + p_Actor->m_sActorName.c_str() + (s_Alive ? " knocked out" : " killed") + ", as on the partner's screen");
    return true;
}

std::string SdkWorld::StepBehindNearestNpc(float p_Distance, bool p_Loneliest) {
    coop::Transform s_Local;
    auto s_Player = SDK()->GetLocalPlayer();

    if (!GetLocalAvatar(s_Local) || !s_Player)
        return "no 47";

    ZActor* s_Best = nullptr;
    float s_BestDistance = 30.f;
    float s_BestAlone = 0.f;
    SMatrix s_Matrix;

    // Loneliest: the civilian farthest from any other NPC, anywhere, so whatever happens there
    // has no witness but the stand-in.
    std::vector<coop::Vec3> s_Others;

    if (p_Loneliest) {
        for (const auto& [s_Id, s_Npc] : m_NpcsById) {
            ZEntityRef s_Ref;

            if (s_Npc && s_Npc->m_bEnabled && !ActorDown(s_Npc) && (s_Npc->GetID(s_Ref), s_Ref))
                if (const auto* s_Spatial = s_Ref.QueryInterface<ZSpatialEntity>())
                    s_Others.push_back(ToTransform(s_Spatial->GetObjectToWorldMatrix()).pos);
        }
    }

    for (const auto& [s_Id, s_Npc] : m_NpcsById) {
        if (!s_Npc || !s_Npc->m_bEnabled || ActorDown(s_Npc))
            continue;

        // A civilian: guards stand where 47 is trespassing (past the Paris checkpoint), and
        // appearing next to one there turned the whole mission hostile.
        if (const auto* s_Kit = s_Npc->m_rOutfit.m_pInterfaceRef; !s_Kit || s_Kit->m_eActorType != EActorType::eAT_Civilian)
            continue;

        ZEntityRef s_Ref;
        s_Npc->GetID(s_Ref);
        const auto* s_Spatial = s_Ref.QueryInterface<ZSpatialEntity>();

        if (!s_Spatial)
            continue;

        const SMatrix s_M = s_Spatial->GetObjectToWorldMatrix();

        if (p_Loneliest) {
            const coop::Vec3 s_At = ToTransform(s_M).pos;
            float s_Alone = 1e9f;

            for (const auto& s_Other : s_Others)
                if (const float s_D = coop::Distance(s_Other, s_At); s_D > 0.05f)
                    s_Alone = std::min(s_Alone, s_D);

            if (s_Alone > s_BestAlone && s_Alone < 1e8f) {
                s_Best = s_Npc;
                s_BestAlone = s_Alone;
                s_BestDistance = coop::Distance(s_At, s_Local.pos);
                s_Matrix = s_M;
            }

            continue;
        }

        if (const float s_D = coop::Distance(ToTransform(s_M).pos, s_Local.pos); s_D < s_BestDistance) {
            s_Best = s_Npc;
            s_BestDistance = s_D;
            s_Matrix = s_M;
        }
    }

    if (!s_Best)
        return "no civilian within 30 m";

    // Characters face -Y in their own frame, so "behind" is along +Y.
    s_Matrix.Trans.x += s_Matrix.YAxis.x * p_Distance;
    s_Matrix.Trans.y += s_Matrix.YAxis.y * p_Distance;

    if (auto* s_Spatial = s_Player.m_entityRef.QueryInterface<ZSpatialEntity>())
        s_Spatial->SetObjectToWorldMatrixFromEditor(s_Matrix);

    return std::string(s_Best->m_sActorName.c_str()) + " was " + std::to_string(s_BestDistance) + " m away" +
        (p_Loneliest ? ", " + std::to_string(s_BestAlone) + " m from any other NPC" : std::string());
}

std::string SdkWorld::DescribeVictims() const {
    char s_Text[160];
    std::snprintf(s_Text, sizeof(s_Text), "local %llx%s | remote %llx shown %llu",
        static_cast<unsigned long long>(m_LocalVictim ? m_LocalVictimId : 0), m_VictimBones.empty() ? "" : " (posed)",
        static_cast<unsigned long long>(m_RemoteVictim ? m_RemoteVictimId : 0),
        static_cast<unsigned long long>(m_VictimPosesShown));
    std::string s_Out = s_Text;

    if (m_LocalVictim) {
        std::snprintf(s_Text, sizeof(s_Text), " | local %s dead=%d ko=%d dragged=%d | remote flags=%d | known ko %zu", m_LocalVictim->m_sActorName.c_str(),
            Dead(m_LocalVictim), Pacified(m_LocalVictim), m_LocalVictim->m_bIsBeingDragged, m_RemoteVictimFlags, g_Pacified.size());
        s_Out += s_Text;
    }

    // Root and pelvis of our 47 and of our victim, to compare the two skeletons' conventions.
    const auto s_Bones = [&](const char* p_Name, const std::vector<PoseHook::Bone>& p_Bones) {
        for (size_t i = 0; i < 2 && i < p_Bones.size(); ++i) {
            const auto& b = p_Bones[i];
            std::snprintf(s_Text, sizeof(s_Text), " | %s%zu r(%.2f %.2f %.2f %.2f) p(%.2f %.2f %.2f) n%zu", p_Name, i, b.rot[0], b.rot[1],
                b.rot[2], b.rot[3], b.pos[0], b.pos[1], b.pos[2], p_Bones.size());
            s_Out += s_Text;
        }
    };
    s_Bones("own", m_LocalBones);
    s_Bones("vic", m_VictimBones);
    s_Bones("shown", m_RemoteVictimBones);

    if (m_RemoteVictim) {
        std::vector<PoseHook::Bone> s_Native;
        const uint32_t s_Count = PoseHook::NativePoseOf(m_RemoteVictimAnimator, s_Native);
        s_Bones("native", s_Native);
        s_Out += " | native count " + std::to_string(s_Count);

        s_Out += " | rig " + std::to_string(m_RemoteVictimRig) + " apart " + std::to_string(m_RemoteVictimRigDiffer);
    }
    return s_Out;
}

bool SdkWorld::GetLocalPose(const coop::Transform& p_Frame, coop::Pose& p_Out, std::optional<coop::Vec3>& p_GripOffset) {
    p_GripOffset.reset();
    if (!m_InScene || !PoseHook::SourcePoseInFrame(p_Frame, m_LocalBones))
        return false;

    BonesToPose(m_LocalBones, p_Out);
    return true;
}

void SdkWorld::ShowRemotePose(const coop::Pose& p_Pose) {
    m_RemoteBones.resize(p_Pose.rotations.size());

    for (size_t i = 0; i < p_Pose.rotations.size(); ++i) {
        const auto& s_Q = p_Pose.rotations[i];
        m_RemoteBones[i] = { { s_Q.x, s_Q.y, s_Q.z, s_Q.w }, { 0.f, 0.f, 0.f, 0.f } };
    }

    if (m_RemoteBones.size() >= 2) {
        m_RemoteBones[0].pos[0] = p_Pose.rootPos.x;
        m_RemoteBones[0].pos[1] = p_Pose.rootPos.y;
        m_RemoteBones[0].pos[2] = p_Pose.rootPos.z;
        m_RemoteBones[1].pos[0] = p_Pose.pelvisPos.x;
        m_RemoteBones[1].pos[1] = p_Pose.pelvisPos.y;
        m_RemoteBones[1].pos[2] = p_Pose.pelvisPos.z;
    }

    CheckPartnerSkeleton();

    // Posed once its skeleton is matched to 47's (half a second after it appears or changes
    // outfit): posed before that, bone for bone by index, its arms were twisted up for a moment.
    // Meanwhile it just stands (its AI reasoning is off, so nothing else shows).
    if (!m_Mirror) {
        if (m_PartnerRig == 1)
            PoseHook::SetTargetPose(m_RemoteBones, false);
        else
            PoseHook::ClearTargetPose();
    }

    // Shown a few frames after it is posed with the matched skeleton (not while away, see Hide).
    // Their poses in another layout than the skeleton they sent (in flight around an outfit
    // change): not posed, and hidden, until they agree (at most 2 s, then posed as they come).
    bool s_LayoutOk = m_RemoteParents.empty() || m_RemoteParents.size() == m_RemoteBones.size();

    if (s_LayoutOk)
        m_LayoutMismatchSince = -1.0;
    else if (m_LayoutMismatchSince < 0.0)
        m_LayoutMismatchSince = m_Now;
    else if (m_Now - m_LayoutMismatchSince > 2.0)
        s_LayoutOk = true;

    if (!s_LayoutOk && !m_Mirror)
        PoseHook::ClearTargetPose();

    // Every frame while not ready: the rebuilt body comes back visible on its own (seen on video,
    // its arms up against a wall for half a second after a disguise change).
    if (m_Partner && !m_PartnerHidden && !m_Mirror) {
        bool s_Ready = m_PartnerRig == 1 && s_LayoutOk && m_Now - m_PartnerRigReadyAt > 0.1;
        bool s_GaveUp = false;

        if (s_Ready)
            m_RigHiddenSince = -1.0;
        else if (m_RigHiddenSince < 0.0)
            m_RigHiddenSince = m_Now;
        else if (m_Now - m_RigHiddenSince > 3.0)
            s_Ready = s_GaveUp = true; // shown as it is (until the match is made) rather than not at all

        if (!s_Ready) {
            if (!m_RigHidden && m_Trace)
                m_Trace("partner: hidden until its skeleton is matched");

            m_Partner.SetProperty("m_bVisible", false);
            m_RigHidden = true;
        }
        else if (m_RigHidden) {
            m_Partner.SetProperty("m_bVisible", true);
            m_RigHidden = false;

            if (s_GaveUp)
                Logger::Warn("[HitmanCoop] Partner stand-in shown before its skeleton was matched (rig {}, layout {}, {} bones from the partner, {} sent).",
                    m_PartnerRig, s_LayoutOk ? "ok" : "differs", m_RemoteBones.size(), m_RemoteParents.size());
            else if (!m_StandInShownLogged)
                Logger::Info("[HitmanCoop] Partner stand-in shown.");

            m_StandInShownLogged = true;

            if (m_Trace)
                m_Trace(s_GaveUp ? "partner: shown though its skeleton isn't matched yet" : "partner: shown, posed with the matched skeleton");
        }
    }

    m_RemotePoseTime = m_Now;
}

ZActor* SdkWorld::NearestNpc(float* p_Distance) const {
    coop::Transform s_Local;

    if (!GetLocalAvatar(s_Local))
        return nullptr;

    ZActor* s_Best = nullptr;
    float s_BestDistance = 1e9f;

    for (const auto& s_Entry : Globals::ActorManager->m_activatedActors) {
        ZActor* s_Actor = s_Entry.m_pInterfaceRef;

        if (!s_Actor || s_Actor == m_PartnerActor || !s_Actor->m_bEnabled || !s_Entry.m_entityRef)
            continue;

        const auto* s_Spatial = s_Entry.m_entityRef.QueryInterface<ZSpatialEntity>();

        if (!s_Spatial)
            continue;

        const float s_Distance = coop::Distance(ToTransform(s_Spatial->GetObjectToWorldMatrix()).pos, s_Local.pos);

        if (s_Distance < s_BestDistance) {
            s_Best = s_Actor;
            s_BestDistance = s_Distance;
        }
    }

    if (p_Distance)
        *p_Distance = s_BestDistance;

    return s_Best;
}

std::string SdkWorld::DescribeNearestNpc() const {
    float s_Distance = 0.f;
    ZActor* s_Actor = NearestNpc(&s_Distance);

    if (!s_Actor)
        return "none";

    char s_Text[200];
    std::snprintf(s_Text, sizeof(s_Text), "%s at %.1f m: alive=%d dead=%d pacified=%d dragged=%d enabled=%d",
        s_Actor->m_sActorName.c_str(), s_Distance, s_Actor->IsAlive() ? 1 : 0, s_Actor->IsDead() ? 1 : 0,
        s_Actor->IsPacified() ? 1 : 0, s_Actor->m_bIsBeingDragged ? 1 : 0, s_Actor->m_bEnabled ? 1 : 0);
    return s_Text;
}

std::string SdkWorld::TakedownTest(int p_DamageEvent, int p_DeathBehavior) {
    ZActor* s_Actor = NearestNpc(nullptr);

    if (!s_Actor)
        return "takedown: no NPC";

    const std::string s_Before = DescribeNearestNpc();
    m_TakedownVictim = s_Actor;
    TEntityRef<IItem> s_Item;
    TEntityRef<ZSetpieceEntity> s_Setpiece;
    Functions::ZActor_KillActor->Call(s_Actor, s_Item, s_Setpiece, static_cast<EDamageEvent>(p_DamageEvent),
        static_cast<EDeathBehavior>(p_DeathBehavior));
    return "takedown: before " + s_Before + " | after " + DescribeVictim();
}

namespace {
// An engine struct built from its reflection data, so fields are found by name and the layout
// always matches the running game.
class ReflectedValue {
public:
    explicit ReflectedValue(const char* p_TypeName) {
        STypeID* s_Id = (*Globals::TypeRegistry)->GetTypeID(ZString(std::string_view(p_TypeName)));
        m_Type = s_Id ? s_Id->GetTypeInfo() : nullptr;

        if (!m_Type || !m_Type->IsClass() || !m_Type->m_pTypeFunctions)
            return;

        m_Data = _aligned_malloc(m_Type->m_nTypeSize, std::max<size_t>(16, m_Type->m_nTypeAlignment));
        std::memset(m_Data, 0, m_Type->m_nTypeSize);
        m_Type->m_pTypeFunctions->placementConstruct(m_Data);
    }

    ~ReflectedValue() {
        if (m_Data) {
            m_Type->m_pTypeFunctions->destruct(m_Data);
            _aligned_free(m_Data);
        }
    }

    ReflectedValue(const ReflectedValue&) = delete;
    ReflectedValue& operator=(const ReflectedValue&) = delete;

    bool Valid() const { return m_Data != nullptr; }
    void* Data() const { return m_Data; }

    template <class T>
    bool Set(const char* p_Field, const T& p_Value) {
        const auto* s_Class = reinterpret_cast<const IClassType*>(m_Type);

        for (uint16_t i = 0; m_Data && i < s_Class->m_nProperties; ++i) {
            const auto& s_Property = s_Class->m_pProperties[i];

            if (s_Property.m_pszPropertyName && std::strcmp(s_Property.m_pszPropertyName, p_Field) == 0) {
                const IType* s_FieldType = s_Property.m_propertyInfo.m_Type ? s_Property.m_propertyInfo.m_Type->GetTypeInfo() : nullptr;

                if (!s_FieldType || s_FieldType->m_nTypeSize != sizeof(T))
                    return false;

                std::memcpy(static_cast<uint8_t*>(m_Data) + s_Property.m_propertyInfo.m_nExtraData, &p_Value, sizeof(T));
                return true;
            }
        }

        return false;
    }

private:
    IType* m_Type = nullptr;
    void* m_Data = nullptr;
};
}

uint64_t SdkWorld::NpcIdOf(ZActor* p_Actor) const {
    if (!p_Actor || !m_InScene || p_Actor == m_PartnerActor)
        return 0;

    ZEntityRef s_Ref;
    p_Actor->GetID(s_Ref);

    if (!s_Ref || !s_Ref->GetType())
        return 0;

    const uint64_t s_Id = s_Ref->GetType()->m_nEntityID;
    const auto s_It = m_NpcsById.find(s_Id);
    return s_It != m_NpcsById.end() && s_It->second == p_Actor ? s_Id : 0;
}

bool SdkWorld::HitByOurPlayer(const void* p_HitInfo) const {
    // Where SHitInfo keeps m_rWeaponOwner, looked up once in the game's type registry.
    static int64_t s_Offset = -2;

    if (s_Offset == -2) {
        s_Offset = -1;
        STypeID* s_Id = (*Globals::TypeRegistry)->GetTypeID(ZString("SHitInfo"));
        const IType* s_Type = s_Id ? s_Id->GetTypeInfo() : nullptr;

        if (s_Type && s_Type->IsClass()) {
            const auto* s_Class = reinterpret_cast<const IClassType*>(s_Type);

            for (uint16_t i = 0; i < s_Class->m_nProperties; ++i) {
                const auto& s_Property = s_Class->m_pProperties[i];
                const IType* s_FieldType = s_Property.m_propertyInfo.m_Type ? s_Property.m_propertyInfo.m_Type->GetTypeInfo() : nullptr;

                if (s_Property.m_pszPropertyName && std::strcmp(s_Property.m_pszPropertyName, "m_rWeaponOwner") == 0 && s_FieldType &&
                    s_FieldType->m_nTypeSize == sizeof(ZEntityRef))
                    s_Offset = s_Property.m_propertyInfo.m_nExtraData;
            }
        }
    }

    auto s_Player = SDK()->GetLocalPlayer();

    if (s_Offset < 0 || !p_HitInfo || !s_Player)
        return false;

    ZEntityRef s_Owner;
    std::memcpy(&s_Owner, static_cast<const uint8_t*>(p_HitInfo) + s_Offset, sizeof(ZEntityRef));
    return s_Owner.GetEntity() && s_Owner.GetEntity() == s_Player.m_entityRef.GetEntity();
}

std::string SdkWorld::KnockOutTest(uint32_t p_DeathType, uint32_t p_DeathContext) {
    ZActor* s_Actor = NearestNpc(nullptr);

    if (!s_Actor)
        return "knockout: no NPC";

    m_TakedownVictim = s_Actor;
    const std::string s_Before = DescribeVictim();
    ReflectedValue s_Hit("SHitInfo");

    if (!s_Hit.Valid())
        return "knockout: SHitInfo isn't known";

    ZEntityRef s_Victim;
    s_Actor->GetID(s_Victim);
    ZEntityRef s_Owner;

    if (auto s_Player = SDK()->GetLocalPlayer())
        s_Owner = s_Player.m_entityRef;

    const bool s_Ok = s_Hit.Set("m_rHitEntity", s_Victim) && s_Hit.Set("m_rWeaponOwner", s_Owner) &&
        s_Hit.Set("m_nDeathType", p_DeathType) && s_Hit.Set("m_nDeathContext", p_DeathContext);

    const bool s_Result = Hooks::ZActor_YouGotHit->Call(static_cast<IBaseCharacter*>(s_Actor), *static_cast<const SHitInfo*>(s_Hit.Data()));
    return std::string("knockout: fields ") + (s_Ok ? "set" : "NOT set") + ", hit returned " + (s_Result ? "true" : "false") +
        " | before " + s_Before + " | after " + DescribeVictim();
}

bool SdkWorld::PacifyForPartner(ZActor* p_Actor) {
    // A real knock-out: a hit with eDT_PACIFY, as from a thrown object, so the game has it
    // unconscious (not dead, no "non-target killed"). Its events are dropped like a kill's.
    NotePartnerVictim(p_Actor);
    CrashGuards::SetPuppet(p_Actor, false); // its AI back first, for the game's own knock-out handling

    ReflectedValue s_Hit("SHitInfo");

    if (!s_Hit.Valid())
        return false;

    ZEntityRef s_Victim;
    p_Actor->GetID(s_Victim);

    if (!s_Hit.Set("m_rHitEntity", s_Victim) || !s_Hit.Set("m_rWeaponOwner", m_Partner) ||
        !s_Hit.Set("m_nDeathType", static_cast<uint32_t>(EDeathType::eDT_PACIFY)) ||
        !s_Hit.Set("m_nDeathContext", static_cast<uint32_t>(EDeathContext::eDC_NOT_HERO)))
        return false;

    s_Hit.Set("m_fImpactForce", 0.f);
    const bool s_Done = Hooks::ZActor_YouGotHit->Call(static_cast<IBaseCharacter*>(p_Actor), *static_cast<const SHitInfo*>(s_Hit.Data()));

    if (s_Done || p_Actor->IsPacified() || p_Actor->IsDead())
        g_Pacified.insert(p_Actor);

    return s_Done;
}

bool SdkWorld::KilledHere(uint64_t p_Id) const {
    const auto s_Actor = m_NpcsById.find(p_Id);

    if (s_Actor == m_NpcsById.end() || !s_Actor->second)
        return false;

    const auto s_Kill = m_KillEventsByName.find(s_Actor->second->m_sActorName.c_str());
    return s_Kill != m_KillEventsByName.end() && m_Now - s_Kill->second < 8.0;
}

void SdkWorld::NotePacified(const std::string& p_EventJson, bool p_Pacified) {
    const std::string c_Key = "\"ActorName\":\"";

    const size_t s_At = p_EventJson.find(c_Key);

    if (s_At == std::string::npos)
        return;

    const size_t s_Start = s_At + c_Key.size();
    const std::string s_Name = p_EventJson.substr(s_Start, p_EventJson.find('"', s_Start) - s_Start);

    if (!p_Pacified)
        m_KillEventsByName[s_Name] = m_Now;

    // The paired movement identifies the actor before the event's health change is
    // necessarily visible. Several actors can share the name used by the event.
    if (m_LocalVictim && FindNpc(m_LocalVictimId) == m_LocalVictim && s_Name == m_LocalVictim->m_sActorName.c_str()) {
        if (p_Pacified)
            g_Pacified.insert(m_LocalVictim);
        else {
            g_Pacified.erase(m_LocalVictim);
            g_KilledDown.insert(m_LocalVictim);
        }
        return;
    }

    // The event names the NPC only by name, and many share theirs ("John Doe"): of those, the one
    // that just went down (a knock-out) or lay knocked out (a kill), nearest our 47 (whose doing it
    // nearly always is).
    coop::Transform s_Local;
    const bool s_HaveLocal = GetLocalAvatar(s_Local);
    ZActor* s_Best = nullptr;
    float s_BestDistance = 1e9f;

    for (const auto& [s_Id, s_Actor] : m_NpcsById) {
        if (!s_Actor || s_Name != s_Actor->m_sActorName.c_str() || !s_Actor->IsDead())
            continue;

        if (g_Pacified.contains(s_Actor) == p_Pacified)
            continue;

        coop::Transform s_Xf;
        ZEntityRef s_Ref;
        s_Actor->GetID(s_Ref);
        const auto* s_Spatial = s_Ref.QueryInterface<ZSpatialEntity>();
        const float s_Distance = s_Spatial && s_HaveLocal ? coop::Distance(ToTransform(s_Spatial->GetObjectToWorldMatrix()).pos, s_Local.pos) : 1e8f;

        if (s_Distance < s_BestDistance) {
            s_Best = s_Actor;
            s_BestDistance = s_Distance;
        }
    }

    if (!s_Best)
        return;

    if (p_Pacified)
        g_Pacified.insert(s_Best);
    else
        g_Pacified.erase(s_Best);
}

bool SdkWorld::SharedName(const std::string& p_Name) const {
    if (p_Name.empty())
        return true;

    int s_Count = 0;

    for (const auto& [s_Id, s_Actor] : m_NpcsById)
        if (s_Actor && p_Name == s_Actor->m_sActorName.c_str() && ++s_Count > 1)
            return true;

    return p_Name == "John Doe" || p_Name == "Jane Doe";
}

void SdkWorld::NotePartnerVictim(ZActor* p_Actor) {
    const std::string s_Name = p_Actor->m_sActorName.c_str();

    // A name of its own picks out this NPC's events for good. A shared one, only the next event
    // with it (its own Kill or Pacify, a moment later).
    if (!SharedName(s_Name))
        m_PartnerKills.insert(s_Name);
    else
        m_PendingSharedKills.emplace_back(s_Name, m_Now + 3.0);
}

void SdkWorld::AddPartnerKillKey(const std::string& p_Key, const std::string& p_EventJson) {
    std::string s_Name;
    coop::GameEvents::String(p_EventJson, "ActorName", s_Name);

    // A shared name's repository id is shared too (the crowd's), so it isn't kept.
    for (auto s_It = m_PendingSharedKills.begin(); s_It != m_PendingSharedKills.end(); ++s_It) {
        if (s_It->first == s_Name) {
            m_PendingSharedKills.erase(s_It);
            return;
        }
    }

    if (!p_Key.empty())
        m_PartnerKills.insert(p_Key);
}

std::string SdkWorld::DescribeVictim() const {
    ZActor* s_Actor = m_TakedownVictim;

    if (!s_Actor)
        return "no victim";

    char s_Text[200];
    std::snprintf(s_Text, sizeof(s_Text), "%s: alive=%d dead=%d pacified=%d dragged=%d enabled=%d", s_Actor->m_sActorName.c_str(),
        s_Actor->IsAlive() ? 1 : 0, s_Actor->IsDead() ? 1 : 0, s_Actor->IsPacified() ? 1 : 0, s_Actor->m_bIsBeingDragged ? 1 : 0,
        s_Actor->m_bEnabled ? 1 : 0);
    return s_Text;
}

std::string SdkWorld::DumpBones(size_t p_Bytes) const {
    std::string s_Out;

    if (auto s_Player = SDK()->GetLocalPlayer())
        s_Out += BoneProbe::Dump("47", s_Player.m_pInterfaceRef, p_Bytes);

    s_Out += BoneProbe::Dump("stand-in", m_PartnerActor, p_Bytes);

    for (const auto& s_Entry : Globals::ActorManager->m_activatedActors) {
        if (s_Entry.m_pInterfaceRef && s_Entry.m_pInterfaceRef != m_PartnerActor && s_Entry.m_pInterfaceRef->m_bEnabled) {
            s_Out += BoneProbe::Dump("npc", s_Entry.m_pInterfaceRef, p_Bytes);
            break;
        }
    }

    return s_Out;
}

std::string SdkWorld::DescribeCamera() const {
    const auto s_Camera = Functions::GetCurrentCamera->Call();

    if (!s_Camera)
        return "null";

    const SMatrix s_M = s_Camera->GetObjectToWorldMatrix();
    char s_Text[320];
    std::snprintf(s_Text, sizeof(s_Text),
        "{\"pos\":[%.2f,%.2f,%.2f],\"x\":[%.3f,%.3f,%.3f],\"y\":[%.3f,%.3f,%.3f],\"z\":[%.3f,%.3f,%.3f]}",
        s_M.Trans.x, s_M.Trans.y, s_M.Trans.z, s_M.XAxis.x, s_M.XAxis.y, s_M.XAxis.z, s_M.YAxis.x, s_M.YAxis.y,
        s_M.YAxis.z, s_M.ZAxis.x, s_M.ZAxis.y, s_M.ZAxis.z);
    return s_Text;
}

std::string SdkWorld::StandInTest(const std::string& p_What) {
    if (p_What == "spawn") {
        // Test channel: exercise the real stand-in and scene-clear path without a network peer.
        coop::Transform s_Local;
        if (!GetLocalAvatar(s_Local))
            return "standin spawn: no local avatar";
        s_Local.pos.x += 2.f;
        ShowRemoteAvatar(s_Local, std::nullopt);
        return "standin spawn: " + DescribeStandIn();
    }

    if (!m_PartnerActor || !m_Partner)
        return "standin: none";

    // IActor (at ZActor +0x2E8): +0x08 enables, +0x10 disables (ZActorPickerEffectState, 3.280.0).
    using Fn = void (*)(void*);
    auto* s_Actor = reinterpret_cast<uint8_t*>(m_PartnerActor) + 0x2E8;
    void** s_Table = *reinterpret_cast<void***>(s_Actor);

    if (p_What == "disable" && m_PartnerActor->m_bEnabled)
        reinterpret_cast<Fn>(s_Table[2])(s_Actor);
    else if (p_What == "enable" && !m_PartnerActor->m_bEnabled)
        reinterpret_cast<Fn>(s_Table[1])(s_Actor);
    else if (p_What == "visible")
        m_Partner.SetProperty("m_bVisible", true);
    else if (p_What == "invisible")
        m_Partner.SetProperty("m_bVisible", false);

    return "standin " + p_What + ": " + DescribePartner();
}

void SdkWorld::RetireHelpers() {
    const bool s_Loaded = m_AiFactories || m_UnseenFactories || m_Puppet.HasFactories();

    if (!s_Loaded && !m_PartnerAi && !m_PartnerUnseen && m_BodyUnseen.empty() && m_SpentUnseen.empty() && m_Puppet.LiveHelpers() == 0)
        return;

    // Each step is logged before it runs (the black box keeps debug lines at any log level), so a
    // crash report names the step it died in.
    const auto s_Step = [](const char* p_What) { CoopLog::Fmt(coop::LogLevel::Debug, "lifetime", "%s", p_What); };

    const auto s_Ai = FactoryLifetime::DeleteThenRelease(
        m_AiBuilt,
        [&] {
            if (!m_PartnerAi)
                return 0;

            s_Step("AI modifier: letting go of the stand-in, switching off, deleting");
            m_PartnerAi.SetProperty("m_pActor", TEntityRef<IActor>());

            if (auto* s_Entity = m_PartnerAi.GetEntity())
                s_Entity->Deactivate(0);

            DeleteHelper(m_PartnerAi, m_AiBuilt);
            return 1;
        },
        [&] {
            if (m_AiFactories)
                s_Step("releasing the AI modifier's template");

            m_AiFactories.reset();
        });

    const auto s_Unseen = FactoryLifetime::DeleteThenRelease(
        m_UnseenBuilt,
        [&] {
            int s_Count = 0;
            // Switched off first (that ends its frame update), then let go of its actor.
            const auto s_Retire = [&](ZEntityRef& p_Unseen) {
                if (auto* s_Entity = p_Unseen ? p_Unseen.GetEntity() : nullptr) {
                    s_Entity->Deactivate(0);
                    p_Unseen.SetProperty("m_rActor", TEntityRef<ZActor>());
                }

                if (p_Unseen)
                    ++s_Count;

                DeleteHelper(p_Unseen, m_UnseenBuilt);
            };

            if (m_PartnerUnseen) {
                s_Step("unseen modifier: switching off, letting go of the stand-in, deleting");
                s_Retire(m_PartnerUnseen);
            }

            if (!m_BodyUnseen.empty()) {
                s_Step("body unseen modifiers: switching off, letting go, deleting");

                for (auto& [s_Id, s_Body] : m_BodyUnseen)
                    s_Retire(s_Body);

                m_BodyUnseen.clear();
            }

            if (!m_SpentUnseen.empty()) {
                s_Step("body unseen modifiers switched off earlier: deleting");

                for (auto& s_Spent : m_SpentUnseen) {
                    if (s_Spent)
                        ++s_Count;

                    DeleteHelper(s_Spent, m_UnseenBuilt);
                }

                m_SpentUnseen.clear();
            }

            return s_Count;
        },
        [&] {
            if (m_UnseenFactories)
                s_Step("releasing the perceptibility template");

            m_UnseenFactories.reset();
        });

    s_Step("steering helpers: letting go of the stand-in, switching off, deleting, releasing their classes");
    const auto s_Steering = m_Puppet.Retire();

    const int s_Deleted = s_Ai.deleted + s_Unseen.deleted + s_Steering.deleted;
    const int s_Alive = s_Ai.alive + s_Unseen.alive + s_Steering.alive;

    if (s_Alive > 0)
        CoopLog::Fmt(coop::LogLevel::Warn, "lifetime",
            "deleted %d helpers before the scene clear; %d more the mod lost track of are alive, so their templates stay loaded (AI %d, perceptibility %d, steering %d)",
            s_Deleted, s_Alive, s_Ai.alive, s_Unseen.alive, s_Steering.alive);
    else
        CoopLog::Fmt(coop::LogLevel::Info, "lifetime", "deleted %d helpers and released their templates before the scene clear", s_Deleted);
}

bool SdkWorld::GetLocalSkeleton(std::vector<int16_t>& p_Out) {
    void* s_Ours = nullptr;

    if (auto s_Player = SDK()->GetLocalPlayer())
        s_Ours = s_Player.m_pInterfaceRef->m_pMorphemeEntity.m_entityRef.QueryInterface<IBoneAnimator>();

    const uint32_t s_Bones = PoseHook::SourceBoneCount();

    if (!m_InScene || !s_Ours || s_Bones < 2)
        return false;

    // Looked for again only when our rig changes (an outfit can bring another).
    const void* s_Rig = *reinterpret_cast<void* const*>(static_cast<const uint8_t*>(s_Ours) + 0x50);

    if (s_Rig != m_LocalParentsRig || s_Bones != m_LocalParentsBones) {
        m_LocalParentsRig = s_Rig;
        m_LocalParentsBones = s_Bones;
        m_LocalParents.clear();
        const auto s_Found = RigScan::FindParents(s_Ours, s_Bones);

        if (!s_Found.empty())
            for (const int32_t s_Parent : s_Found[0].parents)
                m_LocalParents.push_back(static_cast<int16_t>(s_Parent));
        PoseHook::SetGripRig(m_LocalParents, RigScan::FindHands(s_Ours, s_Bones));
    }

    p_Out = m_LocalParents;
    return !p_Out.empty();
}

void SdkWorld::SetRemoteSkeleton(const std::vector<int16_t>& p_Parents) {
    m_RemoteParents.assign(p_Parents.begin(), p_Parents.end());

    // Matched again (hidden meanwhile) as soon as their poses are in it.
    if (m_PartnerActor) {
        ResetPartnerRig(0.05);
        m_SkeletonRematches = 0;
    }

    if (m_Trace)
        m_Trace("partner: their 47's skeleton arrived (" + std::to_string(p_Parents.size()) + " bones)");
}

std::string SdkWorld::DumpRemoteBones(size_t p_Count) const {
    std::string s_Out;

    for (size_t i = 0; i < m_RemoteBones.size() && i < p_Count; ++i) {
        char s_Line[160];
        std::snprintf(s_Line, sizeof(s_Line), "remote %2zu %7.3f %7.3f %7.3f %7.3f  pos %7.3f %7.3f %7.3f\n", i, m_RemoteBones[i].rot[0],
            m_RemoteBones[i].rot[1], m_RemoteBones[i].rot[2], m_RemoteBones[i].rot[3], m_RemoteBones[i].pos[0], m_RemoteBones[i].pos[1],
            m_RemoteBones[i].pos[2]);
        s_Out += s_Line;
    }

    return s_Out;
}

std::string SdkWorld::DescribeStandIn() const {
    if (!m_InScene)
        return "not in a mission";

    if (!m_PartnerEnabled)
        return "turned off (test channel)";

    char s_Text[160];
    const double s_PositionAge = m_PartnerWantedTime > 0.0 ? m_Now - m_PartnerWantedTime : -1.0;

    if (!m_Partner) {
        if (m_PartnerSpawnFailed)
            return "couldn't be shown: " + m_SpawnFailure;

        if (s_PositionAge < 0.0)
            return "not shown: no position from the partner yet";

        std::snprintf(s_Text, sizeof(s_Text), " (%.0f s; their last position %.1f s ago)", m_SpawnWait ? m_Now - m_SpawnWaitSince : 0.0, s_PositionAge);
        return std::string("not shown yet, waiting for ") + (m_SpawnWait ? m_SpawnWait : "the next position") + s_Text;
    }

    std::string s_Out = m_PartnerHidden ? "hidden (partner away or loading)" : m_RigHidden ? "hidden while its skeleton is matched" : "shown";
    coop::Vec3 s_At;
    coop::Transform s_Local;
    const bool s_Distance = GetPartnerPosition(s_At) && GetLocalAvatar(s_Local);

    std::snprintf(s_Text, sizeof(s_Text), ", %.0f m away, position %.1f s ago, pose %s, skeleton %s%s, wears ", s_Distance ? coop::Distance(s_At, s_Local.pos) : -1.f,
        s_PositionAge, PartnerPosed() ? "arriving" : "none", m_PartnerRig == 1 ? (m_BoneMap.empty() ? "same" : "matched") : "not matched",
        m_RemoteParents.empty() ? "" : " (sent)");
    return s_Out + s_Text + (m_StandInWears.empty() ? std::string("?") : m_StandInWears);
}

std::string SdkWorld::DescribePartner() const {
    if (!m_PartnerActor)
        return "none";

    const int32_t s_Tension = CrashGuards::TensionOf(m_PartnerActor->m_pKnowledge);

    char s_Text[512];
    std::snprintf(s_Text, sizeof(s_Text),
        "anim=%p enabled=%d activated=%d alive=%d dead=%d hidden=%d outfit=%s tension=%d icon=%d enforcer=%d%d%d "
        "muted_lines=%u/%u calmed=%u highest_wanted=%d no_close_combat=%d no_drag=%d pose_updates=%llu skipped_thinks=%u puppets=%zu",
        static_cast<void*>(m_PartnerActor->m_pAnimatedActor),
        m_PartnerActor->m_bEnabled ? 1 : 0, m_PartnerActor->m_bActorActivated ? 1 : 0,
        m_PartnerActor->IsAlive() ? 1 : 0, m_PartnerActor->IsDead() ? 1 : 0, m_PartnerActor->m_bBodyHidden ? 1 : 0,
        m_PartnerActor->m_OutfitRepositoryID.ToString().c_str(), s_Tension, m_PartnerActor->m_bHasAIIcon ? 1 : 0,
        m_PartnerActor->m_bIsActiveEnforcer ? 1 : 0, m_PartnerActor->m_bIsPotentialEnforcer ? 1 : 0,
        m_PartnerActor->m_bIsDynamicEnforcer ? 1 : 0, CrashGuards::MutedLines(), CrashGuards::AllLines(), CrashGuards::Calmed(), CrashGuards::HighestWanted(),
        m_PartnerActor->m_bUnk38 ? 1 : 0, m_PartnerActor->m_bUnk39 ? 1 : 0, static_cast<unsigned long long>(PoseHook::TargetCalls()), CrashGuards::SkippedThinks(), CrashGuards::PuppetCount());
    return s_Text;
}

void SdkWorld::ShowRemoteAvatar(const coop::Transform& p_Xf, const std::optional<coop::Transform>& p_AnimatedRoot) {
    if (!m_InScene || !m_PartnerEnabled)
        return;

    // Never an enforcer: in the partner's disguise the stand-in counted as one for that outfit
    // and saw through ours. The game may set these again, so every frame.
    if (m_PartnerActor) {
        m_PartnerActor->m_bIsActiveEnforcer = false;
        m_PartnerActor->m_bIsPotentialEnforcer = false;
        m_PartnerActor->m_bIsDynamicEnforcer = false;
        m_PartnerActor->m_bActiveSentry = false;
        // The ordinary actor picker. Window and ledge movements have their own checks
        // (see SetLedgePartner in RefreshNpcControl).
        m_PartnerActor->m_bUnk38 = true;
        m_PartnerActor->m_bUnk39 = true;
        // Its reasoning off once its AI has set itself up as a calm, living NPC (2 s after it shows).
        CrashGuards::SetKnowledge(m_PartnerActor->m_pKnowledge, m_Now - m_PartnerShownTime < 2.0);
    }


    m_PartnerSentXf = p_Xf;
    m_PartnerAnimatedRoot = p_AnimatedRoot;
    m_HasPartnerSentXf = true;

    // Horizontal speed, smoothed over a few frames, picks walk / jog / sprint.
    if (m_PartnerWantedTime > 0.0 && m_Now > m_PartnerWantedTime) {
        const float s_Dt = static_cast<float>(m_Now - m_PartnerWantedTime);
        const float s_Dx = p_Xf.pos.x - m_PartnerWanted.x, s_Dy = p_Xf.pos.y - m_PartnerWanted.y;
        const float s_Speed = std::sqrt(s_Dx * s_Dx + s_Dy * s_Dy) / s_Dt;
        const float s_Blend = std::min(1.f, s_Dt / 0.3f);
        m_PartnerSpeed += (std::min(s_Speed, 15.f) - m_PartnerSpeed) * s_Blend;

        if (s_Speed < 15.f) {
            m_PartnerVelocity.x += (s_Dx / s_Dt - m_PartnerVelocity.x) * s_Blend;
            m_PartnerVelocity.y += (s_Dy / s_Dt - m_PartnerVelocity.y) * s_Blend;
        }
    }

    m_PartnerWanted = p_Xf.pos;
    m_PartnerWantedTime = m_Now;

    if (!m_Partner) {
        if (m_PartnerSpawnFailed)
            return;

        const Spawn s_Result = SpawnPartner(p_Xf);

        if (s_Result != Spawn::Done) {
            m_PartnerSpawnFailed = s_Result == Spawn::Failed;
            return;
        }

        m_PartnerShownTime = m_Now;
    }

    if (m_PartnerHidden) {
        // Back from a leave: show the stand-in again, where the partner is now.
        if (auto* s_Spatial = m_Partner.QueryInterface<ZSpatialEntity>())
            ActorMotion::Place(s_Spatial, m_PartnerActor, ToMatrix(p_Xf));

        if (m_Trace)
            m_Trace("partner: showing again");

        m_StandInChangedAt = m_Now;

        m_Partner.SetProperty("m_bVisible", true);
        m_PartnerHidden = false;
        m_RigHidden = false; // hidden again at once if its skeleton isn't matched yet
        m_PartnerShownTime = m_Now;
    }

    // Only when it isn't already there. The stand-in is still an NPC, and its own AI would walk it
    // off (away from a body, say), so this compares with where it actually is.
    auto* s_Spatial = m_Partner.QueryInterface<ZSpatialEntity>();

    if (!s_Spatial)
        return;

    const coop::Transform s_Now = ToTransform(s_Spatial->GetObjectToWorldMatrix());

    // With the partner's skeleton pose arriving, the stand-in is placed exactly where the
    // partner is and moves like them; the AI must not walk it anywhere.
    if (PartnerPosed()) {
        if (m_Puppet.Attached())
            m_Puppet.Pause();
    }
    else if (m_PuppetMode && m_Now - m_PartnerShownTime > 1.5) {
        if (!m_Puppet.Attached() && !m_PuppetFailed) {
            if (m_PuppetRequestStart < 0.0)
                m_PuppetRequestStart = m_Now;

            const auto s_Load = m_Puppet.Request(m_Trace);

            if (s_Load == PartnerPuppet::Load::Ready)
                m_PuppetFailed = !m_Puppet.Attach(m_Partner, p_Xf, m_Trace);
            else if (s_Load == PartnerPuppet::Load::Failed || m_Now - m_PuppetRequestStart > 15.0)
                m_PuppetFailed = true;
        }

        if (m_Puppet.Attached()) {
            // Characters face their local -Y; look 10 m ahead at head height.
            const DirectX::XMVECTOR s_Q = DirectX::XMVectorSet(p_Xf.rot.x, p_Xf.rot.y, p_Xf.rot.z, p_Xf.rot.w);
            DirectX::XMFLOAT3 s_Fwd;
            DirectX::XMStoreFloat3(&s_Fwd, DirectX::XMVector3Rotate(DirectX::XMVectorSet(0.f, -1.f, 0.f, 0.f), s_Q));
            const coop::Vec3 s_Look { p_Xf.pos.x + 10.f * s_Fwd.x, p_Xf.pos.y + 10.f * s_Fwd.y, p_Xf.pos.z + 1.6f };
            m_Puppet.Resume();
            const bool s_Promoted = m_Puppet.Steer(p_Xf, m_PartnerVelocity, s_Now.pos, s_Look, m_Now);

            if (m_Now < m_TrackUntil) {
                if (FILE* s_File = std::fopen(m_TrackPath.c_str(), "a")) {
                    const coop::Vec3 s_Goal = m_Puppet.Goal();
                    std::fprintf(s_File, "%.3f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%d,%d\n", m_Now - m_TrackStart, p_Xf.pos.x,
                        p_Xf.pos.y, s_Now.pos.x, s_Now.pos.y, s_Goal.x, s_Goal.y, m_PartnerSpeed, s_Promoted ? 1 : 0, m_Puppet.SpeedLevel());
                    std::fclose(s_File);
                }
            }

            // Only a big gap (a vault, a ladder, lag) is closed by teleporting.
            if (coop::Distance(p_Xf.pos, s_Now.pos) > 8.f)
                ActorMotion::Place(s_Spatial, m_PartnerActor, ToMatrix(p_Xf));

            return;
        }
    }

    // Test channel: where it was asked to be and where it actually is, every frame.
    if (m_Now < m_TrackUntil) {
        if (FILE* s_File = std::fopen(m_TrackPath.c_str(), "a")) {
            std::fprintf(s_File, "%.4f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%d\n", m_Now - m_TrackStart, p_Xf.pos.x, p_Xf.pos.y, p_Xf.pos.z,
                s_Now.pos.x, s_Now.pos.y, s_Now.pos.z, PartnerPosed() ? 1 : 0);
            std::fclose(s_File);
        }
    }

    if (coop::Distance(p_Xf.pos, s_Now.pos) < 0.01f && coop::AngleBetween(p_Xf.rot, s_Now.rot) < 0.005f)
        return;

    // Through the game's motion component too: placed by the spatial entity alone, the stand-in
    // was turned back to a fixed rotation whenever the component wrote (ActorMotionCode.h).
    ActorMotion::Place(s_Spatial, m_PartnerActor, ToMatrix(p_Xf));
}

void SdkWorld::HideRemoteAvatar() {
    m_PartnerEquipment = {};
    m_PartnerAnimatedRoot.reset();
    m_TestEquipment.reset();
    if (!m_Partner || m_PartnerHidden)
        return;

    // Only made invisible, in place. Each of these crashed the game within a second (tested in
    // Paris, 3.280.0): deleting the live actor, teleporting it far outside the map, Deactivate().
    if (m_Trace)
        m_Trace("partner: hiding");

    // Stop posing it first: a restart tears the actor down (m_pAnimatedActor goes null) and the
    // game then crashed reading through it (HITMAN3+0x16acc2 / +0x177ad0, 3.280.0).
    PoseHook::SetTarget(nullptr);
    PoseHook::SetFinalTarget(nullptr);
    PoseHook::ClearTargetPose();
    m_PartnerHidden = true;
    m_StandInChangedAt = m_Now;

    if (!m_PartnerActor || !m_PartnerActor->m_pAnimatedActor) {
        if (m_Trace)
            m_Trace("partner: being torn down, left alone");
        return;
    }

    m_Partner.SetProperty("m_bVisible", false);

    if (m_Trace)
        m_Trace("partner: hidden");
}

void SdkWorld::SetRemoteOutfit(const coop::OutfitDesc& p_Outfit) {
    m_PartnerOutfit = p_Outfit;
    m_HasPartnerOutfit = true;

    if (m_PartnerActor)
        ApplyPartnerOutfit();
}

void SdkWorld::ClearRemoteOutfit() {
    m_PartnerOutfit = {};
    m_HasPartnerOutfit = false;
    m_PartnerOutfitWaitStart = -1.0;
    m_NextPartnerOutfitTry = -1.0;
}

// Mirrors Assets::EquipOutfit from the SDK: temporarily point the kit's "Actor" variations at
// the "HeroA" ones so the stand-in wears the outfit with 47's head, then restore them.
const TEntityRef<ZGlobalOutfitKit>* SdkWorld::FindOutfitKit(const std::string& p_RepositoryId) {
    if (p_RepositoryId.empty())
        return nullptr;

    const auto s_It = Globals::ContentKitManager->m_repositoryGlobalOutfitKits.find(ZRepositoryID(ZString(p_RepositoryId)));
    return s_It == Globals::ContentKitManager->m_repositoryGlobalOutfitKits.end() ? nullptr : &s_It->second;
}

// Pick an outfit kit with valid NPC behaviour. The stand-in can render the actual suit using
// this kit's actor variation without giving its AI the player-only outfit kit.
coop::OutfitDesc SdkWorld::StandInOutfit(const coop::OutfitDesc& p_Wanted) {
    const auto* s_Wanted = FindOutfitKit(p_Wanted.repositoryId);

    if (s_Wanted && s_Wanted->m_pInterfaceRef && (!s_Wanted->m_pInterfaceRef->m_bIsHitmanSuit || m_HeroSuitStandIn))
        return p_Wanted;

    // Looked for at most once a second while there is none: a mission that starts with no NPC in it
    // (Hawke's Bay) searched, and logged, every frame.
    if (!m_HasCivilianOutfit && m_Now - m_CivilianSearchAt >= 1.0) {
        m_CivilianSearchAt = m_Now;
        std::unordered_map<ZGlobalOutfitKit*, std::pair<int, ZActor*>> s_Counts;
        const auto Count = [&](ZActor* s_Actor, bool p_EnabledOnly) {
            ZGlobalOutfitKit* s_Kit = s_Actor ? s_Actor->m_rOutfit.m_pInterfaceRef : nullptr;

            if (!s_Kit || s_Actor == m_PartnerActor || (p_EnabledOnly && !s_Actor->m_bEnabled) || s_Kit->m_bIsHitmanSuit)
                return;

            // Civilian outfits first; any other NPC outfit only if the mission has no civilians,
            // because an NPC in one of 47's suits crashes the game when it sees a kill.
            const bool s_Civilian = s_Kit->m_eActorType == EActorType::eAT_Civilian && !s_Kit->m_bWeaponsAllowed;
            auto& s_Count = s_Counts[s_Kit];
            s_Count.first += s_Civilian ? 1000 : 1;
            s_Count.second = s_Actor;
        };

        for (const auto& s_Entry : Globals::ActorManager->m_activatedActors)
            Count(s_Entry.m_pInterfaceRef, true);

        // None in the mission yet (Hawke's Bay starts empty, 35 waiting to come in): any of the
        // mission's actors, in or not.
        if (s_Counts.empty())
            for (const auto& s_Ref : Globals::ActorManager->m_aActors)
                Count(s_Ref.m_pInterfaceRef, false);

        int s_BestScore = -1;

        for (const auto& [s_Kit, s_Count] : s_Counts) {
            // Prefer outfits 47 can wear: they have the HeroA variations that carry his head.
            const int s_Score = s_Count.first + (s_Kit->m_bHeroDisguiseAvailable ? 100000 : 0) + (s_Kit->m_bIsFemale ? 0 : 200000);

            if (s_Score > s_BestScore) {
                s_BestScore = s_Score;
                m_CivilianOutfit.repositoryId = OutfitKitToRepositoryId(s_Kit);
                m_CivilianOutfit.charset = s_Count.second->m_nOutfitCharset;
                m_CivilianOutfit.variation = 0; // the first variation is the one with a 47 version
            }
        }

        m_HasCivilianOutfit = s_BestScore >= 0 && !m_CivilianOutfit.repositoryId.empty();

        if (m_Trace && (m_HasCivilianOutfit || !m_CivilianNoneTold)) {
            m_CivilianNoneTold = !m_HasCivilianOutfit;
            m_Trace("partner: stand-in outfit for 47's suits: " + (m_HasCivilianOutfit ? m_CivilianOutfit.repositoryId : "none found (looking again every second)"));
        }
    }

    return m_HasCivilianOutfit ? m_CivilianOutfit : p_Wanted;
}

void SdkWorld::ApplyPartnerOutfit() {
    m_NextPartnerOutfitTry = -1.0;
    const coop::OutfitDesc s_Use = StandInOutfit(m_PartnerOutfit);
    const auto* s_KitPtr = FindOutfitKit(s_Use.repositoryId);
    const auto* s_Wanted = FindOutfitKit(m_PartnerOutfit.repositoryId);

    if (!s_KitPtr || !s_KitPtr->m_pInterfaceRef || !s_Wanted || !s_Wanted->m_pInterfaceRef) {
        m_NextPartnerOutfitTry = m_Now + 1.0;
        return;
    }

    const auto s_Variations = [](ZGlobalOutfitKit& p_Kit, int p_Charset, ECharSetCharacterType p_Type) -> ZCharsetCharacterType* {
        if (p_Charset < 0 || static_cast<size_t>(p_Charset) >= p_Kit.m_aCharSets.size())
            return nullptr;

        const auto* s_Collection = p_Kit.m_aCharSets[p_Charset].m_pInterfaceRef;
        const size_t s_Type = static_cast<size_t>(p_Type);
        return s_Collection && s_Type < s_Collection->m_aCharacters.size() ? s_Collection->m_aCharacters[s_Type].m_pInterfaceRef : nullptr;
    };

    auto& s_Kit = *s_KitPtr->m_pInterfaceRef;
    auto* s_ActorType = s_Variations(s_Kit, s_Use.charset, ECharSetCharacterType::ECSCT_Actor);
    auto* s_HeroType = s_Variations(*s_Wanted->m_pInterfaceRef, m_PartnerOutfit.charset, ECharSetCharacterType::ECSCT_HeroA);
    const bool s_UsesCarrier = s_Use.repositoryId != m_PartnerOutfit.repositoryId;

    if ((!m_HeroSuitStandIn && s_Kit.m_bIsHitmanSuit) || !s_ActorType || !s_ActorType->m_aVariations.size()) {
        m_NextPartnerOutfitTry = m_Now + 1.0;
        return;
    }

    const int s_ActorIndex = s_Use.variation >= 0 && static_cast<size_t>(s_Use.variation) < s_ActorType->m_aVariations.size() ? s_Use.variation : 0;
    auto* s_ActorVariant = s_ActorType->m_aVariations[s_ActorIndex].m_pInterfaceRef;
    ZOutfitVariation* s_HeroVariant = nullptr;

    if (s_HeroType && s_HeroType->m_aVariations.size()) {
        const int s_Index = m_PartnerOutfit.variation >= 0 && static_cast<size_t>(m_PartnerOutfit.variation) < s_HeroType->m_aVariations.size() ?
            m_PartnerOutfit.variation : 0;
        s_HeroVariant = s_HeroType->m_aVariations[s_Index].m_pInterfaceRef;
    }

    if (s_UsesCarrier && (!s_ActorVariant || !s_HeroVariant)) {
        m_NextPartnerOutfitTry = m_Now + 1.0;
        return;
    }

    // The SDK's outfit application resolves the variation during the call. Only this slot is
    // borrowed, and the NPC kit's behaviour, profiles and animations stay on the stand-in.
    struct RestoreVariation {
        ZOutfitVariation* slot;
        ZRuntimeResourceID original;
        ~RestoreVariation() { if (slot) slot->m_Outfit = original; }
    } s_Restore { s_ActorVariant && s_HeroVariant ? s_ActorVariant : nullptr, {} };

    if (s_Restore.slot)
        s_Restore.original = std::exchange(s_ActorVariant->m_Outfit, s_HeroVariant->m_Outfit);

    Functions::ZActor_SetOutfit->Call(m_PartnerActor, *s_KitPtr, s_Use.charset, s_ActorIndex, false);
    m_StandInWears = m_PartnerOutfit.repositoryId;

    // Matched again for the new body (see CheckPartnerSkeleton), hidden meanwhile.
    ResetPartnerRig(0.5);
    m_SkeletonRematches = 0;

}

void SdkWorld::ResetPartnerRig(double p_CheckIn) {
    // Not even one more frame with the old match on the new body.
    PoseHook::ClearTargetPose();
    m_PartnerRig = 0;
    m_PartnerRigCheckAt = m_Now + p_CheckIn;
    m_RigParents.clear();
    m_BoneMap.clear();
    PoseHook::SetTargetMap({});
    PoseHook::SetTargetMask({});
}

void SdkWorld::CheckPartnerSkeleton() {
    if (!m_PartnerActor || m_PartnerRig != 0 || m_Now < m_PartnerRigCheckAt)
        return;

    // Decided by the two skeletons' layouts (their parent tables), never by comparing poses: those
    // differ whenever the two are doing different things, and 0.5.1 waited for them to match,
    // leaving the stand-in to its own AI meanwhile (it yelled, fled and snapped back).
    const uint32_t s_TargetBones = PoseHook::TargetBoneCount();
    const uint32_t s_SourceBones = PoseHook::SourceBoneCount();
    void* s_Ours = nullptr;

    if (auto s_Player = SDK()->GetLocalPlayer())
        s_Ours = s_Player.m_pInterfaceRef->m_pMorphemeEntity.m_entityRef.QueryInterface<IBoneAnimator>();

    // The partner's own skeleton when they sent it (and their poses are in that layout yet);
    // else ours, as before they could send it.
    const bool s_HaveRemote = !m_RemoteParents.empty();

    if (s_HaveRemote && m_RemoteParents.size() != m_RemoteBones.size() && m_Now - m_PartnerRigCheckAt < 2.0)
        return;

    if (s_TargetBones > 1 && (s_HaveRemote || (s_SourceBones > 1 && s_Ours))) {
        const auto s_Theirs = RigScan::FindParents(AnimatorOf(m_PartnerActor), s_TargetBones);
        std::vector<RigScan::Found> s_Hero;

        if (s_HaveRemote)
            s_Hero.push_back({ "sent by the partner", m_RemoteParents, 2 });
        else
            s_Hero = RigScan::FindParents(s_Ours, s_SourceBones);

        if (!s_Theirs.empty() && !s_Hero.empty()) {
            // NPC skeletons lack one of 47's bones (26), so every later bone was one index off and
            // limbs got their neighbours' poses: matched bone for bone instead.
            m_RigParents = s_Theirs[0].parents;
            m_BoneMap = s_Theirs[0].parents == s_Hero[0].parents ? std::vector<int32_t> {} : MatchBones(s_Hero[0].parents, s_Theirs[0].parents);
            PoseHook::SetTargetMap(m_BoneMap);
            m_PartnerRig = 1;
            m_PartnerRigReadyAt = m_Now;

            if (m_Trace) {
                // How far its own pose is from the partner's, bone for bone as mapped (both
                // standing: a few; a rig whose bones are oriented differently: many).
                std::vector<PoseHook::Bone> s_Native, s_Mapped;
                PoseHook::TargetNativePose(s_Native);

                for (size_t j = 0; j < s_Native.size(); ++j) {
                    const int32_t s_From = m_BoneMap.empty() ? static_cast<int32_t>(j) : m_BoneMap[j];
                    s_Mapped.push_back(s_From >= 0 && static_cast<size_t>(s_From) < m_RemoteBones.size() ? m_RemoteBones[s_From] : s_Native[j]);
                }

                m_Trace(std::string(m_BoneMap.empty() ? "partner: skeleton is the same as 47's" : "partner: skeleton matched to 47's bone for bone") +
                    " (" + std::to_string(s_TargetBones) + " bones, partner's 47 " + std::to_string(s_Hero[0].parents.size()) +
                    (s_HaveRemote ? " as they sent it, " : " taken as ours, ") +
                    std::to_string(CountDisagreeing(s_Native, s_Mapped)) + " apart from its own pose)");
            }

            return;
        }
    }

    // Skeletons not readable yet: try again shortly, and after 5 s pose as it is.
    if (m_Now - m_PartnerRigCheckAt < 5.0)
        return;

    m_PartnerRig = 1;
    m_PartnerRigReadyAt = m_Now;

    if (m_Trace)
        m_Trace("partner: skeletons couldn't be read, posing bone for bone by index");
}

bool SdkWorld::IsPartnerActor(const void* p_Character) const {
    return m_PartnerActor && p_Character && static_cast<const void*>(m_PartnerActor) == p_Character;
}

void SdkWorld::ListNpcs(std::vector<coop::NpcState>& p_Out) const {
    m_NpcsById.clear();
    m_DisabledBodies.clear();

    if (!m_InScene)
        return;

    const bool s_RefreshRoots = m_PresenceSynced && m_Now >= m_NextRootSources;
    std::vector<void*> s_RootSources;
    if (s_RefreshRoots)
        m_NextRootSources = m_Now + 0.25;

    // Entity ids come from the mission's templates, so the same NPC has the same id on both machines.
    // An id shared by two actors (one template instanced twice) can't be matched up reliably
    // between the machines, so those actors aren't synced at all.
    auto& s_IdCount = m_IdCountScratch;
    s_IdCount.clear();

    for (const auto& s_Entry : Globals::ActorManager->m_activatedActors) {
        if (s_Entry.m_pInterfaceRef && s_Entry.m_pInterfaceRef != m_PartnerActor && s_Entry.m_entityRef &&
            s_Entry.m_entityRef->GetType())
            ++s_IdCount[s_Entry.m_entityRef->GetType()->m_nEntityID];
    }

    // Disabled actors are pooled NPCs that haven't entered the mission yet (Paris has 30, parked
    // under the map). They aren't dead, so they're left out until the game enables them.

    size_t s_Shared = 0, s_Disabled = 0;

    for (const auto& s_Entry : Globals::ActorManager->m_activatedActors) {
        ZActor* s_Actor = s_Entry.m_pInterfaceRef;

        if (!s_Actor || s_Actor == m_PartnerActor || !s_Entry.m_entityRef || !s_Entry.m_entityRef->GetType())
            continue;

        const uint64_t s_Id = s_Entry.m_entityRef->GetType()->m_nEntityID;

        if (!s_Actor->m_bEnabled) {
            if (s_IdCount[s_Id] == 1 && m_Bodies.contains(s_Id))
                m_DisabledBodies.emplace(s_Id, s_Actor);

            ++s_Disabled;
            continue;
        }

        if (s_IdCount[s_Id] > 1) {
            ++s_Shared;
            continue;
        }

        const auto* s_Spatial = s_Entry.m_entityRef.QueryInterface<ZSpatialEntity>();

        if (!s_Spatial)
            continue;

        coop::NpcState s_State;
        s_State.id = s_Id;
        s_State.xf = ToTransform(s_Spatial->GetObjectToWorldMatrix());
        s_State.flags = (Dead(s_Actor) ? 0 : coop::NpcFlag_Alive) | (Pacified(s_Actor) ? coop::NpcFlag_Pacified : 0);
        s_State.tension = static_cast<uint8_t>(std::clamp<int32_t>(CrashGuards::TensionOf(s_Actor->m_pKnowledge), 0, 255));

        if (s_State.flags == coop::NpcFlag_Alive && m_StoryActors.contains(s_Id))
            s_State.flags |= coop::NpcFlag_StoryScene;

        if (m_PresenceSynced && s_State.Alive() && !(s_State.flags & coop::NpcFlag_Pacified)) {
            auto* s_Inner = AnimatorOf(s_Actor);
            auto* s_Final = PoseHook::BodyAnimator(s_Actor);
            if (s_RefreshRoots) {
                if (s_Inner)
                    s_RootSources.push_back(s_Inner);
                if (s_Final && s_Final != s_Inner)
                    s_RootSources.push_back(s_Final);
            }
            if (const auto s_Root = PoseHook::WorldRoot(s_Final, s_State.xf, s_Inner)) {
                s_State.flags |= coop::NpcFlag_AnimatedRoot;
                s_State.rootRotation = s_Root->rot;
                s_State.rootOffset = s_Root->pos - s_State.xf.pos;
            }
        }

        m_NpcsById[s_Id] = s_Actor;
        p_Out.push_back(s_State);
    }

    if (s_RefreshRoots)
        PoseHook::SetRootSources(s_RootSources);

    // What can't be shared at all, told when it changes: NPCs left out here are on their own in
    // each game (a mission with many actors sharing an id has that many never in sync).
    if (m_Now >= m_NextListLog && (p_Out.size() != m_ListLogged[0] || s_Shared != m_ListLogged[1] || s_Disabled != m_ListLogged[2]) &&
        CoopLog::On(coop::LogLevel::Info)) {
        m_NextListLog = m_Now + 10.0;
        CoopLog::Fmt(coop::LogLevel::Info, "npcs", "%zu NPCs can be shared; %zu left out (actors sharing an id: they never sync), %zu not in the mission yet",
            p_Out.size(), s_Shared, s_Disabled);
        m_ListLogged[0] = p_Out.size();
        m_ListLogged[1] = s_Shared;
        m_ListLogged[2] = s_Disabled;
    }
}

bool SdkWorld::GetPartnerPosition(coop::Vec3& p_Out) const {
    if (!m_Partner)
        return false;

    const auto* s_Spatial = m_Partner.QueryInterface<ZSpatialEntity>();

    if (!s_Spatial)
        return false;

    p_Out = ToTransform(s_Spatial->GetObjectToWorldMatrix()).pos;
    return true;
}

std::string SdkWorld::DescribeNotAliveNpcs() const {
    std::string s_Out;
    int s_Count = 0;

    for (const auto& s_Entry : Globals::ActorManager->m_activatedActors) {
        ZActor* s_Actor = s_Entry.m_pInterfaceRef;

        if (!s_Actor || s_Actor->IsAlive() || !s_Entry.m_entityRef || !s_Entry.m_entityRef->GetType())
            continue;

        const auto* s_Spatial = s_Entry.m_entityRef.QueryInterface<ZSpatialEntity>();
        const auto s_Pos = s_Spatial ? ToTransform(s_Spatial->GetObjectToWorldMatrix()).pos : coop::Vec3 {};
        char s_Line[256];
        std::snprintf(s_Line, sizeof(s_Line),
            "npc %016llx dead=%d enabled=%d activated=%d hidden=%d startEnabled=%d at (%.1f, %.1f, %.1f)\n",
            static_cast<unsigned long long>(s_Entry.m_entityRef->GetType()->m_nEntityID), s_Actor->IsDead() ? 1 : 0,
            s_Actor->m_bEnabled ? 1 : 0, s_Actor->m_bActorActivated ? 1 : 0, s_Actor->m_bBodyHidden ? 1 : 0,
            s_Actor->m_bStartEnabled ? 1 : 0, s_Pos.x, s_Pos.y, s_Pos.z);
        s_Out += s_Line;
        ++s_Count;
    }

    return std::to_string(s_Count) + " actors not alive\n" + s_Out;
}

void SdkWorld::CollectAlerts(std::vector<coop::NpcAlert>& p_Out) {
    for (const auto& [s_Id, s_Npc] : m_NpcsById) {
        if (!s_Npc || s_Npc == m_PartnerActor || !s_Npc->m_bEnabled || ActorDown(s_Npc) || p_Out.size() >= coop::kMaxAlerts)
            continue;

        const int32_t s_Tension = CrashGuards::TensionOf(s_Npc->m_pKnowledge);

        // Only what our game came to by itself: an NPC we keep alert for the partner is theirs,
        // and so is a puppet's level (its AI runs in the partner's game). A level we raised for
        // them, told back as ours, kept both games' guards up for the rest of the mission.
        if (s_Tension <= static_cast<int32_t>(EGameTension::EGT_Ambient) ||
            s_Tension <= CrashGuards::AlertFloor(s_Npc->m_pKnowledge) || m_SessionPuppets.count(s_Id))
            continue;

        if (const auto s_Raised = m_RaisedForPeer.find(s_Id); s_Raised != m_RaisedForPeer.end() && s_Tension <= s_Raised->second)
            continue;

        p_Out.push_back({ s_Id, static_cast<uint8_t>(std::min<int32_t>(s_Tension, 255)) });
    }
}

void SdkWorld::ApplyPeerAlerts(const std::vector<coop::NpcAlert>& p_Alerts) {
    // At most "alerted": the partner's guards searching or hunting for them make ours alert and
    // searching too, but never hunting or fighting our 47 for what the partner did.
    constexpr int32_t c_Cap = static_cast<int32_t>(EGameTension::EGT_AlertedHigh);
    std::vector<std::pair<const void*, int32_t>> s_Floors;

    for (const auto& s_Alert : p_Alerts) {
        ZActor* s_Npc = FindNpc(s_Alert.id);

        if (!s_Npc || s_Npc == m_PartnerActor || !s_Npc->m_pKnowledge || ActorDown(s_Npc))
            continue;

        const int32_t s_Floor = std::min<int32_t>(s_Alert.tension, c_Cap);
        s_Floors.emplace_back(s_Npc->m_pKnowledge, s_Floor);

        if (CrashGuards::TensionOf(s_Npc->m_pKnowledge) < s_Floor) {
            Hooks::ZKnowledge_SetGameTension->Call(s_Npc->m_pKnowledge, static_cast<EGameTension>(s_Floor));
            m_RaisedForPeer[s_Alert.id] = s_Floor;
        }
        else if (const auto s_It = m_RaisedForPeer.find(s_Alert.id); s_It != m_RaisedForPeer.end())
            s_It->second = std::max(s_It->second, s_Floor);
    }

    // The partner's alert is over for these: let ours down again, unless our own AI has since
    // gone further by itself (a puppet's always: its AI doesn't run here, nothing else would).
    m_PeerAlertsAt = m_Now;

    for (auto s_It = m_RaisedForPeer.begin(); s_It != m_RaisedForPeer.end();) {
        const bool s_Still = std::any_of(p_Alerts.begin(), p_Alerts.end(), [&](const coop::NpcAlert& a) { return a.id == s_It->first; });

        if (s_Still) {
            ++s_It;
            continue;
        }

        if (ZActor* s_Npc = FindNpc(s_It->first); s_Npc && s_Npc->m_pKnowledge && !ActorDown(s_Npc)) {
            const int32_t s_Now = CrashGuards::TensionOf(s_Npc->m_pKnowledge);

            if (m_SessionPuppets.count(s_It->first) || s_Now <= s_It->second)
                Hooks::ZKnowledge_SetGameTension->Call(s_Npc->m_pKnowledge, EGameTension::EGT_Ambient);
        }

        s_It = m_RaisedForPeer.erase(s_It);
    }

    // Held a little longer than the partner sends (every 0.2 s), so a lost packet changes nothing.
    CrashGuards::SetAlertFloors(s_Floors, 1000);

    if (m_Trace && (s_Floors.empty() != (m_PeerAlertCount == 0)))
        m_Trace("alerts: " + std::to_string(s_Floors.size()) + " NPCs kept alert for the partner");

    m_PeerAlertCount = s_Floors.size();
}

ZActor* SdkWorld::FindNpc(uint64_t p_Id) const {
    const auto s_It = m_NpcsById.find(p_Id);
    return s_It == m_NpcsById.end() ? nullptr : s_It->second;
}

bool SdkWorld::CanSampleNpc(ZActor* p_Actor) const {
    return p_Actor && p_Actor->m_bEnabled && p_Actor != m_LocalVictim && p_Actor != m_RemoteVictim &&
        !ActorDown(p_Actor) && !p_Actor->m_bIsBeingDragged && !p_Actor->m_bIsBeingDumped;
}

bool SdkWorld::CanDriveNpc(ZActor* p_Actor) const {
    // Not one 47's move named in the last moments either (LocalPairGates::RecentCandidates).
    return CanSampleNpc(p_Actor) && p_Actor != FindNpc(m_SubdueTargetId) &&
        !m_RecentCandidates.Any([&](uint64_t p_Id) { return FindNpc(p_Id) == p_Actor; });
}

void SdkWorld::ClearNpcMotion(uint64_t p_Id) {
    ClearNpcPose(p_Id);
    if (const auto s_Pin = m_NpcPins.find(p_Id); s_Pin != m_NpcPins.end()) {
        PoseHook::ClearPin(s_Pin->second.animator);
        PoseHook::ClearPin(s_Pin->second.innerAnimator);
        m_NpcPins.erase(s_Pin);
    }
}

coop::NpcPlacement SdkWorld::SetNpcTransform(uint64_t p_Id, const coop::Transform& p_Xf, std::optional<coop::Transform> p_Root) {
    ZActor* s_Actor = FindNpc(p_Id);

    if (!CanDriveNpc(s_Actor)) {
        ClearNpcMotion(p_Id);
        return s_Actor ? coop::NpcPlacement::Protected : coop::NpcPlacement::Missing;
    }

    ZEntityRef s_Ref;
    s_Actor->GetID(s_Ref);

    // Pinned there too (PoseHook.h): the game's own movement code may turn or shift the body
    // after this, on the NPC's last orders.
    if (m_SessionPuppets.contains(p_Id)) {
        NpcPin& s_Pin = m_NpcPins[p_Id];
        if (s_Pin.actor == s_Actor) {
            coop::Transform s_Actual;
            if (ActorTransform(s_Actor, s_Actual)) {
                const float s_Error = coop::Distance(s_Actual.pos, s_Pin.xf.pos);
                if (!(s_Error <= 0.5f))
                    s_Pin.stability = {};
                if ((s_Error > 0.1f || p_Id == m_StoryProbe.id) && m_Now >= s_Pin.nextLog) {
                    CoopLog::Fmt(coop::LogLevel::Debug, "motion",
                        "before %016llx drift=%.3f rows=%02x puppet=%d scene=%d", p_Id, s_Error,
                        ActorMotion::PendingRows(s_Actor, ToMatrix(s_Pin.xf)), int(CrashGuards::IsPuppet(s_Actor)),
                        int(m_StoryActors.contains(p_Id)));
                    s_Pin.nextLog = m_Now + 0.5;
                }
            }
            else
                s_Pin.stability = {};
        }
        if (s_Pin.actor != s_Actor)
            s_Pin.stability = {};
        s_Pin.actor = s_Actor;

        void* s_Animator = NpcAnimatorOf(s_Actor);
        void* s_Inner = AnimatorOf(s_Actor);
        if (s_Inner == s_Animator)
            s_Inner = nullptr;
        if (s_Pin.animator != s_Animator)
            PoseHook::ClearPin(s_Pin.animator);
        if (s_Pin.innerAnimator != s_Inner || !p_Root)
            PoseHook::ClearPin(s_Pin.innerAnimator);
        s_Pin.animator = s_Animator;
        s_Pin.innerAnimator = s_Inner;

        s_Pin.xf = p_Xf;
        s_Pin.animatedRoot = p_Root;
        s_Pin.at = m_Now;
    }
    else
        ClearNpcMotion(p_Id);

    if (auto* s_Spatial = s_Ref.QueryInterface<ZSpatialEntity>()) {
        // Test (pintest): the body is put down turned, the pin stays true. Drawn right all the same.
        if (m_PinTestYaw != 0.f) {
            coop::Transform s_Turned = p_Xf;
            const float s_Half = m_PinTestYaw * 0.00872665f;
            const coop::Quat s_Yaw { 0.f, 0.f, std::sin(s_Half), std::cos(s_Half) };
            const coop::Quat q = p_Xf.rot;
            s_Turned.rot = coop::Normalize({ s_Yaw.w * q.x + s_Yaw.x * q.w + s_Yaw.y * q.z - s_Yaw.z * q.y,
                s_Yaw.w * q.y - s_Yaw.x * q.z + s_Yaw.y * q.w + s_Yaw.z * q.x,
                s_Yaw.w * q.z + s_Yaw.x * q.y - s_Yaw.y * q.x + s_Yaw.z * q.w,
                s_Yaw.w * q.w - s_Yaw.x * q.x - s_Yaw.y * q.y - s_Yaw.z * q.z });
            ActorMotion::Place(s_Spatial, s_Actor, ToMatrix(s_Turned));
            return coop::NpcPlacement::Applied;
        }

        const auto s_Actual = ToTransform(s_Spatial->GetObjectToWorldMatrix());
        const auto s_Target = ToMatrix(p_Xf);
        if (coop::Distance(s_Actual.pos, p_Xf.pos) > 0.015f || coop::AngleBetween(s_Actual.rot, p_Xf.rot) > 0.01f ||
            (m_SessionPuppets.contains(p_Id) && ActorMotion::PendingMove(s_Actor, s_Target))) {
            ActorMotion::Place(s_Spatial, s_Actor, s_Target);
            const auto s_After = ToTransform(s_Spatial->GetObjectToWorldMatrix());
            if (!ActorMotionCode::ConfirmPlacement(coop::Distance(s_After.pos, p_Xf.pos), [&] { ClearNpcMotion(p_Id); }))
                return coop::NpcPlacement::Rejected;
            if (m_SessionPuppets.contains(p_Id) && ActorMotion::PendingMove(s_Actor, s_Target)) {
                ClearNpcMotion(p_Id);
                return coop::NpcPlacement::Rejected;
            }
        }
        return coop::NpcPlacement::Applied;
    }
    ClearNpcMotion(p_Id);
    return coop::NpcPlacement::Missing;
}

bool SdkWorld::CanResumeNpc(uint64_t p_Id) const {
    const auto s_Pin = m_NpcPins.find(p_Id);
    auto* s_Actor = FindNpc(p_Id);
    return s_Pin != m_NpcPins.end() && s_Pin->second.actor == s_Actor && CanDriveNpc(s_Actor) &&
        CrashGuards::IsPuppet(s_Actor) && s_Pin->second.stability.Ready(m_Now);
}

// For diagnostics only. A static surface may be a table or a lower floor.
// Never use a collision hit as a navigation target.
static std::optional<float> StaticSurfaceZ(coop::Vec3 p_Pos) {
    if (!Globals::CollisionManager || !*Globals::CollisionManager ||
        !std::isfinite(p_Pos.x) || !std::isfinite(p_Pos.y) || !std::isfinite(p_Pos.z))
        return {};
    ZRayQueryInput s_Input {
        .m_vFrom = float4(p_Pos.x, p_Pos.y, p_Pos.z + .25f, 1.f),
        .m_vTo = float4(p_Pos.x, p_Pos.y, p_Pos.z - 15.f, 1.f),
        .m_eType = ECollidablesType::ECST_STATIC_ONLY
    };
    ZRayQueryOutput s_Output {};
    if ((*Globals::CollisionManager)->RayCastClosestHit(s_Input, &s_Output) && s_Output.m_bHasHit &&
        std::isfinite(s_Output.m_vPosition.z))
        return s_Output.m_vPosition.z;
    return {};
}

// A separate game-thread update samples the interval between consecutive
// network placements. Never retain a spatial interface across scene changes.
void SdkWorld::CheckNpcMotion() {
    if (!m_InScene || m_NpcPins.empty() || !Globals::ActorManager)
        return;
    for (const auto& s_Entry : Globals::ActorManager->m_activatedActors) {
        if (!s_Entry.m_entityRef || !s_Entry.m_entityRef->GetType())
            continue;
        const auto s_Id = s_Entry.m_entityRef->GetType()->m_nEntityID;
        const auto s_It = m_NpcPins.find(s_Id);
        if (s_It == m_NpcPins.end())
            continue;
        auto& s_Pin = s_It->second;
        auto* s_Actor = s_Entry.m_pInterfaceRef;
        if (!s_Actor || s_Pin.actor != s_Actor || s_Pin.at != m_Now || !m_SessionPuppets.contains(s_Id) ||
            !CanDriveNpc(s_Actor) || !CrashGuards::IsPuppet(s_Actor))
            continue;
        auto* s_Spatial = s_Entry.m_entityRef.QueryInterface<ZSpatialEntity>();
        if (!s_Spatial)
            continue;
        const auto s_Target = ToMatrix(s_Pin.xf);
        const auto s_Pos = ToTransform(s_Spatial->GetObjectToWorldMatrix()).pos;
        const auto s_Error = coop::Distance(s_Pos, s_Pin.xf.pos);
        ActorMotionCode::Heights s_Heights;
        const auto s_Rows = ActorMotion::PendingRows(s_Actor, s_Target, &s_Heights);
        const auto s_Drift = ActorMotionCode::Classify(s_Error, s_Rows != 0, true);
        if (s_Drift != ActorMotionCode::Drift::Stable)
            ActorMotion::Place(s_Spatial, s_Actor, s_Target);
        const auto s_After = s_Drift == ActorMotionCode::Drift::Stable ? s_Pos : ToTransform(s_Spatial->GetObjectToWorldMatrix()).pos;
        const auto s_AfterRows = s_Drift == ActorMotionCode::Drift::Stable ? 0u : ActorMotion::PendingRows(s_Actor, s_Target);
        const float s_Residual = coop::Distance(s_After, s_Pin.xf.pos);
        s_Pin.stability.Observe(m_Now, s_Error, s_Residual, s_AfterRows);
        if (LogEnabled(coop::LogLevel::Debug) &&
            (s_Error > 0.1f || s_AfterRows || s_Id == m_StoryProbe.id || m_StoryTalkTargets.contains(s_Id)) &&
            m_Now >= s_Pin.nextStageLog) {
            const auto s_Root = PoseHook::WorldRoot(s_Pin.animator, s_Pin.xf, s_Pin.innerAnimator);
            const auto s_Surface = StaticSurfaceZ(s_Pin.xf.pos);
            CoopLog::Fmt(coop::LogLevel::Debug, "motion",
                "checkpoint %016llx drift=%.3f rows=%02x corrected=%.3f rowsAfter=%02x localZ=%.3f ownerZ=%.3f "
                "afterZ=%.3f deltaXY=%.3f,%.3f root=%d rootZ=%.3f sentRoot=%d sentRootZ=%.3f stable=%d scene=%d "
                "component=%d inputZ=%.3f outputZ=%.3f cachedZ=%.3f surface=%d surfaceZ=%.3f",
                s_Id, s_Error, s_Rows, s_Residual, s_AfterRows, s_Pos.z, s_Pin.xf.pos.z, s_After.z,
                s_Pos.x - s_Pin.xf.pos.x, s_Pos.y - s_Pin.xf.pos.y, int(!!s_Root), s_Root ? s_Root->pos.z : 0.f,
                int(!!s_Pin.animatedRoot), s_Pin.animatedRoot ? s_Pin.animatedRoot->pos.z : 0.f,
                int(s_Pin.stability.Ready(m_Now)), int(m_StoryActors.contains(s_Id)), int(s_Heights.valid),
                s_Heights.input, s_Heights.output, s_Heights.cached, int(!!s_Surface), s_Surface.value_or(0.f));
            s_Pin.nextStageLog = m_Now + 0.5;
        }
    }
}

void SdkWorld::FlushNpcPins() {
    m_PinScratch.clear();

    for (auto s_It = m_NpcPins.begin(); s_It != m_NpcPins.end();) {
        if (!m_InScene || !CanDriveNpc(FindNpc(s_It->first)) || !m_SessionPuppets.contains(s_It->first) ||
            m_Now - s_It->second.at > 0.5) {
            ClearNpcPose(s_It->first);
            s_It = m_NpcPins.erase(s_It);
            continue;
        }

        if (s_It->second.animator) {
            const coop::Transform& s_Xf = s_It->second.xf;
            m_PinScratch.push_back({ s_It->second.animator, { s_Xf.rot.x, s_Xf.rot.y, s_Xf.rot.z, s_Xf.rot.w },
                { s_Xf.pos.x, s_Xf.pos.y, s_Xf.pos.z } });
            if (const auto& s_Root = s_It->second.animatedRoot) {
                m_PinScratch.back().worldRotation = s_Root->rot;
                m_PinScratch.back().worldPosition = s_Root->pos;
            }
            if (s_It->second.innerAnimator && s_It->second.animatedRoot) {
                auto s_Pin = m_PinScratch.back();
                s_Pin.animator = s_It->second.innerAnimator;
                m_PinScratch.push_back(s_Pin);
            }
        }

        ++s_It;
    }

    if (m_HasPartnerSentXf && !m_PartnerHidden && (m_PartnerAnimatedRoot || PartnerPosed())) {
        for (void* s_Animator : { AnimatorOf(m_PartnerActor), PoseHook::BodyAnimator(m_PartnerActor) }) {
            if (!s_Animator)
                continue;
            const auto& s_Xf = m_PartnerSentXf;
            PoseHook::Pin s_Pin { s_Animator, { s_Xf.rot.x, s_Xf.rot.y, s_Xf.rot.z, s_Xf.rot.w }, { s_Xf.pos.x, s_Xf.pos.y, s_Xf.pos.z } };
            if (m_PartnerAnimatedRoot) {
                s_Pin.worldRotation = m_PartnerAnimatedRoot->rot;
                s_Pin.worldPosition = m_PartnerAnimatedRoot->pos;
            }
            m_PinScratch.push_back(s_Pin);
        }
    }
    PoseHook::SetPins(m_PinScratch);
}

bool SdkWorld::IsLocallyPaused() const {
    return m_InScene && GamePause::MenuOpen();
}

void SdkWorld::SetPartnerPaused(bool p_Paused) {
    m_PartnerWantsPause = p_Paused;
    m_PartnerPauseSince = p_Paused ? m_Now : -1.0;
    m_PauseCapped = false;
    GamePause::SetPartnerPause(WantPartnerHold());

    if (m_Trace)
        m_Trace(std::string("pause: ") + (p_Paused ? "held for the partner" : "released") +
            (GamePause::Available() ? "" : " (pause not found in this game build)"));
}

void SdkWorld::RestartMission() {
    if (!m_InScene)
        return;

    // Not at once: this comes in with the partner's messages, at any moment. Restarting while our
    // own restart or load was under way, or with our pause for the partner still held, crashed the
    // game (players' reports, 0.11.0).
    if (m_RestartAskedAt < 0.0)
        m_RestartAskedAt = m_Now;
}

void SdkWorld::UpdateRestart(bool p_Playing) {
    if (m_RestartAskedAt < 0.0)
        return;

    // Our mission was cleared meanwhile (our own restart, or a load): that one does instead.
    if (!m_InScene) {
        m_RestartAskedAt = -1.0;

        if (m_Trace)
            m_Trace("restart: for the partner, left out (our mission is reloading already)");

        return;
    }

    if (m_Now - m_RestartAskedAt > 60.0) {
        m_RestartAskedAt = -1.0;
        Notify("Your partner restarted the mission: restart yours from the pause menu.");
        return;
    }

    if (!p_Playing || m_Now - m_SceneReadyAt < 2.0)
        return;

    // Not right after the stand-in was hidden, shown or handed something: the game works such a
    // change off over the next frames, and a restart in the middle of it read an actor the
    // restart had already taken out (a guest's game went down 37 ms after the hide, 0.13.95).
    if (m_Now - m_StandInChangedAt < 1.0)
        return;

    // Their pause menu, which they restarted from, held ours: let go first, restart a frame later.
    if (m_PartnerWantsPause || GamePause::Holding()) {
        m_PartnerWantsPause = false;
        GamePause::SetPartnerPause(false);
        return;
    }

    m_RestartAskedAt = -1.0;
    m_RestartForPartner = true;

    if (!GamePause::Restart()) {
        m_RestartForPartner = false;
        Notify("Your partner restarted the mission: restart yours from the pause menu (this game version can't do it by itself).");
    }

    if (m_Trace)
        m_Trace(std::string("restart: for the partner") + (GamePause::CanRestart() ? "" : " (RestartLevel not found)"));
}

void SdkWorld::SetNpcPuppet(uint64_t p_Id, bool p_Puppet) {
    if (m_Now - m_SceneReadyAt < 3.0) {
        m_PendingPuppets[p_Id] = p_Puppet;
        return;
    }

    m_PendingPuppets.erase(p_Id);

    if (p_Puppet)
        m_SessionPuppets.insert(p_Id);
    else {
        m_SessionPuppets.erase(p_Id);
        ClearNpcMotion(p_Id);
    }

    if (ZActor* s_Actor = FindNpc(p_Id))
        CrashGuards::SetPuppet(s_Actor, (p_Puppet && CanDriveNpc(s_Actor)) || (s_Actor == m_RemoteVictim && m_RemoteVictimStilled));
}

void SdkWorld::ApplyPendingPuppets() {
    if (m_PendingPuppets.empty() || m_Now - m_SceneReadyAt < 3.0)
        return;

    for (const auto& [s_Id, s_Puppet] : m_PendingPuppets) {
        if (s_Puppet)
            m_SessionPuppets.insert(s_Id);
        else {
            m_SessionPuppets.erase(s_Id);
            ClearNpcMotion(s_Id);
        }

        if (ZActor* s_Actor = FindNpc(s_Id))
            CrashGuards::SetPuppet(s_Actor, (s_Puppet && CanDriveNpc(s_Actor)) || (s_Actor == m_RemoteVictim && m_RemoteVictimStilled));
    }

    if (m_Trace)
        m_Trace("shared NPCs: " + std::to_string(CrashGuards::PuppetCount()) + " run by the partner's game (puppets here)");

    m_PendingPuppets.clear();
}

void SdkWorld::ShowNpcPose(uint64_t p_Id, const coop::Pose& p_Pose) {
    ZActor* s_Actor = FindNpc(p_Id);

    if (!CanDriveNpc(s_Actor) || !m_SessionPuppets.contains(p_Id)) {
        ClearNpcMotion(p_Id);
        return;
    }

    void* s_Animator = NpcAnimatorOf(s_Actor);
    if (const auto s_Old = m_NpcPoseAnimators.find(p_Id); s_Old != m_NpcPoseAnimators.end() && s_Old->second != s_Animator)
        ClearNpcPose(p_Id);
    if (s_Animator) {
        PoseToBones(p_Pose, m_NpcPoseBones);
        if (PoseHook::SetPoseFor(s_Animator, m_NpcPoseBones))
            m_NpcPoseAnimators.insert_or_assign(p_Id, s_Animator);
    }
}

void SdkWorld::ClearNpcPose(uint64_t p_Id) {
    if (const auto s_Pose = m_NpcPoseAnimators.find(p_Id); s_Pose != m_NpcPoseAnimators.end()) {
        PoseHook::ClearPoseFor(s_Pose->second);
        m_NpcPoseAnimators.erase(s_Pose);
    }
}

void SdkWorld::WatchNpcPoses(const std::vector<uint64_t>& p_Ids) {
    std::vector<void*> s_Animators;

    for (const uint64_t s_Id : p_Ids)
        if (ZActor* s_Actor = FindNpc(s_Id))
            if (void* s_Animator = NpcAnimatorOf(s_Actor))
                s_Animators.push_back(s_Animator);

    PoseHook::SetWatched(s_Animators);
}

bool SdkWorld::GetNpcPose(uint64_t p_Id, const coop::Transform& p_Frame, coop::Pose& p_Out) {
    ZActor* s_Actor = FindNpc(p_Id);

    if (!CanSampleNpc(s_Actor) || !PoseHook::WatchedPose(NpcAnimatorOf(s_Actor), p_Frame, m_NpcPoseBones))
        return false;

    BonesToPose(m_NpcPoseBones, p_Out);
    return true;
}

void SdkWorld::KillNpc(uint64_t p_Id) {
    ZActor* s_Actor = FindNpc(p_Id);
    if (!s_Actor || (s_Actor == m_LocalVictim && !ActorDown(s_Actor)))
        return;

    if (s_Actor == m_RemoteVictim)
        ReleaseRemoteVictim();
    ClearNpcMotion(p_Id);

    // Knocked out here and killed in the partner's game: dead here too, by our word (see
    // g_KilledDown). It stayed knocked out, and could be woken up.
    if (Pacified(s_Actor)) {
        g_KilledDown.insert(s_Actor);
        CrashGuards::SetPuppet(s_Actor, true);
        // The outcome can change without transferring control of an existing body.
        if (const auto s_Body = m_Bodies.find(p_Id); s_Body == m_Bodies.end() || !s_Body->second.authored)
            m_DownForPartner.insert(p_Id);

        if (m_Trace)
            m_Trace(std::string("kill: ") + s_Actor->m_sActorName.c_str() + " lay knocked out here and was killed in the partner's game: dead here too");

        return;
    }

    if (!s_Actor->IsAlive())
        return;

    if (m_Trace) {
        char s_Text[96];
        std::snprintf(s_Text, sizeof(s_Text), "kill: actor %p", static_cast<void*>(s_Actor));
        m_Trace(s_Text);
    }

    m_DownForPartner.insert(p_Id);
    KillForPartner(s_Actor, EDamageEvent::eDE_UNDEFINED, EDeathBehavior::eDB_IMPACT_ANIM);
}

bool SdkWorld::ApplyNpcOutcome(uint64_t p_Id, bool p_Dead, const std::optional<coop::Transform>& p_Placement) {
    ZActor* s_Actor = FindNpc(p_Id);
    if (!s_Actor || s_Actor == m_LocalVictim)
        return false;
    if (p_Dead ? Dead(s_Actor) : ActorDown(s_Actor))
        return true;
    if (!s_Actor->m_bEnabled || (!p_Dead && !m_Partner))
        return false;
    if (p_Dead && (Pacified(s_Actor) || (!p_Placement && s_Actor != m_RemoteVictim))) {
        KillNpc(p_Id);
        return Dead(s_Actor);
    }

    const auto s_FinalFrame = s_Actor == m_RemoteVictim ? m_RemoteVictimFrame : std::nullopt;

    // A played pair has already brought the actor to its release point. With no
    // animation in the buffer, seed the ragdoll from the sender's outcome location.
    if (p_Placement && !s_FinalFrame) {
        ZEntityRef s_Ref;
        s_Actor->GetID(s_Ref);
        // Still alive here: its motion component must agree, or the knock-down's first writes
        // turn it back to the heading it had (ActorMotionCode.h).
        if (auto* s_Spatial = s_Ref.QueryInterface<ZSpatialEntity>())
            ActorMotion::Place(s_Spatial, s_Actor, ToMatrix(*p_Placement));
    }

    if (!PutDown(s_Actor, p_Id, p_Dead ? 0 : coop::NpcFlag_Alive))
        return false;
    if (s_FinalFrame || p_Placement) {
        auto& s_Body = m_Bodies[p_Id];
        s_Body.actor = s_Actor;
        s_Body.pairedFall = true;
        s_Body.afterDrag = false;
        ForgetMovedBody(p_Id);
    }
    if (s_FinalFrame)
        PoseHook::SetBodyPose(PoseHook::BodyAnimator(s_Actor), *s_FinalFrame, m_RemoteVictimBones, PoseHook::BodyPoseMode::FadingRoot);
    return true;
}

void SdkWorld::KillForPartner(ZActor* p_Actor, EDamageEvent p_Event, EDeathBehavior p_Behavior) {
    // Its AI back first: the game's own death handling runs as for any NPC.
    CrashGuards::SetPuppet(p_Actor, false);

    // The partner's game already scored this one; ours drops the Kill event it raises (see
    // IsPartnerKillEvent). Without that a partner's knock-out counted as our non-target kill.
    NotePartnerVictim(p_Actor);

    TEntityRef<IItem> s_Item;
    TEntityRef<ZSetpieceEntity> s_Setpiece;
    Functions::ZActor_KillActor->Call(p_Actor, s_Item, s_Setpiece, p_Event, p_Behavior);
}

bool SdkWorld::IsPartnerKillEvent(const std::string& p_EventJson, bool p_EvenTargets) const {
    // A target's events always count here: the mission's objectives are made of them (the host
    // killing a target kills it here too, and this player has to see it done).
    if (!p_EvenTargets && p_EventJson.find("\"IsTarget\":true") != std::string::npos)
        return false;

    for (const auto& s_Name : m_PartnerKills)
        if (!s_Name.empty() && p_EventJson.find("\"" + s_Name + "\"") != std::string::npos)
            return true;

    // A crowd NPC the partner took down a moment ago: its own event (by its ActorName only).
    if (!m_PendingSharedKills.empty()) {
        std::string s_Name;

        if (coop::GameEvents::String(p_EventJson, "ActorName", s_Name))
            for (const auto& [s_Pending, s_Until] : m_PendingSharedKills)
                if (s_Pending == s_Name && m_Now < s_Until)
                    return true;
    }

    return false;
}

namespace {
// The world inventory's item list. Game 3.290.1 put 0x40 bytes more before it than the SDK's
// ZWorldInventory says (seen in Paris: the list at +0x70, not +0x30; the SDK's 4.2.1 headers still
// say +0x30), and players saw no item reach their partner. So the list is taken where it looks
// like one: a begin, end and capacity in order, a whole number of 16-byte entries.
struct ItemList {
    const TEntityRef<IItemBase>* begin = nullptr;
    const TEntityRef<IItemBase>* end = nullptr;
};

bool LooksLikeList(const uint8_t* p_At, ItemList& p_Out) {
    const auto* s_Words = reinterpret_cast<const uintptr_t*>(p_At);
    const uintptr_t s_Begin = s_Words[0], s_End = s_Words[1], s_Cap = s_Words[2];
    constexpr uintptr_t c_UserTop = 0x00007FFFFFFFFFFFull;

    if (!s_Begin || s_Begin > c_UserTop || s_End > c_UserTop || s_Cap > c_UserTop || s_Begin > s_End || s_End > s_Cap ||
        (s_End - s_Begin) % sizeof(TEntityRef<IItemBase>) != 0 || (s_End - s_Begin) / sizeof(TEntityRef<IItemBase>) > 100000)
        return false;

    p_Out.begin = reinterpret_cast<const TEntityRef<IItemBase>*>(s_Begin);
    p_Out.end = reinterpret_cast<const TEntityRef<IItemBase>*>(s_End);
    return true;
}

ItemList WorldItems(size_t* p_Offset = nullptr) {
    ItemList s_List;

    if (!Globals::WorldInventory)
        return s_List;

    const auto* s_Base = reinterpret_cast<const uint8_t*>(Globals::WorldInventory);
    const size_t s_Sdk = offsetof(ZWorldInventory, m_aItems);

    for (const size_t s_Offset : { s_Sdk, s_Sdk + 0x40 }) {
        if (LooksLikeList(s_Base + s_Offset, s_List)) {
            if (p_Offset)
                *p_Offset = s_Offset;

            return s_List;
        }
    }

    return {};
}

bool ItemUsable(const TEntityRef<IItemBase>& p_Entry) {
    return p_Entry.m_entityRef && p_Entry.m_entityRef.GetEntity() && p_Entry.m_entityRef->GetType();
}

// What an item of our 47's names as its owner: 47 itself, or its character or one of that's
// subcontrollers (players saw nothing they picked up or held reach the partner: on game 3.290.1 an
// item 47 carries didn't name 47 itself).
struct Owner47 {
    std::vector<const void*> refs;

    Owner47() {
        const auto s_Player = SDK()->GetLocalPlayer();

        if (!s_Player || !s_Player.m_pInterfaceRef)
            return;

        refs.push_back(s_Player.m_entityRef.m_pObj);
        const auto& s_Character = s_Player.m_pInterfaceRef->m_pCharacter;

        if (!s_Character.m_entityRef)
            return;

        refs.push_back(s_Character.m_entityRef.m_pObj);

        if (!s_Character.m_pInterfaceRef || !s_Character.m_pInterfaceRef->m_rSubcontrollerContainer.m_pInterfaceRef)
            return;

        const auto& s_Container = s_Character.m_pInterfaceRef->m_rSubcontrollerContainer;
        refs.push_back(s_Container.m_entityRef.m_pObj);

        for (const auto& s_Sub : s_Container.m_pInterfaceRef->m_aReferencedControllers)
            if (s_Sub.m_entityRef)
                refs.push_back(s_Sub.m_entityRef.m_pObj);
    }

    // -1: not ours; else which of ours (0: 47, 1: its character, 2: the container, 3+: a subcontroller).
    int Which(const ZEntityRef& p_Owner) const {
        if (!p_Owner)
            return -1;

        for (size_t i = 0; i < refs.size(); ++i)
            if (refs[i] == p_Owner.m_pObj)
                return static_cast<int>(i);

        return -1;
    }

    bool Has(const ZEntityRef& p_Owner) const { return Which(p_Owner) >= 0; }
};

bool ItemModelVisible(const ZSpatialEntity* p_Model) {
    return p_Model && p_Model->m_bVisible && !p_Model->m_bParentHidden;
}

ZSpatialEntity* ItemModel(const ZHM5Item& p_Item) {
    auto* s_Primary = p_Item.m_rGeomentity.m_pInterfaceRef;
    auto* s_Other = p_Item.m_pGeomEntity.m_pInterfaceRef;
    return s_Other && (!s_Primary || (!ItemModelVisible(s_Primary) && ItemModelVisible(s_Other))) ? s_Other : s_Primary;
}

bool ItemInPhysicsWorld(const ZHM5Item& p_Item) {
    const auto& s_Switch = p_Item.m_rItemInPhysicsWorld.m_entityRef;
    return s_Switch && s_Switch.GetProperty<bool>("m_bValue").Get();
}

ZEntityRef ItemGeometryRef(const TEntityRef<ZGeomEntity>& p_Geometry) {
    // On inventory copies the reference can point to a wrapper. Set visibility
    // on the same spatial entity that ItemModelVisible reads and the game draws.
    ZEntityRef s_Ref;
    if (p_Geometry.m_pInterfaceRef)
        p_Geometry.m_pInterfaceRef->GetID(s_Ref);
    return s_Ref ? s_Ref : p_Geometry.m_entityRef;
}

void SetItemGeometryVisible(const ZHM5Item& p_Item, bool p_Visible) {
    if (ZEntityRef s_Visible = p_Item.m_rItemVisible.m_entityRef)
        s_Visible.SetProperty("m_bValue", p_Visible);

    ZEntityRef s_Geometry = ItemGeometryRef(p_Item.m_rGeomentity);
    ZEntityRef s_Other = ItemGeometryRef(p_Item.m_pGeomEntity);
    if (s_Geometry)
        s_Geometry.SetProperty("m_bVisible", p_Visible);

    if (s_Other && s_Other != s_Geometry)
        s_Other.SetProperty("m_bVisible", p_Visible);
}

void SetItemPresentation(const ZHM5Item& p_Item, ZEntityRef p_Ref, bool p_Visible) {
    if (p_Ref)
        p_Ref.SetProperty("m_bVisible", p_Visible);
    SetItemGeometryVisible(p_Item, p_Visible);
}

void SetItemPickup(const ZHM5Item& p_Item, const ZEntityRef& p_Ref, bool p_Enabled) {
    if (ZEntityRef s_Pickup = p_Item.m_rItemPickupEnabled.m_entityRef)
        s_Pickup.SetProperty("m_bValue", p_Enabled);

    if (p_Ref)
        p_Ref.SignalInputPin(ZString(std::string_view(p_Enabled ? "EnablePickup" : "DisablePickup")));
}

void SetItemShown(ZHM5Item* p_Item, ZEntityRef p_Ref, bool p_Shown) {
    if (p_Ref)
        p_Ref.SignalInputPin(ZString(std::string_view(p_Shown ? "MakeVisible" : "MakeInvisible")));

    SetItemPresentation(*p_Item, p_Ref, p_Shown);
    SetItemPickup(*p_Item, p_Ref, p_Shown);
}

uint64_t Mix(uint64_t p_A, uint64_t p_B) {
    return SceneKeys::Mix(p_A, p_B);
}

uint64_t PlacedItemKey(uint64_t p_Spawner) {
    return Mix(p_Spawner, 0x17E3) | 1;
}

uint64_t DynamicItemKey(uint64_t p_EntityId) {
    static const uint64_t s_Origin = [] {
        std::random_device s_Random;
        return (static_cast<uint64_t>(s_Random()) << 32) | s_Random();
    }();
    return Mix(p_EntityId, s_Origin) | 1;
}

bool RequestQuestItem(ZCharacterSubcontrollerInventory* p_Inventory, const ZRepositoryID& p_Id,
    const ZString& p_Instance, const TArray<ZRepositoryID>& p_Modifiers) noexcept {
    __try {
        return Functions::ZCharacterSubcontrollerInventory_CreateItem->Call(p_Inventory, p_Id, p_Instance, p_Modifiers,
            ZCharacterSubcontrollerInventory::ECreateItemType::ECIT_ContractItem) != nullptr;
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool SignalMissionPin(const ZEntityRef& p_Ref, uint32_t p_Pin, const ZObjectRef& p_Data, bool p_Input) noexcept;

const ZRepositoryID* SpawnerRepository(const ZEntityRef& p_Ref) {
    const auto* s_Spawner = p_Ref.QueryInterface<ZItemSpawner>();
    const auto* s_Key = s_Spawner ? s_Spawner->m_rMainItemKey.m_pInterfaceRef : nullptr;
    return s_Key ? &s_Key->m_RepositoryId : nullptr;
}
}

bool SdkWorld::LoadItemRepository() {
    if (m_ItemRepository.m_nResourceIndex.val < 0)
        Globals::ResourceManager->LoadResource(m_ItemRepository, ResId<"[assembly:/repository/pro.repo].pc_repo">);

    return m_ItemRepository.GetResourceInfo().status == RESOURCE_STATUS_VALID && m_ItemRepository.GetResourceData();
}

bool SdkWorld::IsQuestItem(const ZRepositoryID& p_Id) const {
    if (p_Id == ZRepositoryID(ZString(std::string_view(MissionGraph::c_IngramPhoto))))
        return true;

    using Repository = THashMap<ZRepositoryID, ZDynamicObject, TDefaultHashMapPolicy<ZRepositoryID>>;
    const auto* s_Repository = static_cast<const Repository*>(m_ItemRepository.GetResourceData());

    if (!s_Repository)
        return false;

    const auto s_It = s_Repository->find(p_Id);

    if (s_It == s_Repository->end())
        return false;

    const auto* s_Properties = s_It->second.As<TArray<SDynamicObjectKeyValuePair>>();

    if (!s_Properties)
        return false;

    for (const auto& s_Property : *s_Properties) {
        const auto* s_Value = s_Property.value.As<ZString>();

        if (!s_Value)
            continue;

        if ((s_Property.sKey == "InventoryCategoryIcon" && (*s_Value == "QuestItem" || *s_Value == "questItem" || *s_Value == "questitem" || *s_Value == "key")) ||
            (s_Property.sKey == "ActionRewardType" && (*s_Value == "AR_QuestItem" || *s_Value == "AR_Key" || *s_Value == "AR_Keycard")) ||
            (s_Property.sKey == "ItemType" && (*s_Value == "Other_Keycard_A" || *s_Value == "eOther_Keycard_A")))
            return true;
    }

    return false;
}

void SdkWorld::NoteItemPickup(const std::string& p_Json) {
    if (!m_InScene || WorldScript::Replaying())
        return;

    std::string s_Id = coop::GameEvents::QuestPickup("ItemPickedUp", p_Json);

    // Some repository items use the quest inventory category with no quest reward.
    if (s_Id.empty()) {
        std::string s_Pickup;

        if (!coop::GameEvents::String(p_Json, "RepositoryId", s_Pickup))
            return;

        s_Pickup = coop::GameEvents::NormalizeRepositoryId(s_Pickup);

        if (s_Pickup.empty())
            return;

        if (LoadItemRepository() && IsQuestItem(ZRepositoryID(ZString(s_Pickup)))) {
            s_Id = std::move(s_Pickup);
        }
        else {
            uint64_t s_Placed = 0;

            for (const auto& [s_Key, s_Repository] : m_NearItems) {
                if (s_Repository != s_Pickup)
                    continue;

                if (s_Placed)
                    return;

                s_Placed = s_Key;
            }

            if (s_Placed)
                m_SpawnerPickups.insert(s_Placed);

            return;
        }
    }

    if (!s_Id.empty() && !m_PeerQuestItems.contains(s_Id))
        RecordQuestPickup(std::move(s_Id), 0);
}

void SdkWorld::RecordQuestPickup(std::string p_Id, uint64_t p_Spawner) {
    if (p_Id.empty())
        return;

    const auto [s_Entry, s_Added] = m_LocalQuestItems.try_emplace(std::move(p_Id), p_Spawner);

    if (!s_Added && p_Spawner)
        s_Entry->second = p_Spawner;
}

uint64_t SdkWorld::FindQuestSpawner(const ZRepositoryID& p_Id, uint64_t p_Key) const {
    const auto s_Matches = [&](uint64_t p_Candidate) {
        const auto s_Ref = m_ScriptRefs.find(p_Candidate);

        if (s_Ref == m_ScriptRefs.end())
            return false;

        const auto* s_Repo = SpawnerRepository(s_Ref->second);
        return s_Repo && *s_Repo == p_Id;
    };

    if (p_Key)
        return s_Matches(p_Key) ? p_Key : 0;

    // The pickup event also covers inventory-only props. Without a placement, a unique
    // repository match in the scene is enough to identify an original.
    uint64_t s_Only = 0;

    for (const auto& [s_Object, s_Key] : m_ItemSpawnerKeys) {
        if (!s_Matches(s_Key))
            continue;

        if (s_Only)
            return 0;

        s_Only = s_Key;
    }

    return s_Only;
}

void SdkWorld::HidePeerQuestItem(const ZRepositoryID& p_Id, uint64_t p_Spawner) {
    ZEntityRef s_Spawner;

    if (p_Spawner)
        s_Spawner = m_ScriptRefs.at(p_Spawner);

    const BlackBox::Guarded s_Guarded("hiding the partner's quest pickup");
    const WorldScript::ReplayScope s_Replay;

    if (s_Spawner)
        SignalMissionPin(s_Spawner, Hash::Crc32("MakeInvisible"), {}, true);

    ZEntityRef s_OnlyRef;
    ZHM5Item* s_Only = nullptr;
    uint64_t s_OnlyId = 0;

    const auto s_Hide = [&](uint64_t p_Id, ZHM5Item* p_Item, const ZEntityRef& p_Ref) {
        m_PeerHeldItems.insert(p_Id);
        m_NearItems.erase(p_Id);
        SetItemShown(p_Item, p_Ref, false);
        SignalMissionPin(p_Ref, Hash::Crc32("DisablePickup"), {}, true);
    };

    bool s_Ambiguous = false;
    ForEachItem([&](uint64_t p_WorldId, ZHM5Item* p_Item, const ZEntityRef& p_Ref) {
        if (!p_Item->m_pItemConfigDescriptor || p_Item->m_pItemConfigDescriptor->m_ItemID != p_Id ||
            (p_Item->m_pOwner && p_Item->m_pOwner != p_Item->m_rSpawner))
            return;

        if (s_Spawner) {
            if (p_Item->m_rSpawner == s_Spawner)
                s_Hide(p_WorldId, p_Item, p_Ref);
            return;
        }

        s_Ambiguous |= s_Only && s_Only != p_Item;
        s_Only = p_Item;
        s_OnlyRef = p_Ref;
        s_OnlyId = p_WorldId;
    });

    if (!s_Spawner && s_Only && !s_Ambiguous)
        s_Hide(s_OnlyId, s_Only, s_OnlyRef);
}

void SdkWorld::CompletePeerQuestPickup(const PendingMissionAction& p_Action) {
    const ZRepositoryID s_Repo { ZString(p_Action.questItem) };
    const uint64_t s_Spawner = FindQuestSpawner(s_Repo, p_Action.questSpawner);

    if (s_Spawner)
        m_PeerQuestItems.insert_or_assign(p_Action.questItem, s_Spawner);

    if (const auto s_Local = m_LocalQuestItems.find(p_Action.questItem); s_Spawner &&
        s_Local != m_LocalQuestItems.end() && s_Local->second == s_Spawner)
        return;

    if (s_Spawner && !m_HiddenQuestSpawners.insert(s_Spawner).second)
        return;

    HidePeerQuestItem(s_Repo, s_Spawner);

    if (s_Spawner)
        ApplyPeerScriptPin({ s_Spawner, Hash::Crc32("OnPickup") });

    BlackBox::Note("quest", "collected the partner's quest prop %s (spawner %016llx)", p_Action.questItem.c_str(),
        static_cast<unsigned long long>(s_Spawner));
}

bool SdkWorld::ApplyPeerQuestItem(PendingMissionAction& p_Action) {
    const auto& s_Id = p_Action.questItem;

    if (!LoadItemRepository())
        return false;

    const ZRepositoryID s_RepositoryId { ZString(s_Id) };

    if (!IsQuestItem(s_RepositoryId)) {
        BlackBox::Note("quest", "pickup %s is missing from the local quest item repository", s_Id.c_str());
        return true;
    }

    if (!p_Action.requested && (m_PeerQuestItems.contains(s_Id) || m_LocalQuestItems.contains(s_Id))) {
        CompletePeerQuestPickup(p_Action);
        return true;
    }

    const Owner47 s_Owner;

    if (s_Owner.refs.empty())
        return false;

    const ItemList s_Items = WorldItems();

    for (auto s_Entry = s_Items.begin; s_Entry != s_Items.end; ++s_Entry) {
        const auto* s_Item = ItemUsable(*s_Entry) ? s_Entry->m_entityRef.QueryInterface<ZHM5Item>() : nullptr;

        if (s_Item && s_Item->m_pItemConfigDescriptor && s_Owner.Has(s_Item->m_pOwner) && s_Item->m_pItemConfigDescriptor->m_ItemID == s_RepositoryId) {
            m_PeerQuestItems.insert_or_assign(s_Id, p_Action.questSpawner);
            BlackBox::Note("quest", "partner's pickup %s is in our inventory", s_Id.c_str());
            CompletePeerQuestPickup(p_Action);
            return true;
        }
    }

    if (p_Action.requested)
        return false;

    const auto s_Player = SDK()->GetLocalPlayer();
    const auto* s_Character = s_Player.m_pInterfaceRef->m_pCharacter.m_pInterfaceRef;
    const auto* s_Container = s_Character ? s_Character->m_rSubcontrollerContainer.m_pInterfaceRef : nullptr;
    constexpr size_t c_InventoryController = 6; // the player inventory controller used by the SDK's Assets mod

    if (!s_Container || s_Container->m_aReferencedControllers.size() <= c_InventoryController)
        return false;

    auto* s_Inventory = static_cast<ZCharacterSubcontrollerInventory*>(s_Container->m_aReferencedControllers[c_InventoryController].m_pInterfaceRef);

    if (!s_Inventory || !Functions::ZCharacterSubcontrollerInventory_CreateItem ||
        !Functions::ZCharacterSubcontrollerInventory_CreateItem->Exists())
        return false;

    const BlackBox::Guarded s_Guarded("granting the partner's quest item");
    const WorldScript::ReplayScope s_Replay;

    if (!RequestQuestItem(s_Inventory, s_RepositoryId, {}, {})) {
        BlackBox::Note("quest", "inventory rejected the partner's pickup %s", s_Id.c_str());
        return true;
    }

    // The creation request streams the item in. Wait before replaying the script that uses it.
    p_Action.requested = true;
    p_Action.until = m_Now + 3.0;
    m_PeerQuestItems.insert_or_assign(s_Id, p_Action.questSpawner);
    BlackBox::Note("quest", "queued the partner's pickup %s in our inventory", s_Id.c_str());
    return false;
}

// The main item has the spawner's scene identity even when the game creates it after the scan.
uint64_t SdkWorld::ItemKeyOf(const ZEntityRef& p_Ref) const {
    if (const auto s_It = m_ItemKeys.find(p_Ref.m_pObj); s_It != m_ItemKeys.end())
        return s_It->second;

    const auto* s_Item = p_Ref.QueryInterface<ZHM5Item>();

    if (!s_Item || !s_Item->m_rSpawner || !s_Item->m_pItemConfigDescriptor)
        return 0;

    const auto s_Spawner = m_ItemSpawnerKeys.find(s_Item->m_rSpawner.m_pObj);
    const auto* s_Repo = s_Spawner == m_ItemSpawnerKeys.end() ? nullptr : SpawnerRepository(s_Item->m_rSpawner);
    return s_Repo && *s_Repo == s_Item->m_pItemConfigDescriptor->m_ItemID ? PlacedItemKey(s_Spawner->second) : 0;
}

uint64_t SdkWorld::WorldItemId(const ZEntityRef& p_Ref) const {
    if (const auto s_Copy = m_CopyByItem.find(p_Ref.m_pObj); s_Copy != m_CopyByItem.end())
        return s_Copy->second;

    if (const uint64_t s_Placed = ItemKeyOf(p_Ref))
        return s_Placed;

    // Templates can reuse the same entity ID for multiple instances.
    return DynamicItemKey(Mix(p_Ref->GetType()->m_nEntityID, reinterpret_cast<uintptr_t>(p_Ref.m_pObj)));
}

template <class F>
void SdkWorld::ForEachItem(F&& p_Do) const {
    const ItemList s_Items = WorldItems();
    for (auto* s_Entry = s_Items.begin; s_Entry != s_Items.end; ++s_Entry) {
        const auto& s_Ref = s_Entry->m_entityRef;
        if (m_StandInItemRefs.contains(s_Ref.m_pObj) || !ItemUsable(*s_Entry))
            continue;

        if (auto* s_Item = s_Ref.QueryInterface<ZHM5Item>())
            p_Do(WorldItemId(s_Ref), s_Item, s_Ref);
    }
}

ZHM5Item* SdkWorld::FindItem(uint64_t p_Id, ZEntityRef& p_Ref) const {
    if (const auto s_Copy = m_Copies.find(p_Id); s_Copy != m_Copies.end() && s_Copy->second.item) {
        p_Ref = s_Copy->second.item;
        return p_Ref.QueryInterface<ZHM5Item>();
    }

    ZHM5Item* s_Found = nullptr;
    ForEachItem([&](uint64_t p_ItemId, ZHM5Item* p_Item, const ZEntityRef& p_ItemRef) {
        if (!s_Found && p_ItemId == p_Id) {
            s_Found = p_Item;
            p_Ref = p_ItemRef;
        }
    });
    return s_Found;
}

void SdkWorld::CollectItemChanges(std::vector<coop::ItemChange>& p_Out) {
    if (!m_InScene || m_Now < m_NextItemScan)
        return;

    m_NextItemScan = m_Now + 0.1;
    for (auto s_It = m_PendingItems.begin(); s_It != m_PendingItems.end();) {
        if (TryApplyPeerItem(s_It->second))
            s_It = m_PendingItems.erase(s_It);
        else
            ++s_It;
    }

    HoldPinnedItems();
    CollectDoorChanges(p_Out);
    RetryPeerBodyOutfits();

    // Items wait for their keys (found with the doors, a few seconds in): before that both games
    // would name them differently.
    if (!m_ItemKeysReady || !WorldItems().begin)
        return;

    const Owner47 s_Owner;
    const bool s_RepositoryReady = LoadItemRepository();
    coop::Transform s_Local;

    if (s_Owner.refs.empty() || !GetLocalAvatar(s_Local))
        return;

    const auto s_Carried = GetLocalEquipment(s_Local);
    std::unordered_set<uint64_t> s_Taken;
    const auto s_Take = [&](uint64_t p_Id) {
        m_LocalDrops.erase(p_Id);
        m_PinnedItems.erase(p_Id);
        if (s_Taken.insert(p_Id).second)
            p_Out.push_back({ p_Id, coop::ItemFlag_Taken, {} });
    };

    std::unordered_set<uint64_t> s_Present;
    std::unordered_map<uint64_t, std::string> s_Near;

    ForEachItem([&](uint64_t p_Id, ZHM5Item* p_Item, const ZEntityRef& p_Ref) {
        s_Present.insert(p_Id);

        const bool s_Ours = s_Owner.Has(p_Item->m_pOwner) ||
            std::ranges::find(s_Carried, p_Id, &coop::EquipmentItem::id) != s_Carried.end();
        const auto s_Copy = m_Copies.find(p_Id);
        const bool s_ExtraOriginal = s_Copy != m_Copies.end() && s_Copy->second.item && s_Copy->second.item != p_Ref;
        if (!s_Ours && (m_PeerHeldItems.contains(p_Id) || s_ExtraOriginal)) {
            if (m_HiddenItemObjects[p_Id] != p_Ref.m_pObj || ItemModelVisible(ItemModel(*p_Item))) {
                SetItemShown(p_Item, p_Ref, false);
                m_HiddenItemObjects[p_Id] = p_Ref.m_pObj;
            }
            return;
        }

        if (m_SceneItemKeys.contains(p_Id))
            m_ItemKeys.try_emplace(p_Ref.m_pObj, p_Id);

        auto s_It = m_Items.find(p_Id);
        const bool s_NewlyHeld = s_Ours && (s_It == m_Items.end() || !s_It->second.ours);

        if (s_Ours && (s_NewlyHeld || !m_QuestInventoryScanned)) {
            const auto* s_Config = p_Item->m_pItemConfigDescriptor;

            if (s_RepositoryReady && s_Config && IsQuestItem(s_Config->m_ItemID)) {
                const std::string s_Id = coop::GameEvents::NormalizeRepositoryId(ItemRepository(p_Item));

                if (m_PeerQuestItems.contains(s_Id))
                    return;

                const auto s_Spawner = m_ItemSpawnerKeys.find(p_Item->m_rSpawner.m_pObj);
                RecordQuestPickup(s_Id, s_Spawner == m_ItemSpawnerKeys.end() ? 0 : s_Spawner->second);
            }
        }

        if (s_NewlyHeld) {
            m_Items[p_Id] = { true, 0.0, {} };

            if (m_SceneItemKeys.contains(p_Id) || m_Copies.contains(p_Id) || m_WorldItems.contains(p_Id) || m_LocalDrops.contains(p_Id))
                s_Take(p_Id);

            if (m_Trace && m_SceneItemKeys.contains(p_Id))
                m_Trace("item: " + ItemRepository(p_Item) + " taken by us, told to the partner");

            return;
        }

        const auto* s_Spatial = p_Ref.QueryInterface<ZSpatialEntity>();

        if (!s_Spatial)
            return;

        const coop::Transform s_Xf = ToTransform(s_Spatial->GetObjectToWorldMatrix());

        // A placed item lying within reach, nobody's: watched, in case it is gone next time.
        // (Placed items name their spawner as their owner.)
        const bool s_Loose = ItemInPhysicsWorld(*p_Item) || !p_Item->m_pOwner || p_Item->m_pOwner == p_Item->m_rSpawner;

        if (!s_Ours && s_Loose && m_SceneItemKeys.contains(p_Id) && coop::Distance(s_Xf.pos, s_Local.pos) < 2.5f)
            s_Near[p_Id] = coop::GameEvents::NormalizeRepositoryId(ItemRepository(p_Item));

        if (s_Ours || !s_Loose || s_It == m_Items.end())
            return;

        auto& s_Tracked = s_It->second;

        // Let go of (dropped, placed, thrown): back in the world, followed while it moves. One the
        // partner's game doesn't have (from our loadout, say) is told with what it is, so a copy
        // of it appears there.
        if (s_Tracked.ours) {
            s_Tracked = { false, m_Now + 4.0, s_Xf };
            s_Tracked.from = s_Tracked.last = s_Xf.pos;

            m_LocalDrops.insert(p_Id);
            p_Out.push_back({ p_Id, 0, s_Xf, ItemRepository(p_Item) });
            return;
        }

        // Thrown (some way from where our 47 let go of it): the NPCs it flies past and lands by
        // hear it in our game only. They are ours to run before it lands, so the one who comes
        // to look does so here (run by the partner's game, he stood there with a "?" for good).
        if (!s_Tracked.landed && coop::Distance(s_Xf.pos, s_Tracked.from) > 2.5f) {
            const bool s_Down = coop::Distance(s_Xf.pos, s_Tracked.last) < 0.15f;

            if (m_NoiseSpots.size() < 64)
                m_NoiseSpots.push_back(s_Xf.pos);

            if (s_Down) {
                s_Tracked.landed = true;
                BlackBox::Note("noise", "thrown item %llu landed at %.1f %.1f %.1f, %.1f m from the throw", static_cast<unsigned long long>(p_Id),
                    s_Xf.pos.x, s_Xf.pos.y, s_Xf.pos.z, coop::Distance(s_Xf.pos, s_Tracked.from));
            }
        }

        s_Tracked.last = s_Xf.pos;

        // Still a while: where it came to rest, told as that, so the partner's copy is held there
        // against their own physics (it fell, rolled or slid its own way there).
        if (m_Now > s_Tracked.followUntil) {
            p_Out.push_back({ p_Id, coop::ItemFlag_Rest, s_Xf });
            m_Items.erase(s_It);
            return;
        }

        if (coop::Distance(s_Xf.pos, s_Tracked.sent.pos) > 0.02f || coop::AngleBetween(s_Xf.rot, s_Tracked.sent.rot) > 0.02f) {
            s_Tracked.sent = s_Xf;
            s_Tracked.followUntil = std::max(s_Tracked.followUntil, m_Now + 1.0);
            p_Out.push_back({ p_Id, 0, s_Xf });
        }
    });

    m_QuestInventoryScanned |= s_RepositoryReady;

    // An authored pickup can remove the item outright. Inventory scans handle surviving items.
    for (const uint64_t s_Id : m_SpawnerPickups)
        if (!s_Present.contains(s_Id) && !m_PeerHeldItems.contains(s_Id))
            s_Take(s_Id);
    m_SpawnerPickups.clear();

    // Placed items that were within reach and are gone from the world now: our 47 took them in a
    // way that leaves no item (coins into a stack, say), or used them up. Taken for the partner too.
    for (const auto& [s_Id, s_Repo] : m_NearItems) {
        if (s_Present.contains(s_Id) || m_PeerHeldItems.contains(s_Id))
            continue;

        s_Take(s_Id);

        if (m_Trace)
            m_Trace("item: " + std::to_string(s_Id) + " gone from beside our 47, taken for the partner too");
    }

    m_NearItems = std::move(s_Near);

    // A dropped item may get consumed or merged into a stack before it reaches the inventory scan.
    for (auto s_It = m_LocalDrops.begin(); s_It != m_LocalDrops.end();) {
        const uint64_t s_Id = *s_It++;
        if (!s_Present.contains(s_Id)) {
            m_Items.erase(s_Id);
            s_Take(s_Id);
        }
    }

    for (const auto& s_Change : p_Out)
        RememberItemChange(s_Change);
}

void SdkWorld::ResetItems() {
    m_ToldQuestItems.clear();
    m_NearItems.clear();
    m_PinnedItems.clear();
}

void SdkWorld::ApplyPeerItem(const coop::ItemChange& p_Change) {
    if (!m_InScene)
        return;

    if (!m_DoorsFound)
        FindDoors();

    RememberItemChange(p_Change);

    if (TryApplyPeerItem(p_Change))
        m_PendingItems.erase(p_Change.id);
    else if (m_PendingItems.size() < 2048 || m_PendingItems.contains(p_Change.id))
        m_PendingItems.insert_or_assign(p_Change.id, p_Change);
}

void SdkWorld::RememberItemChange(const coop::ItemChange& p_Change) {
    const bool s_Placed = m_SceneItemKeys.contains(p_Change.id) || m_ItemSpawners.contains(p_Change.id);
    if (p_Change.flags & coop::ItemFlag_Door) {
        m_WorldItems.insert_or_assign(p_Change.id, p_Change);
    } else if (p_Change.Taken()) {
        // A returning peer can still have a world copy of an earlier dynamic drop.
        if (s_Placed || m_WorldItems.contains(p_Change.id) || m_Copies.contains(p_Change.id))
            m_WorldItems.insert_or_assign(p_Change.id, p_Change);
    } else if (!p_Change.repositoryId.empty()) {
        m_WorldItems.insert_or_assign(p_Change.id, p_Change);
    } else if (const auto s_State = m_WorldItems.find(p_Change.id); s_State != m_WorldItems.end()) {
        s_State->second.xf = p_Change.xf;
        s_State->second.flags = p_Change.flags;
    } else if (s_Placed) {
        m_WorldItems.insert_or_assign(p_Change.id, p_Change);
    }
}

bool SdkWorld::TryApplyPeerItem(const coop::ItemChange& p_Change) {
    const WorldScript::ReplayScope s_Replay;
    if (p_Change.flags & coop::ItemFlag_Door) {
        ApplyPeerDoor(p_Change);
        return true;
    }

    auto s_Copy = m_Copies.find(p_Change.id);
    const auto s_Spawner = m_ItemSpawners.find(p_Change.id);
    ZEntityRef s_Ref;
    ZHM5Item* s_Item = s_Copy != m_Copies.end() && !s_Copy->second.item ? nullptr : FindItem(p_Change.id, s_Ref);

    if (s_Item && Owner47().Has(s_Item->m_pOwner)) {
        // A pickup in this game already took ownership of the model.
        if (s_Copy != m_Copies.end()) {
            m_ItemKeys.insert_or_assign(s_Ref.m_pObj, p_Change.id);
            m_CopyByItem.erase(s_Ref.m_pObj);
            m_Copies.erase(s_Copy);
        }
        m_PeerHeldItems.erase(p_Change.id);
        return true;
    }

    const bool s_WasHeld = m_PeerHeldItems.contains(p_Change.id);
    if (s_Spawner != m_ItemSpawners.end() && (p_Change.Taken() || s_WasHeld))
        SignalMissionPin(s_Spawner->second, Hash::Crc32(p_Change.Taken() ? "MakeInvisible" : "MakeVisible"), {}, true);

    if (p_Change.Taken()) {
        m_LocalDrops.erase(p_Change.id);
        m_Items.erase(p_Change.id);
        m_NearItems.erase(p_Change.id);
        m_PinnedItems.erase(p_Change.id);

        if (s_Item || s_Copy != m_Copies.end() || s_Spawner != m_ItemSpawners.end() || m_SceneItemKeys.contains(p_Change.id))
            m_PeerHeldItems.insert(p_Change.id);

        if (s_Copy != m_Copies.end()) {
            auto& s_Model = s_Copy->second;
            s_Model.hidden = true;
            UpdateWorldCopy(s_Model, true);
        } else if (s_Item) {
            SetItemShown(s_Item, s_Ref, false);
            m_HiddenItemObjects[p_Change.id] = s_Ref.m_pObj;
        }

        return true;
    }

    m_PeerHeldItems.erase(p_Change.id);
    m_HiddenItemObjects.erase(p_Change.id);
    if (s_Copy != m_Copies.end()) {
        auto& s_Model = s_Copy->second;
        const bool s_Show = std::exchange(s_Model.hidden, false);
        s_Model.placement.xf = p_Change.xf;
        s_Model.placement.flags = p_Change.flags;
        if (s_Model.item) {
            UpdateWorldCopy(s_Model, s_Show);
            return true;
        }

        if (s_Model.ticket)
            return true;
    }

    if (!s_Item) {
        const auto s_State = m_WorldItems.find(p_Change.id);
        return s_State != m_WorldItems.end() && !s_State->second.repositoryId.empty() && SpawnPeerItem(s_State->second);
    }

    if (s_WasHeld)
        SetItemShown(s_Item, s_Ref, true);

    if (auto* s_Spatial = s_Ref.QueryInterface<ZSpatialEntity>())
        s_Spatial->SetObjectToWorldMatrixFromEditor(ToMatrix(p_Change.xf));

    m_PinnedItems[p_Change.id] = { p_Change.xf, m_Now + ((p_Change.flags & coop::ItemFlag_Rest) ? 2.5 : 0.5) };
    return true;
}

void SdkWorld::HoldPinnedItems() {
    if (m_PinnedItems.empty())
        return;

    const Owner47 s_Owner;

    for (auto s_It = m_PinnedItems.begin(); s_It != m_PinnedItems.end();) {
        ZEntityRef s_Ref;
        ZHM5Item* s_Item = m_Now < s_It->second.until ? FindItem(s_It->first, s_Ref) : nullptr;

        // Done, gone, or in someone's hands (ours, or the partner's again).
        if (!s_Item || s_Owner.Has(s_Item->m_pOwner) || m_PeerHeldItems.contains(s_It->first)) {
            s_It = m_PinnedItems.erase(s_It);
            continue;
        }

        if (auto* s_Spatial = s_Ref.QueryInterface<ZSpatialEntity>()) {
            const coop::Transform s_Is = ToTransform(s_Spatial->GetObjectToWorldMatrix());

            if (coop::Distance(s_Is.pos, s_It->second.xf.pos) > 0.02f || coop::AngleBetween(s_Is.rot, s_It->second.xf.rot) > 0.03f)
                s_Spatial->SetObjectToWorldMatrixFromEditor(ToMatrix(s_It->second.xf));
        }

        ++s_It;
    }
}

bool SdkWorld::SpawnPeerItem(const coop::ItemChange& p_Change) {
    const std::string s_Repo = coop::GameEvents::NormalizeRepositoryId(p_Change.repositoryId);
    if (s_Repo.empty())
        return true;

    if (!m_Copies.contains(p_Change.id) && std::ranges::count_if(m_Copies, [](const auto& p_Entry) {
            return !p_Entry.second.hidden;
        }) >= 48)
        return false;

    ZEntityRef s_ActorRef = m_PartnerActor && m_PartnerActor->m_pInventoryHandler ?
        m_PartnerActor->m_pInventoryHandler->m_rActor.m_entityRef : ZEntityRef {};
    if (!s_ActorRef || !Globals::WorldInventory || !Globals::EntityManager)
        return false;

    const uint64_t s_NewId = Functions::ZEntityManager_GenerateDynamicObjectID->Call(Globals::EntityManager, s_ActorRef,
        EDynamicEntityType::eDET_CharacterInventoryItem, 0);
    const ZMemberDelegate<SdkWorld, void(uint32_t, TEntityRef<IItemBase>)> s_Delegate(this, &SdkWorld::OnCopyCreated);
    const uint32_t s_Ticket = Functions::ZWorldInventory_RequestNewItem->Call(Globals::WorldInventory, ZRepositoryID(ZString(s_Repo)),
        s_Delegate, s_NewId, false, {}, s_ActorRef);

    if (s_Ticket == *Globals::WorldInventory_InvalidTicket) {
        if (m_Trace)
            m_Trace("item: the partner's " + s_Repo + " can't be made here");
        return true;
    }

    auto& s_Copy = m_Copies[p_Change.id];
    s_Copy.ticket = s_Ticket;
    s_Copy.placement = p_Change;
    s_Copy.askedAt = m_Now;
    s_Copy.hidden = false;
    s_Copy.released = false;
    return true;
}

void SdkWorld::OnCopyCreated(uint32_t p_Ticket, TEntityRef<IItemBase> p_Item) {
    if (auto* s_Item = p_Item.m_entityRef.QueryInterface<ZHM5Item>())
        SetItemShown(s_Item, p_Item.m_entityRef, false);

    m_ReadyWorldItems.emplace_back(p_Ticket, p_Item.m_entityRef);
}

void SdkWorld::UpdateWorldCopy(ItemCopy& p_Copy, bool p_VisibilityChanged) {
    auto* s_Item = p_Copy.item.QueryInterface<ZHM5Item>();
    if (!s_Item)
        return;

    if (p_Copy.hidden) {
        SetItemShown(s_Item, p_Copy.item, false);
        return;
    }

    if (!p_Copy.released && m_PartnerActor) {
        m_PartnerActor->ReleaseItem(TEntityRef<IItem>(p_Copy.item), true);
        p_Copy.released = true;
    }

    if (auto* s_Spatial = p_Copy.item.QueryInterface<ZSpatialEntity>())
        s_Spatial->SetObjectToWorldMatrixFromEditor(ToMatrix(p_Copy.placement.xf));

    if (p_VisibilityChanged)
        SetItemShown(s_Item, p_Copy.item, true);

    m_PinnedItems[p_Copy.placement.id] = { p_Copy.placement.xf, m_Now + ((p_Copy.placement.flags & coop::ItemFlag_Rest) ? 2.5 : 0.5) };
}

void SdkWorld::UpdateCopies() {
    const WorldScript::ReplayScope s_Replay;
    for (const auto& [s_Ticket, s_Entity] : m_ReadyWorldItems) {
        const auto s_It = std::ranges::find_if(m_Copies, [&](const auto& p_Entry) { return p_Entry.second.ticket == s_Ticket; });
        if (s_It == m_Copies.end()) {
            DestroyItemWatched(TEntityRef<IItemBase>(s_Entity), "an expired world item request");
            continue;
        }

        auto& s_Copy = s_It->second;
        s_Copy.ticket.reset();
        if (s_Entity) {
            s_Copy.item = s_Entity;
            m_CopyByItem[s_Entity.m_pObj] = s_It->first;
            UpdateWorldCopy(s_Copy, true);
        }
    }
    m_ReadyWorldItems.clear();

    // Keep an inactive copy by its world ID so the next drop uses the same native object.
    // Failed or cancelled loads leave no native object to keep.
    for (auto s_It = m_Copies.begin(); s_It != m_Copies.end();) {
        auto& s_Copy = s_It->second;
        if (s_Copy.item || m_Now - s_Copy.askedAt < 10.0) {
            ++s_It;
            continue;
        }

        if (!s_Copy.hidden)
            m_PendingItems.try_emplace(s_It->first, s_Copy.placement);
        s_It = m_Copies.erase(s_It);
    }
}

void SdkWorld::ForgetItemEntity(const ZEntityRef& p_Entity) {
    if (!p_Entity)
        return;

    m_ItemKeys.erase(p_Entity.m_pObj);
    std::erase(m_EquipmentFallback, p_Entity);
    if (const auto s_Copy = m_CopyByItem.find(p_Entity.m_pObj); s_Copy != m_CopyByItem.end()) {
        if (const auto s_Model = m_Copies.find(s_Copy->second); s_Model != m_Copies.end()) {
            s_Model->second.item = {};
            s_Model->second.released = false;
        }
        m_CopyByItem.erase(s_Copy);
    }

    if (m_StandInItemRefs.erase(p_Entity.m_pObj)) {
        const auto s_Model = std::ranges::find(m_StandInItems, p_Entity, &StandInItem::entity);
        if (s_Model != m_StandInItems.end()) {
            s_Model->entity = {};
            s_Model->shown = false;
        }
    }

    for (auto& [s_Ticket, s_Entity] : m_ReadyWorldItems)
        if (s_Entity == p_Entity)
            s_Entity = {};
    for (auto& [s_Ticket, s_Entity] : m_ReadyStandInItems)
        if (s_Entity == p_Entity)
            s_Entity = {};
}

std::string SdkWorld::ItemSyncTest() const {
    size_t s_Keyed = 0, s_Unkeyed = 0;

    ForEachItem([&](uint64_t p_Id, ZHM5Item*, const ZEntityRef&) {
        (m_SceneItemKeys.contains(p_Id) ? s_Keyed : s_Unkeyed)++;
    });

    return "items: keys " + std::string(m_ItemKeysReady ? "ready" : "not yet") + ", " + std::to_string(m_SceneItemKeys.size()) + " placed keyed, " +
        std::to_string(s_Keyed) + " present keyed, " + std::to_string(s_Unkeyed) + " other, " + std::to_string(m_PeerHeldItems.size()) +
        " held by the partner, " + std::to_string(m_Copies.size()) + " copies of theirs, " + std::to_string(m_LocalDrops.size()) +
        " of ours told, " + std::to_string(m_NearItems.size()) + " within reach";
}

namespace {
bool ActorTransform(ZActor* p_Actor, coop::Transform& p_Out) {
    ZEntityRef s_Ref;
    p_Actor->GetID(s_Ref);

    if (const auto* s_Spatial = s_Ref.QueryInterface<ZSpatialEntity>()) {
        p_Out = SdkWorld::ToTransform(s_Spatial->GetObjectToWorldMatrix());
        return true;
    }

    return false;
}
}

// ---- Bodies moved to where the partner has theirs ---------------------------------------------
// The world matrix alone does not move a live ragdoll. Use the drag constraint
// while held, and guide the proxy separately during fallback and settling.

namespace {
constexpr uint32_t c_PullBones = 12;     // the ragdoll's main bones (pelvis, spine, limbs' roots)
constexpr float c_PullGain = 3.f;        // push per bone for each m/s of speed wanted, at 60 fps

bool PlaceRagdoll(ZActor* p_Actor, const coop::Vec3& p_From, const coop::Vec3& p_To) {
    return BodyStorage::TranslateRagdoll(p_Actor, { p_From.x, p_From.y, p_From.z, 1.f }, { p_To.x, p_To.y, p_To.z, 1.f });
}
}

bool SdkWorld::CanMoveBodies() const {
    return m_BodyMoveMode != 2 && Functions::ZRagdollHandler_ApplyImpulseOnRagdoll->Exists();
}

float SdkWorld::PullBody(MovedBody& p_Body, float p_Dt) {
    coop::Transform s_Is;

    if (!ActorTransform(p_Body.actor, s_Is))
        return 99.f;

    // Its speed, from where it was last frame, smoothed over ~80 ms whatever the frame rate (a
    // ragdoll's root jitters; a fixed half-and-half blend was jumpy at 144 fps and sluggish at 30).
    if (p_Body.hasPrev && p_Dt > 0.f) {
        const coop::Vec3 s_Inst = (s_Is.pos - p_Body.prev) * (1.f / p_Dt);
        const float s_Blend = 1.f - std::exp(-p_Dt / 0.08f);
        p_Body.vel = p_Body.vel + (s_Inst - p_Body.vel) * s_Blend;
    }

    p_Body.prev = s_Is.pos;
    p_Body.hasPrev = true;

    const float s_Off = coop::Distance(s_Is.pos, p_Body.want.pos);

    if (p_Body.stage == MovedBody::Settling && s_Off < 0.35f)
        p_Body.path.clear();

    // Held by the partner: where their body is heading a moment from now (it moves on while ours
    // catches up), but never more than half a metre ahead.
    while (!p_Body.path.empty() && coop::Distance(s_Is.pos, p_Body.path.front()) < 0.65f)
        p_Body.path.pop_front();

    coop::Vec3 s_Target = p_Body.path.empty() ? p_Body.want.pos : p_Body.path.front();

    if (p_Body.path.empty() && p_Body.stage == MovedBody::Held && p_Body.wantAt >= 0.0) {
        coop::Vec3 s_Lead = p_Body.wantVel * 0.12f;
        s_Lead.z = 0.f;

        if (const float s_Len = std::sqrt(s_Lead.x * s_Lead.x + s_Lead.y * s_Lead.y); s_Len > 0.5f)
            s_Lead = s_Lead * (0.5f / s_Len);

        s_Target = s_Target + s_Lead;
    }

    const coop::Vec3 s_Err = s_Target - s_Is.pos;
    const float s_Flat = std::sqrt(s_Err.x * s_Err.x + s_Err.y * s_Err.y);
    ZRagdollHandler* s_Ragdoll = p_Body.actor->m_pRagdollHandler;

    if (!s_Ragdoll || p_Dt <= 0.f || p_Body.stage == MovedBody::Waiting)
        return s_Off;

    // The speed wanted: towards the place, at most a brisk drag, nothing once there.
    const float s_Top = p_Body.drag ? 3.5f : 2.5f;
    coop::Vec3 s_Want {};

    if (s_Flat > 0.12f) {
        const float s_Speed = std::min(4.f * s_Flat, s_Top);
        s_Want = { s_Err.x / s_Flat * s_Speed, s_Err.y / s_Flat * s_Speed, 0.f };
    }

    coop::Vec3 s_Change = { s_Want.x - p_Body.vel.x, s_Want.y - p_Body.vel.y, 0.f };
    const float s_ChangeLen = std::sqrt(s_Change.x * s_Change.x + s_Change.y * s_Change.y);

    if (s_ChangeLen > 2.f)
        s_Change = s_Change * (2.f / s_ChangeLen);

    // Up a step or a stair: a little lift while the place is higher (never a throw). Caught on
    // something (a railing, a low wall, a chair) for a while: a short hop at a set rising speed (the
    // controller stops pushing once it rises that fast, so it can't fling the body).
    if (p_Body.drag && m_Now < p_Body.hopUntil)
        s_Change.z = std::clamp(1.6f - p_Body.vel.z, 0.f, 1.2f);
    else if (p_Body.drag && s_Err.z > 0.25f && s_Flat < 2.5f)
        s_Change.z = std::clamp(std::min(2.f, s_Err.z * 3.f) - p_Body.vel.z, 0.f, 1.5f);

    const float s_Gain = c_PullGain * std::clamp(p_Dt * 60.f, 0.25f, 3.f);
    // Pushed near its root: pushes far from a bone turn it, and a body pushed 0.3 m up its back
    // tumbled and flailed on the way.
    const float4 s_At(s_Is.pos.x, s_Is.pos.y, s_Is.pos.z + m_PullLever, 1.f);
    const float4 s_Push(s_Change.x * s_Gain, s_Change.y * s_Gain, s_Change.z * s_Gain, 0.f);

    for (uint32_t b = 0; b < std::min<uint32_t>(m_PullBoneCount, c_PullBones); ++b)
        Functions::ZRagdollHandler_ApplyImpulseOnRagdoll->Call(s_Ragdoll, s_At, s_Push, b, false);

    return s_Off;
}

void SdkWorld::HoldBody(uint64_t p_Id, ZActor* p_Actor, const coop::Transform& p_Xf, bool p_Dumping, bool p_OverEdge) {
    if (!p_Actor || !m_InScene || !CanMoveBodies())
        return;

    auto& s_Body = m_MovedBodies[p_Id];

    if (s_Body.actor != p_Actor) {
        s_Body = {};
        s_Body.actor = p_Actor;
        s_Body.since = s_Body.progressAt = m_Now;
        coop::Transform s_Was;
        ActorTransform(p_Actor, s_Was);
        s_Body.startOff = coop::Distance(s_Was.pos, p_Xf.pos);
        s_Body.startPos = s_Was.pos;

        if (m_Trace) {
            char s_Text[200];
            std::snprintf(s_Text, sizeof(s_Text), "body: %s in the partner's hands (%.1f m from ours)",
                p_Actor->m_sActorName.c_str(), s_Body.startOff);
            m_Trace(s_Text);
        }
    }

    // Picked up again (by the partner) while it settled.
    if (s_Body.stage != MovedBody::Held) {
        s_Body.stage = MovedBody::Held;
        s_Body.retryGripAt = 0.0;
        s_Body.since = s_Body.progressAt = m_Now;
        s_Body.bestOff = 1e9f;
        s_Body.hops = 0;
        s_Body.tries = 0;
        s_Body.path.clear();
        s_Body.wantAt = -1.0;
        s_Body.wantVel = {};
    }

    if (s_Body.overEdge != p_OverEdge)
        s_Body.placedInFall = false;
    s_Body.overEdge = p_OverEdge;
    s_Body.dumping = p_Dumping;
    if (p_Dumping) {
        s_Body.hopUntil = -1.0;
        s_Body.path.clear();
    }

    if (!p_Actor->m_bUnk39) {
        p_Actor->m_bUnk39 = true; // drag prompt
        s_Body.blockedDrag = true;
    }

    // Keep the partner's route around doorways and corners when the local ragdoll falls behind.
    if (!p_Dumping && !s_Body.native.constraint && s_Body.wantAt >= 0.0 &&
        (s_Body.path.empty() || coop::Distance(s_Body.path.back(), s_Body.want.pos) > 0.45f)) {
        constexpr size_t c_MaxWaypoints = 64;

        if (s_Body.path.size() >= c_MaxWaypoints)
            s_Body.path.pop_front();

        s_Body.path.push_back(s_Body.want.pos);
    }

    // The drag's own speed (smoothed: the stream comes in steps).
    if (s_Body.wantAt >= 0.0 && m_Now - s_Body.wantAt > 0.005) {
        const float s_Dt = static_cast<float>(std::min(m_Now - s_Body.wantAt, 0.25));
        const coop::Vec3 s_Inst = (p_Xf.pos - s_Body.wantPrev) * (1.f / s_Dt);
        s_Body.wantVel = s_Body.wantVel + (s_Inst - s_Body.wantVel) * 0.3f;
    }

    if (s_Body.wantAt < 0.0 || m_Now - s_Body.wantAt > 0.005) {
        s_Body.wantPrev = p_Xf.pos;
        s_Body.wantAt = m_Now;
    }

    // Shown again if it was being moved out of sight: someone is dragging it now.
    if (s_Body.hiddenMove) {
        s_Body.hiddenMove = false;
        ZEntityRef s_Ref;
        p_Actor->GetID(s_Ref);
        s_Ref.SetProperty("m_bVisible", true);
    }

    s_Body.drag = true;
    s_Body.lastHeld = m_Now;
    s_Body.want = p_Xf;
}

void SdkWorld::ReleaseNativeDrag(uint64_t p_Id, MovedBody& p_Move) {
    if (!p_Move.native.constraint)
        return;
    // A container can disable the victim before the final packet arrives.
    const auto s_Disabled = m_DisabledBodies.find(p_Id);
    auto* s_Actor = s_Disabled != m_DisabledBodies.end() ? s_Disabled->second : FindNpc(p_Id);
    p_Move.native.Release(s_Actor == p_Move.actor ? s_Actor : nullptr);
}

void SdkWorld::ReleaseNativeDrags() {
    for (auto& [s_Id, s_Move] : m_MovedBodies)
        ReleaseNativeDrag(s_Id, s_Move);
}

void SdkWorld::LetGoBody(uint64_t p_Id) {
    const auto s_It = m_MovedBodies.find(p_Id);

    if (s_It == m_MovedBodies.end() || s_It->second.stage != MovedBody::Held)
        return;

    ReleaseNativeDrag(p_Id, s_It->second);
    s_It->second.stage = MovedBody::Settling;
    s_It->second.since = s_It->second.progressAt = m_Now;
    s_It->second.bestOff = 1e9f;
    s_It->second.wantVel = {};
    ZActor* s_Actor = FindNpc(p_Id);

    if (s_Actor && s_Actor == s_It->second.actor) {
        coop::Transform s_Was;

        if (ActorTransform(s_Actor, s_Was)) {
            // A timeout has no release keyframe. Let the body fall where it
            // is instead of continuing to pull it towards the last hand.
            if (!s_It->second.dumping && s_It->second.lastContact >= 0.0) {
                s_It->second.want = s_Was;
                s_It->second.path.clear();
            }
            s_It->second.startOff = coop::Distance(s_Was.pos, s_It->second.want.pos);
        }

        if (s_It->second.blockedDrag)
            s_Actor->m_bUnk39 = false;

        if (m_Trace)
            m_Trace(std::string("body: ") + s_Actor->m_sActorName.c_str() + " let go of by the partner");
    }

    s_It->second.blockedDrag = false;
}

bool SdkWorld::SomeoneNear(const coop::Vec3& p_Pos, float p_Range) const {
    coop::Transform s_Local;

    if (GetLocalAvatar(s_Local) && coop::Distance(s_Local.pos, p_Pos) < p_Range)
        return true;

    return m_HasPartnerSentXf && coop::Distance(m_PartnerSentXf.pos, p_Pos) < p_Range;
}

void SdkWorld::MoveBodyTo(uint64_t p_Id, ZActor* p_Actor, const coop::Transform& p_Xf, bool p_Hidden) {
    if (!p_Actor || !m_InScene || !CanMoveBodies())
        return;

    // Being pulled already (the partner's drag): it ends where they say.
    if (const auto s_It = m_MovedBodies.find(p_Id); s_It != m_MovedBodies.end() && s_It->second.actor == p_Actor) {
        auto& s_Body = s_It->second;
        s_Body.want = p_Xf;
        LetGoBody(p_Id);

        if (!p_Hidden && s_Body.hiddenMove) {
            ZEntityRef s_Ref;
            p_Actor->GetID(s_Ref);
            s_Ref.SetProperty("m_bVisible", true);
            s_Body.hiddenMove = false;
        }

        if (s_Body.stage == MovedBody::Waiting) {
            s_Body.since = m_Now;
            s_Body.tries = 0;
        }

        return;
    }

    auto& s_Body = m_MovedBodies[p_Id];
    s_Body = {};
    s_Body.actor = p_Actor;
    s_Body.want = p_Xf;
    s_Body.stage = MovedBody::Settling;
    s_Body.since = s_Body.progressAt = m_Now;
    coop::Transform s_Was;
    ActorTransform(p_Actor, s_Was);
    s_Body.startOff = coop::Distance(s_Was.pos, p_Xf.pos);
    s_Body.startPos = s_Was.pos;

    // Moved out of sight only when nobody is near where it lies or where it goes (a body sliding
    // across the floor by itself is no sight to see). Near a player it moves in plain view: hidden,
    // it was a body that vanished in front of them (and stayed gone when the pull stalled).
    if (p_Hidden && !SomeoneNear(s_Was.pos, 25.f) && !SomeoneNear(p_Xf.pos, 25.f)) {
        s_Body.hiddenMove = true;
        ZEntityRef s_Ref;
        p_Actor->GetID(s_Ref);
        s_Ref.SetProperty("m_bVisible", false);
    }
}

void SdkWorld::ForgetMovedBody(uint64_t p_Id) {
    const auto s_It = m_MovedBodies.find(p_Id);

    if (s_It == m_MovedBodies.end())
        return;

    ReleaseNativeDrag(p_Id, s_It->second);
    if (m_InScene && s_It->second.actor == FindNpc(p_Id)) {
        if (s_It->second.blockedDrag)
            s_It->second.actor->m_bUnk39 = false;

        if (s_It->second.hiddenMove) {
            ZEntityRef s_Ref;
            s_It->second.actor->GetID(s_Ref);
            s_Ref.SetProperty("m_bVisible", true);
        }
    }

    m_MovedBodies.erase(s_It);
}

void SdkWorld::UpdateMovedBodies() {
    const float s_Dt = static_cast<float>(std::clamp(m_Now - m_LastBodyPull, 0.0, 0.1));
    m_LastBodyPull = m_Now;

    if (m_MovedBodies.empty())
        return;

    if (!m_InScene) {
        m_MovedBodies.clear();
        return;
    }

    std::vector<uint64_t> s_Done;
    std::vector<std::pair<uint64_t, ZActor*>> s_Unseen;

    for (auto& [s_Id, s_Body] : m_MovedBodies) {
        ZActor* s_Actor = s_Body.actor;

        // Gone from the scene, or not this actor any more.
        if (!s_Actor || FindNpc(s_Id) != s_Actor || !s_Actor->m_bEnabled || !ActorDown(s_Actor)) {
            s_Done.push_back(s_Id);
            continue;
        }

        // Our own 47 took it (dragging, dumping): the game's from here.
        if (s_Actor->m_bIsBeingDragged || s_Actor->m_bIsBeingDumped) {
            if (m_Trace)
                m_Trace(std::string("body: ") + s_Actor->m_sActorName.c_str() + " taken by our 47");

            ClearBodyUnseen(s_Id);
            s_Done.push_back(s_Id);
            continue;
        }

        // The partner's stream stopped without a word: let go.
        if (s_Body.stage == MovedBody::Held && m_Now - s_Body.lastHeld > 0.75)
            LetGoBody(s_Id);

        if (s_Body.blockedDrag)
            s_Actor->m_bUnk39 = true;

        // The constraint or the container owns the trajectory. Never push the
        // same ragdoll towards a second target while it is attached.
        if (s_Body.native.constraint || s_Body.overEdge || (s_Body.stage == MovedBody::Held && s_Body.dumping))
            continue;

        // A retry's wait over: pulled again.
        if (s_Body.stage == MovedBody::Waiting && m_Now >= s_Body.since) {
            s_Body.stage = MovedBody::Settling;
            s_Body.since = s_Body.progressAt = m_Now;
            s_Body.bestOff = 1e9f;
            s_Body.hops = 0;
        }

        const float s_Off = PullBody(s_Body, s_Dt);
        const float s_Speed = std::sqrt(s_Body.vel.x * s_Body.vel.x + s_Body.vel.y * s_Body.vel.y);

        if (s_Body.stage == MovedBody::Waiting)
            continue;

        // Getting nearer, or caught: well off, no nearer for a second and standing still (not just
        // slow to get going: a body at rest takes a moment, and an early hop in game lifted one onto
        // a table), a short hop (up to 2 a try) frees it from a step's edge, a railing, a chair's leg.
        if (s_Off < s_Body.bestOff - 0.1f) {
            s_Body.bestOff = s_Off;
            s_Body.progressAt = m_Now;
        }
        else if (s_Body.drag && m_Now - s_Body.since > 1.5 && m_Now - s_Body.progressAt > 1.0 && s_Off > 0.8f && s_Speed < 0.15f && s_Body.hops < 2 &&
            m_Now >= s_Body.hopUntil + 1.0) {
            s_Body.hopUntil = m_Now + 0.12;
            s_Body.progressAt = m_Now;
            ++s_Body.hops;
            ++m_BodyHops;

            if (m_Trace) {
                char s_Text[160];
                std::snprintf(s_Text, sizeof(s_Text), "body: %s caught %.1f m off, hop %d", s_Actor->m_sActorName.c_str(), s_Off, s_Body.hops);
                m_Trace(s_Text);
            }
        }

        if (s_Body.stage != MovedBody::Settling)
            continue;

        // Time to get there: longer for a longer way (a long drag let go of far behind the stream).
        const double s_For = m_Now - s_Body.since;
        const double s_Allowed = std::clamp(3.0 + 0.6 * s_Body.startOff, 3.0, 8.0);
        const bool s_There = s_Off < 0.35f && s_Speed < 0.4f;
        coop::Transform s_Now;
        const bool s_Level = ActorTransform(s_Actor, s_Now) && std::fabs(s_Now.pos.z - s_Body.want.pos.z) < 0.5f;

        // There and still (or near enough, on the right floor, when time is up): done.
        if (s_There || (s_For > s_Allowed && s_Off < 1.25f && s_Level)) {
            ++m_BodyMovesOk;
            ClearBodyUnseen(s_Id);

            if (m_Trace) {
                char s_Text[240];
                std::snprintf(s_Text, sizeof(s_Text), "body: %s lies where the partner left it (%.2f m off, pulled %.1f m, moved %.1f m, %d hops, try %d)",
                    s_Actor->m_sActorName.c_str(), s_Off, s_Body.startOff, coop::Distance(s_Now.pos, s_Body.startPos), s_Body.hops, s_Body.tries + 1);
                m_Trace(s_Text);
            }

            s_Done.push_back(s_Id);
            continue;
        }

        if (s_For <= s_Allowed)
            continue;

        // Stalled: tried again a little later (it may have been caught on a door that opens, or
        // under another body), twice. After that it stays where it is, in plain view: a body that
        // vanished was worse than one a few metres off. Our AI doesn't see it then, so it raises no
        // alarm the partner's game wouldn't.
        if (s_Body.tries < 2) {
            ++s_Body.tries;
            ++m_BodyRetries;
            s_Body.stage = MovedBody::Waiting;
            s_Body.since = m_Now + 2.5;
            s_Body.path.clear();

            if (m_Trace) {
                char s_Text[200];
                std::snprintf(s_Text, sizeof(s_Text), "body: %s stalled %.1f m off, trying again in 2.5 s", s_Actor->m_sActorName.c_str(), s_Off);
                m_Trace(s_Text);
            }

            continue;
        }

        ++m_BodyMovesFailed;

        if (m_Trace) {
            char s_Text[220];
            std::snprintf(s_Text, sizeof(s_Text), "body: %s couldn't be pulled there (%.1f m off of %.1f): left in view, unseen to our AI",
                s_Actor->m_sActorName.c_str(), s_Off, s_Body.startOff);
            m_Trace(s_Text);
        }

        s_Unseen.emplace_back(s_Id, s_Actor);
        s_Done.push_back(s_Id);
    }

    for (const uint64_t s_Id : s_Done)
        ForgetMovedBody(s_Id);

    for (const auto& [s_Id, s_Actor] : s_Unseen)
        MakeBodyUnseen(s_Id, s_Actor);
}

void SdkWorld::MakeBodyUnseen(uint64_t p_Id, ZActor* p_Actor) {
    const auto s_Scene = Globals::Hitman5Module->m_pEntitySceneContext->m_pScene;

    if (!p_Actor || !p_Actor->m_bEnabled || m_BodyUnseen.contains(p_Id) || !s_Scene)
        return;

    ZEntityRef s_Ref;
    p_Actor->GetID(s_Ref);

    if (ZEntityRef s_Unseen = SpawnQn(c_PartnerUnseenJson, "HitmanCoopBodyUnseen", s_Scene.m_entityRef, m_UnseenFactories, m_UnseenBuilt)) {
        if (s_Unseen.SetProperty("m_rActor", TEntityRef<ZActor>(s_Ref))) {
            s_Unseen.GetEntity()->Activate(0);
            m_BodyUnseen.emplace(p_Id, s_Unseen);
        }
        else
            DeleteHelper(s_Unseen, m_UnseenBuilt);
    }
}

void SdkWorld::ClearBodyUnseen(uint64_t p_Id) {
    const auto s_It = m_BodyUnseen.find(p_Id);

    if (s_It == m_BodyUnseen.end())
        return;

    auto& s_Unseen = s_It->second;

    if (s_Unseen && s_Unseen.GetEntity()) {
        s_Unseen.GetEntity()->Deactivate(0);
        s_Unseen.SetProperty("m_rActor", TEntityRef<ZActor>());
    }

    // Switched off and without an actor it does nothing, but it is still alive: deleted with the
    // other helpers before the next scene clear, so its template is not released under it.
    if (s_Unseen)
        m_SpentUnseen.push_back(s_Unseen);

    m_BodyUnseen.erase(s_It);
}

void SdkWorld::HideBodyForPartner(uint64_t p_Id, ZActor* p_Actor) {
    // Stop physical placement before hiding it, so a finishing pull cannot show it again.
    ForgetMovedBody(p_Id);
    ClearBodyUnseen(p_Id);
    auto& s_Body = m_Bodies[p_Id];
    ClearPresentedBody(s_Body);
    s_Body.peerHidden = true;
    ZEntityRef s_Ref;
    p_Actor->GetID(s_Ref);
    const WorldScript::ReplayScope s_Replay;
    m_ApplyingPeerBodyHide = true;
    BodyStorage::MarkHidden(p_Actor);
    p_Actor->m_bUnk38 = true;
    p_Actor->m_bUnk39 = true;
    p_Actor->m_bBlockDisguisePickup = true;
    s_Ref.SetProperty("m_bVisible", false);

    if (m_Trace)
        m_Trace(std::string("body: ") + p_Actor->m_sActorName.c_str() + " put away by the partner, hidden here");

    if (p_Actor->m_bEnabled)
        p_Actor->RequestDisable();
    m_ApplyingPeerBodyHide = false;
}

std::string SdkWorld::DescribeMovedBodies() const {
    static constexpr const char* c_Stages[] = { "held", "settling", "waiting to retry" };
    std::string s_Out = std::to_string(m_MovedBodies.size()) + " being placed, " + std::to_string(m_BodyMovesOk) + " placed, " +
        std::to_string(m_BodyMovesFailed) + " failed, " + std::to_string(m_BodyHops) + " hops, " + std::to_string(m_BodyRetries) + " retries" +
        (!Functions::ZRagdollHandler_ApplyImpulseOnRagdoll->Exists() ? " (ragdoll push not found)" : "") + ", mode " + std::to_string(m_BodyMoveMode);

    for (const auto& [s_Id, s_Body] : m_MovedBodies) {
        coop::Transform s_Is;
        const float s_Off = s_Body.actor && ActorTransform(s_Body.actor, s_Is) ? coop::Distance(s_Is.pos, s_Body.want.pos) : -1.f;
        char s_Text[200];
        std::snprintf(s_Text, sizeof(s_Text), " | %s: %s %.1f s, %.2f m off%s", s_Body.actor ? s_Body.actor->m_sActorName.c_str() : "?",
            c_Stages[s_Body.stage], m_Now - s_Body.since, s_Off, s_Body.hiddenMove ? ", out of sight" : "");
        s_Out += s_Text;
    }

    return s_Out;
}

// Test: "bodymove <x> <y> <z>" puts the nearest body there as the partner's word would (ragdoll
// off, placed, ragdoll on, checked); "bodymove drag" follows our 47 1.2 m ahead for 3 s as a
// partner's drag would (needs a frozen pose: its own); "bodymove mode <n>"; "bodymove" says how
// they are.
std::string SdkWorld::BodyMoveTest(const std::string& p_Arg) {
    if (p_Arg.rfind("mode ", 0) == 0) {
        SetBodyMoveMode(std::atoi(p_Arg.c_str() + 5));
        return "bodymove: mode " + std::to_string(m_BodyMoveMode);
    }

    if (p_Arg.rfind("lever ", 0) == 0) {
        m_PullLever = std::clamp(static_cast<float>(std::atof(p_Arg.c_str() + 6)), -0.5f, 1.f);
        return "bodymove: pushes " + std::to_string(m_PullLever) + " m above the root";
    }

    if (p_Arg.rfind("bones ", 0) == 0) {
        m_PullBoneCount = static_cast<uint32_t>(std::clamp(std::atoi(p_Arg.c_str() + 6), 1, static_cast<int>(c_PullBones)));
        return "bodymove: pushes on " + std::to_string(m_PullBoneCount) + " bones";
    }

    if (p_Arg.empty())
        return "bodymove: " + DescribeMovedBodies();

    coop::Transform s_Local;

    if (!GetLocalAvatar(s_Local))
        return "bodymove: no 47";

    ZActor* s_Best = nullptr;
    uint64_t s_BestId = 0;
    float s_BestD = 30.f;

    for (const auto& [s_Id, s_Actor] : m_NpcsById) {
        coop::Transform s_Xf;

        if (s_Actor && ActorDown(s_Actor) && ActorTransform(s_Actor, s_Xf))
            if (const float s_D = coop::Distance(s_Xf.pos, s_Local.pos); s_D < s_BestD) {
                s_Best = s_Actor;
                s_BestId = s_Id;
                s_BestD = s_D;
            }
    }

    if (!s_Best)
        return "bodymove: no body within 30 m";

    coop::Transform s_Was;
    ActorTransform(s_Best, s_Was);

    if (p_Arg == "drag") {
        m_BodyDragTestId = s_BestId;
        m_BodyDragTestUntil = m_Now + 3.0;
        return std::string("bodymove: dragging ") + s_Best->m_sActorName.c_str() + " for 3 s";
    }

    coop::Transform s_To = s_Was;

    // here: 1.5 m in front of our 47, on its floor (characters face -Y), out of sight as for the
    // partner's word; pull: 3 m in front, in sight.
    const bool s_Pull = p_Arg == "pull";

    if (p_Arg == "here" || s_Pull)
        s_To.pos = s_Local.pos + coop::Rotate(s_Local.rot, { s_Pull ? 0.f : -1.6f, s_Pull ? -3.f : -1.2f, 0.f }); // (here: ahead and to the left)
    else if (std::sscanf(p_Arg.c_str(), "%f %f %f", &s_To.pos.x, &s_To.pos.y, &s_To.pos.z) != 3)
        return "bodymove: bodymove [x y z | here | pull | drag | mode n]";

    MoveBodyTo(s_BestId, s_Best, s_To, !s_Pull);
    char s_Text[220];
    std::snprintf(s_Text, sizeof(s_Text), "bodymove: %s from (%.2f %.2f %.2f) to (%.2f %.2f %.2f): %s", s_Best->m_sActorName.c_str(), s_Was.pos.x,
        s_Was.pos.y, s_Was.pos.z, s_To.pos.x, s_To.pos.y, s_To.pos.z, m_MovedBodies.count(s_BestId) ? "moving" : "can't move bodies");
    return s_Text;
}

// Test: "bodyprobe <method> <metres>": tries one way of moving the nearest body that far ahead of
// our 47 and logs where it really is, frame by frame. 0: its matrix set once; 1: ragdoll off, set
// every frame, ragdoll on at frame 90; 2: physics impulses towards the place; 3: revived, placed,
// put down again without a ragdoll, placed; 4: ragdoll off, a few frames' wait, set with the cached
// matrix updated, ragdoll on at frame 90.
std::string SdkWorld::BodyProbeStart(const std::string& p_Arg) {
    int s_Method = 0;
    float s_Metres = 3.f;
    std::sscanf(p_Arg.c_str(), "%d %f", &s_Method, &s_Metres);
    coop::Transform s_Local;

    if (!GetLocalAvatar(s_Local))
        return "bodyprobe: no 47";

    ZActor* s_Best = nullptr;
    uint64_t s_BestId = 0;
    float s_BestD = 30.f;

    for (const auto& [s_Id, s_Actor] : m_NpcsById) {
        coop::Transform s_Xf;

        if (s_Actor && ActorDown(s_Actor) && ActorTransform(s_Actor, s_Xf))
            if (const float s_D = coop::Distance(s_Xf.pos, s_Local.pos); s_D < s_BestD) {
                s_Best = s_Actor;
                s_BestId = s_Id;
                s_BestD = s_D;
            }
    }

    if (!s_Best)
        return "bodyprobe: no body within 30 m";

    m_Probe = {};
    m_Probe.id = s_BestId;
    m_Probe.actor = s_Best;
    m_Probe.method = s_Method;
    ActorTransform(s_Best, m_Probe.from);
    m_Probe.to = m_Probe.from;
    m_Probe.to.pos = s_Local.pos + coop::Rotate(s_Local.rot, { 0.f, -s_Metres, 0.f });
    m_Probe.to.pos.z = m_Probe.from.pos.z;
    m_Probe.active = true;

    char s_Text[220];
    std::snprintf(s_Text, sizeof(s_Text), "bodyprobe: method %d on %s from (%.2f %.2f %.2f) to (%.2f %.2f %.2f), %.2f m; ragdoll handler %p",
        s_Method, s_Best->m_sActorName.c_str(), m_Probe.from.pos.x, m_Probe.from.pos.y, m_Probe.from.pos.z, m_Probe.to.pos.x, m_Probe.to.pos.y,
        m_Probe.to.pos.z, coop::Distance(m_Probe.from.pos, m_Probe.to.pos), static_cast<void*>(s_Best->m_pRagdollHandler));
    return s_Text;
}

void SdkWorld::UpdateBodyProbe() {
    if (!m_Probe.active)
        return;

    ZActor* s_Actor = m_Probe.actor;

    if (!m_InScene || FindNpc(m_Probe.id) != s_Actor) {
        m_Probe.active = false;
        return;
    }

    const int f = m_Probe.frame++;
    ZEntityRef s_Ref;
    s_Actor->GetID(s_Ref);
    auto* s_Spatial = s_Ref.QueryInterface<ZSpatialEntity>();
    auto* s_Character = static_cast<ZHM5BaseCharacter*>(s_Actor);

    // Where it is now, before this frame's step.
    coop::Transform s_Is;
    ActorTransform(s_Actor, s_Is);

    if (f == 1 || f == 2 || f == 5 || f == 10 || f == 30 || f == 60 || f == 89 || f == 92 || f == 100 || f == 120 || f == 150) {
        char s_Text[240];
        std::snprintf(s_Text, sizeof(s_Text), "bodyprobe: method %d frame %d: at (%.2f %.2f %.2f), %.2f m from where it lay, %.2f m from the target; dead=%d alive=%d",
            m_Probe.method, f, s_Is.pos.x, s_Is.pos.y, s_Is.pos.z, coop::Distance(s_Is.pos, m_Probe.from.pos), coop::Distance(s_Is.pos, m_Probe.to.pos),
            s_Actor->IsDead() ? 1 : 0, s_Actor->IsAlive() ? 1 : 0);

        if (m_Trace)
            m_Trace(s_Text);
    }

    const auto s_Set = [&] {
        if (s_Spatial)
            s_Spatial->SetObjectToWorldMatrixFromEditor(ToMatrix(m_Probe.to));
    };

    switch (m_Probe.method) {
        case 0:
            if (f == 0)
                s_Set();
            break;

        case 1:
            if (f == 0)
                Functions::ZHM5BaseCharacter_DeactivateRagdoll->Call(s_Character);

            if (f < 90)
                s_Set();
            else if (f == 90)
                Functions::ZHM5BaseCharacter_ActivateRagdoll->Call(s_Character, false);

            break;

        case 2:
            // A push towards the place on each of its first bones, every frame for a second.
            if (f < 60 && s_Actor->m_pRagdollHandler && Functions::ZRagdollHandler_ApplyImpulseOnRagdoll->Exists()) {
                coop::Vec3 s_Dir = m_Probe.to.pos - s_Is.pos;
                const float s_Len = coop::Distance(m_Probe.to.pos, s_Is.pos);

                if (s_Len > 0.2f) {
                    s_Dir = { s_Dir.x / s_Len * 6.f, s_Dir.y / s_Len * 6.f, 1.5f };

                    for (uint32_t b = 0; b < 12; ++b)
                        Functions::ZRagdollHandler_ApplyImpulseOnRagdoll->Call(s_Actor->m_pRagdollHandler, float4(s_Is.pos.x, s_Is.pos.y, s_Is.pos.z + 0.3f, 1.f),
                            float4(s_Dir.x, s_Dir.y, s_Dir.z, 0.f), b, false);
                }
            }

            break;

        case 3:
            if (f == 0 && Functions::ZActor_ReviveActor->Exists())
                Functions::ZActor_ReviveActor->Call(s_Actor);

            if (f > 0 && f < 90)
                s_Set();

            if (f == 30)
                KillForPartner(s_Actor, EDamageEvent::eDE_UNDEFINED, EDeathBehavior::eDB_NO_RAGDOLL);

            break;

        case 4:
            if (f == 0)
                Functions::ZHM5BaseCharacter_DeactivateRagdoll->Call(s_Character);

            if (f >= 6 && f < 90) {
                s_Set();

                if (s_Spatial)
                    Functions::ZSpatialEntity_UpdateCachedWorldMat->Call(s_Spatial);
            }
            else if (f == 90)
                Functions::ZHM5BaseCharacter_ActivateRagdoll->Call(s_Character, false);

            break;
    }

    if (f >= 150)
        m_Probe.active = false;
}

// The drag test's frame: the body 1.2 m ahead of our 47, as a partner's stream would put it.
void SdkWorld::UpdateBodyDragTest() {
    if (!m_BodyDragTestId)
        return;

    ZActor* s_Actor = FindNpc(m_BodyDragTestId);
    coop::Transform s_Local;

    if (!s_Actor || m_Now > m_BodyDragTestUntil || !GetLocalAvatar(s_Local)) {
        LetGoBody(m_BodyDragTestId);
        m_BodyDragTestId = 0;
        return;
    }

    // Characters face -Y.
    coop::Transform s_Xf = s_Local;
    s_Xf.pos = s_Local.pos + coop::Rotate(s_Local.rot, { 1.5f, -2.5f, 0.f }); // (ahead and to the right: away from where "pull" leaves it)
    HoldBody(m_BodyDragTestId, s_Actor, s_Xf);
}

void SdkWorld::NoteBodyHidden(const std::string& p_Json) {
    if (!m_InScene || m_ApplyingPeerBodyHide)
        return;

    std::string s_Repo, s_Name;
    uint64_t s_Id = 0;

    if (coop::GameEvents::String(p_Json, "RepositoryId", s_Repo)) {
        RefreshNpcRepoIds();

        if (const auto s_It = m_NpcByRepo.find(coop::GameEvents::NormalizeRepositoryId(s_Repo)); s_It != m_NpcByRepo.end())
            s_Id = s_It->second;
    }

    if (!s_Id && coop::GameEvents::String(p_Json, "ActorName", s_Name)) {
        for (const auto& [s_Key, s_Actor] : m_NpcsById) {
            if (!s_Actor || !ActorDown(s_Actor) || s_Name != s_Actor->m_sActorName.c_str())
                continue;

            if (s_Id)
                return; // the event cannot identify either of two bodies with this name

            s_Id = s_Key;
        }
    }

    if (!s_Id)
        return;

    if (const auto s_Known = m_WorldBodies.find(s_Id); s_Known != m_WorldBodies.end() && s_Known->second.change.phase == coop::BodyPhase::Hidden)
        return;

    auto& s_Body = m_Bodies[s_Id];
    coop::BodyChange s_Change = s_Body.handling.Latest();
    s_Change.id = s_Id;

    if (auto* s_Actor = FindNpc(s_Id)) {
        if (s_Actor->m_bEnabled) {
            const auto s_Player = SDK()->GetLocalPlayer();
            ZActor* s_Target = nullptr;
            BodyStorage::Action s_Action;
            const bool s_ActiveEdge = BodyStorage::GetPlayerBody(s_Player.m_pInterfaceRef, HeroMovements(s_Player.m_pInterfaceRef),
                s_Target, s_Action) && s_Target == s_Actor && s_Action == BodyStorage::Action::OverEdge;
            if (s_ActiveEdge || (s_Change.overEdge && !BodyStorage::IsHidden(s_Actor)))
                return; // a disposal signal alone does not establish that the actor is hidden
        }
        s_Body.actor = s_Actor;
        ActorTransform(s_Actor, s_Change.xf);
        s_Change.dead = Dead(s_Actor);
    }

    // The target of a dump isn't proof of insertion. CollectStoredBodies checks the inventory.
    if (s_Change.phase == coop::BodyPhase::Dumping)
        s_Change.container = 0;
    if (!s_Body.peerHidden && s_Body.handling.ConfirmHidden(s_Change))
        m_BodyDisposals.insert_or_assign(s_Id, s_Body.handling.Latest());
}

void SdkWorld::CollectBodyChanges(coop::BodyUpdates& p_Out, const std::function<bool(uint64_t)>& p_OwnsNpc) {
    if (!m_InScene)
        return;

    auto& s_Changes = p_Out.changes;
    auto& s_Held = p_Out.held;
    m_LooseBodySources.clear();
    for (const auto& [s_Id, s_Hidden] : m_BodyDisposals)
        s_Changes.push_back({ s_Hidden });

    m_BodyDisposals.clear();
    coop::Transform s_Local;
    const bool s_HaveLocal = GetLocalAvatar(s_Local);
    const auto s_Player = SDK()->GetLocalPlayer();
    ZActor* s_PlayerBody = nullptr;
    BodyStorage::Action s_Action;
    void* s_Destination = nullptr;
    const bool s_HaveNativeTarget = BodyStorage::GetPlayerBody(s_Player.m_pInterfaceRef, HeroMovements(s_Player.m_pInterfaceRef),
        s_PlayerBody, s_Action, &s_Destination);
    uint64_t s_ContainerKey = 0;
    if (s_HaveNativeTarget && s_Destination) {
        for (const auto& [s_Key, s_Bin] : m_BodyContainers) {
            if (s_Bin.native == s_Destination) {
                s_ContainerKey = s_Key;
                break;
            }
        }
    }

    for (const auto& [s_Id, s_Actor] : m_NpcsById) {
        if (!s_Id || !s_Actor || !s_Actor->m_bEnabled || s_Actor == m_LocalVictim)
            continue;

        const bool down = ActorDown(s_Actor);
        if (!down) {
            if (const auto s_It = m_Bodies.find(s_Id); s_It != m_Bodies.end()) {
                ClearPresentedBody(s_It->second);
                m_Bodies.erase(s_It);
                ForgetMovedBody(s_Id);
                ClearBodyUnseen(s_Id);
                m_DownForPartner.erase(s_Id);
                m_WorldBodies.erase(s_Id);
                m_WorldBodyOutfits.erase(s_Id);
            }

            continue;
        }

        auto& s_Body = m_Bodies[s_Id];

        if (s_Body.actor && s_Body.actor != s_Actor) {
            ClearPresentedBody(s_Body);
            s_Body = {};
            ForgetMovedBody(s_Id);
            ClearBodyUnseen(s_Id);
        }

        s_Body.actor = s_Actor;

        if (!s_Body.peerHidden && s_Body.suspendedAt >= 0.0 && m_Now - s_Body.suspendedAt > 0.75) {
            ResumeBodyPhysics(s_Body);
            if (const auto s_Frame = m_WorldBodies.find(s_Id); s_Frame != m_WorldBodies.end() && s_Frame->second.change.Held())
                s_Frame->second.pose = {};
        }

        if (s_Body.peerHidden) {
            if (!BodyStorage::IsHidden(s_Actor)) {
                const WorldScript::ReplayScope s_Replay;
                BodyStorage::MarkHidden(s_Actor);
            }
            const auto s_Saved = m_WorldBodies.find(s_Id);
            if (s_Saved != m_WorldBodies.end() && s_Saved->second.change.Stored()) {
                PresentContainerBody(s_Body, s_Saved->second, false);
                if (s_Actor->m_bHasAIIcon)
                    BodyStorage::ClearActorIcon(s_Actor);
                continue;
            }
            s_Actor->m_bUnk38 = true;
            s_Actor->m_bUnk39 = true;
            if (s_Actor->m_bHasAIIcon)
                BodyStorage::ClearActorIcon(s_Actor);
            s_Actor->m_bBlockDisguisePickup = true;
            continue;
        }

        // Stripped, by whatever the game does to strip it (the outfit itself often stays as it
        // was): told to the partner, unless it is their doing (see ApplyPeerBodyOutfit).
        if (!s_Body.clothKnown) {
            s_Body.clothKnown = true;
            s_Body.cloth = s_Actor->m_bHasClothOutfit;
        }
        else if (s_Body.cloth && !s_Actor->m_bHasClothOutfit) {
            s_Body.cloth = false;

            if (const std::string s_Repo = s_Actor->m_rOutfit.m_pInterfaceRef ? OutfitKitToRepositoryId(s_Actor->m_rOutfit.m_pInterfaceRef) : std::string(); !s_Repo.empty()) {
                Tell("Coop_BodyOutfit", std::to_string(s_Id) + " " + s_Repo + " " + std::to_string(s_Actor->m_nOutfitCharset) + " " +
                    std::to_string(s_Actor->m_nOutfitVariation) + " 1");

                if (m_Trace)
                    m_Trace(std::string("body: ") + s_Actor->m_sActorName.c_str() + " stripped (seen by its clothes), told to the partner");
            }
        }
        else if (!s_Body.cloth && s_Actor->m_bHasClothOutfit)
            s_Body.cloth = true;

        // 47 took its clothes: it wears something else now, told to the partner (also told as the
        // game does it, see OnActorOutfitSet).
        if (!s_Body.outfitKnown)
            RememberBodyOutfit(s_Body, s_Actor);
        else if (s_Actor->m_rOutfit.m_pInterfaceRef != s_Body.kit || s_Actor->m_nOutfitCharset != s_Body.charset ||
            s_Actor->m_nOutfitVariation != s_Body.variation) {
            RememberBodyOutfit(s_Body, s_Actor);
            const std::string s_Repo = s_Actor->m_rOutfit.m_pInterfaceRef ? OutfitKitToRepositoryId(s_Actor->m_rOutfit.m_pInterfaceRef) : std::string();

            if (!s_Repo.empty()) {
                Tell("Coop_BodyOutfit", std::to_string(s_Id) + " " + s_Repo + " " + std::to_string(s_Body.charset) + " " +
                    std::to_string(s_Body.variation) + (s_Actor->m_bHasClothOutfit ? " 0" : " 1"));

                if (m_Trace)
                    m_Trace(std::string("body: ") + s_Actor->m_sActorName.c_str() + " now wears " + s_Repo + ", told to the partner");
            }
        }

        const auto& s_Last = s_Body.handling.Latest();
        coop::Transform s_Xf = s_Last.xf;
        const bool s_HaveTransform = ActorTransform(s_Actor, s_Xf);
        const bool s_LocalGrip = s_HaveNativeTarget ? s_Actor == s_PlayerBody :
            s_Last.Held() || (s_HaveTransform && s_HaveLocal && coop::Distance(s_Xf.pos, s_Local.pos) < 4.5f);
        const bool s_Dumping = s_Actor->m_bIsBeingDumped || (s_Actor == s_PlayerBody && s_Action != BodyStorage::Action::Drag);
        const bool s_InHands = (s_Actor->m_bIsBeingDragged || s_Dumping) && s_LocalGrip;
        const bool s_Hidden = BodyStorage::IsHidden(s_Actor) && !s_InHands;
        auto s_Phase = coop::BodyPhase::Released;

        if (s_InHands) {
            s_Phase = s_Dumping ? coop::BodyPhase::Dumping : coop::BodyPhase::Dragging;
            s_Body.afterDrag = !s_Dumping;

            if (!s_Last.Held()) {
                ClearNpcMotion(s_Id);
                ClearPresentedBody(s_Body);
                m_PendingBodies.erase(s_Id);
                m_DownForPartner.erase(s_Id);
                s_Body.authored = true;
                s_Body.pairedFall = false;
                s_Body.latestPose = {};
                s_Body.capturedAt = 0;
                ForgetMovedBody(s_Id);
                ClearBodyUnseen(s_Id);
            }
        }
        else if (s_Hidden)
            s_Phase = coop::BodyPhase::Hidden;

        const bool s_NativeEdge = s_Actor == s_PlayerBody && s_Action == BodyStorage::Action::OverEdge;
        const bool s_OverEdge = s_InHands
            ? s_Dumping && (s_NativeEdge || (s_Last.overEdge && s_Action != BodyStorage::Action::Container))
            : s_Last.overEdge;
        const uint64_t s_Target = s_Phase == coop::BodyPhase::Dumping && !s_OverEdge ? s_ContainerKey : 0;
        const coop::BodyChange s_Change { s_Id, s_Phase, s_Xf, Dead(s_Actor), s_Target, s_OverEdge,
            s_Target && BodyStorage::Closing(s_Destination) };
        const bool s_Changed = (s_HaveTransform || s_Last.Held() || s_Hidden) && s_Body.handling.Observe(s_Change, m_Now);
        if (s_Changed && !s_Last.WorldPose())
            s_Changes.push_back({ s_Last });
        if (s_Hidden || s_Last.phase == coop::BodyPhase::Hidden) {
            ClearPresentedBody(s_Body);
            continue;
        }

        if (m_DownForPartner.contains(s_Id)) {
            // The body can stream out or get a new animator when its outfit changes.
            const auto s_Saved = m_WorldBodies.find(s_Id);
            if (m_PresenceSynced && s_Saved != m_WorldBodies.end() && !s_Saved->second.change.Held() &&
                !s_Saved->second.pose.rotations.empty()) {
                void* s_Animator = PoseHook::BodyAnimator(s_Actor);
                if (s_Animator != s_Body.posedAnimator)
                    PresentBodyPose(s_Body, s_Animator, nullptr, s_Saved->second.pose);
            }
            continue;
        }

        if (!s_Last.id && !s_Body.authored && p_OwnsNpc && !p_OwnsNpc(s_Id))
            continue;

        // Watch the held body too, so there is already a world-space sample when the grip ends.
        void* s_Animator = PoseHook::BodyAnimator(s_Actor);
        if (s_Animator)
            m_LooseBodySources.push_back(s_Animator);

        if (s_Last.Held() && !s_Last.WorldPose()) {
            s_Held.push_back(s_Last);
            if (s_Last.phase == coop::BodyPhase::Dragging)
                s_Held.back().grip.limb = BodyStorage::DraggedLimb(s_Actor);
        }
        else if (s_HaveTransform || s_Changed || s_InHands) {
            s_Body.authored |= m_PresenceSynced;
            CollectWorldBody(s_Body, s_Animator, s_Change, p_Out);
        }
    }

    // Dumping into a container can remove the actor from the list before the next observation.
    for (auto& [s_Id, s_Body] : m_Bodies) {
        const auto& s_Last = s_Body.handling.Latest();

        ZActor* s_Actor = FindNpc(s_Id);

        if (s_Actor && s_Actor->m_bEnabled)
            continue;
        ClearPresentedBody(s_Body);
        if (!s_Last.id)
            continue;

        const bool s_Disabled = m_DisabledBodies.contains(s_Id) || (s_Actor && !s_Actor->m_bEnabled);
        if (s_Body.handling.ObserveMissing(s_Disabled, m_Now))
            s_Changes.push_back({ s_Last, s_Last.WorldPose() ? s_Body.latestPose.pose : coop::Pose {} });
    }

    CollectStoredBodies(p_Out);
    PoseHook::WatchLooseBodies(m_LooseBodySources);
    auto* s_AnimatedBody = s_Held.empty() || s_Held.front().phase == coop::BodyPhase::Dragging ? nullptr : FindNpc(s_Held.front().id);
    PoseHook::WatchBody(PoseHook::BodyAnimator(s_AnimatedBody));

    for (const auto& s_Frame : s_Changes) {
        const auto& s_Change = s_Frame.change;
        if (s_Change.phase == coop::BodyPhase::Hidden) {
            ClearPresentedBody(m_Bodies[s_Change.id]);
            m_PendingBodies.erase(s_Change.id);
        }
        m_WorldBodies.insert_or_assign(s_Change.id, s_Frame);
    }

    for (const auto& s_Body : s_Held)
        m_WorldBodies.insert_or_assign(s_Body.id, coop::BodyFrame { s_Body });

    if (m_Trace) {
        for (const auto& [s_Change, s_Pose] : s_Changes) {
            if (s_Change.phase == coop::BodyPhase::NaturalRest)
                continue;

            static constexpr const char* c_Phases[] = { "dragging", "dumping", "released", "settled", "hidden" };
            char s_Text[128];
            std::snprintf(s_Text, sizeof(s_Text), "body: %016llx %s, %zu pose bones, told to the partner",
                static_cast<unsigned long long>(s_Change.id), c_Phases[static_cast<size_t>(s_Change.phase)], s_Pose.rotations.size());
            m_Trace(s_Text);
        }
    }
}

namespace {
bool ReadLinkedWorldPose(const ZActor* p_Actor, size_t p_Count, std::vector<PoseHook::Bone>& p_Bones, coop::Pose& p_Pose);
}

void SdkWorld::CollectStoredBodies(coop::BodyUpdates& p_Out) {
    for (const auto& [s_Key, s_Container] : m_BodyContainers) {
        BodyStorage::Contents s_Contents;
        if (!BodyStorage::Read(s_Container.native, s_Contents))
            continue;

        for (uint32_t i = 0; i < s_Contents.count; ++i) {
            const auto& s_Stored = s_Contents.actors[i];
            const auto* s_Type = s_Stored.m_entityRef ? s_Stored.m_entityRef->GetType() : nullptr;

            if (!s_Type || !s_Stored.m_pInterfaceRef || s_Stored.m_pInterfaceRef == m_PartnerActor || !s_Type->m_nEntityID)
                continue;

            const uint64_t s_Id = s_Type->m_nEntityID;
            if (const auto s_Count = m_IdCountScratch.find(s_Id); s_Count != m_IdCountScratch.end() && s_Count->second > 1)
                continue;
            const auto s_Known = m_WorldBodies.find(s_Id);
            const bool refresh = s_Known != m_WorldBodies.end() && s_Known->second.change.Stored() &&
                s_Known->second.change.container == s_Key;
            auto& body = m_Bodies[s_Id];
            if (body.peerHidden)
                continue; // Never relay a pose that we applied ourselves.
            auto* actor = s_Stored.m_pInterfaceRef;
            if (refresh) {
                if (!body.handling.Latest().Stored() || body.handling.Latest().container != s_Key)
                    continue;
                // The clip can settle after insertion, and adding a second
                // occupant can change the first one's slot pose.
                if (body.storedCount != s_Contents.count) {
                    body.storedAt = m_Now;
                    body.storedCount = s_Contents.count;
                    body.nextStorageSample = m_Now;
                }
                if (m_Now < body.nextStorageSample || m_Now - body.storedAt > 2.0 || !actor->m_bEnabled)
                    continue;
            }

            auto change = refresh ? s_Known->second.change : body.handling.Latest();
            change.id = s_Id;
            change.container = s_Key;
            change.dead |= Dead(actor);
            if (actor->m_bEnabled)
                ActorTransform(actor, change.xf);
            if (!refresh) {
                if (!body.handling.ConfirmHidden(change))
                    continue;
                change = body.handling.Latest();
                body.storedAt = m_Now;
                body.storedCount = s_Contents.count;
            }
            body.nextStorageSample = m_Now + (refresh ? .2 : .05);
            coop::BodyFrame sample { change };
            if (actor->m_bEnabled && ReadLinkedWorldPose(actor, 0, m_BodyPoseScratch, m_LoosePoseScratch)) {
                std::swap(sample.pose, m_LoosePoseScratch);
                coop::BodyJoints joints;
                if (BodyStorage::WorldJoints(actor, joints) && joints.Valid(change.xf.pos))
                    sample.pose.joints = joints;
            }
            else if (!refresh && body.latestPose.change.container == s_Key)
                sample.pose = body.latestPose.pose;
            if (refresh && !coop::StoredPoseChanged(s_Known->second, sample))
                continue;

            // Prefer confirmed inventory over generic BodyHidden in the same frame.
            const auto same = [s_Id](const coop::BodyFrame& f) { return f.change.id == s_Id; };
            std::erase_if(p_Out.changes, same);
            std::erase_if(p_Out.moving, same);
            std::erase_if(p_Out.held, [s_Id](const coop::BodyChange& b) { return b.id == s_Id; });
            const auto hip = sample.pose.joints ? sample.pose.joints->hip : coop::Vec3 {};
            CoopLog::Fmt(coop::LogLevel::Debug, "body", "%016llx stored %s: native joints %d, hip %.3f %.3f %.3f",
                static_cast<unsigned long long>(s_Id), refresh ? "refresh" : "source", int(sample.pose.joints.has_value()),
                hip.x, hip.y, hip.z);
            p_Out.changes.push_back(std::move(sample));
        }
    }
}

namespace {
bool ReadBodyPose(const std::vector<PoseHook::Bone>& p_Bones, coop::Pose& p_Pose, bool p_WorldRoot = false) {
    if (p_Bones.size() < 2 || p_Bones.size() > coop::kMaxPoseBones)
        return false;
    BonesToPose(p_Bones, p_Pose);
    const auto& s_Root = p_Pose.rootPos;
    if (p_WorldRoot) {
        if (!(std::fabs(s_Root.x) <= 100000.f && std::fabs(s_Root.y) <= 100000.f && std::fabs(s_Root.z) <= 100000.f))
            return false;
    }
    else if (!(coop::Length(s_Root) <= 10.f))
        return false;
    if (!(coop::Length(p_Pose.pelvisPos) <= 10.f))
        return false;
    for (auto& s_Rotation : p_Pose.rotations) {
        if (!std::isfinite(coop::Dot(s_Rotation, s_Rotation)))
            return false;
        s_Rotation = coop::Normalize(s_Rotation);
    }
    return true;
}

bool ReadLinkedWorldPose(const ZActor* p_Actor, size_t p_Count, std::vector<PoseHook::Bone>& p_Bones, coop::Pose& p_Pose) {
    if (!p_Actor || p_Count == 1 || p_Count > coop::kMaxPoseBones)
        return false;
    const auto* s_Mesh = p_Actor->m_pGeomLinkedEntityInterface.m_pInterfaceRef;
    p_Bones.resize(p_Count ? p_Count : coop::kMaxPoseBones);
    const auto s_Copied = PoseHook::LinkedBodyPose(s_Mesh, p_Count, p_Bones.data(), p_Bones.size());
    if (!s_Copied)
        return false;
    p_Bones.resize(s_Copied);
    if (!ReadBodyPose(p_Bones, p_Pose))
        return false;
    const auto s_Root = coop::PoseRootInWorld(SdkWorld::ToTransform(s_Mesh->GetObjectToWorldMatrix()), p_Pose);
    p_Pose.rootPos = s_Root.pos;
    p_Pose.rotations.front() = s_Root.rot;
    return coop::Length(s_Root.pos) <= 100000.f;
}
}

void SdkWorld::CollectWorldBody(Body& p_Body, void* p_Animator, const coop::BodyChange& p_Change, coop::BodyUpdates& p_Out) {
    coop::BodyFrame s_Observed { p_Change };
    auto& s_Current = m_WorldBodies[p_Change.id];
    const bool s_Released = p_Body.afterDrag && p_Change.Loose() && !p_Change.overEdge;
    const bool s_Endpoint = s_Released && (s_Current.change.phase == coop::BodyPhase::Dragging ||
        (s_Current.change.phase == coop::BodyPhase::Released && p_Body.stillSince >= 0.0 && m_Now - p_Body.stillSince >= 0.7));
    const bool s_Captured = p_Animator && PoseHook::TakeLooseBodyPose(p_Animator, p_Change.xf.pos, p_Body.capturedAt, m_BodyPoseScratch) &&
        ReadBodyPose(m_BodyPoseScratch, m_LoosePoseScratch, true);
    if (s_Captured)
        std::swap(p_Body.latestPose.pose, m_LoosePoseScratch);
    // At release and landing take the current evaluated skeleton, even between
    // regular captures. Never send the previous grip-relative pose as world space.
    bool s_Linked = false;
    if (s_Endpoint || (s_Captured && (s_Released || p_Change.container))) {
        s_Linked = ReadLinkedWorldPose(p_Body.actor, s_Endpoint ? 0 : p_Body.latestPose.pose.rotations.size(),
            m_BodyPoseScratch, m_LoosePoseScratch);
        if (s_Linked)
            std::swap(p_Body.latestPose.pose, m_LoosePoseScratch);
    }
    if (s_Captured || s_Linked) {
        p_Body.latestPose.change = p_Change;
        coop::BodyJoints s_Joints;
        if ((s_Released || p_Change.container) && BodyStorage::WorldJoints(p_Body.actor, s_Joints))
            p_Body.latestPose.pose.joints = s_Joints;
    }
    const bool s_HavePose = !p_Body.latestPose.pose.rotations.empty();
    const bool s_UsePhysicsPosition = (p_Change.overEdge || s_Released) && s_HavePose && !s_Linked &&
        (s_Endpoint || GetTickCount64() - p_Body.capturedAt > 150) &&
        coop::Distance(p_Change.xf.pos, p_Body.latestPose.change.xf.pos) > (s_Endpoint ? 0.f : 0.02f);
    if (s_UsePhysicsPosition) {
        // An off-screen ragdoll can still fall after its animation jobs stop. Keep the
        // last joints and carry them with the source's measured physics position.
        s_Observed.pose = p_Body.latestPose.pose;
        coop::ShiftWorldPose(s_Observed.pose, p_Change.xf.pos - p_Body.latestPose.change.xf.pos);
    }
    const auto& s_Sample = s_HavePose && !s_UsePhysicsPosition ? p_Body.latestPose : s_Observed;

    const auto s_SaveSample = [&] {
        // The sampled origin belongs to the skeleton. Phase and lid state can advance
        // even on a tick when there wasn't a new animation job.
        s_Current.change = p_Change;
        s_Current.change.xf = s_Sample.change.xf;
        s_Current.pose = s_Sample.pose;
        p_Body.stillSince = m_Now;
    };
    const bool s_Started = !s_Current.change.id ||
        ((s_Current.change.Held() || p_Change.Held()) &&
            (s_Current.change.phase != p_Change.phase || s_Current.change.overEdge != p_Change.overEdge ||
             s_Current.change.container != p_Change.container));
    const bool s_Woke = !s_Current.change.Moving() && coop::LooseBodyMoved(s_Current, s_Sample);
    if (s_Started || s_Woke) {
        s_SaveSample();
        p_Out.changes.push_back(s_Current);
        return;
    }

    const bool s_DeathChanged = s_Current.change.dead != p_Change.dead;
    s_Current.change.dead = p_Change.dead;
    if (!s_Current.change.Moving()) {
        if (s_DeathChanged)
            p_Out.changes.push_back(s_Current);
        return;
    }

    if (p_Change.container || coop::LooseBodyMoved(s_Current, s_Sample))
        s_SaveSample();

    if (p_Body.stillSince < 0.0)
        p_Body.stillSince = m_Now;
    const double s_StillFor = m_Now - p_Body.stillSince;
    if (!p_Change.Held() && s_StillFor >= 0.7) {
        s_SaveSample();
        s_Current.change.phase = p_Body.handling.Latest().id ? coop::BodyPhase::Settled : coop::BodyPhase::NaturalRest;
        p_Body.handling.ConfirmSettled(s_Current.change);
        p_Out.changes.push_back(s_Current);
    }
    else if (s_DeathChanged)
        p_Out.changes.push_back(s_Current);
    else if (s_HavePose && s_StillFor < 0.2)
        p_Out.moving.push_back(s_Current);
}

bool SdkWorld::GetLocalBodyPose(uint64_t p_Id, const coop::Transform& p_Avatar, bool p_HaveGrip, coop::DragLimb p_Limb, coop::Pose& p_Pose, bool& p_AtGrip) {
    auto* s_Actor = FindNpc(p_Id);
    p_AtGrip = false;
    if (p_Limb != coop::DragLimb::None)
        return false;
    return PoseHook::BodyPose(PoseHook::BodyAnimator(s_Actor), p_Avatar, p_HaveGrip, m_BodyPoseScratch, p_AtGrip) &&
        ReadBodyPose(m_BodyPoseScratch, p_Pose);
}

void SdkWorld::ApplyPeerBody(const coop::BodyChange& p_Change, const coop::Pose& p_Pose, bool p_Snapshot) {
    if (!m_InScene)
        return;

    if (TryApplyPeerBody(p_Change, p_Pose, p_Snapshot))
        m_PendingBodies.erase(p_Change.id);
    else if (m_PendingBodies.size() < 1024 || m_PendingBodies.contains(p_Change.id)) {
        const double s_Until = p_Change.Loose() ? std::numeric_limits<double>::infinity() : m_Now + (p_Change.Held() ? 0.75 : 20.0);
        m_PendingBodies.insert_or_assign(p_Change.id, PendingBody { { p_Change, p_Pose }, s_Until, p_Snapshot, m_Now });
    }
}

void SdkWorld::DriveNativeDrag(uint64_t id, MovedBody& move, coop::DragLimb limb) {
    // All transforms below come from this client's evaluated meshes. Preserve
    // the local joint orientation on pickup, then rotate with the hands.
    const bool active = move.native.constraint != nullptr;
    if (limb == coop::DragLimb::None && active)
        limb = move.native.limb;
    coop::Transform hands, body, joint;
    if (!m_PartnerActor || m_PartnerHidden || !BodyStorage::HandFrame(m_PartnerActor, hands) ||
        !ActorTransform(move.actor, body)) {
        if (active && m_Now - move.lastContact > .15)
            ReleaseNativeDrag(id, move);
        return;
    }
    // A rig without a native constraint can still follow the local hands
    // using the ordinary loose-body physics. Never chase the sender's torso.
    move.want.pos = hands.pos;
    if (limb == coop::DragLimb::None || m_Now < move.retryGripAt)
        return;
    if (!active || limb != move.native.limb) {
        if (!BodyStorage::WorldGrip(move.actor, limb, joint))
            return;
        move.gripRotation = coop::InDragFrame(hands, joint).rot;
    }
    const auto target = coop::FromDragFrame(hands, { {}, move.gripRotation });
    const auto partner = m_PartnerAnimatedRoot ? m_PartnerAnimatedRoot->pos : m_PartnerSentXf.pos;
    if (!coop::ValidDragTarget(limb, target, body.pos, partner) || !move.native.Drive(move.actor, limb, target)) {
        ReleaseNativeDrag(id, move);
        move.retryGripAt = m_Now + .2;
        return;
    }
    move.lastContact = m_Now;
    if (!active) {
        move.path.clear();
        move.hasPrev = false;
        move.vel = {};
        move.hopUntil = -1.0;
        CoopLog::Fmt(coop::LogLevel::Debug, "body", "%016llx local native drag, limb %u",
            static_cast<unsigned long long>(id), static_cast<unsigned>(limb));
    }
}

void SdkWorld::ShowPeerBody(const coop::BodyChange& p_Change, const coop::Transform& p_Avatar, const coop::Pose& p_Pose) {
    ApplyPeerBody(p_Change);
    const auto s_Moved = m_MovedBodies.find(p_Change.id);
    if (s_Moved == m_MovedBodies.end() || s_Moved->second.stage != MovedBody::Held)
        return;

    const auto s_Body = m_Bodies.find(p_Change.id);
    if (s_Body == m_Bodies.end() || m_PendingBodies.contains(p_Change.id) ||
        !m_DownForPartner.contains(p_Change.id) || s_Body->second.actor != s_Moved->second.actor ||
        FindNpc(p_Change.id) != s_Moved->second.actor || s_Moved->second.actor->m_bIsBeingDragged ||
        s_Moved->second.actor->m_bIsBeingDumped)
        return;

    if (p_Change.phase == coop::BodyPhase::Dragging)
        DriveNativeDrag(p_Change.id, s_Moved->second, p_Change.grip.limb);
    else if (!p_Pose.rotations.empty())
        PresentBodyPose(s_Body->second, PoseHook::BodyAnimator(s_Moved->second.actor), &p_Avatar, p_Pose);
}

void SdkWorld::ShowPeerWorldBody(const coop::BodyFrame& p_Frame) {
    const auto& s_Change = p_Frame.change;
    if (auto s_Pending = m_PendingBodies.find(s_Change.id); s_Pending != m_PendingBodies.end()) {
        if (s_Pending->second.frame.change.phase == s_Change.phase && s_Pending->second.frame.change.WorldPose() &&
            s_Pending->second.frame.change.container == s_Change.container)
            s_Pending->second.frame = p_Frame;
        return;
    }

    const auto s_Body = m_Bodies.find(s_Change.id);
    auto s_Saved = m_WorldBodies.find(s_Change.id);
    ZActor* s_Actor = FindNpc(s_Change.id);
    if (!s_Actor || !s_Actor->m_bEnabled || !ActorDown(s_Actor) || BodyStorage::IsHidden(s_Actor) ||
        s_Actor->m_bIsBeingDragged || s_Actor->m_bIsBeingDumped ||
        s_Body == m_Bodies.end() || s_Body->second.actor != s_Actor ||
        s_Saved == m_WorldBodies.end() || s_Saved->second.change.phase != s_Change.phase ||
        s_Saved->second.change.overEdge != s_Change.overEdge || s_Saved->second.change.container != s_Change.container ||
        !m_DownForPartner.contains(s_Change.id))
        return;

    s_Saved->second = p_Frame;
    if (s_Change.container) {
        PresentContainerBody(s_Body->second, s_Saved->second, false);
        return;
    }

    PresentBodyPose(s_Body->second, PoseHook::BodyAnimator(s_Actor), nullptr, p_Frame.pose);

    if (s_Change.overEdge) {
        HoldBody(s_Change.id, s_Actor, s_Change.xf, true, true);
        const auto s_Moved = m_MovedBodies.find(s_Change.id);
        // Once the source is clear of the upper floor, move the proxy off that floor
        // as well. This keeps the falling model inside the actor's rendering bounds.
        coop::Transform s_Local;
        const auto s_Target = coop::EdgeBodyPosition(s_Change, p_Frame.pose);
        if (s_Moved != m_MovedBodies.end() && !s_Moved->second.placedInFall &&
            ActorTransform(s_Actor, s_Local) && s_Local.pos.z - s_Target.z > 1.25f)
            s_Moved->second.placedInFall = PlaceRagdoll(s_Actor, s_Local.pos, s_Target);
        return;
    }

    if (s_Body->second.pairedFall || s_Body->second.afterDrag)
        return;

    if (auto s_Moved = m_MovedBodies.find(s_Change.id); s_Moved != m_MovedBodies.end()) {
        if (s_Moved->second.hiddenMove)
            MoveBodyTo(s_Change.id, s_Actor, s_Change.xf, false);
        else
            s_Moved->second.want = s_Change.xf;
    }
    else {
        coop::Transform s_Local;
        if (ActorTransform(s_Actor, s_Local) && coop::Distance(s_Local.pos, s_Change.xf.pos) > 0.35f)
            MoveBodyTo(s_Change.id, s_Actor, s_Change.xf, false);
    }
}

void SdkWorld::ResumeBodyPhysics(Body& p_Body) {
    if (p_Body.suspendedAt < 0.0)
        return;
    p_Body.suspendedAt = -1.0;
    ClearPresentedBody(p_Body);
    auto* s_Actor = p_Body.actor;
    if (s_Actor && s_Actor->m_bEnabled && ActorDown(s_Actor) && !s_Actor->m_bIsBeingDragged && !s_Actor->m_bIsBeingDumped)
        Functions::ZHM5BaseCharacter_ActivateRagdoll->Call(s_Actor, false);
}

void SdkWorld::PresentContainerBody(Body& p_Body, const coop::BodyFrame& p_Frame, bool p_Start) {
    auto* s_Actor = p_Body.actor;
    if (!s_Actor || !s_Actor->m_bEnabled)
        return;

    const auto& s_Change = p_Frame.change;
    // Keep the source actor's clip origin. The slot offset belongs to the skeleton.
    const auto& s_Anchor = s_Change.xf;
    if (!s_Change.Stored()) {
        HoldBody(s_Change.id, s_Actor, s_Anchor, true);
        const auto s_Bin = m_BodyContainers.find(s_Change.container);
        if (s_Bin != m_BodyContainers.end() && !s_Change.closing)
            BodyStorage::AnimateContainer(s_Bin->second.native, p_Start);
    }

    if (p_Frame.pose.rotations.size() < 2)
        return;
    // Measure the previous evaluated frame BEFORE moving the actor for this one.
    // The animation worker can skip a submitted pose or evaluate it more than once.
    void* s_Animator = PoseHook::BodyAnimator(s_Actor);
    if (s_Animator != p_Body.posedAnimator ||
        (p_Body.posedGeometry && p_Body.posedGeometry != s_Actor->m_pGeomLinkedEntityInterface.m_pInterfaceRef)) {
        // An outfit can replace the linked mesh while reusing the animator.
        // Never feed back the previous mesh's evaluated placement.
        ClearPresentedBody(p_Body);
        p_Body.posedAnimator = s_Animator;
    }
    bool s_Updated = false;
    if (s_Animator && p_Frame.pose.joints) {
        const auto s_Last = PoseHook::TakeEvaluatedPlacement(s_Animator);
        coop::BodyJoints s_Actual;
        if (s_Last && BodyStorage::WorldJoints(s_Actor, s_Actual)) {
            const auto s_Adjusted = s_Last->Adjust(s_Actual);
            s_Updated = coop::Distance(s_Adjusted, p_Body.jointCorrection) > 0.001f;
            p_Body.jointCorrection = s_Adjusted;
            if (m_Now >= p_Body.nextJointReport) {
                CoopLog::Fmt(coop::LogLevel::Debug, "body",
                    "%016llx %s joint error cm: hip %.1f chest %.1f head %.1f, correction %.1f",
                    static_cast<unsigned long long>(s_Change.id), s_Change.Stored() ? "stored" : "moving",
                    100.f * coop::Distance(s_Last->target.hip, s_Actual.hip),
                    100.f * coop::Distance(s_Last->target.chest, s_Actual.chest),
                    100.f * coop::Distance(s_Last->target.head, s_Actual.head), 100.f * coop::Length(s_Adjusted));
                p_Body.nextJointReport = m_Now + (s_Change.Stored() ? 5.0 : 0.5);
            }
        }
    }
    else
        p_Body.jointCorrection = {};
    ZEntityRef s_Ref;
    s_Actor->GetID(s_Ref);
    auto* s_Spatial = s_Ref.QueryInterface<ZSpatialEntity>();
    if (!s_Spatial)
        return;

    // The local physics proxy otherwise keeps the old orientation and can move the
    // rendered skeleton outside the doors. The animated actor also caches rotation.
    if (p_Body.suspendedAt < 0.0 && s_Actor->m_pRagdollHandler &&
        Functions::ZHM5BaseCharacter_DeactivateRagdoll->Exists() && Functions::ZHM5BaseCharacter_ActivateRagdoll->Exists()) {
        Functions::ZHM5BaseCharacter_DeactivateRagdoll->Call(s_Actor);
        p_Body.suspendedAt = m_Now;
    }
    if (p_Body.suspendedAt >= 0.0)
        p_Body.suspendedAt = m_Now;
    const auto s_Local = ToTransform(s_Spatial->GetObjectToWorldMatrix());
    if (p_Start || coop::Distance(s_Local.pos, s_Anchor.pos) > 0.01f || coop::AngleBetween(s_Local.rot, s_Anchor.rot) > 0.01f)
        ActorMotion::Place(s_Spatial, s_Actor, ToMatrix(s_Anchor));
    if (p_Start && !s_Spatial->m_bVisible)
        s_Ref.SetProperty("m_bVisible", true);
    if (!s_Animator)
        return;

    // The animation job can still supply the old ragdoll frame. Use the actual
    // linked geometry after placement, including when a disguise swaps the mesh.
    const auto* s_Geometry = s_Actor->m_pGeomLinkedEntityInterface.m_pInterfaceRef;
    const auto s_Model = ToTransform((s_Geometry ? s_Geometry : s_Spatial)->GetObjectToWorldMatrix());
    const auto s_Close = [](const coop::Transform& a, const coop::Transform& b) {
        return coop::Distance(a.pos, b.pos) < 0.002f && coop::AngleBetween(a.rot, b.rot) < 0.003f;
    };
    // A linked pose is from a completed job. Only trust its root if bone 1
    // matches the last submission, never an old drag pose or a replacement rig.
    PoseHook::Bone s_Read[2];
    if (!p_Frame.pose.joints && p_Body.posedModel && PoseHook::LinkedBodyPose(s_Geometry, p_Frame.pose.rotations.size(), s_Read, 2)) {
        const auto s_Joint = [](const PoseHook::Bone& b) -> coop::Transform {
            return { { b.pos[0], b.pos[1], b.pos[2] }, coop::Normalize({ b.rot[0], b.rot[1], b.rot[2], b.rot[3] }) };
        };
        const auto s_Seen = s_Joint(s_Read[0]);
        if (s_Close(s_Joint(s_Read[1]), p_Body.submittedHip) && coop::Length(s_Seen.pos) < 5.f &&
            std::isfinite(coop::Dot(s_Seen.rot, s_Seen.rot))) {
            if (s_Close(s_Seen, p_Body.submittedRoot)) {
                s_Updated = p_Body.evaluatedRoot.has_value();
                p_Body.evaluatedRoot.reset();
            }
            else if (!p_Body.evaluatedRoot || !s_Close(s_Seen, *p_Body.evaluatedRoot)) {
                s_Updated = true;
                p_Body.evaluatedRoot = s_Seen;
            }
        }
    }
    if (!p_Start && !s_Updated && s_Change.Stored() && p_Body.posedModel &&
        coop::Distance(s_Model.pos, p_Body.posedModel->pos) < 0.001f &&
        coop::AngleBetween(s_Model.rot, p_Body.posedModel->rot) < 0.001f)
        return;

    auto s_Root = coop::ContainerModelRoot(p_Frame.pose, s_Model);
    std::optional<coop::Transform> s_HipPin;
    coop::Transform s_Hip { p_Frame.pose.pelvisPos, p_Frame.pose.rotations[1] };
    std::optional<coop::BodyPlacement> s_Placement;
    if (p_Frame.pose.joints) {
        p_Body.evaluatedRoot.reset();
        s_Placement = coop::BodyPlacement { *p_Frame.pose.joints, p_Body.jointCorrection };
        // The clip origin can be well outside the occupied slot. Give the
        // final animator the world-space hip, and keep a mesh-local fallback
        // for builds where the animation job exposes no usable world matrix.
        s_HipPin = coop::Transform { p_Frame.pose.joints->hip + p_Body.jointCorrection,
            coop::DragJointRotation(p_Frame.pose.rotations.front(), p_Frame.pose.rotations[1]) };
        s_Root = {};
        s_Hip = coop::ContainerPelvis(p_Frame.pose, s_Model);
        s_Hip.pos = s_Hip.pos + coop::Rotate(coop::Conjugate(s_Model.rot), p_Body.jointCorrection);
    }
    else if (p_Body.evaluatedRoot) {
        const auto& s_Seen = *p_Body.evaluatedRoot;
        s_Hip = coop::ContainerPelvis(p_Frame.pose, { s_Model.pos + coop::Rotate(s_Model.rot, s_Seen.pos),
            coop::Normalize(coop::Multiply(s_Model.rot, s_Seen.rot)) });
    }
    PoseToBones(p_Frame.pose, m_BodyPoseScratch);
    m_BodyPoseScratch.front() = { { s_Root.rot.x, s_Root.rot.y, s_Root.rot.z, s_Root.rot.w },
        { s_Root.pos.x, s_Root.pos.y, s_Root.pos.z, 0.f } };
    m_BodyPoseScratch[1] = { { s_Hip.rot.x, s_Hip.rot.y, s_Hip.rot.z, s_Hip.rot.w },
        { s_Hip.pos.x, s_Hip.pos.y, s_Hip.pos.z, 0.f } };
    PoseHook::SetBodyPose(s_Animator, s_HipPin, m_BodyPoseScratch, PoseHook::BodyPoseMode::Container, s_Placement);
    p_Body.submittedRoot = s_Root;
    p_Body.submittedHip = s_Hip;
    p_Body.posedModel = s_Model;
    p_Body.posedGeometry = s_Geometry;
    if (p_Start && s_Change.Stored())
        CoopLog::Fmt(coop::LogLevel::Debug, "body", "%016llx stored: proxy %.2f %.2f %.2f, model %.2f %.2f %.2f, local root %.2f %.2f %.2f",
            static_cast<unsigned long long>(s_Change.id), s_Anchor.pos.x, s_Anchor.pos.y, s_Anchor.pos.z,
            s_Model.pos.x, s_Model.pos.y, s_Model.pos.z, s_Root.pos.x, s_Root.pos.y, s_Root.pos.z);
}

void SdkWorld::PresentBodyPose(Body& p_Body, void* p_Animator, const coop::Transform* p_Attachment, const coop::Pose& p_Pose,
    const coop::Pose* p_From) {
    if (p_Animator != p_Body.posedAnimator) {
        ClearPresentedBody(p_Body);
        p_Body.posedAnimator = p_Animator;
    }
    if (!p_Animator || p_Pose.rotations.size() < 2)
        return;
    PoseToBones(p_Pose, m_BodyPoseScratch);
    if (p_Attachment) {
        PoseHook::SetBodyPose(p_Animator, *p_Attachment, m_BodyPoseScratch);
        return;
    }

    // Keep the trajectory neutral as in the measured container poses. A
    // visual-only offset on bone 0 can leave native head queries behind.
    m_BodyPoseScratch.front() = { { 0.f, 0.f, 0.f, 1.f }, {} };
    PoseHook::SetBodyPose(p_Animator, coop::BodyWorldHip(p_Pose), m_BodyPoseScratch,
        PoseHook::BodyPoseMode::Loose, {}, p_From);
}

void SdkWorld::ClearPresentedBody(Body& p_Body) {
    if (p_Body.posedAnimator)
        PoseHook::ClearBodyPose(p_Body.posedAnimator);
    p_Body.posedAnimator = nullptr;
    p_Body.posedModel.reset();
    p_Body.posedGeometry = nullptr;
    p_Body.evaluatedRoot.reset();
    p_Body.jointCorrection = {};
    p_Body.nextJointReport = 0.0;
}

void SdkWorld::RetryPeerBodies() {
    for (auto s_It = m_PendingBodies.begin(); s_It != m_PendingBodies.end();) {
        auto& s_Pending = s_It->second;
        if (m_Now >= s_Pending.until)
            s_It = m_PendingBodies.erase(s_It);
        else if (m_Now >= s_Pending.retryAt) {
            if (TryApplyPeerBody(s_Pending.frame.change, s_Pending.frame.pose, s_Pending.snapshot)) {
                s_It = m_PendingBodies.erase(s_It);
                continue;
            }
            s_Pending.retryAt = m_Now + 0.1;
            ++s_It;
        }
        else
            ++s_It;
    }
}

void SdkWorld::ResetBodySync() {
    PoseHook::ClearBodyPoses();
    for (auto& [s_Id, s_Body] : m_Bodies) {
        s_Body.posedAnimator = nullptr;
        if (m_InScene && s_Body.suspendedAt >= 0.0 && !s_Body.peerHidden && FindNpc(s_Id) == s_Body.actor)
            ResumeBodyPhysics(s_Body);
    }
    std::erase_if(m_PendingBodies, [](const auto& p_Entry) { return p_Entry.second.frame.change.Held(); });

    for (const auto& [s_Id, s_Body] : m_MovedBodies)
        if (s_Body.stage == MovedBody::Held)
            LetGoBody(s_Id);
}

bool SdkWorld::TryApplyPeerBody(const coop::BodyChange& p_Change, const coop::Pose& p_Pose, bool p_Snapshot) {
    ZActor* s_Actor = FindNpc(p_Change.id);
    const bool s_Hiding = p_Change.phase == coop::BodyPhase::Hidden;
    const bool s_Store = p_Change.Stored() && BodyStorage::Available();
    const auto s_Known = m_WorldBodies.find(p_Change.id);

    // Drop the grip before storing, hiding or suspending the ragdoll. A dump
    // may start immediately, without an intervening Released packet.
    if (p_Change.phase != coop::BodyPhase::Dragging) {
        if (auto s_Move = m_MovedBodies.find(p_Change.id); s_Move != m_MovedBodies.end()) {
            ReleaseNativeDrag(p_Change.id, s_Move->second);
            s_Move->second.retryGripAt = 0.0;
        }
    }

    // The actor list and the knock-out can lag behind the packet. Retry after the next scan.
    if (s_Hiding && s_Known != m_WorldBodies.end() && s_Known->second.change.Stored()) {
        // The native insert, ContainerFull and lid events are one-shot. A
        // subsequent reliable endpoint only replaces the peer's visual pose.
        auto body = m_Bodies.find(p_Change.id);
        if (!p_Snapshot && s_Store && body != m_Bodies.end() && body->second.peerHidden &&
            s_Known->second.change.container == p_Change.container && p_Pose.rotations.size() >= 2 &&
            (!s_Known->second.pose.joints || p_Pose.joints)) {
            s_Known->second = { p_Change, p_Pose };
            body->second.posedModel.reset();
            if (s_Actor && s_Actor == body->second.actor)
                PresentContainerBody(body->second, s_Known->second, false);
        }
        return true;
    }

    if (const auto s_Disabled = m_DisabledBodies.find(p_Change.id); s_Hiding && s_Disabled != m_DisabledBodies.end()) {
        if (s_Store)
            s_Actor = s_Disabled->second;
        else {
            auto& s_Body = m_Bodies[p_Change.id];
            HideBodyForPartner(p_Change.id, s_Disabled->second);
            s_Body.handling = {};
            m_WorldBodies.insert_or_assign(p_Change.id, coop::BodyFrame { p_Change });
            return true;
        }
    }

    if (!s_Actor) {
        // A reliable pickup passes motion to the other player even when our copy
        // is unloaded. Its pending release may replace the pickup before it loads.
        if (const auto s_Body = m_Bodies.find(p_Change.id);
            p_Change.Held() && s_Body != m_Bodies.end() && !s_Body->second.handling.Latest().Held())
            m_DownForPartner.insert(p_Change.id);
        return false;
    }
    if (s_Actor == m_LocalVictim)
        return false;
    if (s_Actor->m_bIsBeingDragged || s_Actor->m_bIsBeingDumped)
        return !s_Hiding;

    auto& s_Body = m_Bodies[p_Change.id];
    if ((!s_Store && s_Body.peerHidden) || (!s_Hiding && BodyStorage::IsHidden(s_Actor)))
        return true;
    if (!p_Change.container && s_Body.actor == s_Actor)
        ResumeBodyPhysics(s_Body);

    // A previous holder's late release cannot reclaim a body picked up here. If both
    // games independently saw a natural fall, the host's fall takes precedence.
    if (p_Change.Loose() && !p_Snapshot && !m_DownForPartner.contains(p_Change.id) &&
        (s_Body.handling.Latest().id || (m_WorldHost && s_Body.authored)))
        return true;

    if (!ActorDown(s_Actor)) {
        if (!s_Actor->m_bEnabled || s_Actor == m_RemoteVictim || (!p_Change.dead && !m_Partner))
            return false;
        // The first falling pose can arrive before the timed takedown outcome.
        // Wait for that outcome, or for the reliable final state if it never comes.
        if (p_Change.phase == coop::BodyPhase::Released && !p_Snapshot)
            return false;

        PutDown(s_Actor, p_Change.id, p_Change.dead ? 0 : coop::NpcFlag_Alive);

        if (!ActorDown(s_Actor))
            return false;
    }
    else if (p_Change.dead && !Dead(s_Actor))
        KillNpc(p_Change.id);

    if (s_Actor == m_RemoteVictim)
        ReleaseRemoteVictim();

    ClearNpcMotion(p_Change.id);

    if (s_Hiding) {
        if (s_Store) {
            const auto s_Container = m_BodyContainers.find(p_Change.container);
            if (s_Container == m_BodyContainers.end())
                return false;

            ZEntityRef s_BodyRef;
            s_Actor->GetID(s_BodyRef);
            const WorldScript::ReplayScope s_Replay;
            bool s_Full = false;
            m_ApplyingPeerBodyHide = true;
            const bool s_Stored = BodyStorage::Store(TEntityRef<ZActor>(s_BodyRef), s_Container->second.ref, s_Container->second.native, s_Full);
            m_ApplyingPeerBodyHide = false;
            if (!s_Stored)
                return false;

            if (s_Full)
                SignalMissionPin(s_Container->second.ref, WorldScript::PinId("ContainerFull"), {}, false);
        }

        s_Body.actor = s_Actor;
        s_Body.handling = {};
        if (s_Store) {
            ForgetMovedBody(p_Change.id);
            ClearBodyUnseen(p_Change.id);
            s_Body.peerHidden = true;
            auto& s_Saved = m_WorldBodies[p_Change.id];
            if (!p_Pose.rotations.empty() || s_Saved.change.container != p_Change.container)
                s_Saved.pose = p_Pose;
            s_Saved.change = p_Change;
            PresentContainerBody(s_Body, s_Saved, true);
            BodyStorage::ClearActorIcon(s_Actor);
        }
        else {
            HideBodyForPartner(p_Change.id, s_Actor);
            m_WorldBodies.insert_or_assign(p_Change.id, coop::BodyFrame { p_Change });
        }
        return true;
    }

    coop::Transform s_Ours;

    if (!s_Actor->m_bEnabled || (!p_Change.container && CanMoveBodies() && !s_Actor->m_pRagdollHandler) || !ActorTransform(s_Actor, s_Ours))
        return false;

    if (s_Body.actor != s_Actor)
        ClearPresentedBody(s_Body);
    s_Body.actor = s_Actor;
    s_Body.handling = {};
    s_Body.authored = false;
    if (p_Change.Held() || p_Change.overEdge) {
        s_Body.pairedFall = false;
        s_Body.afterDrag = p_Change.phase == coop::BodyPhase::Dragging;
    }
    s_Body.latestPose = {};
    m_DownForPartner.insert(p_Change.id);

    auto& s_Saved = m_WorldBodies[p_Change.id];
    const bool directRelease = !p_Snapshot && s_Saved.change.phase == coop::BodyPhase::Dragging &&
        p_Change.Loose() && !p_Change.overEdge;
    if (p_Change.WorldPose() && p_Pose.rotations.empty() && !s_Saved.pose.rotations.empty() &&
        s_Saved.change.container == p_Change.container) {
        if ((p_Change.overEdge || s_Body.afterDrag || s_Saved.pose.joints) && p_Change.Loose() && !p_Change.Moving()) {
            coop::ShiftWorldPose(s_Saved.pose, p_Change.xf.pos - s_Saved.change.xf.pos);
            s_Saved.change.xf = p_Change.xf;
        }
        s_Saved.change.phase = p_Change.phase;
        s_Saved.change.container = p_Change.container;
        s_Saved.change.closing = p_Change.closing;
        s_Saved.change.dead = p_Change.dead;
        s_Saved.change.overEdge = p_Change.overEdge;
    }
    else
        s_Saved = { p_Change, p_Pose };

    if (p_Change.Held() && !p_Change.WorldPose()) {
        auto target = p_Change.xf;
        if (p_Change.phase == coop::BodyPhase::Dragging) {
            // Drop even a previously settled override before the first local
            // physics tick. Pickup can precede the first valid limb by a frame.
            if (s_Body.posedAnimator)
                ClearPresentedBody(s_Body);
            if (auto held = m_MovedBodies.find(p_Change.id); held != m_MovedBodies.end() &&
                held->second.stage == MovedBody::Held && held->second.actor == s_Actor)
                target = held->second.want;
        }
        HoldBody(p_Change.id, s_Actor, target, p_Change.phase == coop::BodyPhase::Dumping);
        return true;
    }

    if (p_Change.container) {
        PresentContainerBody(s_Body, s_Saved, true);
        return true;
    }

    if (m_PresenceSynced && !s_Saved.pose.rotations.empty()) {
        // Read the last displayed local pose before moving the physical
        // proxy. The animation job can finish the transition even if the
        // sender stops streaming as soon as the body comes to rest.
        const coop::Pose* from = nullptr;
        if (directRelease && ReadLinkedWorldPose(s_Actor, s_Saved.pose.rotations.size(), m_BodyPoseScratch, m_LoosePoseScratch)) {
            coop::BodyJoints joints;
            if (BodyStorage::WorldJoints(s_Actor, joints))
                m_LoosePoseScratch.joints = joints;
            from = &m_LoosePoseScratch;
        }
        PresentBodyPose(s_Body, PoseHook::BodyAnimator(s_Actor), nullptr, s_Saved.pose, from);
    }

    if (p_Change.Loose() && !p_Change.overEdge && (s_Body.afterDrag || s_Saved.pose.joints)) {
        // Reliable release and landing: the evaluated skeleton above owns the
        // visual pose. Align the whole local proxy once at each endpoint, not
        // with a new sequence of impulses fighting the fall.
        if (s_Saved.pose.rotations.empty())
            ClearPresentedBody(s_Body);
        ForgetMovedBody(p_Change.id);
        ClearBodyUnseen(p_Change.id);
        if (coop::Distance(s_Ours.pos, p_Change.xf.pos) <= 0.005f ||
            PlaceRagdoll(s_Actor, s_Ours.pos, p_Change.xf.pos)) {
            s_Body.afterDrag = p_Change.Moving();
            return true;
        }
        // A sleeping or unsupported rig can still use the existing placement path.
        s_Body.afterDrag = false;
        MoveBodyTo(p_Change.id, s_Actor, p_Change.xf, false);
        return true;
    }

    if (p_Change.overEdge) {
        if (p_Change.Moving()) {
            HoldBody(p_Change.id, s_Actor, p_Change.xf, true, true);
            return true;
        }
        // A settled body may be on another floor. Move the actual ragdoll as a
        // group so dragging, collisions and AI use the landing position.
        const auto s_Target = coop::EdgeBodyPosition(p_Change, p_Pose);
        if (coop::Distance(s_Ours.pos, s_Target) > 0.2f && !PlaceRagdoll(s_Actor, s_Ours.pos, s_Target))
            return false;
        ForgetMovedBody(p_Change.id);
        ClearBodyUnseen(p_Change.id);
        return true;
    }

    if (s_Body.pairedFall) {
        // The sender's pose already drives the fall. Move the rigid parts together
        // on landing so a second physics controller cannot throw the replica.
        if (p_Change.Moving())
            return true;
        if (coop::Distance(s_Ours.pos, p_Change.xf.pos) > 0.35f && !PlaceRagdoll(s_Actor, s_Ours.pos, p_Change.xf.pos))
            return false;
        s_Body.pairedFall = false;
        ClearBodyUnseen(p_Change.id);
        return true;
    }

    const float s_Tolerance = p_Change.phase == coop::BodyPhase::NaturalRest && s_Saved.pose.rotations.empty() ? 1.5f : 0.35f;

    if (m_MovedBodies.contains(p_Change.id) || coop::Distance(s_Ours.pos, p_Change.xf.pos) > s_Tolerance)
        MoveBodyTo(p_Change.id, s_Actor, p_Change.xf, s_Saved.pose.rotations.empty());

    return true;
}

// 47 taking a body's clothes leaves its outfit as it was and sets it again "nude": the fields the
// scan compares don't change (players saw stripped bodies keep their clothes on the partner's
// screen), so the game's own call tells.
void SdkWorld::OnActorOutfitSet(ZActor* p_Actor, ZGlobalOutfitKit* p_Kit, int32_t p_Charset, int32_t p_Variation, bool p_Nude) {
    if (m_ApplyingBodyOutfit || !m_InScene || !p_Actor || p_Actor == m_PartnerActor || !p_Kit || !ActorDown(p_Actor))
        return;

    ZEntityRef s_Ref;
    p_Actor->GetID(s_Ref);

    if (!s_Ref || !s_Ref->GetType())
        return;

    const uint64_t s_Id = s_Ref->GetType()->m_nEntityID;

    if (const auto s_It = m_NpcsById.find(s_Id); s_It == m_NpcsById.end() || s_It->second != p_Actor)
        return;

    const std::string s_Repo = OutfitKitToRepositoryId(p_Kit);

    if (s_Repo.empty())
        return;

    Tell("Coop_BodyOutfit", std::to_string(s_Id) + " " + s_Repo + " " + std::to_string(p_Charset) + " " +
        std::to_string(p_Variation) + " " + (p_Nude ? "1" : "0"));

    // The scan takes what it wears from here on, without telling it again.
    auto& s_Body = m_Bodies[s_Id];

    s_Body.outfitKnown = false;
    s_Body.clothKnown = true;
    s_Body.cloth = !p_Nude;

    if (m_Trace)
        m_Trace(std::string("body: ") + p_Actor->m_sActorName.c_str() + (p_Nude ? " stripped" : " dressed") + " in " + s_Repo + ", told to the partner");
}

void SdkWorld::RememberBodyOutfit(Body& p_Body, ZActor* p_Actor) {
    p_Body.outfitKnown = true;
    p_Body.kit = p_Actor->m_rOutfit.m_pInterfaceRef;
    p_Body.charset = p_Actor->m_nOutfitCharset;
    p_Body.variation = p_Actor->m_nOutfitVariation;
}

void SdkWorld::ApplyPeerBodyOutfit(const std::string& p_Text) {
    if (!m_InScene)
        return;

    // Not a body here yet (its knock-out on its way, or the scan hasn't listed it): tried again
    // for a while. Players saw stripped bodies stay dressed for the partner.
    if (!ApplyPeerBodyOutfitNow(p_Text) && m_PendingBodyOutfits.size() < 64)
        m_PendingBodyOutfits.emplace_back(m_Now + 15.0, p_Text);
}

void SdkWorld::RetryPeerBodyOutfits() {
    for (auto s_It = m_PendingBodyOutfits.begin(); s_It != m_PendingBodyOutfits.end();) {
        if (m_Now > s_It->first || ApplyPeerBodyOutfitNow(s_It->second))
            s_It = m_PendingBodyOutfits.erase(s_It);
        else
            ++s_It;
    }
}

bool SdkWorld::ApplyPeerBodyOutfitNow(const std::string& p_Text) {
    std::istringstream s_In(p_Text);
    uint64_t s_Id = 0;
    std::string s_Repo;
    int32_t s_Charset = -1, s_Variation = -1, s_Nude = 0;

    if (!(s_In >> s_Id >> s_Repo >> s_Charset >> s_Variation))
        return true; // nothing to try again

    s_In >> s_Nude; // since 0.13.1: stripped to the underwear

    const auto* s_Kit = FindOutfitKit(s_Repo);

    if (!s_Kit || !s_Kit->m_pInterfaceRef || s_Charset < 0 || static_cast<size_t>(s_Charset) >= s_Kit->m_pInterfaceRef->m_aCharSets.size() ||
        s_Variation < 0)
        return true; // never will be

    ZActor* s_Actor = FindNpc(s_Id);

    if (!s_Actor || !ActorDown(s_Actor))
        return false;

    m_WorldBodyOutfits.insert_or_assign(s_Id, p_Text);

    // In that outfit already, as the partner has it: nothing to do.
    if (s_Actor->m_rOutfit.m_pInterfaceRef == s_Kit->m_pInterfaceRef && s_Actor->m_nOutfitCharset == s_Charset &&
        s_Actor->m_nOutfitVariation == s_Variation && s_Actor->m_bHasClothOutfit == (s_Nude == 0))
        return true;

    m_ApplyingBodyOutfit = true;
    Functions::ZActor_SetOutfit->Call(s_Actor, *s_Kit, s_Charset, s_Variation, s_Nude != 0);
    m_ApplyingBodyOutfit = false;

    // What it wears now is agreed: not told back (neither its outfit nor its clothes).
    auto& s_Body = m_Bodies[s_Id];

    RememberBodyOutfit(s_Body, s_Actor);
    s_Body.clothKnown = true;
    s_Body.cloth = s_Actor->m_bHasClothOutfit;

    // Nothing left to take from it.
    if (s_Nude)
        s_Actor->m_bBlockDisguisePickup = true;

    if (m_Trace)
        m_Trace(std::string("body: ") + s_Actor->m_sActorName.c_str() + (s_Nude ? " stripped" : " now wears " + s_Repo) + ", as on the partner's screen");

    return true;
}

std::string SdkWorld::BodyTest(const std::string& p_Arg) {
    // body | body move | body hide: the nearest body, and the partner's word about it.
    coop::Transform s_Local;

    if (!GetLocalAvatar(s_Local))
        return "body: no 47";

    ZActor* s_Best = nullptr;
    uint64_t s_BestId = 0;
    float s_BestD = 30.f;
    coop::Transform s_BestXf;

    for (const auto& [s_Id, s_Actor] : m_NpcsById) {
        coop::Transform s_Xf;

        if (s_Actor && ActorDown(s_Actor) && ActorTransform(s_Actor, s_Xf))
            if (const float s_D = coop::Distance(s_Xf.pos, s_Local.pos); s_D < s_BestD) {
                s_Best = s_Actor;
                s_BestId = s_Id;
                s_BestD = s_D;
                s_BestXf = s_Xf;
            }
    }

    if (!s_Best)
        return "body: none within 30 m";

    char s_Text[256];
    std::snprintf(s_Text, sizeof(s_Text), "%s at (%.2f, %.2f, %.2f), %.1f m: dead=%d dragged=%d dumped=%d hidden=%d", s_Best->m_sActorName.c_str(),
        s_BestXf.pos.x, s_BestXf.pos.y, s_BestXf.pos.z, s_BestD, s_Best->IsDead() ? 1 : 0, s_Best->m_bIsBeingDragged ? 1 : 0,
        s_Best->m_bIsBeingDumped ? 1 : 0, s_Best->m_bBodyHidden ? 1 : 0);

    // As the partner's word: it moved (or was put away) there.
    if (p_Arg == "move" || p_Arg == "hide")
        ApplyPeerBody({ s_BestId, p_Arg == "hide" ? coop::BodyPhase::Hidden : coop::BodyPhase::Settled, s_BestXf });

    // body strip: as 47 taking its clothes does it in our game (the game's call, so the hook tells
    // the partner); body peerstrip: as if the partner had.
    if ((p_Arg == "strip" || p_Arg == "peerstrip") && s_Best->m_rOutfit.m_pInterfaceRef) {
        if (p_Arg == "strip")
            Functions::ZActor_SetOutfit->Call(s_Best, s_Best->m_rOutfit, s_Best->m_nOutfitCharset, s_Best->m_nOutfitVariation, true);
        else
            ApplyPeerBodyOutfit(std::to_string(s_BestId) + " " + OutfitKitToRepositoryId(s_Best->m_rOutfit.m_pInterfaceRef) + " " +
                std::to_string(s_Best->m_nOutfitCharset) + " " + std::to_string(s_Best->m_nOutfitVariation) + " 1");
    }

    ZEntityRef s_Ref;
    s_Best->GetID(s_Ref);

    // body face: our 47 a step from it, facing it (characters face -Y), to take its clothes.
    if (p_Arg == "face") {
        if (auto s_Player = SDK()->GetLocalPlayer()) {
            if (auto* s_Spatial = s_Player.m_entityRef.QueryInterface<ZSpatialEntity>()) {
                SMatrix s_M = s_Spatial->GetObjectToWorldMatrix();
                float s_Dx = s_BestXf.pos.x - s_Local.pos.x, s_Dy = s_BestXf.pos.y - s_Local.pos.y;
                const float s_Len = std::max(0.01f, std::sqrt(s_Dx * s_Dx + s_Dy * s_Dy));
                s_Dx /= s_Len;
                s_Dy /= s_Len;
                s_M.Trans.x = s_BestXf.pos.x - s_Dx * 0.9f;
                s_M.Trans.y = s_BestXf.pos.y - s_Dy * 0.9f;
                s_M.YAxis.x = -s_Dx; s_M.YAxis.y = -s_Dy; s_M.YAxis.z = 0.f;
                s_M.ZAxis.x = 0.f; s_M.ZAxis.y = 0.f; s_M.ZAxis.z = 1.f;
                s_M.XAxis.x = -s_Dy; s_M.XAxis.y = s_Dx; s_M.XAxis.z = 0.f;
                s_Spatial->SetObjectToWorldMatrixFromEditor(s_M);
            }
        }
    }

    // body deactivate: taken out of the mission the way an entity is (test for a body put away).
    if (p_Arg == "deactivate" && s_Ref.GetEntity())
        s_Ref.GetEntity()->Deactivate(0);

    // body info: what it wears, every way the actor says it, and the words around those fields.
    std::string s_Info;

    if (p_Arg == "info" || p_Arg == "deactivate") {
        char s_Line[400];
        std::snprintf(s_Line, sizeof(s_Line), " | kit %p (%s) repository-id %s charset %d variation %d cloth %d enabled %d activated %d",
            static_cast<void*>(s_Best->m_rOutfit.m_pInterfaceRef),
            s_Best->m_rOutfit.m_pInterfaceRef ? OutfitKitToRepositoryId(s_Best->m_rOutfit.m_pInterfaceRef).c_str() : "-",
            s_Best->m_OutfitRepositoryID.ToString().c_str(), s_Best->m_nOutfitCharset, s_Best->m_nOutfitVariation, s_Best->m_bHasClothOutfit ? 1 : 0,
            s_Best->m_bEnabled ? 1 : 0, s_Best->m_bActorActivated ? 1 : 0);
        s_Info = s_Line;
        s_Info += " | at 0x420" + RigScan::Words(reinterpret_cast<const uint8_t*>(s_Best) + 0x420, 0x30);
        s_Info += " | at 0xFF0" + RigScan::Words(reinterpret_cast<const uint8_t*>(s_Best) + 0xFF0, 0x20);
    }

    return std::string("body: ") + s_Text + s_Info;
}

namespace {
constexpr const char* c_EquipmentSlots[] { "hand", "left hand", "free bone", "back", "rifle" };
static_assert(std::size(c_EquipmentSlots) == coop::Equipment_Count);
static_assert(static_cast<size_t>(EAttachLocation::eALRightHand) == coop::Equipment_RightHand);
static_assert(static_cast<size_t>(EAttachLocation::eALLeftHand) == coop::Equipment_LeftHand);
static_assert(static_cast<size_t>(EAttachLocation::eALFreeBone) == coop::Equipment_FreeBone);
static_assert(static_cast<size_t>(EAttachLocation::eALBack) == coop::Equipment_Back);
static_assert(static_cast<size_t>(EAttachLocation::eALRifle) == coop::Equipment_Rifle);

// ZHM5BaseCharacter::Activate allocates its ZAttachmentHandler in the SDK's gap at 0x60.
// The handler indexes five item records by EAttachLocation. Each starts with a TEntityRef.
bool ReadEquipmentAttachments(const ZHitman5* p_Player, std::array<ZEntityRef, coop::Equipment_Count>& p_Items) noexcept {
    __try {
        const auto* s_Character = static_cast<const ZHM5BaseCharacter*>(p_Player);
        const auto* s_Handler = *reinterpret_cast<const uint8_t* const*>(reinterpret_cast<const uint8_t*>(s_Character) + 0x60);
        if (!s_Handler)
            return false;

        const auto s_Base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
        const auto* s_Vtable = *reinterpret_cast<const uintptr_t* const*>(s_Handler);
        const auto* s_Locator = reinterpret_cast<const uint32_t*>(s_Vtable[-1]);
        const auto s_LocatorAddress = reinterpret_cast<uintptr_t>(s_Locator);
        if (s_LocatorAddress < s_Base || s_Locator[0] != 1 || s_Locator[5] != s_LocatorAddress - s_Base)
            return false;

        constexpr char c_Type[] = ".?AVZAttachmentHandler@@";
        const auto* s_TypeName = reinterpret_cast<const char*>(s_Base + s_Locator[3] + 2 * sizeof(void*));
        if (std::memcmp(s_TypeName, c_Type, sizeof(c_Type)) != 0)
            return false;

        const auto* s_Slots = reinterpret_cast<const ZEntityRef* const*>(s_Handler + 0x20);
        for (size_t i = 0; i < p_Items.size(); ++i)
            p_Items[i] = s_Slots[i] ? *s_Slots[i] : ZEntityRef();
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

using GetAttachmentPivot = void (*)(const IItem*, TEntityRef<ZSpatialEntity>*);

ZSpatialEntity* ReadAttachmentPivot(const IItem* p_Item, GetAttachmentPivot p_Get) noexcept {
    __try {
        // The attachment handler calls the item's GetSpatial virtual before assigning a bone.
        constexpr size_t c_PivotSlot = 0x2a0 / sizeof(void*);
        if (!p_Item || (*reinterpret_cast<GetAttachmentPivot const* const*>(p_Item))[c_PivotSlot] != p_Get)
            return nullptr;
        TEntityRef<ZSpatialEntity> s_Pivot;
        p_Get(p_Item, &s_Pivot);
        return s_Pivot.m_pInterfaceRef;
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

ZSpatialEntity* AttachmentPivot(const ZEntityRef& p_Item) {
    static const auto s_Get = []() -> GetAttachmentPivot {
        const auto s_Found = CrashGuards::FindAll(
            "40 53 48 83 EC 20 48 8B DA 33 D2 48 89 13 48 8B 81 08 03 00 00 48 89 03 "
            "48 8B 89 08 03 00 00 48 85 C9 75 ?? 48 89 53 08 48 8B C3 48 83 C4 20 5B C3");
        return s_Found.size() == 1 ? reinterpret_cast<GetAttachmentPivot>(s_Found.front()) : nullptr;
    }();
    return s_Get ? ReadAttachmentPivot(p_Item.QueryInterface<IItem>(), s_Get) : nullptr;
}

bool BelowPivot(const ZSpatialEntity* p_Model, const ZSpatialEntity* p_Pivot) {
    for (int i = 0; p_Model && i < 16; ++i, p_Model = p_Model->m_pTransformParent)
        if (p_Model == p_Pivot)
            return true;
    return false;
}

}

std::string SdkWorld::ItemRepository(const ZHM5Item* p_Item) const {
    if (!p_Item || !p_Item->m_pItemConfigDescriptor)
        return {};

    const ZString s_Id = p_Item->m_pItemConfigDescriptor->m_ItemID.ToString();
    std::string s_Text(s_Id.c_str(), s_Id.size());
    return s_Text == "00000000-0000-0000-0000-000000000000" ? std::string() : s_Text;
}

coop::Equipment SdkWorld::GetLocalEquipment(const coop::Transform& p_Avatar) const {
    coop::Equipment s_Equipment {};
    const auto s_Player = SDK()->GetLocalPlayer();
    if (!m_InScene || !s_Player)
        return s_Equipment;

    const auto s_Sample = [&](const ZEntityRef& p_Ref, const ZHM5Item& p_Item, bool p_Back) -> coop::EquipmentItem {
        const auto* s_Model = ItemModel(p_Item);
        const auto* s_Pivot = AttachmentPivot(p_Ref);
        const bool s_HasPivot = s_Pivot && BelowPivot(s_Model, s_Pivot);
        const auto& s_Visible = p_Item.m_rItemVisible.m_entityRef;
        const bool s_ShowHolster = p_Back && s_HasPivot && s_Model->m_bVisible && s_Visible &&
            s_Visible.GetProperty<bool>("m_bValue").Get() && !ItemInPhysicsWorld(p_Item);
        if (!ItemModelVisible(s_Model) && !s_ShowHolster)
            return {};

        const auto s_World = ToTransform((s_HasPivot ? s_Pivot : s_Model)->GetObjectToWorldMatrix());
        const auto s_Relative = Rebase(s_World, p_Avatar, {});
        if (!(coop::Length(s_Relative.pos) < 4.f))
            return {};

        auto s_Repo = ItemRepository(&p_Item);
        if (s_Repo.empty())
            return {};

        return { WorldItemId(p_Ref), std::move(s_Repo), s_Relative, s_HasPivot };
    };

    std::array<ZEntityRef, coop::Equipment_Count> s_Items {};
    if (ReadEquipmentAttachments(s_Player.m_pInterfaceRef, s_Items)) {
        constexpr coop::EquipmentSlot c_Slots[] {
            coop::Equipment_Back, coop::Equipment_Rifle, coop::Equipment_RightHand, coop::Equipment_LeftHand, coop::Equipment_FreeBone
        };
        for (const auto s_Slot : c_Slots)
            if (const auto* s_Item = s_Items[s_Slot].QueryInterface<ZHM5Item>()) {
                auto s_SampleItem = s_Sample(s_Items[s_Slot], *s_Item, s_Slot == coop::Equipment_Back || s_Slot == coop::Equipment_Rifle);
                if (s_SampleItem.id && std::ranges::find(s_Equipment, s_SampleItem.id, &coop::EquipmentItem::id) == s_Equipment.end())
                    s_Equipment[s_Slot] = std::move(s_SampleItem);
            }
    }

    // Some holsters attach the geometry through the character's inventory. Pick up visible
    // owned models there too, using the model's actual placement.
    const Owner47 s_Owner;
    if (m_Now >= m_NextEquipmentRead) {
        m_NextEquipmentRead = m_Now + 0.1;
        m_EquipmentFallback.clear();
        const ItemList s_List = WorldItems();
        for (auto* s_Entry = s_List.begin; s_Entry != s_List.end; ++s_Entry) {
            if (m_StandInItemRefs.contains(s_Entry->m_entityRef.m_pObj) || !ItemUsable(*s_Entry))
                continue;

            const auto* s_Item = s_Entry->m_entityRef.QueryInterface<ZHM5Item>();
            if (s_Item && s_Owner.Has(s_Item->m_pOwner))
                m_EquipmentFallback.push_back(s_Entry->m_entityRef);
        }
    }

    for (const auto& s_Ref : m_EquipmentFallback) {
        const auto* s_Item = s_Ref.QueryInterface<ZHM5Item>();
        if (!s_Item || !s_Owner.Has(s_Item->m_pOwner) || ItemInPhysicsWorld(*s_Item))
            continue;
        auto s_Model = s_Sample(s_Ref, *s_Item, false);
        if (!s_Model.id || std::ranges::find(s_Equipment, s_Model.id, &coop::EquipmentItem::id) != s_Equipment.end())
            continue;

        const auto s_Free = std::ranges::find(s_Equipment, uint64_t { 0 }, &coop::EquipmentItem::id);
        if (s_Free != s_Equipment.end())
            *s_Free = std::move(s_Model);
    }

    return s_Equipment;
}

std::string SdkWorld::HeldItemsTest() const {
    coop::Transform s_Local;
    if (!GetLocalAvatar(s_Local))
        return "held: no 47";

    m_NextEquipmentRead = 0.0;
    const auto s_Equipment = GetLocalEquipment(s_Local);
    std::string s_Out = "held:";
    for (size_t i = 0; i < s_Equipment.size(); ++i)
        s_Out += " " + std::string(c_EquipmentSlots[i]) + " [" + s_Equipment[i].repositoryId + "]";
    return s_Out;
}

void SdkWorld::ShowRemoteEquipment(const coop::Transform& p_Avatar, const coop::Equipment& p_Equipment) {
    if (m_TestEquipment && !std::ranges::equal(m_PartnerEquipment, p_Equipment, [](const auto& p_A, const auto& p_B) {
            return p_A.id == p_B.id && p_A.repositoryId == p_B.repositoryId;
        }))
        m_TestEquipment.reset();

    m_EquipmentAvatar = p_Avatar;
    m_PartnerEquipment = p_Equipment;
}

namespace {
// The root and every entity its blueprints made under it (the item's subactions among them), as
// the SDK's editor collects a tree before deleting it. Sixteen levels and 4096 entities at most.
std::unordered_set<const void*> EntityTree(const ZEntityRef& p_Root) {
    std::unordered_set<const void*> s_Tree;

    if (!p_Root)
        return s_Tree;

    s_Tree.insert(p_Root.m_pObj);
    struct Level { ZEntityBlueprintFactoryBase* factory; ZEntityRef root; int depth; };
    std::vector<Level> s_Queue;

    if (auto* s_Factory = p_Root.GetBlueprintFactory())
        s_Queue.push_back({ s_Factory, p_Root, 0 });

    for (size_t q = 0; q < s_Queue.size() && s_Tree.size() < 4096; ++q) {
        const auto [s_Factory, s_Root, s_Depth] = s_Queue[q];

        for (int64_t i = 0; i < s_Factory->GetSubEntitiesCount() && s_Tree.size() < 4096; ++i) {
            const ZEntityRef s_Sub = s_Factory->GetSubEntity(s_Root.m_pObj, static_cast<int>(i));
            const void* s_Type = nullptr;

            // Not created in the game, or an aspect with no entity at its address.
            if (!s_Sub.m_pObj || !InteractionWatch::ReadPointer(s_Sub.m_pObj, s_Type) ||
                reinterpret_cast<uintptr_t>(s_Type) < 0x10000 || reinterpret_cast<uintptr_t>(s_Type) > 0x7FFFFFFFFFFF)
                continue;

            if (!s_Tree.insert(s_Sub.m_pObj).second)
                continue;

            if (auto* s_SubFactory = s_Factory->GetSubEntityBlueprint(static_cast<int>(i));
                s_SubFactory && s_SubFactory != s_Factory && s_Depth < 16)
                s_Queue.push_back({ s_SubFactory, s_Sub, s_Depth + 1 });
        }
    }

    return s_Tree;
}
}

void SdkWorld::DestroyItemWatched(const TEntityRef<IItemBase>& p_Item, const char* p_Why) {
    if (!p_Item.m_entityRef || !Globals::WorldInventory)
        return;

    if (InteractionWatch::Ready() != InteractionWatch::State::Found) {
        Functions::ZWorldInventory_DestroyItem->Call(Globals::WorldInventory, p_Item);
        return;
    }

    auto s_Tree = EntityTree(p_Item.m_entityRef);
    const auto s_Before = InteractionWatch::Referencing(s_Tree);
    Functions::ZWorldInventory_DestroyItem->Call(Globals::WorldInventory, p_Item);

    if (!s_Before.ok)
        return;

    const auto s_After = InteractionWatch::Referencing(s_Tree);
    CoopLog::Fmt(coop::LogLevel::Debug, "interact", "%s destroyed (%zu entities): %zu of %zu interactions named them before, %zu after",
        p_Why, s_Tree.size(), s_Before.referencing, s_Before.entries, s_After.referencing);

    // The manager drops them on its next rebuild, or reads them freed: looked at again later.
    if (s_Before.referencing || s_After.referencing)
        m_DestroyedItems.push_back({ std::move(s_Tree), p_Why, m_Now, 0 });
}

void SdkWorld::UpdateInteractionWatch() {
    if (!m_InScene)
        return;

    InteractionWatch::Start();

    // Report the result of the background search once.
    if (!m_InteractionWatchTold && InteractionWatch::Ready() >= InteractionWatch::State::Found) {
        m_InteractionWatchTold = true;

        if (InteractionWatch::Ready() == InteractionWatch::State::Found)
            CoopLog::Fmt(coop::LogLevel::Info, "interact", "interaction manager found at HITMAN3+0x%llx: destroyed items are checked",
                static_cast<unsigned long long>(InteractionWatch::Offset()));
        else
            CoopLog::Fmt(coop::LogLevel::Info, "interact", "interaction manager not found (or not readable) in this game build: destroyed items aren't checked");
    }

    for (auto s_It = m_DestroyedItems.begin(); s_It != m_DestroyedItems.end();) {
        // On a later frame, then 2 s later.
        const bool s_Due = (s_It->checks == 0 && m_Now > s_It->at) || m_Now - s_It->at >= 2.0;

        if (!s_Due) {
            ++s_It;
            continue;
        }

        const auto s_Count = InteractionWatch::Referencing(s_It->tree);
        const bool s_Last = s_It->checks > 0;

        if (s_Count.ok && (s_Count.referencing || s_Last))
            CoopLog::Fmt(s_Count.referencing && s_Last ? coop::LogLevel::Warn : coop::LogLevel::Debug, "interact",
                "%s destroyed %.1f s ago: %zu of %zu interactions still name its entities%s", s_It->why.c_str(), m_Now - s_It->at,
                s_Count.referencing, s_Count.entries,
                s_Count.referencing && s_Last ? " (the manager may read them freed, unless a new entity took the address)" : "");

        ++s_It->checks;
        s_It = s_Last || !s_Count.ok ? m_DestroyedItems.erase(s_It) : std::next(s_It);
    }
}

void SdkWorld::UpdateStandInItems() {
    // Completions are applied after RequestNewItem returns its ticket, even for cached resources.
    for (const auto& [s_Ticket, s_Entity] : m_ReadyStandInItems) {
        const auto s_Model = std::ranges::find(m_StandInItems, std::optional(s_Ticket), &StandInItem::ticket);
        if (s_Model != m_StandInItems.end()) {
            s_Model->ticket.reset();
            s_Model->entity = s_Entity;
            continue;
        }

        m_StandInItemRefs.erase(s_Entity.m_pObj);
        DestroyItemWatched(TEntityRef<IItemBase>(s_Entity), "an expired equipment request");
    }
    m_ReadyStandInItems.clear();

    const coop::Equipment s_Empty {};
    const auto& s_Wanted = !m_InScene || !m_Partner || m_PartnerHidden || m_RigHidden ? s_Empty :
        m_TestEquipment ? *m_TestEquipment : m_PartnerEquipment;
    const auto s_CanShow = [&](const coop::EquipmentItem& p_Item) {
        if (!p_Item.id || StandInItems::VisualRepositoryId(p_Item.repositoryId).empty())
            return false;

        // A reliable drop can arrive before the corresponding avatar frame is played back.
        const auto s_WorldItem = m_WorldItems.find(p_Item.id);
        return s_WorldItem == m_WorldItems.end() || s_WorldItem->second.Taken();
    };

    // A model follows the item through hand and holster changes. Park unused models until the
    // scene clears so repeated draws and stows never release them into the world.
    for (auto& s_Model : m_StandInItems) {
        if (s_Model.id && std::ranges::any_of(s_Wanted, [&](const auto& p_Item) {
                return p_Item.id == s_Model.id && p_Item.repositoryId == s_Model.repositoryId && s_CanShow(p_Item);
            }))
            continue;

        s_Model.id = 0;
        if (const auto* s_Item = s_Model.entity.QueryInterface<ZHM5Item>();
            s_Item && (s_Model.shown || ItemModelVisible(ItemModel(*s_Item))))
            SetItemPresentation(*s_Item, s_Model.entity, false);

        if (std::exchange(s_Model.shown, false)) {
            m_StandInChangedAt = m_Now;
            if (m_Trace)
                m_Trace("held item: " + s_Model.repositoryId + " taken from the stand-in");
        }
    }

    for (size_t i = 0; i < s_Wanted.size(); ++i) {
        const auto& s_Want = s_Wanted[i];
        if (!s_CanShow(s_Want))
            continue;

        auto s_Model = std::ranges::find_if(m_StandInItems, [&](const auto& p_Model) {
            return p_Model.id == s_Want.id && p_Model.repositoryId == s_Want.repositoryId;
        });
        if (s_Model == m_StandInItems.end()) {
            s_Model = std::ranges::find_if(m_StandInItems, [&](const auto& p_Model) {
                return !p_Model.id && p_Model.repositoryId == s_Want.repositoryId;
            });
            if (s_Model == m_StandInItems.end()) {
                m_StandInItems.push_back({ s_Want.id, s_Want.repositoryId });
                s_Model = std::prev(m_StandInItems.end());
            }
            s_Model->id = s_Want.id;
        }

        if (!s_Model->entity) {
            if (m_Now >= s_Model->retryAt)
                RequestStandInItem(*s_Model);
            continue;
        }

        const auto* s_Item = s_Model->entity.QueryInterface<ZHM5Item>();
        auto* s_Geometry = s_Item ? ItemModel(*s_Item) : nullptr;
        if (!s_Geometry)
            continue;

        const auto s_Pose = Rebase(s_Want.relative, {}, m_EquipmentAvatar);
        auto* s_Pivot = s_Want.attachmentPivot ? AttachmentPivot(s_Model->entity) : nullptr;
        (s_Pivot ? s_Pivot : s_Geometry)->SetObjectToWorldMatrixFromEditor(ToMatrix(s_Pose));
        if (!s_Model->shown || !ItemModelVisible(s_Geometry)) {
            SetItemPresentation(*s_Item, s_Model->entity, true);
            SetItemPickup(*s_Item, s_Model->entity, false);
        }

        if (!s_Model->shown && ItemModelVisible(s_Geometry)) {
            s_Model->shown = true;
            m_StandInChangedAt = m_Now;
            BlackBox::Note("standin", "showing equipment %s", s_Model->repositoryId.c_str());
            if (m_Trace) {
                const bool s_Back = i == coop::Equipment_Back || i == coop::Equipment_Rifle;
                m_Trace("held item: " + s_Model->repositoryId + (s_Back ? " on the stand-in's " : " in the stand-in's ") + c_EquipmentSlots[i]);
            }
        }
    }
}

void SdkWorld::RequestStandInItem(StandInItem& p_Model) {
    p_Model.retryAt = m_Now + 10.0;
    const auto* s_Context = Globals::Hitman5Module ? Globals::Hitman5Module->m_pEntitySceneContext : nullptr;
    ZEntityRef s_Creator = s_Context ? s_Context->m_pScene.m_entityRef : ZEntityRef {};
    if (!s_Creator || !Globals::WorldInventory || !Globals::EntityManager)
        return;

    const uint64_t s_NewId = Functions::ZEntityManager_GenerateDynamicObjectID->Call(Globals::EntityManager, s_Creator,
        EDynamicEntityType::eDET_CharacterInventoryItem, 0);
    const ZMemberDelegate<SdkWorld, void(uint32_t, TEntityRef<IItemBase>)> s_Delegate(this, &SdkWorld::OnStandInItemCreated);
    const uint32_t s_Ticket = Functions::ZWorldInventory_RequestNewItem->Call(Globals::WorldInventory, ZRepositoryID(ZString(p_Model.repositoryId)),
        s_Delegate, s_NewId, false, {}, s_Creator);

    p_Model.ticket.reset();
    if (s_Ticket != *Globals::WorldInventory_InvalidTicket)
        p_Model.ticket = s_Ticket;

    if (m_Trace)
        m_Trace("held item: " + (p_Model.ticket ? "asked for " + p_Model.repositoryId : p_Model.repositoryId + " can't be made here"));
}

void SdkWorld::OnStandInItemCreated(uint32_t p_Ticket, TEntityRef<IItemBase> p_Item) {
    const ZEntityRef s_Ref = p_Item.m_entityRef;
    if (const auto* s_Item = s_Ref.QueryInterface<ZHM5Item>()) {
        if (ZEntityRef s_Physics = s_Item->m_rItemInPhysicsWorld.m_entityRef)
            s_Physics.SetProperty("m_bValue", false);
        SetItemPickup(*s_Item, s_Ref, false);
        SetItemPresentation(*s_Item, s_Ref, false);
        m_StandInItemRefs.insert(s_Ref.m_pObj);
        m_ReadyStandInItems.emplace_back(p_Ticket, s_Ref);
        return;
    }

    DestroyItemWatched(p_Item, "an equipment model that could not be created");
    m_ReadyStandInItems.emplace_back(p_Ticket, ZEntityRef {});
}

std::string SdkWorld::StandInItemTest(const std::string& p_Arg) {
    if (p_Arg == "placed") {
        // A real, loose scene item for the bot's itemid command. Match by instance,
        // since several props can share one repository ID.
        coop::Transform s_Local;
        if (!m_InScene || !GetLocalAvatar(s_Local))
            return "standinitem: no 47";
        const bool s_RepositoryReady = LoadItemRepository();
        std::string s_Result = "standinitem: no placed item nearby";
        float s_Nearest = 40.f;
        ForEachItem([&](uint64_t p_Id, ZHM5Item* p_Item, const ZEntityRef& p_Ref) {
            if (!m_SceneItemKeys.contains(p_Id) || m_CopyByItem.contains(p_Ref.m_pObj) ||
                !p_Item->m_pItemConfigDescriptor || (p_Item->m_pOwner && p_Item->m_pOwner != p_Item->m_rSpawner))
                return;
            const auto* s_Model = ItemModel(*p_Item);
            const auto& s_Pickup = p_Item->m_rItemPickupEnabled.m_entityRef;
            if (!ItemModelVisible(s_Model) || !s_Pickup || !s_Pickup.GetProperty<bool>("m_bValue").Get())
                return;
            const auto s_Pos = ToTransform(s_Model->GetObjectToWorldMatrix()).pos;
            const float s_Distance = coop::Distance(s_Pos, s_Local.pos);
            if (s_Distance >= s_Nearest)
                return;
            const auto s_Repo = ItemRepository(p_Item);
            if (StandInItems::VisualRepositoryId(s_Repo).empty() ||
                (s_RepositoryReady && IsQuestItem(p_Item->m_pItemConfigDescriptor->m_ItemID)))
                return;
            s_Nearest = s_Distance;
            s_Result = "standinitem: placed " + std::to_string(p_Id) + " repo " + s_Repo;
        });
        return s_Result;
    }

    unsigned long long s_Placed = 0;
    if (p_Arg == "status" || std::sscanf(p_Arg.c_str(), "status %llu", &s_Placed) == 1) {
        std::string s_Status = "standinitem: models";
        const auto s_Describe = [&](const ZEntityRef& p_Ref, const std::string& p_Label) {
            const auto* s_Item = p_Ref.QueryInterface<ZHM5Item>();
            if (!s_Item)
                return;

            const auto& s_Pickup = s_Item->m_rItemPickupEnabled.m_entityRef;
            s_Status += " | " + p_Label + " entity " + std::to_string(p_Ref->GetType()->m_nEntityID) +
                " visible " + std::to_string(ItemModelVisible(ItemModel(*s_Item))) +
                " pickup " + std::to_string(s_Pickup && s_Pickup.GetProperty<bool>("m_bValue").Get());
        };
        const auto& s_Equipment = m_TestEquipment ? *m_TestEquipment : m_PartnerEquipment;
        for (const auto& s_Model : m_StandInItems) {
            const auto s_Slot = std::ranges::find(s_Equipment, s_Model.id, &coop::EquipmentItem::id);
            const auto s_Index = !s_Model.id || s_Slot == s_Equipment.end() ? -1 : std::distance(s_Equipment.begin(), s_Slot);
            s_Describe(s_Model.entity, s_Model.repositoryId + " slot " + std::to_string(s_Index));
        }
        for (const auto& [s_Id, s_Copy] : m_Copies)
            s_Describe(s_Copy.item, "world " + std::to_string(s_Id));
        if (s_Placed)
            ForEachItem([&](uint64_t p_Id, ZHM5Item*, const ZEntityRef& p_Ref) {
                if (p_Id == s_Placed && !m_CopyByItem.contains(p_Ref.m_pObj))
                    s_Describe(p_Ref, "placed " + std::to_string(p_Id));
            });
        return s_Status;
    }

    // standinitem <attach> <weapon 0/1> <repository id | mine | off>
    std::istringstream s_Args(p_Arg);
    std::string s_What;
    size_t s_Attach = coop::Equipment_RightHand;
    int s_Weapon = 0;
    if (!(s_Args >> s_Attach >> s_Weapon >> s_What) || s_Attach >= coop::Equipment_Count)
        return "standinitem: expected attach 0-4, weapon 0/1 and an item id, mine or off";

    if (!m_TestEquipment)
        m_TestEquipment = m_PartnerEquipment;

    if (s_What == "mine") {
        const Owner47 s_Owner;
        s_What.clear();
        ForEachItem([&](uint64_t, ZHM5Item* p_Item, const ZEntityRef&) {
            if (s_What.empty() && s_Owner.Has(p_Item->m_pOwner))
                s_What = ItemRepository(p_Item);
        });
    } else if (s_What == "off") {
        s_What.clear();
    }

    const float s_Y = s_Attach == coop::Equipment_Back || s_Attach == coop::Equipment_Rifle ? 0.2f : -0.3f;
    const float s_X = s_Attach == coop::Equipment_LeftHand ? -0.25f : 0.25f;
    auto& s_Item = (*m_TestEquipment)[s_Attach];
    s_Item = s_What.empty() ? coop::EquipmentItem {} :
        coop::EquipmentItem { std::numeric_limits<uint64_t>::max() - s_Attach, s_What, { { s_X, s_Y, 1.15f }, {} } };
    return "standinitem: attach " + std::to_string(s_Attach) + " weapon " + std::to_string(s_Weapon) + " [" + s_What + "]";
}

namespace {
const STemplateEntityBlueprint* TemplateOf(ZEntityBlueprintFactoryBase* p_Blueprint) {
    return p_Blueprint && p_Blueprint->IsTemplateEntityBlueprintFactory()
        ? static_cast<ZTemplateEntityBlueprintFactory*>(p_Blueprint)->m_pTemplateEntityBlueprint : nullptr;
}

std::string_view MemberName(const STemplateBlueprintSubEntity& p_Member) {
    return std::string_view(p_Member.entityName.c_str(), p_Member.entityName.size());
}

// Resolve once per factory walk. Keep the live blueprint path for resources loaded before
// the plugin and SDK builds that still expose the source data.
struct MemberKeys {
    const STemplateEntityBlueprint* live;
    std::shared_ptr<const SceneKeys::Conversations::Members> captured;

    uint64_t Hop(uint64_t p_Parent, uint64_t p_Id) const {
        if (captured)
            return SceneKeys::Hop(p_Parent, captured->Part(p_Id));
        return SceneKeys::Hop(p_Parent, live ? SceneKeys::TemplateMemberPart(p_Id, live->rootEntityIndex,
            live->subEntities, [](const STemplateBlueprintSubEntity& p_Sub) { return p_Sub.entityId; }, MemberName) : p_Id);
    }
};

MemberKeys KeysFor(const SceneKeys::Conversations& p_Catalog, ZEntityBlueprintFactoryBase* p_Factory) {
    if (!p_Factory || !p_Factory->IsTemplateEntityBlueprintFactory())
        return {};
    return { TemplateOf(p_Factory), p_Catalog.Find(p_Factory->m_ridResource.GetID()) };
}
}

void SdkWorld::CaptureBlueprint(uint64_t p_Resource, const STemplateEntityBlueprint& p_Data) {
    m_Wiring.Capture(p_Resource, p_Data);
    m_Conversations.Capture(p_Resource, p_Data.rootEntityIndex, p_Data.subEntities,
        [](const STemplateBlueprintSubEntity& p_Sub) { return p_Sub.entityId; }, MemberName);
}

void SdkWorld::ForEachSceneEntity(const std::function<void(uint64_t, const ZEntityRef&, const ScenePlacement&)>& p_Do) const {
    ForEachScenePart([&](const ZEntityRef& p_Part, uint64_t p_Key) { ForEachEntityInPart(p_Part, p_Key, p_Do); });
}

void SdkWorld::ForEachEntityInPart(const ZEntityRef& p_Part, uint64_t p_Key,
    const std::function<void(uint64_t, const ZEntityRef&, const ScenePlacement&)>& p_Do) const {
    // Each entity's key is the chain of sub-entity ids down from its brick: the same on both
    // machines for the same scene, and unique, where an entity's own id repeats per template copy.
    // Inside IOI's generated conversation templates the chain takes members' names instead, as
    // their ids change with every content build (SceneKeys::KeyedByName).
    std::function<void(ZEntityType**, ZEntityBlueprintFactoryBase*, uint64_t, int, bool)> s_Walk =
        [&](ZEntityType** p_Entity, ZEntityBlueprintFactoryBase* p_Blueprint, uint64_t p_Key, int p_Depth, bool p_LocalPlayerOnly) {
            if (!p_Entity || !p_Blueprint || p_Depth > 16)
                return;

            const uint64_t s_ParentBlueprint = p_Blueprint->m_ridResource.GetID();
            const int64_t s_Count = p_Blueprint->GetSubEntitiesCount();
            const auto s_Keys = s_Count > 0 ? KeysFor(m_Conversations, p_Blueprint) : MemberKeys {};

            for (int i = 0; i < s_Count; ++i) {
                ZEntityType** s_Sub = p_Blueprint->GetSubEntity(p_Entity, i);

                if (!s_Sub)
                    continue;

                const uint64_t s_Member = p_Blueprint->GetSubEntityId(i);
                const uint64_t s_Key = s_Keys.Hop(p_Key, s_Member);
                auto* s_ChildBlueprint = p_Blueprint->GetSubEntityBlueprint(i);
                const bool s_LocalOnly = p_LocalPlayerOnly || (s_ChildBlueprint && MissionGraph::LocalPlayerOnly(s_ChildBlueprint->m_ridResource.GetID()));
                p_Do(s_Key, ZEntityRef(s_Sub), { s_ChildBlueprint, ZEntityRef(p_Entity), p_Blueprint, s_ParentBlueprint,
                    s_Member, s_LocalOnly, s_Key != SceneKeys::Hop(p_Key, s_Member) });
                s_Walk(s_Sub, s_ChildBlueprint, s_Key, p_Depth + 1, s_LocalOnly);
            }
        };

    auto* s_Blueprint = p_Part.GetBlueprintFactory();
    p_Do(p_Key, p_Part, { s_Blueprint });
    s_Walk(p_Part.m_pObj, s_Blueprint, p_Key, 0, false);
}

void SdkWorld::ForEachScenePart(const std::function<void(const ZEntityRef&, uint64_t)>& p_Do) const {
    if (!Globals::Hitman5Module || !Globals::Hitman5Module->m_pEntitySceneContext)
        return;

    const auto* s_Context = Globals::Hitman5Module->m_pEntitySceneContext;
    const ZEntityRef& s_Root = s_Context->m_pScene.m_entityRef;
    bool s_RootInBricks = false;

    for (const auto& s_Brick : s_Context->m_aLoadedBricks) {
        if (!s_Brick.m_EntityRef)
            continue;

        s_RootInBricks |= s_Brick.m_EntityRef == s_Root;
        p_Do(s_Brick.m_EntityRef, SceneKeys::BrickKey(s_Brick.m_RuntimeResourceID.GetID()));
    }

    if (s_Root && !s_RootInBricks)
        p_Do(s_Root, Mix(s_Context->m_SceneConfig.m_ridSceneFactory.GetID(), 0x5CE0E) | 1);
}

namespace {
// A property's address in an entity, found by name in the running game's reflection data (so it
// holds across game versions). Only for plain fields (no getter).
const uint8_t* PropertyAddress(const ZEntityRef& p_Ref, const char* p_Name, std::string_view* p_TypeName = nullptr) {
    const auto* s_Entity = p_Ref.GetEntity();
    const auto* s_Type = s_Entity ? s_Entity->GetType() : nullptr;

    if (!s_Type || !s_Type->m_pPropertyData)
        return nullptr;

    const uint32_t s_Id = Hash::Crc32(p_Name, std::strlen(p_Name));

    for (uint32_t i = 0; i < s_Type->m_pPropertyData->size(); ++i) {
        const SPropertyData& s_Property = (*s_Type->m_pPropertyData)[i];

        if (s_Property.m_nPropertyID != s_Id)
            continue;

        const auto* s_Info = s_Property.GetPropertyInfo();

        if (!s_Info || (s_Info->m_propertyInfo.m_Flags & EPropertyInfoFlags::E_HAS_GETTER_SETTER))
            return nullptr;

        if (p_TypeName) {
            const auto* s_TypeId = s_Info->m_propertyInfo.m_Type;
            const auto* s_TypeInfo = s_TypeId ? s_TypeId->GetTypeInfo() : nullptr;
            *p_TypeName = s_TypeInfo && s_TypeInfo->pszTypeName ? s_TypeInfo->pszTypeName : "";
        }
        return reinterpret_cast<const uint8_t*>(p_Ref.m_pObj) + s_Property.m_nPropertyOffset;
    }

    return nullptr;
}

std::optional<bool> ReadScriptBool(const ZEntityRef& p_Ref, const char* p_Name) {
    if (const auto* s_Byte = PropertyAddress(p_Ref, p_Name))
        return *s_Byte != 0;
    const uint32_t s_Pin = WorldScript::PinId(p_Name);
    const auto* s_Type = p_Ref ? p_Ref->GetType() : nullptr;
    if (!s_Type || !s_Type->FindProperty(s_Pin))
        return std::nullopt;
    const auto s_Value = p_Ref.GetProperty<bool>(s_Pin);
    if (const auto* s_Bool = s_Value.As<bool>())
        return *s_Bool;
    return std::nullopt;
}

ZEntityRef ReadScriptEntity(const ZEntityRef& p_Ref, const char* p_Name) {
    std::string_view s_Type;
    if (const auto* s_Data = PropertyAddress(p_Ref, p_Name, &s_Type)) {
        if (s_Type == "ZEntityRef" || s_Type.starts_with("TEntityRef<"))
            return *reinterpret_cast<const ZEntityRef*>(s_Data);
        return {};
    }
    const auto s_Resolved = p_Ref.GetProperty<ZEntityRef>(WorldScript::PinId(p_Name));
    const auto* s_Id = s_Resolved.GetTypeID();
    const auto* s_Info = s_Id ? s_Id->GetTypeInfo() : nullptr;
    if (!s_Info || !s_Info->pszTypeName || !s_Resolved.GetData())
        return {};
    s_Type = s_Info->pszTypeName;
    return s_Type == "ZEntityRef" || s_Type.starts_with("TEntityRef<") ?
        *static_cast<const ZEntityRef*>(s_Resolved.GetData()) : ZEntityRef();
}

using SpeechBinding = TEntityRef<ICharacterSpeakController>;

SpeechBinding* LineBinding(const ZEntityRef& p_Line) {
    const auto* s_Type = p_Line ? p_Line->GetType() : nullptr;
    const auto* s_Property = s_Type ? s_Type->FindProperty(WorldScript::PinId("m_rCharacter")) : nullptr;
    if (!s_Property || !s_Property->m_pPropertyInfo)
        return nullptr;
    const auto& s_Info = *s_Property->m_pPropertyInfo;
    const auto* s_ValueType = s_Info.m_Type ? s_Info.m_Type->GetTypeInfo() : nullptr;
    if (!s_ValueType || s_ValueType->m_nTypeSize != sizeof(SpeechBinding) || (s_Info.m_Flags & E_HAS_GETTER_SETTER))
        return nullptr;
    return reinterpret_cast<SpeechBinding*>(reinterpret_cast<uint8_t*>(p_Line.m_pObj) + s_Property->m_nPropertyOffset);
}

ZActor* ResolvedSpeaker(const ZEntityRef& p_Line) {
    const auto* s_Binding = LineBinding(p_Line);
    if (!s_Binding || !s_Binding->m_entityRef)
        return nullptr;
    if (auto* s_Actor = s_Binding->m_entityRef.QueryInterface<ZActor>())
        return s_Actor;

    // Screenplay roles forward speech to their current actor. Only the game
    // running the drama is guaranteed to have made that assignment.
    return ReadScriptEntity(s_Binding->m_entityRef, "m_rActor").QueryInterface<ZActor>();
}

// For the voice log: what a line's speaker binding holds in this game, so a cue sent without a
// speaker (or one played through the receiver's own binding) says why.
const char* SpeakerBindingKind(const ZEntityRef& p_Line) {
    const auto* s_Binding = LineBinding(p_Line);
    if (!s_Binding)
        return "no m_rCharacter binding";
    const ZEntityRef& s_Bound = s_Binding->m_entityRef;
    if (!s_Bound)
        return "binding empty";
    if (s_Bound.QueryInterface<ZActor>())
        return "bound to an actor";
    if (s_Bound.QueryInterface<ZHitman5>())
        return "bound to 47";
    if (ReadScriptEntity(s_Bound, "m_rActor").QueryInterface<ZActor>())
        return "role, cast in m_rActor";
    const auto s_Provider = ReadScriptEntity(s_Bound, "m_rActorProvider");
    if (s_Provider && (s_Provider.QueryInterface<ZActor>() || ReadScriptEntity(s_Provider, "m_rActor").QueryInterface<ZActor>()))
        return "role, actor only in m_rActorProvider";
    return "role, not cast";
}

// For the voice log: how far the speaking NPC stands from our 47 (lines themselves have no place).
std::string SpeakerDistance(ZActor* p_Speaker, bool p_HaveLocal, const coop::Vec3& p_Local) {
    ZEntityRef s_Ref;
    if (p_Speaker)
        p_Speaker->GetID(s_Ref);
    const auto* s_Spatial = s_Ref ? s_Ref.QueryInterface<ZSpatialEntity>() : nullptr;
    if (!s_Spatial || !p_HaveLocal)
        return "no speaker to measure from";
    const SMatrix s_World = s_Spatial->GetObjectToWorldMatrix();
    char s_Text[48];
    std::snprintf(s_Text, sizeof(s_Text), "speaker %.1f m from our 47",
        coop::Distance({ s_World.Trans.x, s_World.Trans.y, s_World.Trans.z }, p_Local));
    return s_Text;
}

// Native Start records the handle returned by the speaking controller and tests it for -1.
// The handle lets us observe accepted speech even on a compiled pin path.
uint32_t VoiceHandleOffset(const STypeID* p_Type) {
    const auto* s_Info = p_Type ? p_Type->GetTypeInfo() : nullptr;
    if (!s_Info || !(s_Info->m_nTypeInfoFlags & TIF_Class))
        return 0;
    const auto* s_Class = reinterpret_cast<const IClassType*>(s_Info);
    if (!s_Class->m_pInputPins)
        return 0;

    for (uint16_t i = 0; i < s_Class->m_nInputPins; ++i) {
        const auto& s_Pin = s_Class->m_pInputPins[i];
        if (s_Pin.m_nPinID != WorldScript::PinId("Start"))
            continue;
        const auto* s_Code = reinterpret_cast<const uint8_t*>(s_Pin.m_InputPinInfo.m_functor.func.__pfn);
        MEMORY_BASIC_INFORMATION s_Memory {};
        if (!s_Code || !VirtualQuery(s_Code, &s_Memory, sizeof(s_Memory)) || s_Memory.State != MEM_COMMIT ||
            s_Memory.AllocationBase != GetModuleHandleW(nullptr) ||
            !(s_Memory.Protect & (PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)))
            return 0;

        const auto* s_End = static_cast<const uint8_t*>(s_Memory.BaseAddress) + s_Memory.RegionSize;
        const size_t s_Length = std::min<size_t>(s_End - s_Code, 0x300);
        uint32_t s_Handle = 0;
        for (size_t j = 0; j + 10 <= s_Length; ++j) {
            const auto* s_Store = s_Code + j;
            if (s_Store[0] != 0x89 || s_Store[1] != 0x83 || std::memcmp(s_Store + 6, "\x83\xF8\xFF\x74", 4) != 0)
                continue;
            uint32_t s_Offset = 0;
            std::memcpy(&s_Offset, s_Store + 2, sizeof(s_Offset));
            if (s_Offset < 0x18 || s_Offset > s_Info->m_nTypeSize - sizeof(int32_t))
                continue;
            if (s_Handle && s_Handle != s_Offset)
                return 0;
            s_Handle = s_Offset;
        }
        return s_Handle;
    }
    return 0;
}

// The handle's place, for the output hook's reads (WorldScript::SetLineHandleReader).
std::atomic<uint32_t> g_LineHandleOffset { 0 };

int32_t ReadVoiceHandle(const ZEntityRef& p_Line, uint32_t p_Offset) {
    int32_t s_Handle = -1;
    if (p_Line && p_Offset)
        CopyGuarded(reinterpret_cast<const uint8_t*>(p_Line.GetEntity()) + p_Offset, &s_Handle, sizeof(s_Handle));
    return s_Handle;
}

void ForEachEntityInProperty(const ZEntityRef& p_Ref, const char* p_Name, const auto& p_Visit) {
    const auto s_VisitArray = [&](const void* p_Array, std::string_view p_Type) {
        if (p_Type == "TArray<ZEntityRef>") {
            for (const auto& s_Ref : *static_cast<const TArray<ZEntityRef>*>(p_Array))
                p_Visit(s_Ref);
        }
        else if (p_Type.starts_with("TArray<TEntityRef<")) {
            for (const auto& s_Ref : *static_cast<const TArray<TEntityRef<ZEntityImpl>>*>(p_Array))
                p_Visit(s_Ref.m_entityRef);
        }
    };
    std::string_view s_Type;
    if (const auto* s_Array = PropertyAddress(p_Ref, p_Name, &s_Type)) {
        s_VisitArray(s_Array, s_Type);
        return;
    }

    const auto* s_TypeData = p_Ref ? p_Ref->GetType() : nullptr;
    const auto* s_Property = s_TypeData ? s_TypeData->FindProperty(WorldScript::PinId(p_Name)) : nullptr;
    const auto* s_Info = s_Property && s_Property->m_pPropertyInfo ? s_Property->GetPropertyInfo() : nullptr;
    const auto* s_ArrayType = s_Info && s_Info->m_propertyInfo.m_Type ? s_Info->m_propertyInfo.m_Type->GetTypeInfo() : nullptr;
    if (!s_ArrayType || !s_ArrayType->pszTypeName)
        return;
    s_Type = s_ArrayType->pszTypeName;
    if (s_Type != "TArray<ZEntityRef>" && !s_Type.starts_with("TArray<TEntityRef<"))
        return;
    const auto s_Resolved = p_Ref.GetProperty<ZEntityRef>(WorldScript::PinId(p_Name));
    if (const auto* s_Data = s_Resolved.GetData())
        s_VisitArray(s_Data, s_Type);
}

bool HasMissionInput(const ZEntityRef& p_Ref, uint32_t p_Pin) {
    auto* s_Type = p_Ref ? p_Ref->GetType() : nullptr;
    if (!s_Type || !s_Type->m_pInputPins)
        return false;

    // The live pin table stores the ID at +0x20 in each 0x28-byte entry.
    static_assert(sizeof(SPinData) == 0x28);
    for (const auto& s_Entry : *s_Type->m_pInputPins) {
        uint32_t s_Id = 0;
        std::memcpy(&s_Id, reinterpret_cast<const uint8_t*>(&s_Entry) + 0x20, sizeof(s_Id));
        if (s_Id == p_Pin)
            return true;
    }
    return false;
}

// A door's m_rDoorOpen (a TEntityRef<ZValueBool>), read through to its m_bValue.
bool ReadDoorOpen(const ZEntityRef& p_Door, bool& p_Open) {
    const auto* s_RefAddress = PropertyAddress(p_Door, "m_rDoorOpen");

    if (!s_RefAddress)
        return false;

    const ZEntityRef& s_Value = *reinterpret_cast<const ZEntityRef*>(s_RefAddress);

    if (!s_Value.GetEntity())
        return false;

    const auto* s_Bool = PropertyAddress(s_Value, "m_bValue");

    if (!s_Bool)
        return false;

    p_Open = *s_Bool != 0;
    return true;
}

ZEntityRef TemplateMember(const ZEntityRef& p_Root, ZEntityBlueprintFactoryBase* p_Blueprint, uint64_t p_Expected, uint64_t p_Member) {
    if (!p_Blueprint || p_Blueprint->m_ridResource.GetID() != p_Expected)
        return {};

    const int s_Index = p_Blueprint->GetSubEntityIndex(p_Member);
    return s_Index >= 0 ? ZEntityRef(p_Blueprint->GetSubEntity(p_Root.m_pObj, s_Index)) : ZEntityRef();
}
}

void SdkWorld::FindDoors() {
    const auto* s_Context = Globals::Hitman5Module ? Globals::Hitman5Module->m_pEntitySceneContext : nullptr;
    if (!Globals::TypeRegistry || !*Globals::TypeRegistry || !s_Context || !s_Context->m_pScene.m_entityRef)
        return;

    m_Doors.clear();
    m_ItemKeys.clear();
    m_SceneItemKeys.clear();

    const bool s_BulldogScene = m_Scene.scene.ends_with("/scene_bulldog.entity");
    const STypeID* s_Single = (*Globals::TypeRegistry)->GetTypeID(ZString("ZHM5SingleDoor2"));
    const STypeID* s_Double = (*Globals::TypeRegistry)->GetTypeID(ZString("ZHM5DoubleDoor2"));
    const STypeID* s_BodyContainer = BodyStorage::Available() ? (*Globals::TypeRegistry)->GetTypeID(ZString("ZHM5BodyContainer")) : nullptr;
    std::unordered_set<void*> s_Containers;
    const struct {
        const STypeID* type;
        WorldScript::Source source;
        const char* name;
    } c_MissionEntities[] = {
        { (*Globals::TypeRegistry)->GetTypeID(ZString("ZItemSpawner")), WorldScript::Source::Pickup, "item spawner" },
        { (*Globals::TypeRegistry)->GetTypeID(ZString("ZLevelObjectiveEntity")), WorldScript::Source::LevelObjective, "level objective" },
        { (*Globals::TypeRegistry)->GetTypeID(ZString("ZObjectiveEntity")), WorldScript::Source::Objective, "objective" },
        { (*Globals::TypeRegistry)->GetTypeID(ZString("ZContractBreadcrumb")), WorldScript::Source::Breadcrumb, "mission story step" },
        { (*Globals::TypeRegistry)->GetTypeID(ZString("ZPeekingEntity")), WorldScript::Source::LocalPresentation, "local peeking" },
        { (*Globals::TypeRegistry)->GetTypeID(ZString("ZHM5DisguiseSafeZoneEntity")), WorldScript::Source::LocalPresentation, "local focused interaction" },
        { (*Globals::TypeRegistry)->GetTypeID(ZString("ZHM5ForceIntoSafeZone")), WorldScript::Source::LocalPresentation, "local safe zone" },
        { (*Globals::TypeRegistry)->GetTypeID(ZString("ZActiveCameraController")), WorldScript::Source::LocalPresentation, "local camera" },
        { (*Globals::TypeRegistry)->GetTypeID(ZString("ZHeroHealthOverride")), WorldScript::Source::LocalPresentation, "local hero controls" },
        { (*Globals::TypeRegistry)->GetTypeID(ZString("ZHeroOutfitModifier")), WorldScript::Source::LocalPresentation, "local outfit change" },
        { (*Globals::TypeRegistry)->GetTypeID(ZString("ZIntroCutHandler")), WorldScript::Source::LocalPresentation, "local intro sequence" },
        { (*Globals::TypeRegistry)->GetTypeID(ZString("ZClosetEntity")), WorldScript::Source::LocalPresentation, "local closet animation" },
    };
    const auto s_Type = [](std::string_view p_Name) { return (*Globals::TypeRegistry)->GetTypeID(ZString(p_Name)); };
    const STypeID* s_Sequence = s_Type("ZSequenceEntity");
    const STypeID* s_Director = s_Type("ZSequenceDirectorEntity");
    const STypeID* s_TrackGroup = s_Type("ZEntityGroup");
    const STypeID* s_HeroStandIn = s_Type("ZHeroStandIn");
    const STypeID* s_HeroCamera = s_Type("ZHeroCameraStandIn");
    const STypeID* s_Speaker = s_Type("ZCharacterSpeakEntity");
    m_VoiceHandleOffset = VoiceHandleOffset(s_Speaker);
    g_LineHandleOffset.store(m_VoiceHandleOffset, std::memory_order_relaxed);
    WorldScript::SetLineHandleReader([](void* p_Line) {
        const uint32_t s_Offset = g_LineHandleOffset.load(std::memory_order_relaxed);
        return s_Offset ? ReadVoiceHandle(ZEntityRef(static_cast<ZEntityType**>(p_Line)), s_Offset) : WorldScript::c_HandleUnknown;
    });
    const STypeID* s_ActionType = s_Type("ZHM5Action");
    const STypeID* s_Condition = s_Type("IBoolCondition");
    const STypeID* s_Volume = s_Type("ZVolumeTriggerListenerEntity");
    const STypeID* s_DelayedValue = s_Type("ZValueBoolDelayed");
    const STypeID* s_HeroKeyword = s_Type("ZHeroKeywordCondition");
    const STypeID* s_StoryGate = s_Type("ZValueBool_Operation_Signal");
    const STypeID* s_Poll = s_Type("ZValueBool_Poll");
    const STypeID* s_Value = s_Type("ZValueBoolBasic");
    const STypeID* s_PlainBool = s_Type("ZValueBool");
    const STypeID* s_ValueSet = s_Type("ZValueBool_Set");
    const STypeID* s_State = s_Type("ZStateEntity");
    const STypeID* s_Controller = s_Type("ZStateControllerEntity");
    const STypeID* s_StateProxy = s_Type("ZStateProxyEntity");
    const STypeID* s_Drama = s_Type("ZDramaSituation2");
    const STypeID* s_DramaProxy = s_Type("ZDramaSituation2Proxy");
    const STypeID* s_Fork = s_Type("ZSignalForkEntity_Void");
    const STypeID* s_Timer = s_Type("ZTimerEntity");
    const auto s_HasType = [](const ZEntityRef& p_Ref, const STypeID* p_Type) {
        return p_Ref && p_Type && p_Ref.QueryInterface(p_Type);
    };
    const auto s_IsNative = [](const ZEntityRef& p_Ref, const STypeID* p_Type) {
        const void* s_Object = p_Type ? p_Ref.QueryInterface(p_Type) : nullptr;
        return s_Object && s_Object == p_Ref.GetEntity();
    };

    // Resolve each factory once in this scan. Never keep live factory pointers across scenes.
    struct BoundWiring {
        std::shared_ptr<const MissionGraph::Wiring> data;
        std::vector<int> slots;
    };
    std::unordered_map<ZEntityBlueprintFactoryBase*, BoundWiring> s_Bound;
    size_t s_Recovered = 0, s_Mismatch = 0, s_Wired = 0;
    const auto s_WiringFor = [&](ZEntityBlueprintFactoryBase* p_Factory) -> const BoundWiring* {
        if (!p_Factory || !p_Factory->IsTemplateEntityBlueprintFactory())
            return nullptr;
        auto [s_It, s_New] = s_Bound.try_emplace(p_Factory);
        auto& s_Result = s_It->second;
        if (s_New) {
            const auto* s_Live = TemplateOf(p_Factory);
            s_Result.data = m_Wiring.Find(p_Factory->m_ridResource.GetID());
            if (!s_Result.data && s_Live)
                s_Result.data = MissionGraph::Wiring::Copy(*s_Live);
            if (s_Result.data) {
                s_Result.slots = s_Result.data->FactoryIndices(p_Factory->GetSubEntitiesCount(),
                    [&](int i) { return p_Factory->GetSubEntityId(i); });
                if (s_Result.slots.empty()) {
                    ++s_Mismatch;
                    const auto s_Count = p_Factory->GetSubEntitiesCount();
                    s_Result.slots = s_Result.data->MatchedSlots(s_Count, [&](int i) { return p_Factory->GetSubEntityId(i); });
                    CoopLog::Fmt(coop::LogLevel::Debug, "script",
                        "partial wiring %016llx blueprint=%zu live=%lld matched=%zu",
                        p_Factory->m_ridResource.GetID(), s_Result.data->subEntities.size(), static_cast<long long>(s_Count),
                        static_cast<size_t>(std::ranges::count_if(s_Result.slots, [](int i) { return i >= 0; })));
                    if (s_Result.slots.empty())
                        s_Result.data.reset();
                }
                else {
                    ++s_Wired;
                    if (!s_Live)
                        ++s_Recovered;
                }
            }
        }
        return s_Result.data ? &s_Result : nullptr;
    };
    struct Instance {
        uint64_t key;
        ZEntityRef ref;
        ZTemplateEntityBlueprintFactory* factory;
        const BoundWiring* wiring;
    };
    std::vector<Instance> s_Instances;
    size_t s_DialogueLines = 0, s_NamedLines = 0;
    std::unordered_set<const void*> s_LocalPresentation, s_HeroSequences, s_SpeechObjects, s_PrivateObjects, s_WatchedObjects, s_SceneRoots;
    std::unordered_map<const void*, std::pair<ZEntityRef, ZEntityBlueprintFactoryBase*>> s_PlaybackTemplates;
    std::unordered_map<const void*, std::pair<ZEntityRef, ZEntityBlueprintFactoryBase*>> s_SequenceOwners;
    struct NativeValue {
        uint64_t key;
        ZEntityRef ref;
        bool stage;
    };
    std::unordered_map<const void*, NativeValue> s_Values;
    std::vector<ZEntityRef> s_Controllers;
    std::unordered_map<const void*, ZEntityRef> s_StateMembers;
    struct TalkGate {
        uint64_t key;
        void* condition;
        size_t talk;
    };
    std::vector<TalkGate> s_TalkGates;
    std::unordered_map<const void*, uint64_t> s_ConditionKeys;
    struct StoryDependency {
        ZEntityRef consumer, condition;
        bool sharePresence;
    };
    std::vector<StoryDependency> s_StoryConditions;
    std::unordered_map<const void*, std::pair<uint64_t, ZEntityRef>> s_Sequences;
    std::vector<std::pair<uint64_t, ZEntityRef>> s_Directors;
    std::unordered_map<void*, uint64_t> s_Volumes;
    std::unordered_set<void*> s_PolledVolumes;
    std::unordered_set<void*> s_PrivatePredicates;

    // The level's items, and the spawners that made them: their places in the scene key the items.
    std::unordered_map<const void*, std::vector<std::pair<ZEntityRef, uint64_t>>> s_BySpawner; // spawner -> (item, own id)
    std::unordered_set<const void*> s_ItemObjects;
    const ItemList s_Items = WorldItems();

    for (auto* s_Entry = s_Items.begin; s_Items.begin && s_Entry != s_Items.end; ++s_Entry) {
        if (!ItemUsable(*s_Entry))
            continue;

        s_ItemObjects.insert(s_Entry->m_entityRef.m_pObj);

        if (const auto* s_Item = s_Entry->m_entityRef.QueryInterface<ZHM5Item>(); s_Item && s_Item->m_rSpawner.m_pObj)
            s_BySpawner[s_Item->m_rSpawner.m_pObj].emplace_back(s_Entry->m_entityRef, s_Entry->m_entityRef->GetType()->m_nEntityID);
    }

    // The level's interactions (and their steps), for the script sync (WorldScript.h): keyed by
    // their place in the scene in the same walk. Kinds with a sync of their own aren't shared.
    constexpr int32_t c_OwnSync = static_cast<int32_t>(EActionType::AT_OPENDOOR) | static_cast<int32_t>(EActionType::AT_CLOSEDOOR) |
        static_cast<int32_t>(EActionType::AT_PICKUP) | static_cast<int32_t>(EActionType::AT_OUTFIT) |
        static_cast<int32_t>(EActionType::AT_CLOTHBUNDLE) | static_cast<int32_t>(EActionType::AT_DRAGBODY) |
        static_cast<int32_t>(EActionType::AT_RETRIEVE_ITEM_FROM_CONTAINER) | static_cast<int32_t>(EActionType::AT_HERO_MOVEMENT) |
        static_cast<int32_t>(EActionType::AT_SWAPITEM) | static_cast<int32_t>(EActionType::AT_DUMPBODY) |
        static_cast<int32_t>(EActionType::AT_COUP_DE_GRACE) | static_cast<int32_t>(EActionType::AT_STASHPOINT_PICKUP) |
        static_cast<int32_t>(EActionType::AT_ENTERCLOSET) | static_cast<int32_t>(EActionType::AT_EXITCLOSET) |
        static_cast<int32_t>(EActionType::AT_ENTERSAFEZONE) | static_cast<int32_t>(EActionType::AT_EXITSAFEZONE) |
        static_cast<int32_t>(EActionType::AT_CANCEL) | static_cast<int32_t>(EActionType::AT_CONTAINERFLUSHBODY) |
        static_cast<int32_t>(EActionType::AT_PLACE_ITEM_IN_CONTAINER) | static_cast<int32_t>(EActionType::AT_ITEMCONTAINER);
    std::unordered_map<const void*, WorldScript::Watched> s_Actions;
    m_ScriptRefs.clear();
    m_VoiceEmitters.clear();
    m_ObservedStages.clear();
    m_StoryScenes.clear();
    ResetStoryAuthority();
    m_StoryGates.clear();
    m_ValueWriters.clear();
    m_StoryTalks.clear();
    m_TalkActorsLogged = static_cast<size_t>(-1);
    m_StoryActivity.clear();
    m_StoryActors.clear();
    m_StoryTalkTargets.clear();
    m_ActiveStoryTalks.clear();
    m_ItemSpawnerKeys.clear();
    m_ItemSpawners.clear();
    m_MissionFlags.clear();
    MissionPresence::ClearScene();
    SceneHold::ClearScene();
    m_Presence.clear();
    m_Footprints = {};
    m_BodyContainers.clear();

    if (Globals::HM5ActionManager) {
        const auto s_Place = [](const ZEntityRef& p_Ref, WorldScript::Watched& p_Out) {
            if (p_Out.hasPos || !p_Ref)
                return;

            if (const auto* s_Spatial = p_Ref.QueryInterface<ZSpatialEntity>()) {
                const SMatrix s_World = s_Spatial->GetObjectToWorldMatrix();
                p_Out.pos[0] = s_World.Trans.x;
                p_Out.pos[1] = s_World.Trans.y;
                p_Out.pos[2] = s_World.Trans.z;
                // The world's origin is where things without a place of their own sit.
                p_Out.hasPos = std::fabs(s_World.Trans.x) + std::fabs(s_World.Trans.y) + std::fabs(s_World.Trans.z) > 0.01f;
            }
        };

        const auto s_AddSteps = [&](const auto& p_AddSteps, const auto& p_Steps, const WorldScript::Watched& p_Parent) -> void {
            for (const auto& s_Sub : p_Steps) {
                if (!s_Sub.m_pInterfaceRef || !s_Sub.m_entityRef || s_Actions.size() >= 8192)
                    continue;

                WorldScript::Watched s_Step = p_Parent;
                s_Step.object = s_Sub.m_entityRef.m_pObj;
                s_Step.type = static_cast<int32_t>(s_Sub.m_pInterfaceRef->m_eActionType);
                s_Step.shared = p_Parent.shared && (s_Step.type & c_OwnSync) == 0;
                s_Place(s_Sub.m_pInterfaceRef->m_rContextLocation.m_entityRef, s_Step);
                s_Place(s_Sub.m_pInterfaceRef->m_Object, s_Step);

                if (s_Actions.emplace(s_Step.object, s_Step).second)
                    p_AddSteps(p_AddSteps, s_Sub.m_pInterfaceRef->m_aSubactions, s_Step);
            }
        };

        for (ZHM5Action* s_Action : Globals::HM5ActionManager->m_Actions) {
            if (!s_Action || s_Actions.size() >= 8192)
                continue;

            ZEntityRef s_Ref;
            s_Action->GetID(s_Ref);

            if (!s_Ref || s_ItemObjects.contains(s_Ref.m_pObj))
                continue;

            WorldScript::Watched s_Watched;
            s_Watched.object = s_Ref.m_pObj;
            s_Watched.type = static_cast<int32_t>(s_Action->m_eActionType);
            s_Watched.shared = (s_Watched.type & c_OwnSync) == 0;
            strncpy_s(s_Watched.name, s_Action->m_sActionName.c_str() ? s_Action->m_sActionName.c_str() : "", _TRUNCATE);
            s_Place(s_Action->m_3dPromptPosition.m_entityRef, s_Watched);
            s_Place(s_Action->m_Object, s_Watched);
            s_Place(s_Ref, s_Watched);
            if (s_Actions.emplace(s_Ref.m_pObj, s_Watched).second)
                s_AddSteps(s_AddSteps, s_Action->m_aSubactions, s_Watched);
        }
    }

    std::vector<WorldScript::Watched> s_Watch;
    std::unordered_set<const void*> s_LocalActions;
    std::unordered_set<const void*> s_LocalStoryActivations;
    std::unordered_set<const void*> s_StorySignals;
    const auto s_WatchEntity = [&](WorldScript::Watched& p_Watched, uint64_t p_Key, const ZEntityRef& p_Ref) {
        p_Watched.key = SceneKeys::WatchKey(p_Key);
        s_Watch.push_back(p_Watched);
        s_WatchedObjects.insert(p_Watched.object);
        m_ScriptRefs.try_emplace(p_Watched.key, p_Ref);
    };
    const auto s_WatchSignal = [&](uint64_t p_Key, const ZEntityRef& p_Ref, WorldScript::Source p_Source, const char* p_Name,
        WorldScript::StoryTrack p_Track = WorldScript::StoryTrack::None, uint8_t p_Stage = 0) {
        WorldScript::Watched s_Watched {
            .object = p_Ref.m_pObj, .shared = p_Source != WorldScript::Source::LocalPresentation && p_Source != WorldScript::Source::LocalStoryActivation,
            .source = p_Source, .storyTrack = p_Track, .storyStage = p_Stage
        };
        strncpy_s(s_Watched.name, p_Name, _TRUNCATE);
        s_WatchEntity(s_Watched, p_Key, p_Ref);

        if (p_Source == WorldScript::Source::Pickup) {
            m_ItemSpawnerKeys.try_emplace(p_Ref.m_pObj, s_Watched.key);
            const uint64_t s_ItemKey = PlacedItemKey(s_Watched.key);
            m_ItemSpawners.try_emplace(s_ItemKey, p_Ref);
            m_SceneItemKeys.insert(s_ItemKey);
        }
        else if (p_Source == WorldScript::Source::ProgressFlag)
            m_MissionFlags.push_back({ p_Ref, p_Ref, Hash::Crc32("OnTrue") });
        else if (p_Source == WorldScript::Source::LocalPresentation)
            s_LocalPresentation.insert(p_Ref.m_pObj);
        else if (p_Source == WorldScript::Source::LocalStoryActivation)
            s_LocalStoryActivations.insert(p_Ref.m_pObj);
        else if (p_Source == WorldScript::Source::StoryScene)
            s_StorySignals.insert(p_Ref.m_pObj);
        else if (p_Source == WorldScript::Source::StoryState) {
            m_MissionFlags.push_back({ p_Ref, p_Ref, Hash::Crc32("OnCurrent"), false, "m_bIsCurrent" });
            m_ObservedStages.emplace(s_Watched.key, p_Ref);
        }

        return s_Watched.key;
    };

    const auto s_WatchState = [&](uint64_t p_Key, const ZEntityRef& p_Value, const ZEntityRef& p_Apply,
        WorldScript::Source p_Source, bool p_PublishOnSync = false) {
        if (!p_Value || s_WatchedObjects.contains(p_Value.m_pObj))
            return;

        const bool s_Stage = p_Source == WorldScript::Source::StoryState;
        const bool s_Bool = p_Source == WorldScript::Source::MissionValue;
        const char* s_Property = s_Stage ? "m_bIsCurrent" : "m_bValue";
        const uint32_t s_Pin = WorldScript::PinId(s_Stage ? "OnCurrent" : s_Bool ? "OnValue" : "OnTrue");
        WorldScript::Watched s_Watched { .object = p_Value.m_pObj, .shared = true, .source = p_Source };
        strncpy_s(s_Watched.name, s_Stage ? "mission stage" : s_Bool ? "mission value" : "mission story revealed", _TRUNCATE);
        s_WatchEntity(s_Watched, Mix(p_Key, 0x5C71) | 1, p_Apply);
        m_MissionFlags.push_back({ p_Value, p_Value, s_Pin, s_Bool && !p_PublishOnSync && ReadScriptBool(p_Value, s_Property).value_or(false),
            s_Property, s_Bool, p_PublishOnSync });
        if (s_Stage)
            m_ObservedStages.emplace(s_Watched.key, p_Value);
    };

    LARGE_INTEGER s_Start, s_End, s_Freq;
    QueryPerformanceCounter(&s_Start);

    ForEachSceneEntity([&](uint64_t p_Key, const ZEntityRef& p_Ref, const ScenePlacement& p_Placement) {
        // A named member identifies its parent as a conversation even when the source
        // blueprint is gone. This includes the root member itself.
        if (p_Placement.keyedByName && p_Placement.parent)
            s_SpeechObjects.insert(p_Placement.parent.m_pObj);
        if (p_Placement.blueprint && p_Placement.blueprint->m_ridResource.GetID() == MissionGraph::c_DialogLine) {
            ++s_DialogueLines;
            if (p_Placement.keyedByName)
                ++s_NamedLines;
        }
        if ((s_Single && p_Ref.QueryInterface(s_Single)) || (s_Double && p_Ref.QueryInterface(s_Double)))
            m_Doors[p_Key] = { p_Ref, false, false };

        if (void* s_Native = s_BodyContainer ? p_Ref.QueryInterface(s_BodyContainer) : nullptr;
            s_Native && s_Native == p_Ref.GetEntity() && s_Containers.insert(s_Native).second)
            m_BodyContainers.emplace(p_Key, BodyContainer { p_Ref, s_Native });

        if (const auto* s_Wiring = s_WiringFor(p_Placement.blueprint))
            s_Instances.push_back({ p_Key, p_Ref, static_cast<ZTemplateEntityBlueprintFactory*>(p_Placement.blueprint), s_Wiring });

        if (!p_Placement.parent)
            s_SceneRoots.insert(p_Ref.m_pObj);
        if (s_IsNative(p_Ref, s_Controller))
            s_Controllers.push_back(p_Ref);
        // A HeroStandIn may be an ordinary speaking role. Camera ownership or a real
        // sequence track is what makes a whole prefab local.
        if (p_Placement.parent && s_IsNative(p_Ref, s_HeroCamera))
            s_PlaybackTemplates.try_emplace(p_Placement.parent.m_pObj, p_Placement.parent, p_Placement.parentFactory);
        if (s_HasType(p_Ref, s_State) && p_Ref->GetType()->FindProperty(WorldScript::PinId("m_bIsCurrent")))
            s_Values.try_emplace(p_Ref.m_pObj, NativeValue { p_Key, p_Ref, true });
        else if (s_HasType(p_Ref, s_Value) && p_Ref->GetType()->FindProperty(WorldScript::PinId("m_bValue")))
            s_Values.try_emplace(p_Ref.m_pObj, NativeValue { p_Key, p_Ref, false });

        if (s_IsNative(p_Ref, s_Sequence)) {
            s_Sequences.try_emplace(p_Ref.m_pObj, p_Key, p_Ref);
            if (p_Placement.parent)
                s_SequenceOwners.try_emplace(p_Ref.m_pObj, p_Placement.parent, p_Placement.parentFactory);
        }
        if (s_HasType(p_Ref, s_Director))
            s_Directors.emplace_back(p_Key, p_Ref);

        if (s_HasType(p_Ref, s_TrackGroup)) {
            const auto* s_Target = reinterpret_cast<const ZEntityRef*>(PropertyAddress(p_Ref, "m_targetEntity"));
            if (s_Target && (s_HasType(*s_Target, s_HeroStandIn) || s_HasType(*s_Target, s_HeroCamera))) {
                ZEntityRef s_Parent = p_Ref.GetLogicalParent();
                for (int i = 0; s_Parent && i < 8; ++i, s_Parent = s_Parent.GetLogicalParent()) {
                    if (s_HasType(s_Parent, s_Sequence)) {
                        s_HeroSequences.insert(s_Parent.m_pObj);
                        break;
                    }
                }
            }
        }

        if (s_Condition) {
            if (void* s_Test = p_Ref.QueryInterface(s_Condition); s_Test && s_HasType(p_Ref, s_Volume))
                s_Volumes.try_emplace(s_Test, p_Key);
            if (s_HasType(p_Ref, s_HeroKeyword) || s_HasType(p_Ref, s_DelayedValue) || s_HasType(p_Ref, s_StoryGate))
                s_ConditionKeys.try_emplace(p_Ref.m_pObj, p_Key);
        }

        if (s_Condition && (s_HasType(p_Ref, s_Condition) || s_HasType(p_Ref, s_Poll))) {
            const auto s_UseVolume = [&](const ZEntityRef& p_Source) {
                if (s_HasType(p_Source, s_Volume))
                    if (void* s_Test = p_Source.QueryInterface(s_Condition))
                        s_PolledVolumes.insert(s_Test);
            };
            if (const auto* s_ValueRef = reinterpret_cast<const ZEntityRef*>(PropertyAddress(p_Ref, "m_rValueEntity")))
                s_UseVolume(*s_ValueRef);
            ForEachEntityInProperty(p_Ref, "m_aValues", s_UseVolume);
        }

        if (const auto s_It = s_Actions.find(p_Ref.m_pObj); s_It != s_Actions.end()) {
            if (p_Placement.localPlayerOnly)
                s_LocalActions.insert(p_Ref.m_pObj);

            if (!s_It->second.key)
                s_WatchEntity(s_It->second, p_Key, p_Ref);
        }
        else {
            for (const auto& s_Kind : c_MissionEntities) {
                if (!s_Kind.type || !p_Ref.QueryInterface(s_Kind.type))
                    continue;

                const uint64_t s_Key = s_WatchSignal(p_Key, p_Ref, s_Kind.source, s_Kind.name);

                if (p_Placement.parentBlueprint == MissionGraph::c_IngramPhotoSetpiece && p_Placement.member == MissionGraph::c_IngramPhotoSpawner)
                    m_IngramPhotoSpawnerKey = s_Key;

                break;
            }
        }

        for (const auto& s_Signal : MissionGraph::c_Signals) {
            if (s_Signal.blueprint != p_Placement.parentBlueprint || s_Signal.member != p_Placement.member)
                continue;

            const uint64_t s_Key = s_WatchSignal(p_Key, p_Ref, s_Signal.source, s_Signal.name);

            if (s_Signal.blueprint == MissionGraph::c_IngramPhotoSetpiece) {
                if (s_Signal.member == MissionGraph::c_IngramPhotoReady)
                    m_IngramPhotoOfferKey = s_Key;
                else if (s_Signal.member == MissionGraph::c_IngramPhotoTaken)
                    m_IngramPhotoTakenKey = s_Key;
            }

            // Some connections arrive through the blueprint's dispatch rather than the pin hook.
            if (s_Signal.completionFlag) {
                const auto s_Flag = TemplateMember(p_Placement.parent, p_Placement.parentFactory, s_Signal.blueprint, s_Signal.completionFlag);

                if (s_Flag)
                    m_MissionFlags.push_back({ s_Flag, p_Ref, Hash::Crc32("Out") });
            }
        }

        const auto s_WatchStates = [&](const auto& p_States) {
            for (const auto& s_State : p_States) {
                if (s_State.member != p_Placement.member)
                    continue;

                if (const auto s_Ref = TemplateMember(p_Ref, p_Placement.blueprint, MissionGraph::c_StateTemplate, MissionGraph::c_StateEntity))
                    s_WatchSignal(p_Key, s_Ref, WorldScript::Source::StoryState, s_State.name, s_State.track, s_State.stage);
                break;
            }
        };

        const bool s_Dartmoor = p_Placement.parentBlueprint == MissionGraph::c_DartmoorScenario;
        // Resolve siblings in the same instance even when the template's logical
        // parent names and pin connections are unavailable during the scene scan.
        if ((s_Dartmoor || s_BulldogScene) && p_Placement.member == MissionGraph::c_DartmoorShoeFlag && s_HasType(p_Ref, s_Value)) {
            const auto s_Sibling = [&](uint64_t p_Member) {
                return TemplateMember(p_Placement.parent, p_Placement.parentFactory, p_Placement.parentBlueprint, p_Member);
            };
            const auto s_Ground = s_Sibling(MissionGraph::c_DartmoorFootprintZone);
            const auto s_Moving = s_Sibling(MissionGraph::c_DartmoorMovingSteps);
            if (s_Dartmoor || (s_HasType(s_Ground, s_Volume) && s_HasType(s_Moving, s_StoryGate))) {
                m_Footprints.shoeFlag = p_Ref;
                s_PrivateObjects.insert(p_Ref.m_pObj);
                if (s_Condition && s_HasType(s_Ground, s_Volume)) {
                    m_Footprints.ground = s_Ground.QueryInterface(s_Condition);
                    if (m_Footprints.ground)
                        s_PrivatePredicates.insert(m_Footprints.ground);
                }
                if (s_HasType(s_Moving, s_StoryGate)) {
                    m_Footprints.movingSteps = s_Moving;
                    s_PrivateObjects.insert(s_Moving.m_pObj);
                }
            }
        }

        if (s_Dartmoor) {
            s_WatchStates(MissionGraph::c_DartmoorStates);
            if (p_Placement.member == MissionGraph::c_DartmoorFoyerReply || p_Placement.member == MissionGraph::c_DartmoorInvestigatorReply)
                s_WatchState(p_Key, p_Ref, p_Ref, WorldScript::Source::MissionValue, true);
        }
        else if (p_Placement.parentBlueprint == MissionGraph::c_DubaiScenario)
            s_WatchStates(MissionGraph::c_DubaiStates);

        const uint64_t s_Blueprint = p_Placement.blueprint ? p_Placement.blueprint->m_ridResource.GetID() : 0;
        if (s_Blueprint == MissionGraph::c_StateTemplate)
            if (const auto s_Member = TemplateMember(p_Ref, p_Placement.blueprint, s_Blueprint, MissionGraph::c_StateEntity))
                s_StateMembers.emplace(p_Ref.m_pObj, s_Member);

        const bool s_StoryDrama = s_Blueprint == MissionGraph::c_DramaSituation &&
            (ReadScriptEntity(p_Ref, "m_rHeroRole") ||
                p_Ref.GetProperty<EExclusionLayer>("m_eExclusionLayer").Get() == EExclusionLayer::EL_STORY);
        const bool s_TalkTo = MissionGraph::TalkTo(s_Blueprint);
        if (s_Blueprint == MissionGraph::c_OpportunityStep || s_TalkTo || s_StoryDrama) {
            const auto s_Dependency = [&](const ZEntityRef& p_Condition) {
                if (p_Condition)
                    s_StoryConditions.push_back({ p_Ref, p_Condition, true });
            };
            const auto s_LocalDependency = [&](const ZEntityRef& p_Condition) {
                if (p_Condition)
                    s_StoryConditions.push_back({ p_Ref, p_Condition, false });
            };
            if (s_Blueprint == MissionGraph::c_OpportunityStep)
                ForEachEntityInProperty(p_Ref, "Completed", s_Dependency);
            else {
                if (s_TalkTo)
                    ForEachEntityInProperty(p_Ref, "m_aEnableConditions", s_LocalDependency);
                else
                    ForEachEntityInProperty(p_Ref, "m_aEnableConditions", s_Dependency);
                // Start/Busy can test the actual player in conversation range. Follow
                // their shared story state without treating the peer as locally in range.
                ForEachEntityInProperty(p_Ref, "m_aStartConditions", s_LocalDependency);
                if (s_TalkTo) {
                    ForEachEntityInProperty(p_Ref, "StartConditions", s_LocalDependency);
                    ForEachEntityInProperty(p_Ref, "BusyConditions", s_LocalDependency);
                }
            }
        }

        if (s_TalkTo) {
            const uint64_t s_Member = s_Blueprint == MissionGraph::c_TalkTo ? MissionGraph::c_TalkToActivated : MissionGraph::c_TalkToLambicActivated;
            const auto s_Activation = TemplateMember(p_Ref, p_Placement.blueprint, s_Blueprint, s_Member);
            if (s_Activation && !s_WatchedObjects.contains(s_Activation.m_pObj)) {
                const uint64_t s_Key = KeysFor(m_Conversations, p_Placement.blueprint).Hop(p_Key, s_Member);
                const uint64_t s_Request = s_WatchSignal(s_Key, s_Activation, WorldScript::Source::LocalStoryActivation, "conversation request");
                const bool s_Lambic = s_Blueprint == MissionGraph::c_TalkToLambic;
                const auto s_Busy = TemplateMember(p_Ref, p_Placement.blueprint, s_Blueprint,
                    s_Lambic ? MissionGraph::c_TalkToLambicBusy : MissionGraph::c_TalkToBusy);
                const auto s_DramaId = s_Lambic ? MissionGraph::c_TalkToLambicDrama : MissionGraph::c_TalkToDrama;
                const auto s_TalkDrama = TemplateMember(p_Ref, p_Placement.blueprint, s_Blueprint, s_DramaId);
                auto* s_DramaBlueprint = s_TalkDrama ? p_Placement.blueprint->GetSubEntityBlueprint(
                    p_Placement.blueprint->GetSubEntityIndex(s_DramaId)) : nullptr;
                const auto s_Playing = s_TalkDrama ? TemplateMember(s_TalkDrama, s_DramaBlueprint, MissionGraph::c_DramaSituation,
                    MissionGraph::c_DramaPlaying) : ZEntityRef();
                const auto s_Screenplay = s_TalkDrama ? TemplateMember(s_TalkDrama, s_DramaBlueprint, MissionGraph::c_DramaSituation,
                    MissionGraph::c_DramaScreenplay) : ZEntityRef();
                const auto s_Terminated = s_Lambic ? TemplateMember(p_Ref, p_Placement.blueprint, s_Blueprint,
                    MissionGraph::c_TalkToLambicTerminate) : s_TalkDrama;
                if (s_Busy)
                    s_PrivateObjects.insert(s_Busy.m_pObj);
                if (s_Lambic && s_Terminated)
                    s_PrivateObjects.insert(s_Terminated.m_pObj);
                if (s_Condition && s_Busy)
                    s_TalkGates.push_back({ s_Key, s_Busy.QueryInterface(s_Condition), m_StoryTalks.size() });
                m_StoryTalks.push_back({ p_Ref, s_Activation, s_Playing, s_Terminated, s_Lambic ? "m_bValue" : "m_bIsTerminated",
                    s_Request, SceneKeys::WatchKey(p_Key), {} });
                auto& s_Talk = m_StoryTalks.back();
                s_Talk.screenplay = s_Screenplay;
                s_Talk.lambic = s_Lambic;
                s_Talk.button = TemplateMember(p_Ref, p_Placement.blueprint, s_Blueprint,
                    s_Lambic ? MissionGraph::c_LambicPress : MissionGraph::c_TalkPress);
                s_Talk.finish = TemplateMember(p_Ref, p_Placement.blueprint, s_Blueprint,
                    s_Lambic ? MissionGraph::c_LambicFinish : MissionGraph::c_TalkFinish);
                s_Talk.reset = TemplateMember(p_Ref, p_Placement.blueprint, s_Blueprint,
                    s_Lambic ? MissionGraph::c_LambicReset : MissionGraph::c_TalkReset);
                s_Talk.role = TemplateMember(p_Ref, p_Placement.blueprint, s_Blueprint,
                    s_Lambic ? MissionGraph::c_LambicRole : MissionGraph::c_TalkRole);
                s_SpeechObjects.insert(p_Ref.m_pObj);
                // Only direct state prerequisites are mandatory. Nested OR and
                // negated conditions must be evaluated by the mission itself.
                ForEachEntityInProperty(p_Ref, "m_aEnableConditions", [&](const ZEntityRef& p_Test) {
                    if (s_HasType(p_Test, s_StateProxy))
                        m_StoryTalks.back().requiredStates.push_back(ReadScriptEntity(p_Test, "m_rState"));
                    else if (s_Condition)
                        m_StoryTalks.back().conditions.push_back(p_Test.QueryInterface(s_Condition));
                });
            }
            if (!s_WatchedObjects.contains(p_Ref.m_pObj)) {
                const uint64_t s_Key = s_WatchSignal(p_Key, p_Ref, WorldScript::Source::StoryScene, "conversation scene");
                if (s_Activation)
                    m_StoryActivity.emplace(s_Key, StoryActivity { s_Activation, "m_bValue" });
            }
        }

        if (s_Blueprint == MissionGraph::c_OpportunityStep && p_Ref.GetProperty<bool>("CompletionPermanent").Get()) {
            const auto s_Completed = TemplateMember(p_Ref, p_Placement.blueprint, s_Blueprint, MissionGraph::c_OpportunityStepCompleted);
            if (s_Completed && !s_WatchedObjects.contains(s_Completed.m_pObj)) {
                const int s_Index = p_Placement.blueprint->GetSubEntityIndex(MissionGraph::c_OpportunityStepCompleted);
                const uint64_t s_Key = KeysFor(m_Conversations, p_Placement.blueprint).Hop(p_Key, p_Placement.blueprint->GetSubEntityId(s_Index));
                s_WatchSignal(s_Key, s_Completed, WorldScript::Source::ProgressFlag, "completed mission story step");
            }
        }

        if (s_Blueprint == MissionGraph::c_Opportunity) {
            const auto s_Tracked = TemplateMember(p_Ref, p_Placement.blueprint, s_Blueprint, MissionGraph::c_OpportunityTracked);
            const auto s_Hint = TemplateMember(p_Ref, p_Placement.blueprint, s_Blueprint, MissionGraph::c_OpportunityHintTracked);

            if (s_Tracked)
                m_MissionStories.push_back({ p_Key, p_Ref, s_Tracked, s_Hint });
            s_WatchState(p_Key, TemplateMember(p_Ref, p_Placement.blueprint, s_Blueprint, MissionGraph::c_OpportunityUnlocked),
                p_Ref, WorldScript::Source::StoryReveal);
        }

        if (s_Blueprint == MissionGraph::c_FocusedInteraction)
            s_WatchSignal(p_Key, p_Ref, WorldScript::Source::LocalPresentation, "local focused interaction");

        const bool s_StoryScene = s_Blueprint == MissionGraph::c_DramaSituation &&
            (s_StoryDrama || p_Ref.GetProperty<bool>("m_bTerminateOnDone").Get());
        if (s_StoryScene) {
            const auto s_Playing = TemplateMember(p_Ref, p_Placement.blueprint, s_Blueprint, MissionGraph::c_DramaPlaying);
            const auto s_Screenplay = TemplateMember(p_Ref, p_Placement.blueprint, s_Blueprint, MissionGraph::c_DramaScreenplay);
            if (s_Playing && s_Screenplay)
                m_StoryScenes.push_back({ s_Playing, s_Screenplay });

            if (!MissionGraph::TalkTo(p_Placement.parentBlueprint) && !s_WatchedObjects.contains(p_Ref.m_pObj)) {
                const uint64_t s_Key = s_WatchSignal(p_Key, p_Ref, WorldScript::Source::StoryScene, "story scene");
                if (s_Playing)
                    m_StoryActivity.emplace(s_Key, StoryActivity { s_Playing, "m_bIsCurrent" });
            }
        }

        if (MissionGraph::ScenePlayback(s_Blueprint) || s_IsNative(p_Ref, s_Drama) || s_IsNative(p_Ref, s_DramaProxy) ||
            s_IsNative(p_Ref, s_Speaker))
            s_SpeechObjects.insert(p_Ref.m_pObj);

        if (s_Blueprint == MissionGraph::c_IntelSpeech) {
            if (const auto s_Intel = TemplateMember(p_Ref, p_Placement.blueprint, s_Blueprint, MissionGraph::c_IntelSpeechEntity);
                s_Intel && !s_WatchedObjects.contains(s_Intel.m_pObj)) {
                WorldScript::Watched s_Watched { .object = s_Intel.m_pObj, .shared = true, .source = WorldScript::Source::Narrator };
                strncpy_s(s_Watched.name, "mission narration", _TRUNCATE);
                s_WatchEntity(s_Watched, p_Key, p_Ref);
                m_VoiceEmitters.emplace(s_Watched.key, VoiceEmitter { s_Intel, true });
                s_SpeechObjects.insert(p_Ref.m_pObj);
                s_SpeechObjects.insert(s_Intel.m_pObj);
            }
        }

        if (s_IsNative(p_Ref, s_Speaker) && !s_WatchedObjects.contains(p_Ref.m_pObj)) {
            const uint64_t s_Key = s_WatchSignal(p_Key, p_Ref, WorldScript::Source::Conversation, "dialogue line");
            m_VoiceEmitters.emplace(s_Key, VoiceEmitter { p_Ref, false, ReadVoiceHandle(p_Ref, m_VoiceHandleOffset) });
            s_SpeechObjects.insert(p_Ref.m_pObj);
        }

        if (const auto s_It = s_BySpawner.find(p_Ref.m_pObj); s_It != s_BySpawner.end()) {
            for (const auto& [s_ItemRef, s_OwnId] : s_It->second) {
                const auto* s_Item = s_ItemRef.QueryInterface<ZHM5Item>();
                const auto* s_Primary = SpawnerRepository(p_Ref);
                const auto s_Spawner = m_ItemSpawnerKeys.find(p_Ref.m_pObj);
                const bool s_Main = s_Primary && s_Spawner != m_ItemSpawnerKeys.end() && s_Item && s_Item->m_pItemConfigDescriptor &&
                    *s_Primary == s_Item->m_pItemConfigDescriptor->m_ItemID;
                const uint64_t s_Key = s_Main ? PlacedItemKey(s_Spawner->second) : Mix(p_Key, s_OwnId) | 1;
                m_ItemKeys.insert_or_assign(s_ItemRef.m_pObj, s_Key);
                m_SceneItemKeys.insert(s_Key);
            }
        }
        else if (s_ItemObjects.contains(p_Ref.m_pObj) && !m_ItemKeys.contains(p_Ref.m_pObj)) {
            const uint64_t s_Key = Mix(p_Key, 0x17E3) | 1;
            m_ItemKeys[p_Ref.m_pObj] = s_Key;
            m_SceneItemKeys.insert(s_Key);
        }
    });

    // A prefab that owns a hero or hero-camera playback also owns the interactions inside
    // it. Follow the instance's membership through nested templates and aspects.
    for (const void* s_SequenceObject : s_HeroSequences)
        if (const auto s_Owner = s_SequenceOwners.find(s_SequenceObject); s_Owner != s_SequenceOwners.end())
            s_PlaybackTemplates.emplace(s_Owner->second.first.m_pObj, s_Owner->second);

    std::unordered_map<const void*, std::unordered_set<ZEntityBlueprintFactoryBase*>> s_VisitedPlayback;
    const auto s_MarkPrivate = [&](const auto& p_Mark, const ZEntityRef& p_Root, ZEntityBlueprintFactoryBase* p_Factory, int p_Depth) -> void {
        if (!p_Root || p_Depth > 16 || !s_VisitedPlayback[p_Root.m_pObj].insert(p_Factory).second)
            return;
        s_PrivateObjects.insert(p_Root.m_pObj);
        if (s_Condition && s_HasType(p_Root, s_Volume))
            if (void* s_Volume = p_Root.QueryInterface(s_Condition))
                s_PrivatePredicates.insert(s_Volume);
        if (s_Actions.contains(p_Root.m_pObj))
            s_LocalActions.insert(p_Root.m_pObj);
        if (!p_Factory)
            return;
        for (int i = 0; i < p_Factory->GetSubEntitiesCount(); ++i)
            p_Mark(p_Mark, ZEntityRef(p_Factory->GetSubEntity(p_Root.m_pObj, i)), p_Factory->GetSubEntityBlueprint(i), p_Depth + 1);
    };

    for (const auto& [s_Object, s_Prefab] : s_PlaybackTemplates) {
        if (!s_SceneRoots.contains(s_Object))
            s_MarkPrivate(s_MarkPrivate, s_Prefab.first, s_Prefab.second, 0);
    }

    for (const auto& [s_Object, s_SequenceRef] : s_Sequences) {
        if (s_PrivateObjects.contains(s_Object))
            s_HeroSequences.insert(s_Object);
        if (s_HeroSequences.contains(s_Object))
            s_WatchSignal(s_SequenceRef.first, s_SequenceRef.second, WorldScript::Source::LocalPresentation, "hero or camera sequence");
    }
    for (const auto& [s_Key, s_DirectorRef] : s_Directors) {
        bool s_Local = s_PrivateObjects.contains(s_DirectorRef.m_pObj);
        ForEachEntityInProperty(s_DirectorRef, "m_aSequences", [&](const ZEntityRef& p_Sequence) {
            s_Local |= s_HeroSequences.contains(p_Sequence.m_pObj);
        });
        if (s_Local)
            s_WatchSignal(s_Key, s_DirectorRef, WorldScript::Source::LocalPresentation, "hero or camera sequence director");
    }

    const auto s_BindPresence = [&](void* p_Test, uint64_t p_Key, MissionPresence::Kind p_Kind) -> PresenceBinding* {
        if (s_PrivatePredicates.contains(p_Test) || !MissionPresence::Register(p_Test, p_Kind))
            return nullptr;
        auto& s_Binding = m_Presence[Mix(p_Key, 0xB001) | 1];
        s_Binding.condition = p_Test;
        s_Binding.kind = p_Kind;
        return &s_Binding;
    };

    // Stock interaction templates commonly forward Started/Completed from a nested subaction
    // without exposing that action's interface on the outer entity.
    const auto s_ActionForOutput = [&](const auto& p_Find, const ZEntityRef& p_Ref, ZEntityBlueprintFactoryBase* p_Factory,
        const std::string& p_Pin, int p_Depth) -> const void* {
        if (!p_Ref || p_Depth >= 8)
            return nullptr;
        if (s_Actions.contains(p_Ref.m_pObj))
            return p_Ref.m_pObj;
        if (auto* s_Action = s_ActionType ? static_cast<ZHM5Action*>(p_Ref.QueryInterface(s_ActionType)) : nullptr) {
            ZEntityRef s_Native;
            s_Action->GetID(s_Native);
            return s_Native.m_pObj;
        }
        const auto* s_Binding = s_WiringFor(p_Factory);
        if (!s_Binding)
            return nullptr;
        const auto& s_Template = s_Binding->data;
        for (const auto& s_Pin : s_Template->outputPinForwardings) {
            if (s_Pin.toID != s_Template->rootEntityIndex || s_Pin.fromID < 0 ||
                static_cast<size_t>(s_Pin.fromID) >= s_Template->subEntities.size() || s_Pin.toPinName != p_Pin)
                continue;
            const int s_Slot = s_Binding->slots[s_Pin.fromID];
            if (s_Slot < 0)
                continue;
            if (const void* s_Action = p_Find(p_Find, ZEntityRef(p_Factory->GetSubEntity(p_Ref.m_pObj, s_Slot)),
                p_Factory->GetSubEntityBlueprint(s_Slot), s_Pin.fromPinName, p_Depth + 1))
                return s_Action;
        }
        return nullptr;
    };

    MissionGraph::OutcomeGraph s_Outcomes;
    std::unordered_map<const void*, uint64_t> s_PromptKeys;
    for (const auto& s_Talk : m_StoryTalks)
        s_PromptKeys.emplace(s_Talk.root.m_pObj, s_Talk.request);
    std::unordered_set<const void*> s_FocusedValues;
    std::unordered_map<const void*, std::vector<GateWriter>> s_GateWriters;
    std::unordered_map<const void*, GateWriter> s_StateWriters;
    std::unordered_map<const void*, std::vector<uint32_t>> s_ActivationPins;
    using MissionGraph::Pin;
    using MissionGraph::Side;
    using WorldScript::PinId;
    const auto s_Pin = [](const ZEntityRef& p_Ref, const std::string& p_Name, Side p_Side) {
        return Pin { p_Ref.m_pObj, Hash::Crc32(p_Name.c_str(), p_Name.size()), p_Side };
    };

    for (const auto& s_Instance : s_Instances) {
        const auto& s_Template = *s_Instance.wiring->data;
        const auto& s_Slots = s_Instance.wiring->slots;
        const size_t s_Count = s_Template.subEntities.size();
        const auto s_Valid = [&](const MissionGraph::Wiring::Link& p_Link) {
            return p_Link.fromID >= 0 && p_Link.toID >= 0 &&
                static_cast<size_t>(p_Link.fromID) < s_Count && static_cast<size_t>(p_Link.toID) < s_Count &&
                s_Slots[p_Link.fromID] >= 0 && s_Slots[p_Link.toID] >= 0;
        };
        const auto s_Keys = KeysFor(m_Conversations, s_Instance.factory);
        const auto s_Key = [&](size_t p_Index) {
            return s_Keys.Hop(s_Instance.key, s_Template.subEntities[p_Index].entityId);
        };
        struct Node {
            ZEntityRef ref;
            MissionGraph::Effects effects;
            void* condition = nullptr;
            const void* action = nullptr;
            bool value = false;
            bool forwardsInput = false;
            bool setter = false;
        };
        std::vector<Node> s_Nodes(s_Count);
        std::vector<MissionGraph::Flow> s_Flow(s_Count);

        for (size_t i = 0; i < s_Count; ++i) {
            auto& s_Node = s_Nodes[i];
            if (s_Slots[i] < 0)
                continue;
            s_Node.ref = ZEntityRef(s_Instance.factory->GetSubEntity(s_Instance.ref.m_pObj, s_Slots[i]));
            if (!s_Node.ref)
                continue;
            auto* s_Blueprint = s_Instance.factory->GetSubEntityBlueprint(s_Slots[i]);
            if (const auto* s_Nested = s_WiringFor(s_Blueprint))
                s_Node.forwardsInput = !s_Nested->data->inputPinForwardings.empty();
            if (s_Condition)
                s_Node.condition = s_Node.ref.QueryInterface(s_Condition);
            // A partner standing in mud must not keep our shoe decals enabled indoors.
            if (s_Node.condition && s_Template.subEntities[i].footprint)
                s_PrivatePredicates.insert(s_Node.condition);
            const auto s_Direct = s_Values.find(s_Node.ref.m_pObj);
            s_Node.value = s_Direct != s_Values.end() && !s_Direct->second.stage;
            if (s_LocalPresentation.contains(s_Node.ref.m_pObj) || s_PrivateObjects.contains(s_Node.ref.m_pObj) ||
                s_LocalStoryActivations.contains(s_Node.ref.m_pObj)) {
                s_Flow[i] = MissionGraph::Flow::LocalPresentation;
                continue;
            }
            // Resolve references once, before classifying relay and private paths.
            // Setter wrappers may expose the properties without the native interface.
            const auto* s_Type = s_Node.ref->GetType();
            const auto s_Add = [&](ZEntityRef p_Target, bool p_Stage) {
                if (p_Stage)
                    if (const auto s_Member = s_StateMembers.find(p_Target.m_pObj); s_Member != s_StateMembers.end())
                        p_Target = s_Member->second;
                const auto s_It = s_Values.find(p_Target.m_pObj);
                const bool s_Public = s_It != s_Values.end() && s_It->second.stage == p_Stage &&
                    !s_PrivateObjects.contains(p_Target.m_pObj) && !s_LocalStoryActivations.contains(p_Target.m_pObj);
                s_Node.effects.Add(s_Public ? p_Target.m_pObj : nullptr, p_Stage);
            };
            if (s_Direct != s_Values.end())
                s_Add(s_Node.ref, s_Direct->second.stage);
            else if (s_HasType(s_Node.ref, s_ValueSet) ||
                (s_Type && (s_Type->FindProperty(PinId("m_rValueEntity")) || s_Type->FindProperty(PinId("m_aValueEntities"))) &&
                    (HasMissionInput(s_Node.ref, PinId("SetTrue")) || HasMissionInput(s_Node.ref, PinId("SetFalse")) ||
                     HasMissionInput(s_Node.ref, PinId("SetValue"))))) {
                s_Node.setter = true;
                if (const auto s_Target = ReadScriptEntity(s_Node.ref, "m_rValueEntity"))
                    s_Add(s_Target, false);
                ForEachEntityInProperty(s_Node.ref, "m_aValueEntities", [&](const ZEntityRef& p_Target) {
                    s_Add(p_Target, false);
                });
            }
            else if (s_StateMembers.contains(s_Node.ref.m_pObj))
                s_Add(s_Node.ref, true);
            else {
                const auto s_Proxy = s_IsNative(s_Node.ref, s_StateProxy) ||
                    (s_Type && s_Type->FindProperty(PinId("m_rState")) && HasMissionInput(s_Node.ref, PinId("SetTrue"))) ?
                    s_Node.ref : TemplateMember(s_Node.ref, s_Blueprint, MissionGraph::c_StateSetTemplate, MissionGraph::c_StateSetProxy);
                if (s_Proxy) {
                    s_Add(ReadScriptEntity(s_Proxy, "m_rState"), true);
                    if (const auto* s_Target = s_Node.effects.SingleState(); s_Target &&
                        s_IsNative(s_Proxy, s_StateProxy) && !s_PrivateObjects.contains(s_Proxy.m_pObj) &&
                        HasMissionInput(s_Proxy, PinId("SetTrue")))
                        s_StateWriters.try_emplace(s_Target, GateWriter { s_Proxy, PinId("SetTrue") });
                }
            }
            if (!s_Node.effects.targets.empty() || s_Volumes.contains(s_Node.condition))
                s_Flow[i] = MissionGraph::Flow::Predicate;
            if (s_StorySignals.contains(s_Node.ref.m_pObj))
                s_Flow[i] = MissionGraph::Flow::Action;
            if (auto* s_Action = s_ActionType ? static_cast<ZHM5Action*>(s_Node.ref.QueryInterface(s_ActionType)) : nullptr) {
                ZEntityRef s_Native;
                s_Action->GetID(s_Native);
                s_Node.action = s_Native.m_pObj;
                s_Flow[i] = MissionGraph::Flow::Action;
            }
        }
        const auto s_NoteWriter = [&](Node& p_Node, const std::string& p_PinName) {
            const uint32_t s_Pin = p_PinName == "SetTrue" ? PinId("SetTrue") : p_PinName == "SetFalse" ? PinId("SetFalse") :
                p_PinName == "SetValue" ? PinId("SetValue") : 0;
            if (!s_Pin || !HasMissionInput(p_Node.ref, s_Pin))
                return;
            const auto* s_Target = p_Node.effects.SingleWriter();
            if (!s_Target)
                return;
            auto& s_Writers = s_GateWriters[s_Target];
            if (s_Writers.size() >= 8 || std::ranges::any_of(s_Writers, [&](const GateWriter& p_Writer) {
                    return p_Writer.entity.m_pObj == p_Node.ref.m_pObj && p_Writer.pin == s_Pin;
                }))
                return;
            s_Writers.push_back({ p_Node.ref, s_Pin });
        };
        const auto s_NoteActivation = [&](const Node& p_Node, const std::string& p_PinName) {
            // Keep the exposed input on a forwarding wrapper too: the native
            // prompt may signal the wrapper while the child receives the
            // forwarded SetTrue/SetValue.
            if (!s_LocalStoryActivations.contains(p_Node.ref.m_pObj) ||
                (p_PinName != "SetTrue" && p_PinName != "SetValue" && p_PinName != "SetCurrent" &&
                    p_PinName != "Activate" && p_PinName != "Trigger" && p_PinName != "Start"))
                return;
            const uint32_t s_Pin = Hash::Crc32(p_PinName.c_str(), p_PinName.size());
            auto& s_Pins = s_ActivationPins[p_Node.ref.m_pObj];
            if (std::ranges::find(s_Pins, s_Pin) == s_Pins.end() && s_Pins.size() < 8)
                s_Pins.push_back(s_Pin);
        };
        // A setter's exposed input pins are authoritative even when no wiring
        // link was recovered; add them so both polarities are writable.
        for (auto& s_Node : s_Nodes) {
            if (!s_Node.setter || !s_Node.effects.SingleWriter())
                continue;
            for (const char* s_PinName : { "SetTrue", "SetFalse", "SetValue" })
                if (HasMissionInput(s_Node.ref, PinId(s_PinName)))
                    s_NoteWriter(s_Node, s_PinName);
        }
        for (const auto& s_Link : s_Template.inputPinForwardings)
            if (s_Valid(s_Link)) {
                s_Nodes[s_Link.fromID].forwardsInput = true;
                s_NoteWriter(s_Nodes[s_Link.fromID], s_Link.fromPinName);
                s_NoteWriter(s_Nodes[s_Link.toID], s_Link.toPinName);
                s_NoteActivation(s_Nodes[s_Link.fromID], s_Link.fromPinName);
                s_NoteActivation(s_Nodes[s_Link.toID], s_Link.toPinName);
            }

        std::vector<MissionGraph::Connection> s_Links;
        std::unordered_map<uint64_t, uint8_t> s_FocusedFlags;
        std::vector<bool> s_Resets(s_Count);
        for (const auto& s_Link : s_Template.pinConnections) {
            if (!s_Valid(s_Link))
                continue;
            const size_t s_From = s_Link.fromID, s_To = s_Link.toID;
            s_NoteWriter(s_Nodes[s_To], s_Link.toPinName);
            s_NoteActivation(s_Nodes[s_To], s_Link.toPinName);
            if (s_Flow[s_From] != MissionGraph::Flow::LocalPresentation && !s_Nodes[s_From].action) {
                s_Nodes[s_From].action = s_ActionForOutput(s_ActionForOutput, s_Nodes[s_From].ref,
                    s_Instance.factory->GetSubEntityBlueprint(s_Slots[s_Link.fromID]), s_Link.fromPinName, 0);
                if (s_Nodes[s_From].action)
                    s_Flow[s_From] = MissionGraph::Flow::Action;
            }
            if ((s_Link.toPinName == "In" || s_Link.toPinName == "Poll" || s_Link.toPinName == "Get" ||
                s_Link.toPinName == "ForceUpdateValue" || (s_Link.toPinName == "Start" && s_HasType(s_Nodes[s_To].ref, s_Timer))) &&
                s_Flow[s_To] == MissionGraph::Flow::Other)
                s_Flow[s_To] = MissionGraph::Flow::Relay;
            const bool s_StoryRequest = s_LocalStoryActivations.contains(s_Nodes[s_To].ref.m_pObj) &&
                (s_Link.toPinName == "SetTrue" || s_Link.toPinName == "SetValue");
            if (s_Flow[s_To] != MissionGraph::Flow::LocalPresentation || s_StoryRequest ||
                WorldScript::LocalPresentationInput(Hash::Crc32(s_Link.toPinName.c_str(), s_Link.toPinName.size())))
                s_Links.push_back({ s_From, s_To });

            if (s_Link.toPinName == "SetFalse" || s_Link.toPinName == "SetValue" || s_Link.toPinName == "Toggle")
                s_Resets[s_To] = true;
            if (s_Flow[s_From] != MissionGraph::Flow::LocalPresentation || !s_Nodes[s_To].value)
                continue;
            const uint64_t s_Pair = (static_cast<uint64_t>(s_From) << 32) | s_To;
            if (s_Link.fromPinName == "OnEntered" && s_Link.toPinName == "SetTrue")
                s_FocusedFlags[s_Pair] |= 1;
            else if (s_Link.fromPinName == "OnLeft" && s_Link.toPinName == "SetFalse")
                s_FocusedFlags[s_Pair] |= 2;
        }

        const auto s_Private = MissionGraph::LocalSources(s_Flow, s_Links);
        for (size_t i = 0; i < s_Count; ++i) {
            if (!s_Private[i])
                continue;
            if (s_Nodes[i].condition)
                s_PrivatePredicates.insert(s_Nodes[i].condition);
            if (s_StorySignals.contains(s_Nodes[i].ref.m_pObj))
                s_LocalActions.insert(s_Nodes[i].ref.m_pObj);
        }
        for (const auto& s_Link : s_Template.pinConnections)
            if (s_Valid(s_Link) && s_Private[s_Link.fromID] && s_Flow[s_Link.fromID] == MissionGraph::Flow::Action)
                if (const void* s_Action = s_ActionForOutput(s_ActionForOutput, s_Nodes[s_Link.fromID].ref,
                    s_Instance.factory->GetSubEntityBlueprint(s_Slots[s_Link.fromID]), s_Link.fromPinName, 0))
                    s_LocalActions.insert(s_Action);

        const bool s_Playback = MissionGraph::ScenePlayback(s_Instance.factory->m_ridResource.GetID());
        const auto s_Completion = [&](const Pin& p_Pin) {
            return (s_SpeechObjects.contains(p_Pin.entity) && WorldScript::SceneCompleted(p_Pin.id)) ||
                (s_Actions.contains(p_Pin.entity) && WorldScript::ActionCompleted(p_Pin.id)) ||
                (s_Sequences.contains(p_Pin.entity) && p_Pin.id == PinId("Stopped"));
        };
        const MissionGraph::Effects s_NoEffects;
        const auto s_Wire = [&](const MissionGraph::Wiring::Link& p_Link, Side p_FromSide, Side p_ToSide) {
            if (!s_Valid(p_Link))
                return;
            const auto& s_Source = s_Nodes[p_Link.fromID];
            const auto& s_Target = s_Nodes[p_Link.toID];
            if (!s_Source.ref || !s_Target.ref)
                return;
            const auto s_From = s_Pin(s_Source.ref, p_Link.fromPinName, p_FromSide);
            const auto s_To = s_Pin(s_Target.ref, p_Link.toPinName, p_ToSide);
            const bool s_Done = p_FromSide == Side::Output && s_Completion(s_From);
            const bool s_Allowed = MissionGraph::FollowsOutcome(s_Flow[p_Link.fromID], s_Flow[p_Link.toID],
                s_Private[p_Link.fromID], s_Private[p_Link.toID], s_Done);
            if (p_FromSide == Side::Output && p_ToSide == Side::Input) {
                if (const auto s_Prompt = s_PromptKeys.find(s_From.entity); s_Prompt != s_PromptKeys.end())
                    CoopLog::Fmt(coop::LogLevel::Debug, "script",
                        "talk edge %016llx output=%s input=%s targets=%zu stage=%d allowed=%d",
                        s_Prompt->second, p_Link.fromPinName.c_str(), p_Link.toPinName.c_str(),
                        s_Target.effects.targets.size(), int(s_Target.effects.stage), int(s_Allowed));
                if (s_Target.effects.targets.empty() && !s_Target.forwardsInput && s_Flow[p_Link.toID] != MissionGraph::Flow::Relay)
                    return;
            }
            if (!s_Allowed)
                return;
            using MissionGraph::Relay;
            const auto s_Relay = s_IsNative(s_Source.ref, s_Fork) ? Relay::Fork :
                s_IsNative(s_Source.ref, s_Poll) ? Relay::Poll :
                s_IsNative(s_Source.ref, s_StateProxy) ? Relay::StateProxy : Relay::None;
            s_Outcomes.Wire(s_From, s_To, s_Playback ? s_NoEffects : s_Target.effects,
                s_Relay, p_Link.fromPinName.starts_with("Out"), s_Done);
        };
        for (const auto& s_Link : s_Template.pinConnections)
            s_Wire(s_Link, Side::Output, Side::Input);
        for (const auto& s_Link : s_Template.inputPinForwardings)
            s_Wire(s_Link, Side::Input, Side::Input);
        for (const auto& s_Link : s_Template.outputPinForwardings)
            s_Wire(s_Link, Side::Output, Side::Output);

        std::unordered_set<size_t> s_Focused;
        for (const auto& [s_Pair, s_Edges] : s_FocusedFlags) {
            const size_t s_Node = static_cast<uint32_t>(s_Pair);
            if (s_Edges == 3 && !s_Private[s_Node] &&
                s_BindPresence(s_Nodes[s_Node].condition, s_Key(s_Node), MissionPresence::Kind::Value)) {
                s_Focused.insert(s_Node);
                s_FocusedValues.insert(s_Nodes[s_Node].ref.m_pObj);
                MissionPresence::RegisterOutput(s_Nodes[s_Node].ref.m_pObj, s_Nodes[s_Node].condition);
            }
        }

        for (const auto& s_Link : s_Template.pinConnections) {
            if (!s_Valid(s_Link))
                continue;
            const bool s_Enter = s_Link.fromPinName == "OnTrue";
            if (!s_Enter && s_Link.fromPinName != "OnFalse")
                continue;

            const size_t s_From = s_Link.fromID, s_To = s_Link.toID;
            const auto& s_Source = s_Nodes[s_From];
            const auto& s_Target = s_Nodes[s_To];
            if (!s_Source.condition || !s_Target.ref || s_Private[s_To] || s_LocalPresentation.contains(s_Target.ref.m_pObj))
                continue;

            const auto s_Zone = s_Volumes.find(s_Source.condition);
            const bool s_Focus = s_Focused.contains(s_From);
            const bool s_Set = s_Target.value && (s_Link.toPinName == "SetTrue" || s_Link.toPinName == "SetFalse");
            const bool s_Read = s_Focus && s_Link.toPinName == "Poll" && s_HasType(s_Target.ref, s_Poll);
            if ((!s_Focus && s_Zone == s_Volumes.end()) || (!s_Set && !s_Read))
                continue;

            const uint64_t s_SourceKey = s_Focus ? s_Key(s_From) : s_Zone->second;
            if (auto* s_Binding = s_BindPresence(s_Source.condition, s_SourceKey, s_Focus ? MissionPresence::Kind::Value : MissionPresence::Kind::Volume)) {
                MissionPresence::RegisterOutput(s_Source.ref.m_pObj, s_Source.condition);
                const auto s_PinId = Hash::Crc32(s_Link.toPinName.c_str(), s_Link.toPinName.size());
                s_Binding->inputs.push_back({ s_Target.ref, s_PinId, s_Enter, StoryAuthority::WriterValue(s_PinId, PinId("SetTrue")) });

                // A latched flag records a completed step for late joiners even after everyone leaves.
                if (s_Enter && s_Link.toPinName == "SetTrue" && !s_Resets[s_To] &&
                    !m_ScriptRefs.contains(SceneKeys::WatchKey(s_Key(s_To))))
                    s_WatchSignal(s_Key(s_To), s_Target.ref, WorldScript::Source::ProgressFlag, "presence milestone");
            }
        }
    }

    constexpr uint32_t c_ActivationPins[] { PinId("SetTrue"), PinId("SetValue"), PinId("SetCurrent"), PinId("Activate"),
        PinId("Trigger"), PinId("Start") };
    for (auto& s_Talk : m_StoryTalks) {
        for (auto& s_State : s_Talk.requiredStates) {
            if (!s_State)
                continue;
            const auto s_Member = s_StateMembers.find(s_State.m_pObj);
            if (s_Member != s_StateMembers.end()) {
                s_State = s_Member->second;
                continue;
            }
            if (!ReadScriptBool(s_State, "m_bIsCurrent").has_value())
                if (const auto s_Native = TemplateMember(s_State, s_State.GetBlueprintFactory(), MissionGraph::c_StateTemplate,
                        MissionGraph::c_StateEntity))
                    s_State = s_Native;
        }
    }
    for (auto& s_Talk : m_StoryTalks) {
        uint32_t s_Chosen = 0;
        const auto s_Pins = s_ActivationPins.find(s_Talk.activated.m_pObj);
        if (s_Pins != s_ActivationPins.end())
            for (const uint32_t s_Preferred : c_ActivationPins)
                if (std::ranges::find(s_Pins->second, s_Preferred) != s_Pins->second.end()) {
                    s_Chosen = s_Preferred;
                    break;
                }
        if (!s_Chosen)
            for (const uint32_t s_Preferred : c_ActivationPins)
                if (HasMissionInput(s_Talk.activated, s_Preferred)) {
                    s_Chosen = s_Preferred;
                    break;
                }
        s_Talk.activationPin = s_Chosen ? s_Chosen : PinId("SetTrue");
    }

    // Prompt and story prerequisites describe the state the native game consumes.
    // Following their references also covers writers dispatched inside templates or
    // other scripts with no exposed completion output in this blueprint.
    auto s_CompletionScan = s_Outcomes.CompletionOutputs();
    auto s_Shared = s_CompletionScan.values;
    const size_t s_OutcomeValues = s_Shared.size();
    CoopLog::Fmt(coop::LogLevel::Info, "script",
        "wiring: %zu factories (%zu without live blueprint), %zu instances, %zu mismatches, %zu outcome targets",
        s_Wired, s_Recovered, s_Instances.size(), s_Mismatch, s_OutcomeValues);
    std::unordered_set<const void*> s_CheckedPresence, s_CheckedGates;
    std::unordered_set<void*> s_DelayedInputs;
    std::unordered_set<void*> s_DirectVolumes;
    std::vector<std::pair<ZEntityRef, bool>> s_PendingConditions;
    StoryAuthority::Dependencies s_Dependencies;
    for (const auto& [s_Consumer, s_ConditionRef, s_SharePresence] : s_StoryConditions)
        if (!s_PrivateObjects.contains(s_Consumer.m_pObj)) {
            s_Dependencies.Link(s_Consumer.m_pObj, s_ConditionRef.m_pObj);
            s_PendingConditions.emplace_back(s_ConditionRef, s_SharePresence);
        }
    const auto s_VolumeInput = [&](const ZEntityRef& p_Test) -> void* {
        if (s_HasType(p_Test, s_DelayedValue)) {
            const auto s_Input = ReadScriptEntity(p_Test, "m_rValueEntity");
            if (s_HasType(s_Input, s_Volume))
                return s_Input.QueryInterface(s_Condition);
        }
        return s_HasType(p_Test, s_Volume) ? p_Test.QueryInterface(s_Condition) : nullptr;
    };
    // Both proxy conditions and controllers can reference the public wrapper
    // or the native state. Watch the same OnCurrent source in either case.
    const auto s_NativeState = [&](const ZEntityRef& p_State) {
        const auto s_Member = s_StateMembers.find(p_State.m_pObj);
        return s_Member == s_StateMembers.end() ? p_State : s_Member->second;
    };
    std::unordered_set<const void*> s_GateStates, s_GateValues;
    std::unordered_map<const void*, uintptr_t> s_ControllerOf;
    while (!s_PendingConditions.empty()) {
        const auto [s_Ref, s_SharePresence] = s_PendingConditions.back();
        s_PendingConditions.pop_back();
        if (!s_Ref || s_PrivateObjects.contains(s_Ref.m_pObj))
            continue;
        // A value can feed both a presence test and a mission condition. Visit
        // each mode once, independently of blueprint traversal order.
        if (!(s_SharePresence ? s_CheckedPresence : s_CheckedGates).insert(s_Ref.m_pObj).second)
            continue;
        const auto s_Native = s_NativeState(s_Ref);
        s_Dependencies.Link(s_Ref.m_pObj, s_Native.m_pObj);
        if (const auto s_ValueIt = s_Values.find(s_Native.m_pObj); s_ValueIt != s_Values.end()) {
            if (s_ValueIt->second.stage && !s_PrivateObjects.contains(s_Native.m_pObj))
                s_GateStates.insert(s_Native.m_pObj);
            else if (!s_ValueIt->second.stage) {
                s_Shared.insert(s_Native.m_pObj);
                if (!s_SharePresence)
                    s_GateValues.insert(s_Native.m_pObj);
            }
            continue;
        }
        void* s_Test = s_SharePresence && s_Condition ? s_Ref.QueryInterface(s_Condition) : nullptr;
        if (const auto s_Key = s_ConditionKeys.find(s_Ref.m_pObj); s_Test && s_Key != s_ConditionKeys.end()) {
            if (s_HasType(s_Ref, s_StoryGate)) {
                ZEntityRef s_Input;
                size_t s_Inputs = 0;
                ForEachEntityInProperty(s_Ref, "m_aValues", [&](const ZEntityRef& p_Input) {
                    s_Input = p_Input;
                    ++s_Inputs;
                });
                // A wrapper can cache its child. Share its evaluated result when it
                // represents one hero condition, preserving any other authored gates.
                if (s_Inputs == 1) {
                    void* s_Zone = s_VolumeInput(s_Input);
                    if ((s_HasType(s_Input, s_HeroKeyword) || (s_Zone && !s_PrivatePredicates.contains(s_Zone))) &&
                        s_BindPresence(s_Test, s_Key->second, MissionPresence::Kind::StoryGate)) {
                        if (s_Zone)
                            s_DelayedInputs.insert(s_Zone);
                        continue;
                    }
                }
            }
            else if (s_HasType(s_Ref, s_HeroKeyword))
                s_BindPresence(s_Test, s_Key->second, MissionPresence::Kind::HeroKeyword);
            else if (auto* s_Zone = s_VolumeInput(s_Ref); s_Zone && !s_PrivatePredicates.contains(s_Zone)) {
                if (s_BindPresence(s_Test, s_Key->second, MissionPresence::Kind::DelayedVolume)) {
                    // This predicate already includes the scene's dwell time. Keep its input
                    // local so the resulting true value cannot echo back as another arrival.
                    s_DelayedInputs.insert(s_Zone);
                    continue;
                }
            }
        }
        if (s_Volumes.contains(s_Test))
            s_DirectVolumes.insert(s_Test);
        const auto s_Visit = [&](const ZEntityRef& p_Condition) {
            s_Dependencies.Link(s_Ref.m_pObj, p_Condition.m_pObj);
            s_PendingConditions.emplace_back(p_Condition, s_SharePresence);
        };
        ForEachEntityInProperty(s_Ref, "m_aValues", s_Visit);
        if (const auto s_ValueRef = ReadScriptEntity(s_Ref, "m_rValueEntity"))
            s_Visit(s_ValueRef);
        if (const auto s_Inner = ReadScriptEntity(s_Ref, "m_rCondition")) {
            s_Dependencies.Link(s_Ref.m_pObj, s_Inner.m_pObj);
            s_PendingConditions.emplace_back(s_Inner, false);
        }
        if (const auto s_StateRef = ReadScriptEntity(s_Ref, "m_rState"))
            s_Visit(s_StateRef);
    }

    // Include the other destinations of controllers behind native mission gates.
    // A transition away from an enabled state need not itself feed a condition.
    std::vector<const void*> s_Members;
    // Resolve each prompt independently through forwards, forks and predicates.
    // Keep alternative destinations until the host observes which branch ran.
    for (auto& s_Talk : m_StoryTalks) {
        auto s_Effects = s_Outcomes.PromptValues(s_Talk.root.m_pObj, s_CompletionScan);
        for (const auto* s_Object : s_Effects) {
            const auto s_It = s_Values.find(s_Object);
            if (s_It == s_Values.end() || s_PrivateObjects.contains(s_Object))
                continue;
            if (s_It->second.stage) {
                s_GateStates.insert(s_Object);
                s_Talk.destinations.push_back(s_It->second.ref);
            }
            else {
                s_GateValues.insert(s_Object);
                s_CompletionScan.values.insert(s_Object);
                s_Shared.insert(s_Object);
                s_Talk.values.push_back(s_It->second.ref);
            }
        }
    }
    const size_t s_DirectStates = s_GateStates.size();
    for (const auto& s_ControllerRef : s_Controllers) {
        if (s_PrivateObjects.contains(s_ControllerRef.m_pObj))
            continue;
        s_Members.clear();
        ForEachEntityInProperty(s_ControllerRef, "m_States", [&](const ZEntityRef& p_State) {
            if (!p_State)
                return;
            const auto s_StateRef = s_NativeState(p_State);
            const auto s_ValueIt = s_Values.find(s_StateRef.m_pObj);
            if (s_ValueIt != s_Values.end() && s_ValueIt->second.stage && !s_PrivateObjects.contains(s_StateRef.m_pObj))
                s_Members.push_back(s_StateRef.m_pObj);
        });
        MissionGraph::IncludeControllerStates(s_GateStates, s_Members);
        for (const auto* s_Member : s_Members)
            if (s_GateStates.contains(s_Member))
                s_ControllerOf.emplace(s_Member, reinterpret_cast<uintptr_t>(s_ControllerRef.m_pObj));
    }
    s_Shared.insert(s_GateStates.begin(), s_GateStates.end());

    s_PolledVolumes.insert(s_DirectVolumes.begin(), s_DirectVolumes.end());
    for (void* s_Test : s_PolledVolumes)
        if (const auto s_Zone = s_Volumes.find(s_Test); s_Zone != s_Volumes.end() && !s_DelayedInputs.contains(s_Test))
            s_BindPresence(s_Test, s_Zone->second, MissionPresence::Kind::Volume);

    size_t s_BoundTalks = 0;
    for (const auto& s_Gate : s_TalkGates) {
        if (auto* s_Binding = s_BindPresence(s_Gate.condition, s_Gate.key, MissionPresence::Kind::Value)) {
            s_Binding->talk = s_Gate.talk;
            ++s_BoundTalks;
        }
    }
    CoopLog::Fmt(coop::LogLevel::Info, "script", "talk prompt gates: %zu of %zu, %zu state controllers, %zu gate states and %zu additional destinations",
        s_BoundTalks, m_StoryTalks.size(), s_Controllers.size(), s_DirectStates, s_GateStates.size() - s_DirectStates);

    size_t s_SharedValues = 0;
    for (const auto* s_Object : s_Shared) {
        const auto s_Value = s_Values.find(s_Object);
        if (s_Value == s_Values.end() || s_FocusedValues.contains(s_Object) || s_WatchedObjects.contains(s_Object))
            continue;
        const auto& [s_Key, s_Ref, s_Stage] = s_Value->second;
        s_WatchState(s_Key, s_Ref, s_Ref, s_Stage ? WorldScript::Source::StoryState : WorldScript::Source::MissionValue);
        ++s_SharedValues;
    }

    std::erase_if(m_Presence, [&](const auto& p_Binding) { return s_PrivatePredicates.contains(p_Binding.second.condition); });

    if (s_BulldogScene || m_Footprints.shoeFlag) {
        // Validate the native getter without publishing the volume to the peer.
        if (!MissionPresence::Register(m_Footprints.ground, MissionPresence::Kind::Volume))
            m_Footprints.ground = nullptr;
        const bool s_Found = m_Footprints.shoeFlag && m_Footprints.ground && m_Footprints.movingSteps;
        CoopLog::Fmt(s_Found ? coop::LogLevel::Info : coop::LogLevel::Warn, "footprints",
            "Dartmoor: ground=%d shoe flag=%d moving steps=%d", !!m_Footprints.ground, !!m_Footprints.shoeFlag, !!m_Footprints.movingSteps);
    }

    for (auto& [s_Key, s_Door] : m_Doors)
        s_Door.known = ReadDoorOpen(s_Door.ref, s_Door.open);

    // Doors have their own sync. A private action's authored playback runs only on its own player.
    for (auto& s_Watched : s_Watch) {
        if (s_LocalActions.contains(s_Watched.object) ||
            (s_StorySignals.contains(s_Watched.object) && s_PrivateObjects.contains(s_Watched.object)))
            s_Watched.shared = false;
        for (const auto& [s_Key, s_Door] : m_Doors)
            if (s_Door.ref.m_pObj == s_Watched.object)
                s_Watched.shared = false;
    }

    {
        size_t s_SharedWatches = 0;

        for (const auto& s_Watched : s_Watch)
            s_SharedWatches += s_Watched.shared ? 1 : 0;

        if (m_Trace)
            m_Trace("script: " + std::to_string(s_Watch.size()) + " interactions and mission entities found in the scene, " +
                std::to_string(s_SharedWatches) + " of a kind that is shared with the partner");
        if (m_Trace)
            m_Trace("script: " + std::to_string(m_Presence.size()) + " shared presence predicates, " +
                std::to_string(s_SharedValues) + " mission values (" + std::to_string(s_OutcomeValues) + " outcome targets, " +
                std::to_string(s_StoryConditions.size()) + " story or prompt gates), " +
                std::to_string(s_LocalActions.size()) + " local presentation actions, " +
                std::to_string(m_BodyContainers.size()) + " native body containers");
    }

    m_ValueWriters = s_GateWriters;
    for (auto& [s_PresenceKey, s_Binding] : m_Presence) {
        for (auto& s_Input : s_Binding.inputs) {
            if (HasMissionInput(s_Input.target, s_Input.pin))
                continue;
            const auto s_Writers = s_GateWriters.find(s_Input.target.m_pObj);
            if (s_Writers == s_GateWriters.end())
                continue;
            for (const auto& s_Writer : s_Writers->second) {
                const bool s_PinMatches = s_Writer.pin == s_Input.pin ||
                    (s_Writer.pin == PinId("SetValue") && (s_Input.pin == PinId("SetTrue") || s_Input.pin == PinId("SetFalse")));
                if (s_PinMatches && HasMissionInput(s_Writer.entity, s_Writer.pin)) {
                    s_Input.target = s_Writer.entity;
                    s_Input.pin = s_Writer.pin;
                    break;
                }
            }
        }
    }

    // Resolve only public, watched mission conditions. Camera, disguise, distance
    // and ordinary interactive objects retain their native per-player behaviour.
    for (const auto& s_Watched : s_Watch) {
        if (!s_Watched.shared)
            continue;
        const auto s_ControllerIt = s_ControllerOf.find(s_Watched.object);
        const bool s_StateGate = s_Watched.source == WorldScript::Source::StoryState && s_ControllerIt != s_ControllerOf.end();
        const bool s_ValueGate = s_Watched.source == WorldScript::Source::MissionValue && s_GateValues.contains(s_Watched.object);
        if (s_StateGate || s_ValueGate) {
            StoryGate s_Gate { m_ScriptRefs.at(s_Watched.key), s_StateGate ? s_ControllerIt->second : 0, {} };
            if (s_StateGate)
                if (const auto s_It = s_StateWriters.find(s_Watched.object); s_It != s_StateWriters.end())
                    s_Gate.writers.push_back(s_It->second);
            if (s_ValueGate) {
                s_Gate.plainBool = s_IsNative(s_Gate.value, s_PlainBool) && !s_PrivateObjects.contains(s_Watched.object);
                s_Gate.outcome = s_CompletionScan.values.contains(s_Watched.object);
                if (const auto s_Writers = s_GateWriters.find(s_Watched.object); s_Writers != s_GateWriters.end())
                    s_Gate.writers = s_Writers->second;
            }
            m_StoryGates.emplace(s_Watched.key, std::move(s_Gate));
        }
    }
    size_t s_ValueGates = 0, s_WritableValueGates = 0;
    for (const auto& [s_Key, s_Gate] : m_StoryGates) {
        if (s_Gate.controller)
            continue;
        ++s_ValueGates;
        s_WritableValueGates += s_Gate.writers.empty() ? 0 : 1;
    }
    CoopLog::Fmt(coop::LogLevel::Info, "script", "host mission gates: %zu (%zu value gates, %zu with writable inputs)",
        m_StoryGates.size(), s_ValueGates, s_WritableValueGates);
    WorldScript::SetWatched(std::move(s_Watch));
    for (auto& s_Talk : m_StoryTalks) {
        WorldScript::BindTalkPress(s_Talk.button.m_pObj, s_Talk.activated.m_pObj);
        WorldScript::BindTalkReset(s_Talk.root.m_pObj, s_Talk.reset.m_pObj, s_Talk.request);
        s_Dependencies.Protect(s_Talk.root.m_pObj, s_ControllerOf, s_Talk.protection);
        const auto s_Protect = [&](const ZEntityRef& p_Value) {
            const auto s_Controller = s_ControllerOf.find(p_Value.m_pObj);
            s_Talk.protection.Include(p_Value.m_pObj, s_Controller == s_ControllerOf.end() ? 0 : s_Controller->second);
        };
        for (const auto& s_State : s_Talk.requiredStates)
            s_Protect(s_State);
        for (const auto& s_State : s_Talk.destinations)
            s_Protect(s_State);
        for (const auto& s_Value : s_Talk.values)
            s_Protect(s_Value);
        CoopLog::Fmt(coop::LogLevel::Debug, "script",
            "talk wiring %016llx button=%d finish=%d states=%zu values=%zu", s_Talk.request,
            int(!!s_Talk.button), int(!!s_Talk.finish), s_Talk.destinations.size(), s_Talk.values.size());
    }
    m_DoorsFound = m_ItemKeysReady = true;

    QueryPerformanceCounter(&s_End);
    QueryPerformanceFrequency(&s_Freq);

    if (s_DialogueLines) {
        const auto [s_Loads, s_Conversations] = m_Conversations.Counts();
        CoopLog::Fmt(coop::LogLevel::Info, "keys",
            "dialogue placements keyed by name: %zu of %zu, %zu blueprint loads, %zu conversation resources",
            s_NamedLines, s_DialogueLines, s_Loads, s_Conversations);
    }

    if (m_Trace)
        m_Trace("doors: " + std::to_string(m_Doors.size()) + " found, and " + std::to_string(m_ItemKeys.size()) + " of " +
            std::to_string(s_ItemObjects.size()) + " items placed in the scene, in " +
            std::to_string(static_cast<int>((s_End.QuadPart - s_Start.QuadPart) * 1000 / s_Freq.QuadPart)) + " ms");
}

void SdkWorld::CollectDoorChanges(std::vector<coop::ItemChange>& p_Out) {
    // Found once per mission, a few seconds in (2 million entities to look through in Paris).
    if (!m_DoorsFound) {
        if (m_DoorsSearchAt == 0.0)
            m_DoorsSearchAt = m_Now + 5.0;

        if (m_Now < m_DoorsSearchAt)
            return;

        FindDoors();
    }

    coop::Transform s_Local;

    if (m_Doors.empty() || !GetLocalAvatar(s_Local))
        return;

    for (auto& [s_Key, s_Door] : m_Doors) {
        const auto* s_Spatial = s_Door.ref.QueryInterface<ZSpatialEntity>();

        if (!s_Spatial)
            continue;

        const SMatrix s_M = s_Spatial->GetObjectToWorldMatrix();
        const coop::Vec3 s_Pos { s_M.Trans.x, s_M.Trans.y, s_M.Trans.z };
        const float s_Distance = coop::Distance(s_Pos, s_Local.pos);

        if (s_Distance > 6.f)
            continue;

        bool s_Open = false;

        if (!ReadDoorOpen(s_Door.ref, s_Open))
            continue;

        // Only doors our 47 is right at: the ones it opened or closed. (NPCs open doors in both
        // games on their own.)
        if (s_Door.known && s_Open != s_Door.open && s_Distance < 2.5f) {
            const float s_Side = s_M.YAxis.x * (s_Local.pos.x - s_Pos.x) + s_M.YAxis.y * (s_Local.pos.y - s_Pos.y);
            const uint8_t s_Flags = coop::ItemFlag_Door | (s_Open ? coop::ItemFlag_DoorOpen : 0) |
                (s_Side > 0.f ? coop::ItemFlag_DoorFromFront : 0);
            p_Out.push_back({ s_Key, s_Flags, {} });
        }

        s_Door.open = s_Open;
        s_Door.known = true;
    }
}

void SdkWorld::ApplyPeerDoor(const coop::ItemChange& p_Change) {
    if (!m_DoorsFound)
        FindDoors();

    const auto s_It = m_Doors.find(p_Change.id);

    if (s_It == m_Doors.end())
        return;

    auto& s_Door = s_It->second;
    const bool s_Open = (p_Change.flags & coop::ItemFlag_DoorOpen) != 0;
    bool s_Now = false;

    if (ReadDoorOpen(s_Door.ref, s_Now) && s_Now == s_Open)
        return;

    // Swung away from where the partner stood, as theirs did.
    if (!s_Open)
        s_Door.ref.SignalInputPin(ZString("CloseDoor"));
    else
        s_Door.ref.SignalInputPin(ZString(std::string_view((p_Change.flags & coop::ItemFlag_DoorFromFront) ? "OpenDoorIn" : "OpenDoorOut")));

    // Taken as known, so it isn't sent back.
    s_Door.open = s_Open;
    s_Door.known = true;

    if (m_Trace)
        m_Trace(std::string("door: ") + (s_Open ? "opened" : "closed") + " by the partner");
}

std::string SdkWorld::DoorToggleTest() {
    if (!m_DoorsFound)
        FindDoors();

    coop::Transform s_Local;

    if (!GetLocalAvatar(s_Local))
        return "door: no 47";

    uint64_t s_Best = 0;
    float s_BestDistance = 40.f;

    for (const auto& [s_Key, s_Door] : m_Doors) {
        if (const auto* s_Spatial = s_Door.ref.QueryInterface<ZSpatialEntity>()) {
            const SMatrix s_M = s_Spatial->GetObjectToWorldMatrix();

            if (const float s_D = coop::Distance({ s_M.Trans.x, s_M.Trans.y, s_M.Trans.z }, s_Local.pos); s_D < s_BestDistance) {
                s_BestDistance = s_D;
                s_Best = s_Key;
            }
        }
    }

    if (!s_Best)
        return "door: none within 40 m of " + std::to_string(m_Doors.size());

    bool s_Open = false;
    const bool s_Read = ReadDoorOpen(m_Doors[s_Best].ref, s_Open);
    ApplyPeerDoor({ s_Best, static_cast<uint8_t>(coop::ItemFlag_Door | (s_Open ? 0 : coop::ItemFlag_DoorOpen)), {} });
    return "door: " + std::to_string(s_BestDistance) + " m away, was " + (s_Read ? (s_Open ? "open" : "closed") : "unreadable") + ", toggled";
}

std::string SdkWorld::GoToDoorTest() {
    if (!m_DoorsFound)
        FindDoors();

    coop::Transform s_Local;
    auto s_Player = SDK()->GetLocalPlayer();

    if (!GetLocalAvatar(s_Local) || !s_Player)
        return "door: no 47";

    float s_Best = 1e9f;
    SMatrix s_Door;

    for (const auto& [s_Key, s_Entry] : m_Doors) {
        if (const auto* s_Spatial = s_Entry.ref.QueryInterface<ZSpatialEntity>()) {
            const SMatrix s_M = s_Spatial->GetObjectToWorldMatrix();

            if (const float s_D = coop::Distance({ s_M.Trans.x, s_M.Trans.y, s_M.Trans.z }, s_Local.pos); s_D < s_Best) {
                s_Best = s_D;
                s_Door = s_M;
            }
        }
    }

    if (s_Best > 1e8f)
        return "door: none";

    // 1.5 m in front of it, facing it.
    SMatrix s_To = s_Door;
    s_To.Trans.x += s_Door.YAxis.x * 1.5f;
    s_To.Trans.y += s_Door.YAxis.y * 1.5f;

    if (auto* s_Spatial = s_Player.m_entityRef.QueryInterface<ZSpatialEntity>())
        s_Spatial->SetObjectToWorldMatrixFromEditor(s_To);

    return "door: went to one " + std::to_string(s_Best) + " m away";
}

std::string SdkWorld::DoorState() {
    std::string s_Out = "door states near:";
    coop::Transform s_Local;

    if (!GetLocalAvatar(s_Local))
        return s_Out;

    for (const auto& [s_Key, s_Door] : m_Doors) {
        if (const auto* s_Spatial = s_Door.ref.QueryInterface<ZSpatialEntity>()) {
            const SMatrix s_M = s_Spatial->GetObjectToWorldMatrix();

            if (coop::Distance({ s_M.Trans.x, s_M.Trans.y, s_M.Trans.z }, s_Local.pos) < 40.f) {
                bool s_Open = false;
                s_Out += ReadDoorOpen(s_Door.ref, s_Open) ? (s_Open ? " open" : " closed") : " ?";
            }
        }
    }

    return s_Out;
}

std::string SdkWorld::RigScanTest() {
    std::string s_Out;
    std::vector<int32_t> s_Tables[2];
    void* s_Animators[2] = { nullptr, AnimatorOf(m_PartnerActor) };

    if (auto s_Player = SDK()->GetLocalPlayer())
        s_Animators[0] = s_Player.m_pInterfaceRef->m_pMorphemeEntity.m_entityRef.QueryInterface<IBoneAnimator>();

    for (int a = 0; a < 2; ++a) {
        s_Out += a == 0 ? "rig 47:" : " | rig stand-in:";

        if (!s_Animators[a]) {
            s_Out += " no animator";
            continue;
        }

        const auto s_Found = RigScan::FindParents(s_Animators[a], 231);
        s_Out += " " + std::to_string(s_Found.size()) + " found";

        for (const auto& s_Hit : s_Found) {
            s_Out += " [" + s_Hit.path + " w" + std::to_string(s_Hit.width) + ":";

            for (size_t i = 0; i < s_Hit.parents.size(); ++i)
                s_Out += " " + std::to_string(s_Hit.parents[i]);

            s_Out += "]";
        }

        if (!s_Found.empty())
            s_Tables[a] = s_Found[0].parents;
    }

    if (!s_Tables[0].empty() && !s_Tables[1].empty())
        s_Out += std::string(" | same parents: ") + (s_Tables[0] == s_Tables[1] ? "yes" : "no");

    return s_Out;
}

std::string SdkWorld::DoorTest() {
    const STypeID* s_DoorType = (*Globals::TypeRegistry)->GetTypeID(ZString("IHM5Door"));
    size_t s_Entities = 0, s_Doors = 0;
    std::map<std::string, int> s_Classes;

    ForEachSceneEntity([&](uint64_t, const ZEntityRef& p_Ref, const ScenePlacement&) {
        ++s_Entities;

        if (s_DoorType && p_Ref.QueryInterface(s_DoorType)) {
            ++s_Doors;
            const auto* s_Type = p_Ref.GetEntity() ? p_Ref.GetEntity()->GetType() : nullptr;

            if (s_Type && s_Type->m_pInterfaceData && s_Type->m_pInterfaceData->size() > 0) {
                const STypeID* s_First = (*s_Type->m_pInterfaceData)[0].m_Type;
                const IType* s_Info = s_First ? s_First->GetTypeInfo() : nullptr;
                ++s_Classes[s_Info && s_Info->pszTypeName ? s_Info->pszTypeName : "?"];
            }
        }
    });

    std::string s_Out = "doors: " + std::to_string(s_Doors) + " of " + std::to_string(s_Entities) + " entities (IHM5Door " +
        (s_DoorType ? "known" : "unknown") + ")";

    for (const auto& [s_Name, s_N] : s_Classes)
        s_Out += " | " + s_Name + " x" + std::to_string(s_N);

    return s_Out;
}

// Test channel: items that have an owner, and which of our 47's parts it is, if any.
std::string SdkWorld::ItemOwnersTest() const {
    const Owner47 s_Owner;
    std::string s_Out = "items: 47's parts " + std::to_string(s_Owner.refs.size());
    int s_Total = 0, s_Owned = 0, s_Listed = 0;

    ForEachItem([&](uint64_t, ZHM5Item* p_Item, const ZEntityRef&) {
        ++s_Total;

        if (!p_Item->m_pOwner)
            return;

        ++s_Owned;

        if (s_Listed++ >= 14)
            return;

        char s_Line[200];
        std::snprintf(s_Line, sizeof(s_Line), " | %s owner %p (%s)", p_Item->m_pItemConfigDescriptor ? p_Item->m_pItemConfigDescriptor->m_sTitle.c_str() : "?",
            static_cast<const void*>(p_Item->m_pOwner.m_pObj), s_Owner.Which(p_Item->m_pOwner) < 0 ? "not ours" : ("ours #" + std::to_string(s_Owner.Which(p_Item->m_pOwner))).c_str());
        s_Out += s_Line;
    });

    // Where the scan stops, if it finds nothing: the world inventory, the list in it, usable entries.
    size_t s_Offset = 0, s_Usable = 0, s_Items = 0;
    const ItemList s_List = WorldItems(&s_Offset);

    for (auto* s_Entry = s_List.begin; s_Entry != s_List.end; ++s_Entry) {
        if (s_Entry->m_entityRef && s_Entry->m_entityRef.GetEntity() && s_Entry->m_entityRef->GetType()) {
            ++s_Usable;
            s_Items += s_Entry->m_entityRef.QueryInterface<ZHM5Item>() ? 1 : 0;
        }
    }

    char s_Counts[200];
    std::snprintf(s_Counts, sizeof(s_Counts), " | inventory %p: list at +0x%zx, %zu entries, %zu usable, %zu items", static_cast<void*>(Globals::WorldInventory),
        s_Offset, static_cast<size_t>(s_List.end - s_List.begin), s_Usable, s_Items);
    return s_Out + " | " + std::to_string(s_Owned) + " of " + std::to_string(s_Total) + " items have an owner" + s_Counts + " | words" +
        (Globals::WorldInventory ? RigScan::Words(Globals::WorldInventory, 0x140) : std::string(" -"));
}

std::string SdkWorld::ItemTest(bool p_Take) {
    coop::Transform s_Local;

    if (!GetLocalAvatar(s_Local))
        return "item: no 47";

    if (!p_Take) {
        if (!m_ItemTestId)
            return "item: none taken";

        ApplyPeerItem({ m_ItemTestId, 0, m_ItemTestXf });
        return "item: " + std::to_string(m_ItemTestId) + " put back";
    }

    float s_Best = 20.f;
    uint64_t s_BestId = 0;
    std::string s_Name;

    ForEachItem([&](uint64_t p_Id, ZHM5Item* p_Item, const ZEntityRef& p_Ref) {
        const auto* s_Spatial = p_Ref.QueryInterface<ZSpatialEntity>();

        if (!s_Spatial || p_Item->m_pOwner)
            return;

        const coop::Transform s_Xf = ToTransform(s_Spatial->GetObjectToWorldMatrix());

        if (const float s_D = coop::Distance(s_Xf.pos, s_Local.pos); s_D < s_Best) {
            s_Best = s_D;
            s_BestId = p_Id;
            m_ItemTestXf = s_Xf;
            s_Name = p_Item->m_pItemConfigDescriptor ? p_Item->m_pItemConfigDescriptor->m_sTitle.c_str() : "?";
        }
    });

    if (!s_BestId)
        return "item: none within 20 m";

    m_ItemTestId = s_BestId;
    ApplyPeerItem({ s_BestId, coop::ItemFlag_Taken, {} });
    return "item: " + s_Name + " (" + std::to_string(s_BestId) + ", " + std::to_string(s_Best) + " m) taken";
}

void SdkWorld::OnPeerMissionEvent(const std::string& p_Name, const std::string& p_Json) {
    // What happens to the partner's 47 in their game, in a few words (see HitmanCoop's AwarenessOf).
    static const std::map<std::string, std::string> c_Aware = {
        { "spotted", " was spotted." }, { "disguise_blown", "'s disguise was blown!" }, { "trespassing", " is trespassing." },
        { "caught_trespassing", " was caught trespassing." }, { "body_found", ": a body was found near them." },
        { "combat", " is in combat!" }, { "hunted", " is being hunted." }, { "arrest", " is being arrested!" },
    };

    if (m_EventHook && m_EventHook(p_Name, p_Json))
        return;

    if (p_Name == "Coop_Aware") {
        if (const auto s_It = c_Aware.find(p_Json); s_It != c_Aware.end() && m_ToastAlerts)
            NotifyAs(p_Json == "spotted" || p_Json == "trespassing" ? ToastKind::Partner : ToastKind::Warning, m_PartnerName + s_It->second);
    }
    else if (p_Name == "Coop_Kill") {
        // The partner's kill feed: who went down, and how.
        if (coop::GameEvents::Takedown s_Down; m_ToastKillFeed && coop::GameEvents::DecodeTakedown(p_Json, s_Down))
            NotifyAs(ToastKind::Partner, coop::GameEvents::DescribeTakedown(m_PartnerName, s_Down));
    }
    else if (p_Name == "Coop_Challenge" && m_ToastChallenges)
        NotifyAs(ToastKind::Partner, m_PartnerName + " completed a challenge: " + coop::GameEvents::PlainText(p_Json, 60) + ".");
    else if (p_Name == "Coop_BodyOutfit")
        ApplyPeerBodyOutfit(p_Json);
    else if (p_Name == "Coop_Ping") {
        Pulse();
        NotifyAs(ToastKind::Partner, m_PartnerName + " is looking for you: follow the arrow.");
    }
    else if (p_Name == "Coop_Regroup")
        NotifyAs(ToastKind::Partner, m_PartnerName + " regrouped with you.");
    else if (p_Name == "ContractEnd")
        NotifyAs(ToastKind::Partner, m_PartnerName + " completed the mission.");
    else if (p_Name == "ContractFailed")
        NotifyAs(ToastKind::Warning, m_PartnerName + "'s mission failed.");
    else
        Logger::Debug("[HitmanCoop] Partner event {}: {}", p_Name, p_Json);
}

void SdkWorld::OnPeerWorldEvent(const std::string& p_Name, const std::string& p_Data) {
    if (p_Name == "Coop_Voice") {
        WorldScript::VoiceCue s_Cue;
        const bool s_Decoded = WorldScript::DecodeVoice(p_Data, s_Cue);
        const char* s_Dropped = !s_Decoded ? "unreadable" : !m_InScene ? "not in a mission" : !WorldScript::Shared() ? "script sharing off" :
            m_PendingVoices.size() >= 64 ? "too many waiting" : nullptr;
        CoopLog::Fmt(coop::LogLevel::Debug, "voice", "partner's line %016llx (speaker %016llx) received%s%s",
            static_cast<unsigned long long>(s_Cue.pin.key), static_cast<unsigned long long>(s_Cue.speaker), s_Dropped ? ", dropped: " : "",
            s_Dropped ? s_Dropped : "");
        if (!s_Dropped)
            m_PendingVoices.push_back({ s_Cue, m_Now + 1.5 });
        return;
    }

    if (p_Name == "Coop_Talk") {
        if (ScriptSharedWithPeer() && m_TalkEvents.size() < 64)
            if (const auto s_Event = StoryAuthority::Message::Parse(p_Data, m_WorldHost)) {
                // A guest may only accept terminal results inside a complete snapshot.
                if (m_WorldHost || (s_Event->command != 'D' && s_Event->command != 'C'))
                    m_TalkEvents.push_back(*s_Event);
            }
        return;
    }
    if (p_Name == "Coop_Gate") {
        if (m_WorldHost || !ScriptSharedWithPeer())
            return;
        const auto s_Revision = m_GateReceiver.Take(p_Data);
        if (!s_Revision)
            return;
        std::istringstream s_Batch(*s_Revision);
        std::string s_Line;
        if (!std::getline(s_Batch, s_Line) || (s_Line != "full" && s_Line != "delta"))
            return;
        const bool s_Full = s_Line == "full";
        if (s_Full) {
            ClearGateExpectations();
            for (auto& s_Talk : m_StoryTalks)
                s_Talk.consumedFor = 0;
        }
        while (std::getline(s_Batch, s_Line)) {
            if (s_Full && s_Line.starts_with("U ")) {
                if (const auto s_Item = StoryAuthority::ConsumedPrompt::Parse(s_Line)) {
                    const auto s_Talk = std::ranges::find(m_StoryTalks, s_Item->key, &StoryTalk::request);
                    if (s_Talk != m_StoryTalks.end())
                        s_Talk->consumedFor = s_Item->actor;
                }
                continue;
            }
            if (s_Full && (s_Line.starts_with("D ") || s_Line.starts_with("C ") || s_Line.starts_with("H "))) {
                if (const auto s_Event = StoryAuthority::Message::Parse(s_Line, false); s_Event && m_TalkEvents.size() < 64)
                    m_TalkEvents.push_back(*s_Event);
                continue;
            }
            WorldScript::Fired s_Pin;
            if (!WorldScript::Decode(s_Line, s_Pin) || s_Pin.kind != WorldScript::Value_Bool || s_Pin.bits > 1 ||
                s_Pin.pin != WorldScript::PinId("OnValue"))
                continue;
            const auto s_It = m_StoryGates.find(s_Pin.key);
            if (s_It == m_StoryGates.end())
                continue;
            auto& s_Gate = s_It->second;
            if (s_Full)
                s_Gate.correction.Refresh(m_Now);
            if (s_Gate.controller && s_Pin.bits)
                m_SelectedStates.Select(s_Gate.controller, s_Pin.key);
            else if (!s_Gate.controller)
                s_Gate.expected = s_Pin.bits != 0;
        }
        return;
    }
    if (p_Name == "Coop_Presence") {
        WorldScript::Fired s_Presence;
        if (m_InScene && WorldScript::Shared() && WorldScript::Decode(p_Data, s_Presence) &&
            s_Presence.pin == WorldScript::PinId("OnValue") && s_Presence.kind == WorldScript::Value_Bool &&
            m_PendingPresence.size() < 1024)
            m_PendingPresence.emplace_back(s_Presence.key, s_Presence.bits != 0);
        return;
    }

    if (p_Name == "Coop_Story") {
        uint64_t s_Key = 0;
        std::istringstream s_In(p_Data);

        if (s_In >> s_Key) {
            m_PeerStory = s_Key;
            m_PeerStoryUntil = m_Now + 10.0;
        }

        return;
    }

    if (p_Name != "Coop_QuestItem" && p_Name != "Coop_Pin") {
        OnPeerMissionEvent(p_Name, p_Data);
        return;
    }

    QueuePeerMissionAction(p_Name, p_Data, false);
}

void SdkWorld::OnPeerWorldState(const std::string& p_Name, const std::string& p_Data) {
    if (p_Name == "Coop_QuestItem" || p_Name == "Coop_Pin")
        QueuePeerMissionAction(p_Name, p_Data, true);
    else if (p_Name == "Coop_Story" || p_Name == "Coop_BodyOutfit")
        OnPeerWorldEvent(p_Name, p_Data);
}

void SdkWorld::QueuePeerMissionAction(const std::string& p_Name, const std::string& p_Data, bool p_Restoring) {
    if (!m_InScene || m_PendingMissionActions.size() >= 2048)
        return;

    PendingMissionAction s_Action;
    s_Action.until = m_Now + (p_Restoring ? 30.0 : 10.0);
    s_Action.restoring = p_Restoring;

    if (p_Name == "Coop_QuestItem") {
        coop::GameEvents::QuestPickupEvent s_Pickup;

        if (!coop::GameEvents::DecodeQuestPickup(p_Data, s_Pickup))
            return;

        const auto s_Queued = std::find_if(m_PendingMissionActions.begin(), m_PendingMissionActions.end(), [&](const PendingMissionAction& p_Pending) {
            return p_Pending.questItem == s_Pickup.repositoryId && (!p_Pending.questSpawner || p_Pending.questSpawner == s_Pickup.spawner);
        });

        if (s_Queued != m_PendingMissionActions.end()) {
            if (s_Pickup.spawner)
                s_Queued->questSpawner = s_Pickup.spawner;
            return;
        }

        s_Action.questItem = std::move(s_Pickup.repositoryId);
        s_Action.questSpawner = s_Pickup.spawner;
    }
    else if (!WorldScript::Shared() || !WorldScript::Decode(p_Data, s_Action.pin)) {
        return;
    }

    m_PendingMissionActions.push_back(std::move(s_Action));
}

void SdkWorld::BeginWorldSync(bool p_Host, bool p_ScriptAuthority) {
    StopSoloMotion();
    m_StoryProbe.enabled = false;
    ResetStoryAuthority();
    m_WorldHost = p_Host;
    m_PresenceSynced = true;
    m_ScriptAuthority = p_ScriptAuthority;
    CoopLog::Fmt(coop::LogLevel::Info, "script", "negotiated story authority: %s", m_ScriptAuthority ? "on" : "off");
    for (auto& [s_Key, s_Binding] : m_Presence)
        s_Binding.state.sent = false;
    for (auto& s_Flag : m_MissionFlags)
        if (s_Flag.publishOnSync)
            s_Flag.active = false;
    m_OutgoingEvents.clear();
    m_OutgoingVoices.clear();
}

void SdkWorld::EndWorldSync() {
    ResetStoryAuthority();
    m_PresenceSynced = false;
    m_ScriptAuthority = false;
    PoseHook::SetRootSources({});
    m_NextRootSources = 0.0;
    MissionPresence::ClearPeers();
    m_PendingPresence.clear();
    m_PendingVoices.clear();
    m_OutgoingVoices.clear();
    for (auto& [s_Key, s_Binding] : m_Presence) {
        if (s_Binding.talk)
            s_Binding.state.SetPeer(false);
        else if (s_Binding.state.peer)
            m_PendingPresence.emplace_back(s_Key, false);
    }
}

void SdkWorld::CollectWorldSnapshot(coop::WorldSnapshot& p_Out) const {
    for (const auto& [s_Id, s_State] : m_WorldBodies) {
        if (const auto s_Pending = m_PendingBodies.find(s_Id); s_Pending != m_PendingBodies.end() && !s_Pending->second.frame.change.Held())
            continue;
        auto s_Body = s_State;

        if (s_Body.change.Held()) {
            s_Body.change.phase = coop::BodyPhase::Released;
            s_Body.change.container = 0;
            s_Body.change.closing = false;
        }

        p_Out.bodies.push_back(s_Body);
    }
    // A body can be authoritative before its actor has streamed in on this machine.
    for (const auto& [s_Id, s_Pending] : m_PendingBodies)
        if (!s_Pending.frame.change.Held())
            p_Out.bodies.push_back(s_Pending.frame);

    for (const auto& [s_Id, s_Item] : m_WorldItems)
        p_Out.items.push_back(s_Item);

    for (const auto& [s_Id, s_Outfit] : m_WorldBodyOutfits)
        p_Out.events.push_back({ "Coop_BodyOutfit", s_Outfit });

    auto s_QuestItems = m_PeerQuestItems;

    for (const auto& [s_Id, s_Spawner] : m_LocalQuestItems) {
        const auto [s_Entry, s_New] = s_QuestItems.try_emplace(s_Id, s_Spawner);

        if (s_Spawner)
            s_Entry->second = s_Spawner;
    }

    for (const auto& [s_Id, s_Spawner] : s_QuestItems)
        p_Out.events.push_back({ "Coop_QuestItem", coop::GameEvents::EncodeQuestPickup({ s_Id, s_Spawner }) });

    for (const auto& s_Pin : m_ScriptState) {
        if (const auto s_Stage = m_ObservedStages.find(s_Pin.key); s_Stage != m_ObservedStages.end())
            if (const auto s_Current = ReadScriptBool(s_Stage->second, "m_bIsCurrent"); s_Current && !*s_Current)
                continue;
        p_Out.events.push_back({ "Coop_Pin", WorldScript::Encode(s_Pin) });
    }

    p_Out.events.push_back({ "Coop_Story", std::to_string(m_SelectedStory) });
}

std::vector<std::pair<std::string, std::string>> SdkWorld::TakeOutgoingEvents() {
    std::vector<std::pair<std::string, std::string>> s_Events;

    // The corresponding script can check the inventory as soon as its interaction is replayed.
    for (const auto& [s_Id, s_Spawner] : m_LocalQuestItems) {
        const auto [s_Told, s_New] = m_ToldQuestItems.try_emplace(s_Id, s_Spawner);

        if (s_New || s_Told->second != s_Spawner) {
            s_Events.emplace_back("Coop_QuestItem", coop::GameEvents::EncodeQuestPickup({ s_Id, s_Spawner }));
            s_Told->second = s_Spawner;
        }
    }

    s_Events.insert(s_Events.end(), std::make_move_iterator(m_OutgoingEvents.begin()), std::make_move_iterator(m_OutgoingEvents.end()));
    m_OutgoingEvents.clear();
    for (const auto& s_Voice : m_OutgoingVoices)
        s_Events.emplace_back("Coop_Voice", WorldScript::EncodeVoice(s_Voice));
    m_OutgoingVoices.clear();
    return s_Events;
}

void SdkWorld::Tell(const char* p_Name, std::string p_Text) {
    if (std::strcmp(p_Name, "Coop_BodyOutfit") == 0) {
        std::istringstream s_In(p_Text);
        uint64_t s_Id = 0;

        if (s_In >> s_Id)
            m_WorldBodyOutfits.insert_or_assign(s_Id, p_Text);
    }

    if (m_OutgoingEvents.size() >= 256)
        m_OutgoingEvents.erase(m_OutgoingEvents.begin());

    m_OutgoingEvents.emplace_back(p_Name, std::move(p_Text));
}

void SdkWorld::Notify(const std::string& p_Text) {
    // The session's own words: about the partner unless it's about trouble.
    const bool s_Trouble = p_Text.find("Lost") != std::string::npos || p_Text.find("timed out") != std::string::npos ||
        p_Text.find("lost connection") != std::string::npos || p_Text.find("struggling") != std::string::npos ||
        p_Text.find("refused") != std::string::npos || p_Text.find("Could not") != std::string::npos ||
        p_Text.find("Can't") != std::string::npos || p_Text.find("differ") != std::string::npos;
    NotifyAs(s_Trouble ? ToastKind::Warning : ToastKind::Info, p_Text);
}

void SdkWorld::NotifyAs(ToastKind p_Kind, const std::string& p_Text) {
    Logger::Info("[HitmanCoop] {}", p_Text);

    if (m_Trace)
        m_Trace("notify: " + p_Text);

    // A soft sound for what the partner says or warns about (not for our own doings), at most
    // one every 1.5 s. MessageBeep plays it without waiting.
    static double s_LastSound = -100.0;

    if (m_Sounds && p_Kind != ToastKind::Info && m_Now - s_LastSound > 1.5) {
        s_LastSound = m_Now;
        MessageBeep(p_Kind == ToastKind::Warning ? MB_ICONEXCLAMATION : p_Kind == ToastKind::Chat ? MB_ICONASTERISK : MB_OK);
    }

    std::lock_guard s_Lock(m_ToastMutex);

    if (!m_Toasts.empty() && m_Toasts.back().text == p_Text && m_Now - m_Toasts.back().time < 6.0) {
        m_Toasts.back().time = m_Now;
        ++m_Toasts.back().count;

        if (!m_History.empty())
            m_History.back().count = m_Toasts.back().count;

        return;
    }

    m_Toasts.push_back({ p_Text, m_Now, p_Kind, 1 });
    m_History.push_back(m_Toasts.back());

    while (m_Toasts.size() > c_MaxToasts)
        m_Toasts.pop_front();

    while (m_History.size() > c_MaxHistory)
        m_History.pop_front();
}

std::deque<SdkWorld::Toast> SdkWorld::CopyToasts() const {
    std::lock_guard s_Lock(m_ToastMutex);
    auto s_Toasts = m_Toasts;
    if (m_TalkWaitingAt >= 0)
        s_Toasts.push_back({ "Waiting for conversation to sync...", m_TalkWaitingAt });
    return s_Toasts;
}

std::deque<SdkWorld::Toast> SdkWorld::CopyHistory() const {
    std::lock_guard s_Lock(m_ToastMutex);
    return m_History;
}

void SdkWorld::AddChat(const std::string& p_Text, bool p_Ours, bool p_Quick) {
    {
        std::lock_guard s_Lock(m_ToastMutex);
        m_Chat.push_back({ p_Text, p_Ours, p_Quick, m_Now });
        m_PartnerChatCount += p_Ours ? 0 : 1;

        while (m_Chat.size() > 40)
            m_Chat.pop_front();
    }

    if (!p_Ours && m_ToastChat)
        NotifyAs(ToastKind::Chat, m_PartnerName + ": " + p_Text);
}

void SdkWorld::ClearChat() {
    std::lock_guard s_Lock(m_ToastMutex);
    m_Chat.clear();
}

size_t SdkWorld::PartnerChatCount() const {
    std::lock_guard s_Lock(m_ToastMutex);
    return m_PartnerChatCount;
}

std::deque<SdkWorld::ChatLine> SdkWorld::CopyChat() const {
    std::lock_guard s_Lock(m_ToastMutex);
    return m_Chat;
}

void SdkWorld::OnPeerChat(const std::string& p_Text, bool p_Quick) {
    // Printable text only: it is drawn as is.
    std::string s_Text;

    for (const char c : p_Text)
        if (static_cast<unsigned char>(c) >= 0x20)
            s_Text += c;

    if (!s_Text.empty())
        AddChat(s_Text, false, p_Quick);
}

void SdkWorld::KnockOutNpc(uint64_t p_Id) {
    ZActor* s_Actor = FindNpc(p_Id);

    // Taken down here already (our own victim, or the partner's streamed one).
    if (!s_Actor || ActorDown(s_Actor) || s_Actor == m_LocalVictim)
        return;

    PutDown(s_Actor, p_Id, coop::NpcFlag_Alive);
}

std::string SdkWorld::NpcLabel(const ZActor* p_Actor) {
    if (!p_Actor)
        return "a spot";

    const auto* s_Kit = p_Actor->m_rOutfit.m_pInterfaceRef;
    const char* s_Kind = p_Actor->m_bContractTarget ? "target" : s_Kit && s_Kit->m_eActorType == EActorType::eAT_Guard ? "guard" : "civilian";

    // The overlay's font has plain letters only: accented ones are written without their accents,
    // "Andre Beaule".
    const std::string s_Name = coop::GameEvents::PlainText(std::string(p_Actor->m_sActorName.c_str(), p_Actor->m_sActorName.size()));

    if (s_Name.empty() || s_Name == "John Doe")
        return std::string("a ") + s_Kind;

    return s_Name + " (" + s_Kind + ")";
}

bool SdkWorld::PickAimed(uint64_t& p_Id, coop::Vec3& p_Pos, std::string& p_Label) {
    coop::Transform s_Local;

    if (!m_InScene || m_ViewWidth < 1.f || !GetLocalAvatar(s_Local))
        return false;

    SVector3 s_Origin, s_Dir;

    if (!SDK()->ScreenToWorld(SVector2(m_ViewWidth * 0.5f, m_ViewHeight * 0.5f), s_Origin, s_Dir))
        return false;

    const coop::Vec3 s_From { s_Origin.x - s_Dir.x, s_Origin.y - s_Dir.y, s_Origin.z - s_Dir.z }; // the camera
    const coop::Vec3 s_Ray { s_Dir.x, s_Dir.y, s_Dir.z };

    // The NPC whose chest is nearest the line of sight: within about 2.5 degrees (0.5 m of it up
    // close), and 60 m (past that, what's in line is rarely what the player is looking at).
    float s_Best = 1e9f;
    ZActor* s_Picked = nullptr;
    coop::Vec3 s_PickedAt;

    for (const auto& [s_Id, s_Npc] : m_NpcsById) {
        ZEntityRef s_Ref;

        if (!s_Npc || !s_Npc->m_bEnabled || (s_Npc->GetID(s_Ref), !s_Ref))
            continue;

        const auto* s_Spatial = s_Ref.QueryInterface<ZSpatialEntity>();

        if (!s_Spatial)
            continue;

        const coop::Vec3 s_Feet = ToTransform(s_Spatial->GetObjectToWorldMatrix()).pos;
        const coop::Vec3 s_Chest = s_Feet + coop::Vec3 { 0.f, 0.f, 1.3f };
        const coop::Vec3 s_To = s_Chest - s_From;
        const float s_Along = s_To.x * s_Ray.x + s_To.y * s_Ray.y + s_To.z * s_Ray.z;

        if (s_Along < 0.5f || s_Along > 60.f)
            continue;

        const float s_Off = coop::Distance(s_Chest, s_From + s_Ray * s_Along);

        if (s_Off > std::max(0.5f, s_Along * 0.045f))
            continue;

        if (const float s_Score = s_Off / s_Along; s_Score < s_Best) {
            s_Best = s_Score;
            s_Picked = s_Npc;
            p_Id = s_Id;
            s_PickedAt = s_Feet;
        }
    }

    if (s_Picked) {
        p_Pos = s_PickedAt;
        p_Label = NpcLabel(s_Picked);
        return true;
    }

    // No one there: whatever the line of sight hits, by the game's own collision (a wall, a door,
    // a balcony, a car), from just past our 47 (who is in the way of an over-the-shoulder camera).
    if (Globals::CollisionManager && *Globals::CollisionManager) {
        const float s_Skip = std::max(0.8f, coop::Distance(s_From, s_Local.pos + coop::Vec3 { 0.f, 0.f, 1.4f }) + 0.6f);
        const coop::Vec3 s_Start = s_From + s_Ray * s_Skip;
        const coop::Vec3 s_End = s_From + s_Ray * 150.f;
        ZRayQueryInput s_Input {
            .m_vFrom = float4(s_Start.x, s_Start.y, s_Start.z, 1.f),
            .m_vTo = float4(s_End.x, s_End.y, s_End.z, 1.f),
        };
        ZRayQueryOutput s_Output {};

        if ((*Globals::CollisionManager)->RayCastClosestHit(s_Input, &s_Output) && s_Output.m_bHasHit) {
            const coop::Vec3 s_Hit { s_Output.m_vPosition.x, s_Output.m_vPosition.y, s_Output.m_vPosition.z };

            if (std::isfinite(s_Hit.x) && std::isfinite(s_Hit.y) && std::isfinite(s_Hit.z) && coop::Distance(s_Hit, s_From) < 151.f) {
                p_Id = 0;
                p_Pos = s_Hit;
                p_Label = "a spot";
                return true;
            }
        }
    }

    // Nothing hit (or no collision in this build): the floor at our 47's level, where the line of
    // sight comes down to it.
    const float s_Drop = s_From.z - s_Local.pos.z;

    if (s_Ray.z > -0.02f || s_Drop <= 0.f)
        return false;

    const float s_T = s_Drop / -s_Ray.z;

    if (s_T > 100.f)
        return false;

    p_Id = 0;
    p_Pos = s_From + s_Ray * s_T;
    p_Label = "a spot";
    return true;
}

// A mark on that NPC, or for a place one within a few metres of it.
static bool MarksSame(uint64_t p_Id, const coop::Vec3& p_Pos, uint64_t p_OtherId, const coop::Vec3& p_OtherPos) {
    return p_Id != 0 ? p_Id == p_OtherId : p_OtherId == 0 && coop::Distance(p_Pos, p_OtherPos) < 2.5f;
}

void SdkWorld::AddMark(uint64_t p_Id, const coop::Vec3& p_Pos, bool p_Ours, const std::string& p_Label, bool p_Danger) {
    // A few marks per player (Settings, the partner's up to 3): the same one again replaces it, and
    // past that the oldest goes.
    std::erase_if(m_Marks, [&](const MarkState& p_Mark) { return p_Mark.ours == p_Ours && MarksSame(p_Id, p_Pos, p_Mark.id, p_Mark.pos); });
    const size_t s_Max = static_cast<size_t>(p_Ours ? std::clamp(m_MaxMarks, 1, 3) : 3);

    for (size_t s_Count = std::count_if(m_Marks.begin(), m_Marks.end(), [&](const MarkState& p_Mark) { return p_Mark.ours == p_Ours; });
         s_Count >= s_Max; --s_Count)
        m_Marks.erase(std::find_if(m_Marks.begin(), m_Marks.end(), [&](const MarkState& p_Mark) { return p_Mark.ours == p_Ours; }));

    ZActor* s_Actor = p_Id ? FindNpc(p_Id) : nullptr;
    m_Marks.push_back({ p_Id, p_Pos, m_Now, p_Ours, p_Label, p_Danger, s_Actor && s_Actor->m_bContractTarget, s_Actor && ActorDown(s_Actor) });

    if (m_Trace)
        m_Trace(std::string("mark: ") + (p_Ours ? "ours, " : "the partner's, ") + p_Label + (p_Danger ? " (danger)" : ""));
}

bool SdkWorld::OurMarkOn(uint64_t p_Id, const coop::Vec3& p_Pos, double& p_Age, bool& p_Danger) const {
    for (const auto& s_Mark : m_Marks) {
        if (s_Mark.ours && m_Now - s_Mark.time <= m_MarkSeconds && MarksSame(p_Id, p_Pos, s_Mark.id, s_Mark.pos)) {
            p_Age = m_Now - s_Mark.time;
            p_Danger = s_Mark.danger;
            return true;
        }
    }

    return false;
}

void SdkWorld::RemoveMark(bool p_Ours, uint64_t p_Id, const coop::Vec3& p_Pos) {
    std::erase_if(m_Marks, [&](const MarkState& p_Mark) { return p_Mark.ours == p_Ours && MarksSame(p_Id, p_Pos, p_Mark.id, p_Mark.pos); });
}

void SdkWorld::UpdateMarks() {
    std::erase_if(m_Marks, [&](const MarkState& p_Mark) {
        if (m_Now - p_Mark.time > m_MarkSeconds)
            return true;

        ZActor* s_Actor = p_Mark.id && !p_Mark.down ? FindNpc(p_Mark.id) : nullptr;

        if (!s_Actor || !ActorDown(s_Actor))
            return false;

        NotifyAs(ToastKind::Info, (p_Mark.ours ? "Your mark is down: " : m_PartnerName + "'s mark is down: ") + p_Mark.label + ".");
        return true;
    });
}

void SdkWorld::OnPeerMark(uint64_t p_Id, const coop::Vec3& p_Pos, uint8_t p_Kind) {
    if (p_Kind == coop::MarkKind_Remove) {
        RemoveMark(false, p_Id, p_Pos);

        if (m_Trace)
            m_Trace("mark: the partner took theirs back");

        return;
    }

    ZActor* s_Actor = p_Id ? FindNpc(p_Id) : nullptr;
    const bool s_Danger = p_Kind == coop::MarkKind_Danger;
    const std::string s_Label = s_Actor ? NpcLabel(s_Actor) : s_Danger ? "danger" : "a spot";
    AddMark(s_Actor ? p_Id : 0, p_Pos, false, s_Label, s_Danger);

    coop::Transform s_Local;
    const std::string s_Distance = GetLocalAvatar(s_Local) ? " (" + Distance(coop::Distance(s_Local.pos, p_Pos)) + ")" : std::string();

    if (s_Danger)
        NotifyAs(ToastKind::Warning, m_PartnerName + " warns you: " + (s_Actor ? s_Label : std::string("danger there")) + s_Distance + "!");
    else
        NotifyAs(ToastKind::Partner, m_PartnerName + " marked " + s_Label + s_Distance + ".");
}

SdkWorld::Overlay SdkWorld::BuildOverlay() const {
    Overlay s_Out;
    coop::Transform s_Local;
    s_Out.inMission = m_InScene && GetLocalAvatar(s_Local);

    if (!s_Out.inMission)
        return s_Out;

    s_Out.local = s_Local.pos;

    if (const auto s_Camera = Functions::GetCurrentCamera->Call()) {
        const SMatrix s_M = s_Camera->GetObjectToWorldMatrix();
        s_Out.camera = { s_M.Trans.x, s_M.Trans.y, s_M.Trans.z };
    }

    // Which way the view looks, and which way is right on screen (for the radar), from the lines
    // of sight through the screen's centre and a point right of it: no guess at the engine's axes.
    if (SVector3 s_Origin, s_Dir, s_RightOrigin, s_RightDir; m_ViewWidth >= 1.f &&
        SDK()->ScreenToWorld(SVector2(m_ViewWidth * 0.5f, m_ViewHeight * 0.5f), s_Origin, s_Dir) &&
        SDK()->ScreenToWorld(SVector2(m_ViewWidth * 0.5f + 100.f, m_ViewHeight * 0.5f), s_RightOrigin, s_RightDir)) {
        s_Out.cameraForward = { s_Dir.x, s_Dir.y, s_Dir.z };
        s_Out.cameraRight = { s_RightDir.x - s_Dir.x, s_RightDir.y - s_Dir.y, s_RightDir.z - s_Dir.z };
    }

    coop::Vec3 s_Partner;

    if (HasPartner() && GetPartnerPosition(s_Partner)) {
        s_Out.partnerShown = true;
        s_Out.partnerFeet = s_Partner;
        s_Out.partnerHead = s_Partner + coop::Vec3 { 0.f, 0.f, 2.05f };
        s_Out.partnerDistance = coop::Distance(s_Local.pos, s_Partner);
        s_Out.partnerHeight = s_Partner.z - s_Local.pos.z;
        s_Out.partnerDisguise = PartnerDisguise();
        s_Out.instinct = InstinctHeld();
        s_Out.gameGlow = PartnerGlow() > 0;
        std::string& s_Why = m_SilhouetteWhy;
        // The stand-in's parent list: the one matched to the partner's skeleton, or found from the
        // stand-in itself (once per stand-in) when the partner hasn't sent theirs.
        if (s_Out.instinct && m_RigParents.empty() && m_PartnerActor && m_SilhouetteParentsOf != m_PartnerActor && PoseHook::TargetBoneCount() > 1) {
            m_SilhouetteParentsOf = m_PartnerActor;
            const auto s_Found = RigScan::FindParents(AnimatorOf(m_PartnerActor), PoseHook::TargetBoneCount());
            m_SilhouetteParents = s_Found.empty() ? std::vector<int32_t> {} : s_Found[0].parents;
        }

        const std::vector<int32_t>& s_Parents = m_RigParents.empty() ? m_SilhouetteParents : m_RigParents;
        s_Why = !s_Out.instinct ? "instinct off" : PartnerGlow() != 0 ? "the game's own Instinct glow" :
            s_Parents.empty() ? "the stand-in's skeleton isn't known yet" : "";

        // Each bone of the stand-in as drawn this frame, in the world (row vectors, as the engine:
        // a bone's model transform is its own times its parent's; the world's comes last).
        if (s_Out.instinct && PartnerGlow() == 0 && !s_Parents.empty()) {
            std::vector<PoseHook::Bone> s_Pose;
            float s_Rows[4][3];

            if (!PoseHook::TargetWorldPose(s_Pose, s_Rows))
                s_Why = "no pose of the stand-in yet";
            else if (s_Pose.size() != s_Parents.size())
                s_Why = "pose has " + std::to_string(s_Pose.size()) + " bones, skeleton " + std::to_string(s_Parents.size());
            else {
                using namespace DirectX;
                const XMMATRIX s_World(s_Rows[0][0], s_Rows[0][1], s_Rows[0][2], 0.f, s_Rows[1][0], s_Rows[1][1], s_Rows[1][2], 0.f,
                    s_Rows[2][0], s_Rows[2][1], s_Rows[2][2], 0.f, s_Rows[3][0], s_Rows[3][1], s_Rows[3][2], 1.f);
                std::vector<XMMATRIX> s_Model(s_Pose.size());
                s_Out.partnerBones.resize(s_Pose.size());
                s_Out.partnerParents.assign(s_Parents.begin(), s_Parents.end());
                bool s_Ok = true;

                for (size_t i = 0; i < s_Pose.size() && s_Ok; ++i) {
                    const auto& b = s_Pose[i];
                    XMMATRIX s_Local = XMMatrixRotationQuaternion(XMQuaternionNormalize(XMVectorSet(b.rot[0], b.rot[1], b.rot[2], b.rot[3])));
                    s_Local.r[3] = XMVectorSet(b.pos[0], b.pos[1], b.pos[2], 1.f);
                    const int32_t s_Parent = s_Parents[i];

                    // Parents come before their children; anything else isn't a skeleton we can read.
                    if (s_Parent >= static_cast<int32_t>(i)) {
                        s_Ok = false;
                        break;
                    }

                    s_Model[i] = s_Parent < 0 ? s_Local : XMMatrixMultiply(s_Local, s_Model[s_Parent]);
                    XMFLOAT3 s_P;
                    XMStoreFloat3(&s_P, XMVector3Transform(XMVectorZero(), XMMatrixMultiply(s_Model[i], s_World)));
                    s_Out.partnerBones[i] = { s_P.x, s_P.y, s_P.z };
                }

                // Sanity: the skeleton must stand where the partner is (else nothing is drawn).
                const float s_Off = s_Ok ? coop::Distance(s_Out.partnerBones[std::min<size_t>(1, s_Out.partnerBones.size() - 1)], s_Out.partnerFeet) : -1.f;

                if (!s_Ok || s_Off > 3.f) {
                    s_Why = !s_Ok ? "a bone's parent comes after it" : "the skeleton stands " + std::to_string(s_Off) + " m from the partner";
                    s_Out.partnerBones.clear();
                    s_Out.partnerParents.clear();
                }
                else
                    s_Why = "drawn (" + std::to_string(s_Out.partnerBones.size()) + " bones)";
            }
        }
    }

    s_Out.pulse = m_Now < m_PulseUntil;

    s_Out.markSeconds = static_cast<float>(m_MarkSeconds);

    if (m_PartnerSignal >= 0 && m_Now - m_PartnerSignalAt < 4.0) {
        s_Out.signal = m_PartnerSignal;
        s_Out.signalAge = static_cast<float>(m_Now - m_PartnerSignalAt);
    }

    // Target assist: the mission's living targets.
    if (m_ListTargets) {
        for (const auto& [s_Id, s_Npc] : m_NpcsById) {
            ZEntityRef s_Ref;

            if (!s_Npc || !s_Npc->m_bContractTarget || !s_Npc->m_bEnabled || ActorDown(s_Npc) || (s_Npc->GetID(s_Ref), !s_Ref))
                continue;

            if (const auto* s_Spatial = s_Ref.QueryInterface<ZSpatialEntity>())
                s_Out.targets.push_back(ToTransform(s_Spatial->GetObjectToWorldMatrix()).pos);
        }
    }

    for (const auto& s_Mark : m_Marks) {
        if (m_Now - s_Mark.time > m_MarkSeconds)
            continue;

        Overlay::Marker s_Marker;
        s_Marker.pos = s_Mark.pos;

        // An NPC's mark follows it.
        if (ZActor* s_Actor = s_Mark.id ? FindNpc(s_Mark.id) : nullptr) {
            ZEntityRef s_Ref;
            s_Actor->GetID(s_Ref);

            if (const auto* s_Spatial = s_Ref ? s_Ref.QueryInterface<ZSpatialEntity>() : nullptr)
                s_Marker.pos = ToTransform(s_Spatial->GetObjectToWorldMatrix()).pos;
        }

        s_Marker.distance = coop::Distance(s_Local.pos, s_Marker.pos);
        s_Marker.ground = s_Marker.pos;
        s_Marker.pos = s_Marker.pos + coop::Vec3 { 0.f, 0.f, s_Mark.id ? 2.2f : 0.3f };
        s_Marker.label = s_Mark.label;
        s_Marker.ours = s_Mark.ours;
        s_Marker.danger = s_Mark.danger;
        s_Marker.target = s_Mark.target;
        s_Marker.age = static_cast<float>(m_Now - s_Mark.time);
        s_Out.marks.push_back(std::move(s_Marker));
    }

    return s_Out;
}

bool SdkWorld::RegroupToPartner(std::string& p_Why) {
    auto s_Player = SDK()->GetLocalPlayer();
    const auto* s_Stand = m_Partner && HasPartner() ? m_Partner.QueryInterface<ZSpatialEntity>() : nullptr;

    if (!m_InScene || !s_Player || !s_Stand) {
        p_Why = "your partner isn't in the mission with you";
        return false;
    }

    auto* s_Spatial = s_Player.m_entityRef.QueryInterface<ZSpatialEntity>();

    if (!s_Spatial) {
        p_Why = "your 47 isn't there";
        return false;
    }

    // A step behind them (characters face -Y in their own frame), where they just came from.
    SMatrix s_Matrix = s_Stand->GetObjectToWorldMatrix();
    s_Matrix.Trans.x += s_Matrix.YAxis.x * 1.2f;
    s_Matrix.Trans.y += s_Matrix.YAxis.y * 1.2f;
    s_Spatial->SetObjectToWorldMatrixFromEditor(s_Matrix);

    if (m_Trace)
        m_Trace("regroup: our 47 moved behind the stand-in");

    return true;
}

void SdkWorld::SetPauseTogether(bool p_On) {
    if (p_On == m_PauseTogether)
        return;

    m_PauseTogether = p_On;
    GamePause::SetPartnerPause(WantPartnerHold());
}

void SdkWorld::UpdatePauseCap() {
    // A partner who walked away with their pause menu open: after a while our game goes on.
    if (m_PartnerWantsPause && !m_PauseCapped && m_PartnerPauseSince >= 0.0 && m_Now - m_PartnerPauseSince >= c_PauseHoldMax) {
        m_PauseCapped = true;
        NotifyAs(ToastKind::Warning, m_PartnerName + " has been paused for 2 minutes: your game goes on. It pauses with theirs again next time.");
    }

    // Every frame: their menu (only their map, say) can change while they stay paused.
    if (m_InScene)
        GamePause::SetPartnerPause(WantPartnerHold());
}

std::string SdkWorld::Distance(float p_Metres) const {
    char s_Text[24];
    std::snprintf(s_Text, sizeof(s_Text), m_Feet ? "%.0f ft" : "%.0f m", m_Feet ? p_Metres * 3.28084f : p_Metres);
    return s_Text;
}

std::string SdkWorld::PartnerDisguise() const {
    if (!m_HasPartnerOutfit)
        return {};

    const auto* s_Kit = FindOutfitKit(m_PartnerOutfit.repositoryId);

    if (!s_Kit || !s_Kit->m_pInterfaceRef)
        return {};

    if (s_Kit->m_pInterfaceRef->m_bIsHitmanSuit)
        return "their suit";

    const ZString& s_Name = s_Kit->m_pInterfaceRef->m_sCommonName;
    return coop::GameEvents::PlainText(std::string(s_Name.c_str(), s_Name.size()), 40);
}

namespace {
// A 16 byte property (a ZGuid) straight from the entity, without the SDK's allocating getter.
bool GuidProperty(const ZEntityRef& p_Ref, const char* p_Name, ZGuid& p_Out) {
    const auto s_Entity = p_Ref.GetEntity();

    if (!s_Entity)
        return false;

    const auto s_Type = s_Entity->GetType();

    if (!s_Type || !s_Type->m_pPropertyData)
        return false;

    const uint32_t s_Id = Hash::Crc32(p_Name, std::strlen(p_Name));

    for (uint32_t i = 0; i < s_Type->m_pPropertyData->size(); ++i) {
        const SPropertyData* s_Property = &(*s_Type->m_pPropertyData)[i];

        if (s_Property->m_nPropertyID != s_Id)
            continue;

        const auto* s_Info = s_Property->GetPropertyInfo();

        if (!s_Info || !s_Info->m_propertyInfo.m_Type || !s_Info->m_propertyInfo.m_Type->GetTypeInfo() ||
            s_Info->m_propertyInfo.m_Type->GetTypeInfo()->m_nTypeSize != sizeof(ZGuid))
            return false;

        const auto s_Address = reinterpret_cast<uintptr_t>(p_Ref.m_pObj) + s_Property->m_nPropertyOffset;

        if (s_Info->m_propertyInfo.m_Flags & EPropertyInfoFlags::E_HAS_GETTER_SETTER)
            s_Info->m_propertyInfo.m_PropertyGetter(reinterpret_cast<void*>(s_Address), &p_Out, s_Info->m_propertyInfo.m_nExtraData);
        else
            std::memcpy(static_cast<void*>(&p_Out), reinterpret_cast<const void*>(s_Address), sizeof(ZGuid));

        return true;
    }

    return false;
}

std::string LowerGuid(const ZGuid& p_Guid) {
    const ZString s_Str = p_Guid.ToString();
    std::string s_Text(s_Str.c_str(), s_Str.size());

    for (char& c : s_Text)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));

    return s_Text == "00000000-0000-0000-0000-000000000000" ? std::string() : s_Text;
}
}

void SdkWorld::RefreshNpcRepoIds() const {
    // Now and then, and when NPCs came or went.
    if (m_Now - m_NpcByRepoAt < 5.0 && m_NpcByRepoFor == m_NpcsById.size())
        return;

    m_NpcByRepoAt = m_Now;
    m_NpcByRepoFor = m_NpcsById.size();
    m_NpcByRepo.clear();
    std::unordered_set<std::string> s_Shared;
    // The property's name isn't in the SDK: the first of these that an actor has is it.
    static constexpr const char* c_Names[] = { "RepositoryId", "m_RepositoryId", "m_sRepositoryId", "m_CharacterRepositoryId", "CharacterId" };

    for (const auto& [s_Id, s_Actor] : m_NpcsById) {
        if (!s_Actor)
            continue;

        ZEntityRef s_Ref;
        s_Actor->GetID(s_Ref);
        ZGuid s_Guid;
        bool s_Have = false;

        if (m_RepoProperty) {
            s_Have = GuidProperty(s_Ref, m_RepoProperty, s_Guid);
        }
        else {
            for (const char* s_Name : c_Names) {
                if (GuidProperty(s_Ref, s_Name, s_Guid)) {
                    m_RepoProperty = s_Name;
                    s_Have = true;
                    break;
                }
            }
        }

        const std::string s_Text = s_Have ? LowerGuid(s_Guid) : std::string();

        if (s_Text.empty() || s_Shared.contains(s_Text))
            continue;

        // An id two NPCs share (the crowd's) names neither.
        if (!m_NpcByRepo.emplace(s_Text, s_Id).second) {
            m_NpcByRepo.erase(s_Text);
            s_Shared.insert(s_Text);
        }
    }

    BlackBox::Note("npcs", "%zu of %zu NPCs known by repository id (property %s)", m_NpcByRepo.size(), m_NpcsById.size(),
        m_RepoProperty ? m_RepoProperty : "not found");
}

std::string SdkWorld::DescribeNpcIds() const {
    RefreshNpcRepoIds();
    return std::to_string(m_NpcByRepo.size()) + " of " + std::to_string(m_NpcsById.size()) + " NPCs known by repository id" +
        (m_RepoProperty ? "" : " (property not found)");
}

std::vector<uint64_t> SdkWorld::NpcsNamedIn(const std::string& p_EventJson, size_t p_Max) const {
    std::vector<uint64_t> s_Out;

    if (!m_InScene || m_NpcsById.empty())
        return s_Out;

    RefreshNpcRepoIds();

    if (m_NpcByRepo.empty())
        return s_Out;

    // Every "xxxxxxxx-xxxx-xxxx-xxxx-xxxxxxxxxxxx" in the event.
    const auto s_Hex = [](char c) { return std::isxdigit(static_cast<unsigned char>(c)) != 0; };

    for (size_t i = 0; i + 36 <= p_EventJson.size() && s_Out.size() < p_Max; ++i) {
        if (p_EventJson[i] != '"' || i + 37 >= p_EventJson.size() || p_EventJson[i + 37] != '"')
            continue;

        bool s_Guid = true;

        for (size_t k = 0; k < 36 && s_Guid; ++k) {
            const char c = p_EventJson[i + 1 + k];
            s_Guid = (k == 8 || k == 13 || k == 18 || k == 23) ? c == '-' : s_Hex(c);
        }

        if (!s_Guid)
            continue;

        std::string s_Key = p_EventJson.substr(i + 1, 36);

        for (char& c : s_Key)
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));

        i += 37;
        const auto s_It = m_NpcByRepo.find(s_Key);

        if (s_It == m_NpcByRepo.end())
            continue;

        ZActor* s_Actor = FindNpc(s_It->second);

        if (s_Actor && s_Actor != m_PartnerActor && !ActorDown(s_Actor) && std::find(s_Out.begin(), s_Out.end(), s_It->second) == s_Out.end())
            s_Out.push_back(s_It->second);
    }

    return s_Out;
}

void SdkWorld::OnOwnShot() {
    coop::Transform s_Local;

    if (!m_InScene || !GetLocalAvatar(s_Local) || m_NoiseSpots.size() >= 62)
        return;

    // Where our 47 stands, and what the shot hits (the line of sight: the crosshair is where the
    // bullet goes, as in the game). An NPC hit is taken by the hit itself.
    m_NoiseSpots.push_back(s_Local.pos);
    uint64_t s_Id = 0;
    coop::Vec3 s_At;
    std::string s_Label;

    if (PickAimed(s_Id, s_At, s_Label) && s_Id == 0)
        m_NoiseSpots.push_back(s_At);

    BlackBox::Note("noise", "our 47 fired%s", s_Id == 0 && !s_Label.empty() ? ", the bullet lands by a spot" : "");
}

std::vector<uint64_t> SdkWorld::TakeNoiseClaims() {
    std::vector<uint64_t> s_Out;

    if (m_NoiseSpots.empty())
        return s_Out;

    for (const auto& [s_Id, s_Actor] : m_NpcsById) {
        coop::Transform s_Xf;

        // Calm ones only: one searching or fighting stays with the game it does that in.
        if (!s_Actor || s_Actor == m_PartnerActor || ActorDown(s_Actor) || !s_Actor->m_bEnabled ||
            CrashGuards::TensionOf(s_Actor->m_pKnowledge) >= static_cast<int32_t>(EGameTension::EGT_Agitated) || !ActorTransform(s_Actor, s_Xf))
            continue;

        for (const coop::Vec3& s_Spot : m_NoiseSpots) {
            if (coop::Distance(s_Xf.pos, s_Spot) < 9.f) {
                s_Out.push_back(s_Id);
                break;
            }
        }
    }

    m_NoiseSpots.clear();
    return s_Out;
}

void SdkWorld::StopSoloMotion() {
    if (m_StoryProbe.id) {
        SetNpcPuppet(m_StoryProbe.id, false);
        CoopLog::Fmt(coop::LogLevel::Info, "motion", "solo probe released %016llx", m_StoryProbe.id);
        m_StoryProbe.id = 0;
    }
    m_StoryProbe.previous.clear();
}

// One opt-in measurement on a walking background actor. Hold the last
// authoritative position briefly, then return control to the game.
void SdkWorld::SampleSoloMotion(const std::vector<coop::NpcState>& p_Npcs) {
    auto& s_Probe = m_StoryProbe;
    if (!s_Probe.enabled || s_Probe.ran || m_Now - m_SceneReadyAt < 6.0 || !IsMissionScene(m_Scene.scene))
        return;
    coop::Transform s_Local;
    if (!GetLocalAvatar(s_Local))
        return;
    for (const auto& s_Npc : p_Npcs) {
        const auto s_Id = s_Npc.id;
        const auto s_Range = coop::Distance(s_Local.pos, s_Npc.xf.pos);
        auto [s_It, s_New] = s_Probe.previous.try_emplace(s_Id, s_Npc.xf.pos);
        const float s_Step = coop::Distance(s_It->second, s_Npc.xf.pos);
        s_It->second = s_Npc.xf.pos;
        static_assert(static_cast<int>(EGameTension::EGT_Ambient) == 1);
        if (s_New || !ActorMotionCode::ProbeCandidate(s_Npc.tension, s_Range, s_Step) ||
            m_StoryActors.contains(s_Id) || m_StoryTalkTargets.contains(s_Id) || !CanDriveNpc(FindNpc(s_Id)))
            continue;
        s_Probe.ran = true;
        s_Probe.id = s_Id;
        s_Probe.until = m_Now + 2.5;
        s_Probe.target = s_Npc.xf;
        SetNpcPuppet(s_Id, true);
        CoopLog::Fmt(coop::LogLevel::Info, "motion", "solo probe holding %016llx last step=%.3f", s_Id, s_Step);
        break;
    }
}

void SdkWorld::UpdateMissionSync(bool p_Synced, const DriverReady& p_Ready) {
    if (!m_InScene)
        return;

    UpdateScriptSync(p_Ready);
    UpdatePeerMissionActions();
    UpdatePeerVoices();
    UpdateStorySelection();

    if (!p_Synced) {
        if (m_Now >= m_NextOfflineNpcScan) {
            std::vector<coop::NpcState> s_Npcs;
            ListNpcs(s_Npcs);
            SampleSoloMotion(s_Npcs);
            m_NextOfflineNpcScan = m_Now + 0.1;
        }

        if (const auto s_Id = m_StoryProbe.id; s_Id && (m_Now >= m_StoryProbe.until || m_StoryActors.contains(s_Id) ||
            !CanDriveNpc(FindNpc(s_Id)) || SetNpcTransform(s_Id, m_StoryProbe.target) != coop::NpcPlacement::Applied))
            StopSoloMotion();

        std::vector<coop::ItemChange> s_Items;
        coop::BodyUpdates s_Bodies;
        CollectItemChanges(s_Items);
        CollectBodyChanges(s_Bodies);
    }
}

void SdkWorld::UpdateStoryActors() {
    if (m_Now < m_NextStoryActorScan)
        return;
    m_NextStoryActorScan = m_Now + 0.1;
    m_StoryActors.clear();
    m_StoryTalkTargets.clear();
    m_ActiveStoryTalks.clear();
    const auto s_VisitCast = [](const ZEntityRef& p_Screenplay, auto p_Visit) {
        if (!p_Screenplay)
            return;
        ForEachEntityInProperty(p_Screenplay, "m_aRoles", [&](const ZEntityRef& p_Role) {
            if (!p_Role)
                return;
            auto s_Role = TemplateMember(p_Role, p_Role.GetBlueprintFactory(), MissionGraph::c_ScreenplayRole,
                MissionGraph::c_ScreenplayRoleEntity);
            if (!s_Role)
                s_Role = p_Role;
            if (const auto* s_Active = PropertyAddress(s_Role, "m_bActive"); s_Active && !*s_Active)
                return;
            auto* s_Actor = ReadScriptEntity(s_Role, "m_rActor").QueryInterface<ZActor>();
            if (!s_Actor) {
                const auto s_Provider = ReadScriptEntity(s_Role, "m_rActorProvider");
                s_Actor = s_Provider.QueryInterface<ZActor>();
                if (!s_Actor && s_Provider)
                    s_Actor = ReadScriptEntity(s_Provider, "m_rActor").QueryInterface<ZActor>();
            }
            if (s_Actor)
                p_Visit(s_Actor);
        });
    };
    for (auto& s_Talk : m_StoryTalks) {
        s_Talk.cast = {};
        const auto s_ScreenplayActor = [&](const ZEntityRef& p_Screenplay) -> ZActor* {
            ZActor* s_Found = nullptr;
            bool s_Ambiguous = false;
            s_VisitCast(p_Screenplay, [&](ZActor* p_Actor) {
                s_Talk.cast.Include(NpcIdOf(p_Actor));
                s_Ambiguous |= s_Found && p_Actor != s_Found;
                s_Found = p_Actor;
            });
            return s_Ambiguous ? nullptr : s_Found;
        };
        const auto s_Target = ReadScriptEntity(s_Talk.root, "m_pActor");
        auto* s_Actor = s_Target.QueryInterface<ZActor>();
        if (!s_Actor && s_Target)
            s_Actor = ReadScriptEntity(s_Target, "m_rActor").QueryInterface<ZActor>();
        if (!s_Actor && s_Talk.role)
            s_Actor = ReadScriptEntity(s_Talk.role, "m_rActor").QueryInterface<ZActor>();
        if (!s_Actor)
            s_Actor = ReadScriptEntity(s_Talk.root, "m_rActor").QueryInterface<ZActor>();
        auto* s_Speaker = s_ScreenplayActor(s_Talk.screenplay);
        if (!s_Actor)
            s_Actor = s_Speaker;
        if (!s_Actor && s_Talk.playing)
            for (const auto& s_Scene : m_StoryScenes)
                if (s_Scene.playing.m_pObj == s_Talk.playing.m_pObj) {
                    s_Actor = s_ScreenplayActor(s_Scene.screenplay);
                    break;
                }
        const uint64_t s_Id = NpcIdOf(s_Actor);
        const bool s_Resolved = s_Id && s_Actor->m_bEnabled && !ActorDown(s_Actor);
        const bool s_Active = ReadScriptBool(s_Talk.activated, "m_bValue").value_or(false) ||
            ReadScriptBool(s_Talk.playing, "m_bIsCurrent").value_or(false);
        if (s_Talk.observedActive != s_Active) {
            s_Talk.observedActive = s_Active;
            CoopLog::Fmt(coop::LogLevel::Debug, "script", "talk native %016llx actor %016llx active=%d terminated=%d",
                s_Talk.request, s_Id, int(s_Active), int(ReadScriptBool(s_Talk.terminated, s_Talk.terminationProperty).value_or(false)));
        }
        if ((s_Resolved ? s_Id : 0) != s_Talk.actor) {
            WorldScript::SetTalkResolved(s_Talk.activated.m_pObj, s_Resolved);
            const auto s_Term = ReadScriptBool(s_Talk.terminated, s_Talk.terminationProperty);
            CoopLog::Fmt(coop::LogLevel::Debug, "script", "talk actor %016llx %s prompt %016llx pin %s termination %s", s_Id,
                s_Resolved ? "resolved" : "lost", s_Talk.request, WorldScript::PinName(s_Talk.activationPin).c_str(),
                s_Term ? (*s_Term ? "true" : "false") : "unreadable");
        }
        s_Talk.actor = s_Resolved ? s_Id : 0;
        s_Talk.cast.Include(s_Talk.actor);
        if (!s_Resolved)
            continue;

        m_StoryTalkTargets.insert(s_Id);
        if (!ReadScriptBool(s_Talk.activated, "m_bValue").value_or(false))
            continue;
        m_StoryActors.insert(s_Id);
        // The accepted initiator can play the local animation while the host
        // continues to drive the actor through the subsequent escort.
        m_ActiveStoryTalks.insert(s_Id);
    }
    const size_t s_ResolvedTalks = static_cast<size_t>(std::ranges::count_if(m_StoryTalks, [](const StoryTalk& p_Talk) {
        return p_Talk.actor != 0;
    }));
    if (s_ResolvedTalks != m_TalkActorsLogged) {
        m_TalkActorsLogged = s_ResolvedTalks;
        CoopLog::Fmt(coop::LogLevel::Debug, "script", "talk actors: %zu of %zu resolved", s_ResolvedTalks, m_StoryTalks.size());
    }

    const auto s_Current = [](const ZEntityRef& p_State) {
        return ReadScriptBool(p_State, "m_bIsCurrent").value_or(false);
    };
    for (const auto& s_Scene : m_StoryScenes) {
        if (!s_Current(s_Scene.playing))
            continue;
        s_VisitCast(s_Scene.screenplay, [&](ZActor* p_Actor) {
            if (const auto s_Id = NpcIdOf(p_Actor))
                m_StoryActors.insert(s_Id);
        });
    }

    // Sample on the story scan clock. Missing or externally driven actors
    // are not evidence that a scripted walk has finished.
    for (auto& [s_Id, s_Actor] : m_DirectedActors) {
        const bool s_Log = LogEnabled(coop::LogLevel::Debug) && m_Now >= s_Actor.nextMotionLog &&
            (s_Actor.prompt || s_Actor.following || s_Actor.completed);
        if (!s_Actor.following && !s_Log)
            continue;
        coop::Transform s_At;
        auto* s_Npc = FindNpc(s_Id);
        const bool s_Known = CanSampleNpc(s_Npc) && !m_SessionPuppets.contains(s_Id) && ActorTransform(s_Npc, s_At);
        if (s_Log && s_Known) {
            const auto s_Surface = StaticSurfaceZ(s_At.pos);
            const auto s_Root = PoseHook::WorldRoot(NpcAnimatorOf(s_Npc), s_At, AnimatorOf(s_Npc));
            CoopLog::Fmt(coop::LogLevel::Debug, "motion",
                "driver %016llx xyz=%.3f,%.3f,%.3f root=%d rootZ=%.3f surface=%d surfaceZ=%.3f scene=%d following=%d",
                s_Id, s_At.pos.x, s_At.pos.y, s_At.pos.z, int(!!s_Root), s_Root ? s_Root->pos.z : 0.f,
                int(!!s_Surface), s_Surface.value_or(0.f), int(m_StoryActors.contains(s_Id)), int(s_Actor.following));
            s_Actor.nextMotionLog = m_Now + .5;
        }
        if (!m_WorldHost || !s_Actor.following)
            continue;
        const bool s_Moving = !s_Known || !s_Actor.lastPosition || coop::Distance(*s_Actor.lastPosition, s_At.pos) > 0.05f;
        if (s_Known && s_Moving)
            s_Actor.lastPosition = s_At.pos;
        s_Actor.ObserveContinuation(m_Now, s_Moving || m_StoryActors.contains(s_Id) ||
            (s_Actor.completedDestination && s_Current(s_Actor.completedDestination)));
    }
}

bool SdkWorld::CastReserved(const StoryTalk& p_Talk) const {
    return std::ranges::any_of(m_DirectedActors, [&](const auto& p_Entry) {
        return p_Entry.second.Conflicts(p_Talk.request, p_Talk.cast);
    });
}

void SdkWorld::UpdateStorySelection() {
    if (m_MissionStories.empty())
        return;

    const auto s_IsTracked = [](const MissionStory& p_Story) {
        const auto* s_Tracked = PropertyAddress(p_Story.tracked, "m_bValue");
        const auto* s_Hint = p_Story.hintTracked ? PropertyAddress(p_Story.hintTracked, "m_bValue") : nullptr;
        return (s_Tracked && *s_Tracked) || (s_Hint && *s_Hint);
    };

    uint64_t s_Actual = 0;

    for (const auto& s_Story : m_MissionStories) {
        if (s_IsTracked(s_Story) && (!s_Actual || s_Actual == m_SelectedStory))
            s_Actual = s_Story.key;
    }

    if (m_PeerStory) {
        const uint64_t s_Wanted = *m_PeerStory;

        if (s_Actual == s_Wanted) {
            m_SelectedStory = s_Wanted;
            m_PeerStory.reset();

            if (m_WorldHost)
                Tell("Coop_Story", std::to_string(s_Wanted));

            return;
        }

        if (m_Now >= m_PeerStoryUntil) {
            m_PeerStory.reset();
            return;
        }

        if (m_Now < m_NextStoryApply)
            return;

        m_NextStoryApply = m_Now + 0.25;
        const auto s_Target = std::find_if(m_MissionStories.begin(), m_MissionStories.end(), [&](const auto& p_Story) { return p_Story.key == s_Wanted; });

        if (s_Wanted && s_Target == m_MissionStories.end()) {
            m_PeerStory.reset();
            return;
        }

        const WorldScript::ReplayScope s_Replay;
        ZObjectRef s_Tracked;
        s_Tracked.Replace(false);

        for (const auto& s_Story : m_MissionStories)
            if (s_Story.key != s_Wanted && s_IsTracked(s_Story))
                SignalMissionPin(s_Story.root, Hash::Crc32("SetTracked"), s_Tracked, true);

        if (s_Target != m_MissionStories.end() && !s_IsTracked(*s_Target)) {
            SignalMissionPin(s_Target->root, Hash::Crc32("Unlock"), {}, true);
            s_Tracked.Replace(true);
            SignalMissionPin(s_Target->root, Hash::Crc32("SetTracked"), s_Tracked, true);
        }

        return;
    }

    if (s_Actual != m_SelectedStory) {
        m_SelectedStory = s_Actual;
        Tell("Coop_Story", std::to_string(s_Actual));
    }
}

void SdkWorld::UpdateScriptSync(const DriverReady& p_Ready) {
    coop::Transform s_Local;
    const auto s_Player = m_InScene ? SDK()->GetLocalPlayer() : TEntityRef<ZHitman5>();
    const bool s_Have = s_Player && GetLocalAvatar(s_Local);
    WorldScript::SetHero(s_Local.pos.x, s_Local.pos.y, s_Local.pos.z, s_Have ? s_Player.m_entityRef.m_pObj : nullptr);

    if (s_Have && !m_DoorsFound)
        FindDoors();

    if (s_Have && m_DoorsFound) {
        UpdateStoryActors();
        UpdateTalkAuthority(p_Ready);
        UpdateMissionPresence();
        UpdateFootprints(s_Local.pos.z);
    }

    if (m_PresenceSynced && m_VoiceHandleOffset) {
        for (auto& [s_Key, s_Voice] : m_VoiceEmitters) {
            if (s_Voice.narration)
                continue;
            const int32_t s_Handle = ReadVoiceHandle(s_Voice.entity, m_VoiceHandleOffset);
            if (s_Handle >= 0 && s_Handle != s_Voice.handle) {
                // A line replayed here and not yet seen starting, started now by this game's
                // scene: the input hook may already have handed it back (StopPeerVoice).
                const bool s_Ours = WorldScript::TellsLineStart(s_Voice.entity.m_pObj, s_Handle) && !s_Voice.replayed;
                if (s_Ours) {
                    CoopLog::Fmt(coop::LogLevel::Debug, "voice", "our line %016llx started (handle %d -> %d)", static_cast<unsigned long long>(s_Key),
                        s_Voice.handle, s_Handle);
                    WorldScript::OnPin(s_Voice.entity.m_pObj, WorldScript::PinId("OnStart"), WorldScript::Value_None, 0, nullptr, false);
                }
                else if (WorldScript::PeerVoiceActive(s_Voice.entity.m_pObj)) {
                    CoopLog::Fmt(coop::LogLevel::Debug, "voice", "line %016llx started here by what the partner's line set off "
                        "(handle %d -> %d): the partner's, not sent back", static_cast<unsigned long long>(s_Key), s_Voice.handle, s_Handle);
                }
                else {
                    CoopLog::Fmt(coop::LogLevel::Debug, "voice", "partner's line %016llx also started by this game's scene (handle %d -> %d): "
                        "this game's scene gets its end", static_cast<unsigned long long>(s_Key), s_Voice.handle, s_Handle);
                }
            }
            if (s_Handle >= 0 && s_Handle != s_Voice.handle)
                s_Voice.replayed = false;
            s_Voice.handle = s_Handle;

            if (s_Voice.replayed) {
                const auto s_Phase = WorldScript::PeerVoiceState(s_Voice.entity.m_pObj);
                if (s_Phase != WorldScript::PeerVoicePhase::Waiting) {
                    s_Voice.replayed = false;
                    CoopLog::Fmt(coop::LogLevel::Debug, "voice", s_Phase == WorldScript::PeerVoicePhase::Started ?
                        "partner's line %016llx plays here (its start seen)" :
                        "partner's line %016llx: no start seen here, or it ended at once (refused, or culled by distance)",
                        static_cast<unsigned long long>(s_Key));
                }
            }
        }
    }

    if (s_Have && WorldScript::Shared() && m_Now >= m_NextMissionFlagScan) {
        m_NextMissionFlagScan = m_Now + 0.1;
        if (ScriptSharedWithPeer())
            UpdateStoryGates();

        for (auto& s_Flag : m_MissionFlags) {
            const auto s_Value = ReadScriptBool(s_Flag.value, s_Flag.property);
            if (!s_Value)
                continue;
            const bool s_Active = *s_Value;

            if (s_Active != s_Flag.active && (s_Active || s_Flag.sendsValue))
                WorldScript::OnPin(s_Flag.source.m_pObj, s_Flag.pin, s_Flag.sendsValue ? WorldScript::Value_Bool : WorldScript::Value_None,
                    s_Flag.sendsValue && s_Active ? 1u : 0u, nullptr, false);

            s_Flag.active = s_Active;
        }
    }

    m_ScriptFired.clear();

    // Our lines that couldn't be sent while the games weren't in sync, if they still play.
    if (m_PresenceSynced)
        WorldScript::TellHeld();

    if (!WorldScript::Take(m_ScriptFired) || !WorldScript::Shared())
        return;

    for (const auto& s_Fired : m_ScriptFired) {
        if (s_Fired.pin == Hash::Crc32("OnPickup")) {
            const auto s_Ref = m_ScriptRefs.find(s_Fired.key);
            const auto* s_Repo = s_Ref == m_ScriptRefs.end() ? nullptr : SpawnerRepository(s_Ref->second);

            if (s_Repo && LoadItemRepository() && IsQuestItem(*s_Repo)) {
                RecordQuestPickup(coop::GameEvents::NormalizeRepositoryId(s_Repo->ToString().c_str()), s_Fired.key);
                continue;
            }

            if (s_Repo)
                m_SpawnerPickups.insert(PlacedItemKey(s_Fired.key));
        }

        // A pickup can identify a quest spawner even when its native item reference cannot
        // travel, so classify it before dropping unsupported payloads.
        if (s_Fired.kind == WorldScript::Value_Other)
            continue;

        if (s_Fired.key == m_IngramPhotoTakenKey)
            RecordQuestPickup(MissionGraph::c_IngramPhoto, m_IngramPhotoSpawnerKey);

        if (WorldScript::IsVoice(s_Fired)) {
            const auto& s_Voice = m_VoiceEmitters.at(s_Fired.key);
            const auto s_What = s_Voice.narration ? "narration" : "line";
            const auto s_Key = static_cast<unsigned long long>(s_Fired.key);
            if (!m_PresenceSynced || m_OutgoingVoices.size() >= 64) {
                CoopLog::Fmt(coop::LogLevel::Debug, "voice", "our %s %016llx not sent yet: %s (sent once possible, if it still plays)", s_What,
                    s_Key, m_PresenceSynced ? "too many lines at once" : "not in sync with the partner");
                WorldScript::Unsent(s_Fired);
                continue;
            }
            ZActor* s_Actor = s_Voice.narration ? nullptr : ResolvedSpeaker(s_Voice.entity);
            const uint64_t s_Speaker = s_Voice.narration ? 0 : NpcIdOf(s_Actor);
            m_OutgoingVoices.push_back({ s_Fired, s_Speaker });
            CoopLog::Fmt(coop::LogLevel::Debug, "voice", "our %s %016llx sent, speaker %016llx (%s%s), handle %d, %s", s_What, s_Key,
                static_cast<unsigned long long>(s_Speaker), s_Voice.narration ? "none for narration" : SpeakerBindingKind(s_Voice.entity),
                s_Actor && !s_Speaker ? (s_Actor == m_PartnerActor ? ", the partner's stand-in" : ", actor not in the NPC list") : "",
                s_Voice.narration ? -1 : ReadVoiceHandle(s_Voice.entity, m_VoiceHandleOffset), SpeakerDistance(s_Actor, s_Have, s_Local.pos).c_str());
        }
        else {
            if (ScriptSharedWithPeer() && (m_StoryGates.contains(s_Fired.key) ||
                std::ranges::any_of(m_StoryTalks, [&](const auto& p_Talk) { return p_Talk.scene == s_Fired.key && p_Talk.actor; })))
                continue;
            RememberScriptPin(s_Fired);
            Tell("Coop_Pin", WorldScript::Encode(s_Fired));
        }
        BlackBox::Note("script", "sent %s of %016llx to partner", WorldScript::PinName(s_Fired.pin).c_str(),
            static_cast<unsigned long long>(s_Fired.key));
    }
}

void SdkWorld::UpdateFootprints(float p_FeetZ) {
    auto& s_Fx = m_Footprints;
    if (!s_Fx.shoeFlag)
        return;

    const auto s_Flag = ReadScriptBool(s_Fx.shoeFlag, "m_bValue");
    if (!s_Flag) {
        CoopLog::Fmt(coop::LogLevel::Warn, "footprints", "Dartmoor: unreadable shoe flag");
        s_Fx.shoeFlag = {};
        return;
    }
    std::optional<bool> s_Ground;
    if (s_Fx.ground)
        s_Ground = MissionPresence::ReadLocal(s_Fx.ground, MissionPresence::Kind::Volume);
    const auto s_Allowed = MissionGraph::DartmoorFootprintUpdate(p_FeetZ, s_Ground, *s_Flag, s_Fx.lastAllowed);
    if (!s_Allowed)
        return;

    // Both shoes and the delayed prints after stopping use bIsOutside. The walking
    // path also caches it in a second operation, which can miss the same transition.
    if (s_Flag != s_Allowed) {
        SignalMissionPin(s_Fx.shoeFlag, WorldScript::PinId(*s_Allowed ? "SetTrue" : "SetFalse"), {}, true);
        if (ReadScriptBool(s_Fx.shoeFlag, "m_bValue") != s_Allowed)
            s_Fx.shoeFlag.SetProperty("m_bValue", *s_Allowed);
        const bool s_Applied = ReadScriptBool(s_Fx.shoeFlag, "m_bValue") == s_Allowed;
        if (!s_Fx.reported || !s_Applied) {
            CoopLog::Fmt(s_Applied ? coop::LogLevel::Info : coop::LogLevel::Warn, "footprints",
                "Dartmoor: shoe flag %d -> %d, applied=%d", *s_Flag, *s_Allowed, s_Applied);
            s_Fx.reported = true;
        }
        if (!s_Applied) {
            s_Fx.shoeFlag = {};
            return;
        }
    }
    const bool s_Refreshed = s_Fx.movingSteps && SignalMissionPin(s_Fx.movingSteps, WorldScript::PinId("ForceUpdateValue"), {}, true);
    if (s_Fx.lastAllowed != s_Allowed)
        CoopLog::Fmt(coop::LogLevel::Debug, "footprints", "feet z=%.2f ground=%d prints=%d refreshed=%d",
            p_FeetZ, s_Ground ? int(*s_Ground) : -1, *s_Allowed, s_Refreshed);
    s_Fx.lastAllowed = s_Allowed;
}

bool SdkWorld::HostDirectsStoryActor(uint64_t p_Id) const {
    if (!m_WorldHost || !ScriptSharedWithPeer())
        return false;
    for (const auto& [s_Id, s_Other] : m_DirectedActors)
        if (s_Id != p_Id && s_Other.Reserves(p_Id))
            return true;
    const auto s_It = m_DirectedActors.find(p_Id);
    if (s_It == m_DirectedActors.end())
        return false;
    const auto& s_Actor = s_It->second;
    const bool s_DestinationCurrent = s_Actor.completedDestination &&
        ReadScriptBool(s_Actor.completedDestination, "m_bIsCurrent").value_or(false);
    const bool s_Direct = s_Actor.pending || s_Actor.Directs(s_DestinationCurrent);
    const char* s_Reason = s_Actor.pending ? "preparing cast" : s_Actor.prompt ? "active grant" :
        !s_DestinationCurrent && s_Actor.following ? "story progress" : !s_Actor.completed ? "no active grant" :
        !s_Actor.completedDestination ? "destination missing" :
        s_DestinationCurrent ? "completed destination" : "destination left current";
    const bool s_ReasonChanged = s_Direct &&
        (!s_Actor.loggedDirectReason || std::strcmp(s_Actor.loggedDirectReason, s_Reason) != 0);
    if (s_Direct != (s_Actor.loggedDirectReason != nullptr) || s_ReasonChanged) {
        CoopLog::Fmt(coop::LogLevel::Debug, "script",
            "talk director actor %016llx %s reason=%s prompt=%016llx serial %u destination=%016llx",
            static_cast<unsigned long long>(p_Id), s_Direct ? "active" : "released", s_Reason,
            static_cast<unsigned long long>(s_Actor.prompt), s_Actor.serial,
            static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(s_Actor.completedDestination.m_pObj)));
        s_Actor.loggedDirectReason = s_Direct ? s_Reason : nullptr;
    }
    return s_Direct;
}

void SdkWorld::ResetStoryAuthority() {
    {
        std::lock_guard s_Lock(m_ToastMutex);
        m_TalkWaitingAt = -1;
    }
    for (const auto& [s_Id, s_Actor] : m_DirectedActors)
        if (s_Actor.loggedDirectReason)
            CoopLog::Fmt(coop::LogLevel::Debug, "script",
                "talk director actor %016llx released reason=authority reset prompt=%016llx serial %u",
                static_cast<unsigned long long>(s_Id), static_cast<unsigned long long>(s_Actor.prompt), s_Actor.serial);
    WorldScript::SetTalkAuthority(false);
    m_DirectedActors.clear();
    m_TalkEvents.clear();
    ClearGateExpectations();
    for (auto& [s_Key, s_Gate] : m_StoryGates)
        s_Gate.correction = {};
    m_GateReceiver = {};
    // Keep the revision monotonic: an asymmetric reset must not let the guest's
    // receiver reject every new batch as an old revision.
    m_NextGateRefresh = 0;
    for (auto& s_Talk : m_StoryTalks) {
        s_Talk.blocked = false;
        s_Talk.consumedFor = 0;
        s_Talk.blockReason = nullptr;
        WorldScript::SetPeerTalkBlocked(s_Talk.activated.m_pObj, false);
    }
    for (auto& [s_Key, s_Binding] : m_Presence)
        if (s_Binding.talk)
            MissionPresence::SetPeer(s_Binding.condition, false);
}

void SdkWorld::ClearGateExpectations() {
    m_SelectedStates = {};
    for (auto& [s_Key, s_Gate] : m_StoryGates)
        s_Gate.expected.reset();
}

void SdkWorld::UpdateStoryGates() {
    if (!ScriptSharedWithPeer())
        return;
    // A joining game may finish discovery after the first update. Batch periodic
    // snapshots so even large missions stay within the world event allowance.
    const bool s_Refresh = m_WorldHost && m_Now >= m_NextGateRefresh;
    if (s_Refresh)
        m_NextGateRefresh = m_Now + 5.0;
    std::vector<std::string> s_Parts;
    const auto s_Append = [&](const std::string& p_Line) {
        // Reserve room for the revision, index, fragment count and separators.
        if (s_Parts.empty() || s_Parts.back().size() + p_Line.size() + 1 > coop::kMaxEventJson - 48)
            s_Parts.emplace_back();
        s_Parts.back() += p_Line + '\n';
    };
    if (s_Refresh) {
        s_Append("full");
        for (const auto& [s_Id, s_Actor] : m_DirectedActors) {
            for (const auto s_Key : s_Actor.consumed)
                s_Append(StoryAuthority::ConsumedPrompt { s_Id, s_Key }.Encode());
            if (s_Actor.result.key)
                s_Append(s_Actor.result.Encode(s_Id));
        }
    }
    std::vector<const StoryAuthority::Protection*> s_Protected;
    if (!m_WorldHost) {
        for (const auto& s_Talk : m_StoryTalks) {
            const auto s_It = m_DirectedActors.find(s_Talk.actor);
            if ((s_It != m_DirectedActors.end() && s_It->second.prompt == s_Talk.request) || CastReserved(s_Talk))
                s_Protected.push_back(&s_Talk.protection);
        }
    }
    // Poll the actual selected member, including changes made by replaying the
    // guest's action. Historic OnCurrent suppression cannot describe A -> B -> A.
    for (auto& [s_Key, s_Gate] : m_StoryGates) {
        const auto s_Current = ReadScriptBool(s_Gate.value, s_Gate.controller ? "m_bIsCurrent" : "m_bValue");
        if (!s_Current)
            continue;
        if (m_WorldHost) {
            if (s_Gate.controller && !*s_Current)
                continue;
            const bool s_Changed = s_Gate.controller ? m_SelectedStates.Select(s_Gate.controller, s_Key) : s_Gate.expected != s_Current;
            if (!s_Changed && !s_Refresh)
                continue;
            s_Gate.expected = s_Current;
            const auto s_Line = WorldScript::Encode({ s_Key, WorldScript::PinId("OnValue"), WorldScript::Value_Bool, *s_Current ? 1u : 0u });
            if (s_Parts.empty())
                s_Append("delta");
            s_Append(s_Line);
            if (s_Changed)
                CoopLog::Fmt(coop::LogLevel::Debug, "script", "host gate %016llx = %d", s_Key, int(*s_Current));
            continue;
        }

        if (std::ranges::any_of(s_Protected, [&](const auto* p_Set) {
                return p_Set->Protects(s_Gate.value.m_pObj, s_Gate.controller);
            }))
            continue;
        // SetCurrent on one member implicitly deselects its siblings. Never
        // signal an old member just because it was active in an earlier snapshot.
        const auto s_Wanted = s_Gate.controller ? std::optional<bool>(m_SelectedStates.Wanted(s_Gate.controller, s_Key)) : s_Gate.expected;
        if (!s_Wanted || (s_Gate.controller && !*s_Wanted)) {
            // A controller member that is no longer selected may be selected
            // again later; its old refusal must not suppress that re-entry.
            if (s_Gate.controller)
                s_Gate.correction = {};
            continue;
        }
        if (s_Current == s_Wanted) {
            s_Gate.correction = {};
            continue;
        }
        if (!s_Gate.correction.Due(*s_Wanted, m_Now))
            continue;
        const bool s_First = s_Gate.correction.Begin(m_Now);
        const WorldScript::ReplayScope s_Replay;
        bool s_Sent = false, s_Changed = false;
        ZEntityRef s_Used;
        uint32_t s_UsedPin = 0;
        if (s_Gate.controller) {
            s_Sent = SignalMissionPin(s_Gate.value, WorldScript::PinId("SetCurrent"), {}, true);
            if (s_Sent) {
                s_Used = s_Gate.value;
                s_UsedPin = WorldScript::PinId("SetCurrent");
            }
            else if (!s_Gate.writers.empty()) {
                // Some layouts expose selection on a native state proxy only.
                // Never set m_bIsCurrent directly: the controller owns siblings.
                const auto& s_Writer = s_Gate.writers.front();
                s_Used = s_Writer.entity;
                s_UsedPin = s_Writer.pin;
                s_Sent = SignalMissionPin(s_Used, s_UsedPin, {}, true);
            }
        }
        else {
            auto s_Try = [&](const ZEntityRef& p_Target, uint32_t p_Pin, bool p_WithValue) {
                ZObjectRef s_Data;
                if (p_WithValue)
                    s_Data.Replace(*s_Wanted);
                if (!SignalMissionPin(p_Target, p_Pin, s_Data, true))
                    return false;
                s_Sent = true;
                s_Used = p_Target;
                s_UsedPin = p_Pin;
                return ReadScriptBool(s_Gate.value, "m_bValue") == s_Wanted;
            };
            // Some value entities expose their own inputs; mission scripts
            // usually write them through a ZValueBool_Set node instead.
            s_Changed = s_Try(s_Gate.value, WorldScript::PinId(*s_Wanted ? "SetTrue" : "SetFalse"), false);
            if (!s_Sent)
                s_Changed = s_Try(s_Gate.value, WorldScript::PinId("SetValue"), true);
            for (const auto& s_Writer : s_Gate.writers) {
                if (s_Changed)
                    break;
                if (s_Writer.pin == WorldScript::PinId("SetTrue") && !*s_Wanted)
                    continue;
                if (s_Writer.pin == WorldScript::PinId("SetFalse") && *s_Wanted)
                    continue;
                s_Changed = s_Try(s_Writer.entity, s_Writer.pin, s_Writer.pin == WorldScript::PinId("SetValue"));
            }
            if (StoryAuthority::CanWriteOutcomeProperty(s_Gate.plainBool, s_Gate.outcome, s_Sent)) {
                s_Used = s_Gate.value;
                s_UsedPin = WorldScript::PinId("m_bValue");
                s_Sent = s_Used.SetProperty(s_UsedPin, *s_Wanted);
                s_Changed = ReadScriptBool(s_Used, "m_bValue") == s_Wanted;
                s_Sent |= s_Changed;
            }
        }
        if (s_Sent && s_Gate.controller)
            s_Changed = ReadScriptBool(s_Gate.value, "m_bIsCurrent") == s_Wanted;
        if (s_First)
            CoopLog::Fmt(coop::LogLevel::Debug, "script", "host gate %016llx correcting to %d, dispatched=%d", s_Key, int(*s_Wanted),
                int(s_Sent));
        if (!s_Sent) {
            s_Gate.correction.Missing();
            CoopLog::Fmt(coop::LogLevel::Debug, "script", "host gate %016llx cannot be corrected to %d: no writable input", s_Key,
                int(*s_Wanted));
            continue;
        }
        const auto s_Attempts = s_Gate.correction.attempts;
        s_Gate.correction.ApplyResult(s_Changed);
        if (s_Changed)
            CoopLog::Fmt(coop::LogLevel::Debug, "script", "host gate %016llx corrected to %d via %016llx pin %s (attempt %u)",
                s_Key, int(*s_Wanted), static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(s_Used.m_pObj)),
                s_UsedPin == WorldScript::PinId("m_bValue") ? "m_bValue" : WorldScript::PinName(s_UsedPin).c_str(), s_Attempts);
        else if (s_Gate.correction.Failed())
            CoopLog::Fmt(coop::LogLevel::Debug, "script", "host gate %016llx correction to %d had no effect after %u attempts", s_Key,
                int(*s_Wanted), s_Gate.correction.attempts);
    }
    if (!s_Parts.empty()) {
        ++m_GateRevision;
        for (size_t i = 0; i < s_Parts.size(); ++i)
            Tell("Coop_Gate", std::to_string(m_GateRevision) + " " + std::to_string(i) + " " +
                std::to_string(s_Parts.size()) + "\n" + s_Parts[i]);
    }
}

void SdkWorld::UpdateTalkAuthority(const DriverReady& p_Ready) {
    const bool s_Solo = m_StoryProbe.enabled && !m_PresenceSynced && WorldScript::Shared();
    if (!ScriptSharedWithPeer() && !s_Solo) {
        if (!m_DirectedActors.empty() || !m_TalkEvents.empty())
            ResetStoryAuthority();
        return;
    }
    WorldScript::SetTalkAuthority(true);
    const auto s_Unavailable = [&] {
        if (!s_Solo)
            Notify("Conversation unavailable. Move closer and try again.");
    };
    for (const auto& [s_Key, s_Sequence] : WorldScript::TakeTalkResets()) {
        for (auto& [s_Id, s_Actor] : m_DirectedActors)
            s_Actor.ObserveReset(s_Key, s_Sequence);
        m_NextGateRefresh = 0;
    }
    const auto s_Send = [&](char p_Command, uint64_t p_Key, uint64_t p_Id, uint32_t p_Serial, uint32_t p_Token = 0) {
        auto s_Data = std::string(1, p_Command) + " " + std::to_string(p_Key) + " " +
            std::to_string(p_Id) + " " + std::to_string(p_Serial);
        if (p_Token)
            s_Data += " " + std::to_string(p_Token);
        if (!s_Solo)
            Tell("Coop_Talk", std::move(s_Data));
        CoopLog::Fmt(coop::LogLevel::Debug, "script", "talk %c actor %016llx prompt %016llx serial %u token %u",
            p_Command, p_Id, p_Key, p_Serial, p_Token);
    };
    const auto s_Distance = [&](uint64_t p_Id) {
        auto* s_Actor = FindNpc(p_Id);
        coop::Transform s_Local, s_At;
        if (!s_Actor || !s_Actor->m_bEnabled || ActorDown(s_Actor) || !GetLocalAvatar(s_Local) || !ActorTransform(s_Actor, s_At))
            return -1.f;
        return coop::Distance(s_Local.pos, s_At.pos);
    };
    const auto s_Available = [&](const StoryTalk& p_Talk, bool p_Local, bool p_IgnoreBlocked = false) {
        // An unreadable termination flag must not silently disable every prompt
        // in the mission; native enable conditions still gate local presses.
        return (p_IgnoreBlocked || !p_Talk.blocked) && !CastReserved(p_Talk) &&
            !ReadScriptBool(p_Talk.terminated, p_Talk.terminationProperty).value_or(false) &&
            std::ranges::all_of(p_Talk.requiredStates, [](const ZEntityRef& p_State) {
                return p_State && ReadScriptBool(p_State, "m_bIsCurrent") == true;
            }) && (!p_Local || std::ranges::all_of(p_Talk.conditions, MissionPresence::Evaluate));
    };
    const auto s_ReachedDestination = [](const StoryTalk& p_Talk, const DirectedActor& p_Actor) {
        StoryAuthority::DestinationChange s_Change;
        for (size_t i = 0; i < p_Talk.destinations.size(); ++i)
            s_Change.Observe(i, p_Actor.before[p_Talk.values.size() + i],
                ReadScriptBool(p_Talk.destinations[i], "m_bIsCurrent"));
        const auto s_Index = s_Change.Unique();
        return s_Index ? p_Talk.destinations[*s_Index] : ZEntityRef {};
    };
    const auto s_Publish = [&](const StoryTalk& p_Talk, DirectedActor& p_Actor, bool p_Done) {
        p_Actor.verifying = false;
        WorldScript::ArmTalk(p_Talk.scene, 0);
        if (!m_WorldHost && p_Actor.guest) {
            p_Actor.report.Start(p_Done, m_Now);
            s_Send(p_Actor.report.command, p_Talk.request, p_Talk.actor, p_Actor.serial);
            return;
        }
        p_Actor.Commit(p_Talk.request, p_Actor.serial, [=] { return p_Done; });
        if (p_Done)
            p_Actor.completedDestination = s_ReachedDestination(p_Talk, p_Actor);
        if (m_WorldHost && p_Done && p_Actor.completedDestination)
            p_Actor.ConfirmChoice(p_Talk.request);
        CoopLog::Fmt(coop::LogLevel::Debug, "script", "talk result %c actor %016llx serial %u replay failed=0",
            p_Done ? 'D' : 'C', p_Talk.actor, p_Actor.serial);
        if (m_WorldHost) {
            p_Actor.result = p_Actor.Result(p_Talk.request);
            m_NextGateRefresh = m_NextMissionFlagScan = 0;
        }
    };
    const auto s_Finish = [&](const StoryTalk& p_Talk, DirectedActor& p_Actor, bool p_Done) {
        if (!p_Done) {
            s_Publish(p_Talk, p_Actor, false);
            return;
        }
        if (p_Actor.verifying)
            return; // A retransmitted report must not run the completion fork twice.
        const bool s_Local = p_Actor.guest != m_WorldHost;
        if (!s_Local) {
            // A synchronous reset from the native completion fork must win.
            p_Actor.ObserveDone(WorldScript::TalkCompletionCursor());
            const WorldScript::ReplayScope s_Replay;
            // The stock fork clears activation, fires OnDone, releases the speaker
            // and terminates one-shot variants. A bare output bypasses those effects.
            if (!p_Talk.finish || !SignalMissionPin(p_Talk.finish, WorldScript::PinId("In"), {}, true)) {
                CoopLog::Fmt(coop::LogLevel::Warn, "script", "talk fork failed prompt %016llx serial %u", p_Talk.request, p_Actor.serial);
                s_Publish(p_Talk, p_Actor, false);
                return;
            }
        }
        p_Actor.verifying = true;
        p_Actor.verifyUntil = m_Now + 1.5;
    };
    const auto s_Start = [&](const StoryTalk& p_Talk, DirectedActor& p_Actor, uint32_t p_Token) {
        p_Actor.StartAttempt(p_Talk.cast, p_Token, m_Now, s_Solo);
        p_Actor.completedDestination = {};
        p_Actor.before.clear();
        for (const auto& s_Value : p_Talk.values)
            p_Actor.before.push_back(ReadScriptBool(s_Value, "m_bValue"));
        for (const auto& s_State : p_Talk.destinations)
            p_Actor.before.push_back(ReadScriptBool(s_State, "m_bIsCurrent"));
        const auto s_Press = p_Actor.press;
        p_Actor.press = {};
        if (m_WorldHost)
            s_Send(p_Actor.guest ? 'G' : 'H', p_Talk.request, p_Talk.actor, p_Actor.serial, p_Token);
        if (!m_WorldHost && !p_Actor.guest)
            s_Send('A', p_Talk.request, p_Talk.actor, p_Actor.serial);
        if (p_Actor.guest == m_WorldHost)
            return;
        if (!m_WorldHost && !s_Press.Valid(p_Talk.request, p_Token, m_Now, s_Distance(p_Talk.actor), s_Available(p_Talk, true))) {
            s_Unavailable();
            s_Finish(p_Talk, p_Actor, false);
            return;
        }
        // Capture the boundary before the activation input, which can finish synchronously.
        if (!m_WorldHost)
            s_Send('A', p_Talk.request, p_Talk.actor, p_Actor.serial);
        WorldScript::ArmTalk(p_Talk.scene, p_Actor.serial);
        const WorldScript::TalkGrant s_Grant(p_Talk.activated.m_pObj);
        const auto s_Input = [&](uint32_t p_Pin, bool p_Value) {
            ZObjectRef s_Data;
            if (p_Value)
                s_Data.Replace(true);
            return SignalMissionPin(p_Talk.activated, p_Pin, s_Data, true);
        };
        const uint32_t s_Pin = p_Talk.activationPin ? p_Talk.activationPin : WorldScript::PinId("SetTrue");
        bool s_Started = s_Input(s_Pin, s_Pin == WorldScript::PinId("SetValue"));
        for (const uint32_t s_Fallback : { WorldScript::PinId("SetTrue"), WorldScript::PinId("SetValue"),
                 WorldScript::PinId("SetCurrent"), WorldScript::PinId("Activate"), WorldScript::PinId("Trigger"),
                 WorldScript::PinId("Start") })
            if (!s_Started && s_Fallback != s_Pin)
                s_Started = s_Input(s_Fallback, s_Fallback == WorldScript::PinId("SetValue"));
        CoopLog::Fmt(coop::LogLevel::Debug, "script", "talk activation %016llx scene=%016llx serial=%u dispatched=%d",
            p_Talk.request, p_Talk.scene, p_Actor.serial, int(s_Started));
        if (!s_Started) {
            s_Unavailable();
            s_Finish(p_Talk, p_Actor, false);
        }
    };

    for (const auto& s_Event : m_TalkEvents) {
        if (!m_WorldHost && s_Event.command == 'N') {
            const auto s_It = m_DirectedActors.find(s_Event.actor);
            if (s_It != m_DirectedActors.end() && s_It->second.RejectPress(s_Event.request, s_Event.token))
                s_Unavailable();
            continue;
        }
        const auto s_Talk = std::ranges::find(m_StoryTalks, s_Event.request, &StoryTalk::request);
        if (s_Talk == m_StoryTalks.end() || s_Talk->actor != s_Event.actor) {
            if (m_WorldHost && s_Event.command == 'R')
                s_Send('N', s_Event.request, s_Event.actor, s_Event.serial, s_Event.token);
            if (!m_WorldHost && s_Event.command == 'G')
                s_Send('C', s_Event.request, s_Event.actor, s_Event.serial);
            continue;
        }
        auto& s_Actor = m_DirectedActors[s_Event.actor];
        if (s_Event.command == 'S') {
            s_Actor.SyncIdle(s_Event.serial);
        }
        else if (m_WorldHost && s_Event.command == 'A') {
            s_Actor.Acknowledge(s_Event.request, s_Event.serial);
            s_Actor.result.Acknowledge(s_Event.request, s_Event.serial);
        }
        else if (m_WorldHost && s_Event.command == 'R') {
            if (s_Actor.pending && s_Actor.pending->key == s_Event.request && s_Actor.pending->token == s_Event.token)
                continue;
            if (s_Actor.IsRetryOfGrant(true, s_Event.serial)) {
                // A retry only resends the original offer. It cannot replace a live attempt.
                if (s_Actor.prompt == s_Event.request && s_Actor.token == s_Event.token)
                    s_Send('G', s_Actor.prompt, s_Event.actor, s_Actor.serial, s_Actor.token);
                continue;
            }
            if (!s_Actor.prompt && s_Event.serial < s_Actor.serial) {
                s_Send('S', s_Event.request, s_Event.actor, s_Actor.serial);
                continue;
            }
            if (!s_Available(*s_Talk, false) || !s_Actor.Request(s_Event.request, true, s_Event.serial,
                    s_Event.token, s_Talk->cast, m_Now)) {
                s_Send('N', s_Event.request, s_Event.actor, s_Event.serial, s_Event.token);
                CoopLog::Fmt(coop::LogLevel::Debug, "script", "talk request rejected actor %016llx prompt %016llx serial %u",
                    s_Event.actor, s_Event.request, s_Event.serial);
            }
        }
        else if (!m_WorldHost && (s_Event.command == 'G' || s_Event.command == 'H')) {
            if (s_Actor.Accept(s_Event.request, s_Event.command == 'G', s_Event.serial))
                s_Start(*s_Talk, s_Actor, s_Event.token);
            else if (s_Actor.prompt == s_Event.request && s_Actor.serial == s_Event.serial)
                s_Send('A', s_Event.request, s_Event.actor, s_Event.serial);
        }
        else if (s_Event.command == 'D' || s_Event.command == 'C') {
            if (m_WorldHost && s_Event.command == 'D' && !s_Actor.accepted && s_Actor.prompt)
                continue;
            if (s_Actor.prompt != s_Event.request || s_Actor.serial != s_Event.serial) {
                if (!m_WorldHost && s_Event.command == 'C' && s_Actor.ObserveIdleCancellation(s_Event.serial)) {
                    s_Actor.timedOutRequest = 0;
                    s_Actor.completedDestination = {};
                    continue;
                }
                if (m_WorldHost && s_Actor.result.serial == s_Event.serial && s_Actor.result.key == s_Event.request)
                    m_NextGateRefresh = 0; // resend a lost result without replay
                else if (!m_WorldHost && s_Actor.timedOutRequest == s_Event.request && s_Actor.AcceptsLateResult(s_Event.serial)) {
                    // The host result repeated after this side's report timed out.
                    s_Actor.timedOutRequest = 0;
                    s_Actor.report = {};
                    if (s_Event.command == 'D') {
                        s_Actor.completedDestination = s_ReachedDestination(*s_Talk, s_Actor);
                        CoopLog::Fmt(coop::LogLevel::Debug, "script",
                            "talk result D actor %016llx serial %u applied after timeout", s_Event.actor, s_Event.serial);
                    }
                }
                continue;
            }
            if (!m_WorldHost && s_Actor.guest) {
                s_Actor.End(s_Event.request, s_Event.serial);
                s_Actor.report = {};
                if (s_Event.command == 'D')
                    s_Actor.completedDestination = s_ReachedDestination(*s_Talk, s_Actor);
            }
            else if (!m_WorldHost || s_Actor.guest)
                s_Finish(*s_Talk, s_Actor, s_Event.command == 'D');
        }
    }
    m_TalkEvents.clear();

    for (const auto s_Key : WorldScript::TakeTalkRequests()) {
        const auto s_Drop = [&](const char* p_Why) {
            CoopLog::Fmt(coop::LogLevel::Debug, "script", "talk request %016llx dropped: %s", s_Key, p_Why);
        };
        const auto s_Talk = std::ranges::find(m_StoryTalks, s_Key, &StoryTalk::request);
        if (s_Talk == m_StoryTalks.end()) {
            s_Drop("no such prompt");
            continue;
        }
        if (!s_Talk->actor) {
            s_Drop("actor unresolved");
            continue;
        }
        if (!s_Available(*s_Talk, true)) {
            s_Drop((s_Talk->blocked ? "prompt blocked" : ReadScriptBool(s_Talk->terminated, s_Talk->terminationProperty).value_or(false)
                ? "already terminated" : "required state or local condition unmet"));
            continue;
        }
        auto& s_Actor = m_DirectedActors[s_Talk->actor];
        if (s_Actor.ReservedKey()) {
            s_Drop("another prompt is active on the actor");
            continue;
        }
        if (s_Actor.press.key && m_Now >= s_Actor.press.at && m_Now - s_Actor.press.at <= 2.0) {
            s_Drop(s_Actor.press.key == s_Key ? "already waiting for the host's decision" : "another prompt is waiting for the host's decision");
            continue;
        }
        if (!m_WorldHost) {
            const float s_Range = s_Distance(s_Talk->actor);
            if (s_Range < 0) {
                s_Drop("distance to actor unavailable");
                continue;
            }
            if (++m_NextPress == 0)
                ++m_NextPress;
            s_Actor.press = { s_Key, m_NextPress, m_Now, s_Range };
            s_Send('R', s_Key, s_Talk->actor, s_Actor.serial, m_NextPress);
        }
        else if (!s_Actor.Request(s_Key, false, s_Actor.serial, 0, s_Talk->cast, m_Now, s_Distance(s_Talk->actor)))
            s_Unavailable();
    }

    // Reserve first so the next ownership decision can move the entire cast
    // to the host. No grant, activation or serial change until all are ready.
    for (auto& [s_Id, s_Actor] : m_DirectedActors) {
        if (s_Actor.ExpirePress(m_Now))
            s_Unavailable();
        if (!s_Actor.pending)
            continue;
        const auto s_Request = *s_Actor.pending;
        const auto s_Talk = std::ranges::find(m_StoryTalks, s_Request.key, &StoryTalk::request);
        const float s_Range = s_Request.guest ? 0.f : s_Distance(s_Id);
        const bool s_Valid = s_Talk != m_StoryTalks.end() && s_Talk->actor == s_Id &&
            s_Talk->cast == s_Actor.cast && s_Range >= 0 && s_Range <= s_Request.distance + .5f &&
            s_Available(*s_Talk, !s_Request.guest);
        const auto s_Decision = s_Actor.Advance(m_Now, s_Valid, [&](uint64_t p_Id) {
            return s_Solo || (p_Ready(p_Id) && CanDriveNpc(FindNpc(p_Id)) && !m_SessionPuppets.contains(p_Id));
        });
        if (s_Decision == StoryAuthority::GrantDecision::Granted)
            s_Start(*s_Talk, s_Actor, s_Request.token);
        else if (s_Decision == StoryAuthority::GrantDecision::Refused) {
            if (s_Request.guest)
                s_Send('N', s_Request.key, s_Id, s_Actor.serial, s_Request.token);
            else
                s_Unavailable();
        }
    }
    const bool s_Waiting = std::ranges::any_of(m_DirectedActors, [&](const auto& p_Entry) {
        return p_Entry.second.ShowWaiting(m_Now);
    });
    {
        std::lock_guard s_Lock(m_ToastMutex);
        if (!s_Waiting)
            m_TalkWaitingAt = -1;
        else if (m_TalkWaitingAt < 0)
            m_TalkWaitingAt = m_Now;
    }

    const auto s_Done = WorldScript::TakeTalkCompletions();
    for (const auto& s_Event : s_Done)
        CoopLog::Fmt(coop::LogLevel::Debug, "script", "talk OnDone scene=%016llx serial=%u", s_Event.scene, s_Event.serial);
    for (auto& [s_Id, s_Actor] : m_DirectedActors) {
        // Drop the live state reference independently of confirmed choices.
        if (s_Actor.completedDestination && ReadScriptBool(s_Actor.completedDestination, "m_bIsCurrent") == false)
            s_Actor.completedDestination = {};
        if (!s_Actor.prompt)
            continue;
        const auto s_Talk = std::ranges::find(m_StoryTalks, s_Actor.prompt, &StoryTalk::request);
        if (s_Talk == m_StoryTalks.end())
            continue;
        if (m_WorldHost && !s_Actor.accepted && m_Now >= s_Actor.nextGrant && m_Now < s_Actor.grantExpires) {
            s_Send(s_Actor.guest ? 'G' : 'H', s_Actor.prompt, s_Id, s_Actor.serial, s_Actor.token);
            s_Actor.nextGrant = m_Now + 0.4;
        }
        if (s_Talk->actor != s_Id || m_Now >= s_Actor.deadline ||
            (m_WorldHost && s_Actor.guest && !s_Actor.accepted && m_Now >= s_Actor.grantExpires) ||
            (s_Actor.report.command && !s_Actor.report.Waiting(m_Now))) {
            if (m_WorldHost) {
                auto s_Old = *s_Talk;
                s_Old.actor = s_Id;
                s_Finish(s_Old, s_Actor, false);
            }
            else {
                WorldScript::ArmTalk(s_Talk->scene, 0);
                if (s_Actor.report.command == 'D') {
                    s_Actor.timedOutRequest = s_Actor.prompt;
                    ClearGateExpectations(); // never restore pre-completion state after a lost commit
                }
                else if (s_Actor.guest)
                    s_Send('C', s_Actor.prompt, s_Id, s_Actor.serial);
                s_Actor.End(s_Actor.prompt, s_Actor.serial);
                s_Actor.report = {};
            }
            continue;
        }
        if (s_Actor.verifying) {
            const bool s_Active = ReadScriptBool(s_Talk->activated, "m_bValue").value_or(false) ||
                ReadScriptBool(s_Talk->playing, "m_bIsCurrent").value_or(false);
            size_t s_Index = 0;
            bool s_Changed = false, s_Expected = false;
            const auto s_Check = [&](const ZEntityRef& p_Value, bool p_State) {
                const auto s_Was = s_Actor.before[s_Index++];
                if (!s_Was || (p_State && *s_Was))
                    return;
                s_Expected = true;
                const auto s_Now = ReadScriptBool(p_Value, p_State ? "m_bIsCurrent" : "m_bValue");
                if (s_Now && s_Was != s_Now)
                    s_Changed = true;
            };
            for (const auto& s_Value : s_Talk->values)
                s_Check(s_Value, false);
            for (const auto& s_State : s_Talk->destinations)
                s_Check(s_State, true);
            // The host validates mission outcomes. On the guest a controller
            // may legitimately need the ensuing authoritative correction.
            const bool s_Unterminated = s_Talk->lambic &&
                !ReadScriptBool(s_Talk->terminated, s_Talk->terminationProperty).value_or(false);
            const auto s_Result = StoryAuthority::VerifyOutcome(s_Active || s_Unterminated, m_WorldHost && s_Expected,
                s_Changed, m_Now >= s_Actor.verifyUntil);
            if (s_Result != StoryAuthority::Outcome::Waiting) {
                const bool s_Ok = s_Result == StoryAuthority::Outcome::Complete;
                CoopLog::Fmt(s_Ok ? coop::LogLevel::Debug : coop::LogLevel::Warn, "script",
                    "talk verify %016llx serial %u active=%d unterminated=%d expected=%d changed=%d ok=%d",
                    s_Talk->request, s_Actor.serial, int(s_Active), int(s_Unterminated), int(s_Expected), int(s_Changed), int(s_Ok));
                s_Publish(*s_Talk, s_Actor, s_Ok);
            }
            continue;
        }
        if (s_Actor.report.Retry(m_Now))
            s_Send(s_Actor.report.command, s_Actor.prompt, s_Id, s_Actor.serial);
        if (s_Actor.guest == m_WorldHost || s_Actor.report.command)
            continue;
        const auto s_Completion = std::ranges::find_if(s_Done, [&](const auto& p_Event) {
            return p_Event.ForGrant(s_Talk->scene, s_Actor.serial);
        });
        if (s_Completion != s_Done.end()) {
            s_Actor.ObserveDone(s_Completion->sequence);
            s_Finish(*s_Talk, s_Actor, true);
        }
        else if (ReadScriptBool(s_Talk->playing, "m_bIsCurrent").value_or(false)) {
            // Some blueprints forward OnDone but do not expose OnStart.
            WorldScript::ObserveTalkPlaying(s_Talk->scene, s_Actor.serial);
            s_Actor.inactiveSince = -1;
        }
        else if (ReadScriptBool(s_Talk->activated, "m_bValue").value_or(false))
            s_Actor.inactiveSince = -1;
        else if (s_Actor.inactiveSince < 0)
            s_Actor.inactiveSince = m_Now;
        else if (m_Now - s_Actor.inactiveSince > 0.5)
            s_Finish(*s_Talk, s_Actor, false);
    }
}

void SdkWorld::UpdateMissionPresence() {
    const bool s_Share = WorldScript::Shared();

    for (auto& [s_Key, s_Binding] : m_Presence) {
        bool s_Local;
        if (s_Binding.talk) {
            const auto& s_Talk = m_StoryTalks[*s_Binding.talk];
            // The grant blocks every sibling. While a native conversation runs
            // here its own busy state is shared too, and a termination disables
            // only its own prompt until the template explicitly resets it.
            s_Local = MissionPresence::TalkBlocked(ReadScriptBool(s_Talk.activated, "m_bValue").value_or(false),
                ReadScriptBool(s_Talk.playing, "m_bIsCurrent").value_or(false),
                ReadScriptBool(s_Talk.terminated, s_Talk.terminationProperty).value_or(false));
        }
        else
            s_Local = MissionPresence::ReadLocal(s_Binding.condition, s_Binding.kind);
        s_Binding.state.local = s_Local;
        if (m_PresenceSynced && s_Share && s_Binding.state.TakeLocal(s_Local))
            Tell("Coop_Presence", WorldScript::Encode({ s_Key, WorldScript::PinId("OnValue"), WorldScript::Value_Bool, s_Local ? 1u : 0u }));
    }

    if (!m_PresenceSynced || !s_Share) {
        m_PendingPresence.clear();
        for (const auto& [s_Key, s_Binding] : m_Presence)
            if (s_Binding.state.peer)
                m_PendingPresence.emplace_back(s_Key, false);
    }

    const WorldScript::ReplayScope s_Replay;
    for (const auto& [s_Key, s_Active] : m_PendingPresence) {
        const auto s_It = m_Presence.find(s_Key);
        if (s_It == m_Presence.end())
            continue;

        auto& s_Binding = s_It->second;
        if (s_Binding.state.peer == s_Active)
            continue;

        const bool s_Edge = s_Binding.state.SetPeer(s_Active);
        if (!s_Binding.talk)
            MissionPresence::SetPeer(s_Binding.condition, s_Active);
        if (s_Edge)
            for (const auto& s_Input : s_Binding.inputs)
                if (s_Input.entered == s_Active) {
                    ZObjectRef s_Data;
                    if (s_Input.pin == WorldScript::PinId("SetValue"))
                        s_Data.Replace(s_Input.value);
                    SignalMissionPin(s_Input.target, s_Input.pin, s_Data, true);
                }
    }
    m_PendingPresence.clear();
    std::unordered_map<size_t, PresenceBinding*> s_TalkPresence;
    for (auto& [s_Key, s_Binding] : m_Presence)
        if (s_Binding.talk)
            s_TalkPresence.emplace(*s_Binding.talk, &s_Binding);
    for (size_t s_Index = 0; s_Index < m_StoryTalks.size(); ++s_Index) {
        auto& s_Talk = m_StoryTalks[s_Index];
        const auto s_Presence = s_TalkPresence.find(s_Index);
        auto* s_Binding = s_Presence == s_TalkPresence.end() ? nullptr : s_Presence->second;
        const auto s_Actor = s_Talk.actor ? m_DirectedActors.find(s_Talk.actor) : m_DirectedActors.end();
        const bool s_ActivePrompt = s_Actor != m_DirectedActors.end() && s_Actor->second.prompt;
        const bool s_AtDestination = s_Talk.actor && s_Talk.consumedFor == s_Talk.actor;
        const bool s_Reserved = CastReserved(s_Talk);
        const bool s_Busy = s_Reserved || s_AtDestination || (s_Actor != m_DirectedActors.end() &&
            s_Actor->second.Blocks(s_Talk.request, m_WorldHost, false, s_Talk.observedActive));
        const bool s_PeerBlocked = s_Binding && s_Binding->state.peer;
        const bool s_Blocked = StoryAuthority::ShouldBlockTalk(ScriptSharedWithPeer() || m_StoryProbe.enabled, s_Share, s_Busy, s_PeerBlocked);
        const char* s_Reason = !s_Blocked ? "cleared" : s_ActivePrompt || s_Reserved ? "active grant" :
            s_Busy ? "completed destination" : "partner state";
        const bool s_ReasonChanged = s_Blocked && s_Reason != s_Talk.blockReason;
        if (s_Blocked != s_Talk.blocked || s_ReasonChanged) {
            const bool s_Changed = s_Blocked != s_Talk.blocked;
            s_Talk.blocked = s_Blocked;
            s_Talk.blockReason = s_Blocked ? s_Reason : nullptr;
            if (s_Changed) {
                if (s_Binding)
                    MissionPresence::SetPeer(s_Binding->condition, s_Blocked);
                WorldScript::SetPeerTalkBlocked(s_Talk.activated.m_pObj, s_Blocked);
            }
            CoopLog::Fmt(coop::LogLevel::Debug, "script",
                "talk prompt %016llx %s actor %016llx serial %u reason=%s active=%016llx completed=%016llx",
                s_Talk.request, s_Blocked ? "blocked" : "released", s_Talk.actor,
                s_Actor != m_DirectedActors.end() ? s_Actor->second.serial : 0, s_Reason,
                static_cast<unsigned long long>(s_Actor != m_DirectedActors.end() ? s_Actor->second.prompt : 0),
                static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(
                    s_Actor != m_DirectedActors.end() ? s_Actor->second.completedDestination.m_pObj : nullptr)));
        }
    }
}

void SdkWorld::RememberScriptPin(const WorldScript::Fired& p_Pin) {
    if (!WorldScript::Restorable(p_Pin))
        return;

    const auto s_Previous = std::find_if(m_ScriptState.begin(), m_ScriptState.end(), [&](const auto& p_Entry) {
        return p_Entry.key == p_Pin.key && p_Entry.pin == p_Pin.pin;
    });

    if (s_Previous != m_ScriptState.end()) {
        if (s_Previous->kind == p_Pin.kind && s_Previous->bits == p_Pin.bits)
            return;

        m_ScriptState.erase(s_Previous);
    }

    if (m_ScriptState.size() < 1536)
        m_ScriptState.push_back(p_Pin);
}

namespace {
bool SignalMissionPin(const ZEntityRef& p_Ref, uint32_t p_Pin, const ZObjectRef& p_Data, bool p_Input) noexcept {
    __try {
        if (p_Input) {
            // The engine invokes void handlers. Its dispatch return register is not a success result.
            if (!HasMissionInput(p_Ref, p_Pin) || WorldScript::BlocksReplay(p_Ref.m_pObj, p_Pin))
                return false;
            p_Ref.SignalInputPin(p_Pin, p_Data);
        }
        else {
            p_Ref.SignalOutputPin(p_Pin, p_Data);
        }
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

}

bool SdkWorld::ApplyPeerScriptPin(const WorldScript::Fired& p_Pin, bool p_Restoring, std::optional<uint64_t> p_VoiceSpeaker) {
    // The voice log: one line for each partner's line, saying what became of it.
    const auto s_VoiceLog = [&](const char* p_Format, auto... p_Args) {
        if (!p_VoiceSpeaker)
            return;
        char s_Text[600];
        std::snprintf(s_Text, sizeof(s_Text), p_Format, p_Args...);
        CoopLog::Fmt(coop::LogLevel::Debug, "voice", "partner's line %016llx (speaker %016llx): %s", static_cast<unsigned long long>(p_Pin.key),
            static_cast<unsigned long long>(*p_VoiceSpeaker), s_Text);
    };
    m_VoiceWait = nullptr;

    if (!WorldScript::Shared())
        return true;

    if (!m_DoorsFound) {
        m_VoiceWait = "the mission's interactions not found yet";
        return false;
    }

    std::string s_Name;
    uint32_t s_TargetPin = 0;
    // An ordinary pin (including a rejoin snapshot) cannot bypass host selection.
    if (ScriptSharedWithPeer() && (m_StoryGates.contains(p_Pin.key) ||
        std::ranges::any_of(m_StoryTalks, [&](const auto& p_Talk) { return p_Talk.scene == p_Pin.key && p_Talk.actor; })))
        return true;
    auto s_Replay = WorldScript::PrepareReplay(p_Pin, s_Name, s_TargetPin);
    if (s_Replay == WorldScript::Replay::Skip) {
        s_VoiceLog("skipped: not shared here, or this game already played it in the last 1.5 s");
        RememberScriptPin(p_Pin);
        return true;
    }

    if (s_Replay == WorldScript::Replay::Missing) {
        s_VoiceLog("skipped: no such line in this game");
        BlackBox::Note("script", "partner's %s has no local entity %016llx", WorldScript::PinName(p_Pin.pin).c_str(),
            static_cast<unsigned long long>(p_Pin.key));
        return true;
    }

    if (p_VoiceSpeaker.has_value() != WorldScript::IsVoice(p_Pin) || (p_Restoring && !WorldScript::Restorable(p_Pin))) {
        s_VoiceLog("skipped: not a voice cue in this game");
        return true;
    }

    const auto s_Target = m_ScriptRefs.find(p_Pin.key);
    if (s_Target == m_ScriptRefs.end() || !s_Target->second) {
        m_VoiceWait = "the line's entity not found here";
        return false;
    }

    VoiceEmitter* s_Voice = nullptr;
    ZEntityRef s_Speaker;
    int32_t s_HandleBefore = -1;
    if (p_VoiceSpeaker) {
        const auto s_Emitter = m_VoiceEmitters.find(p_Pin.key);
        if (s_Emitter == m_VoiceEmitters.end()) {
            s_VoiceLog("skipped: not a line this game watches");
            return true;
        }

        s_Voice = &s_Emitter->second;
        s_HandleBefore = s_Voice->narration ? -1 : ReadVoiceHandle(s_Voice->entity, m_VoiceHandleOffset);
        if (!s_Voice->narration && s_HandleBefore >= 0) {
            s_VoiceLog("skipped: this game's scene holds the line (handle %d)", s_HandleBefore);
            return true; // the native scene already owns the line
        }

        if (*p_VoiceSpeaker) {
            auto* s_Actor = FindNpc(*p_VoiceSpeaker);
            if (!s_Actor) {
                m_VoiceWait = "the speaker NPC not found here";
                return false;
            }
            s_Actor->GetID(s_Speaker);
        }
    }

    if (const auto s_Active = m_StoryActivity.find(p_Pin.key); s_Active != m_StoryActivity.end() &&
        ReadScriptBool(s_Active->second.state, s_Active->second.property).value_or(false)) {
        if (p_Pin.pin == WorldScript::PinId("OnStart")) {
            s_VoiceLog("skipped: its scene is already playing in this game");
            return true;
        }
        // Both stock screenplay templates expose Done. Finishing the live copy also releases its roles.
        s_TargetPin = WorldScript::PinId("Done");
        s_Replay = WorldScript::Replay::Input;
    }

    ZObjectRef s_Data;
    switch (p_Pin.kind) {
        case WorldScript::Value_Int32: s_Data.Replace(std::bit_cast<int32>(p_Pin.bits)); break;
        case WorldScript::Value_Bool: s_Data.Replace(p_Pin.bits != 0); break;
        case WorldScript::Value_Float: s_Data.Replace(std::bit_cast<float32>(p_Pin.bits)); break;
        case WorldScript::Value_UInt32: s_Data.Replace(p_Pin.bits); break;
        case WorldScript::Value_Hero:
            if (!m_Partner)
                return false;
            s_Data.Replace(m_Partner);
            break;
        case WorldScript::Value_NullEntity: s_Data.Replace(ZEntityRef()); break;
    }

    const ZEntityRef s_Ref = s_Target->second;
    const BlackBox::Guarded s_Guarded("replaying a partner's mission interaction");
    const WorldScript::ReplayScope s_Scope;
    bool s_Applied;

    if (p_Pin.key == m_IngramPhotoOfferKey) {
        const auto s_Spawner = m_ScriptRefs.find(m_IngramPhotoSpawnerKey);
        s_Applied = m_LocalQuestItems.contains(MissionGraph::c_IngramPhoto) || m_PeerQuestItems.contains(MissionGraph::c_IngramPhoto) ||
            (s_Spawner != m_ScriptRefs.end() && SignalMissionPin(s_Spawner->second, Hash::Crc32("SpawnItem"), {}, true));
    }
    else if (s_Voice) {
        const SpeechBinding s_Actor(s_Speaker);
        auto* s_Binding = s_Actor && !s_Voice->narration ? LineBinding(s_Voice->entity) : nullptr;
        const char* s_OwnBinding = s_Voice->narration ? "narration" : SpeakerBindingKind(s_Voice->entity);
        SpeechBinding s_Original;
        if (s_Binding) {
            s_Original = *s_Binding;
            *s_Binding = s_Actor;
        }
        WorldScript::StartPeerVoice(s_Voice->entity.m_pObj, s_Voice->narration);
        s_Applied = SignalMissionPin(s_Ref, s_TargetPin, s_Data, s_Replay == WorldScript::Replay::Input);
        if (s_Binding && s_Binding->m_entityRef == s_Actor.m_entityRef)
            *s_Binding = s_Original;
        if (!s_Voice->narration)
            s_Voice->handle = ReadVoiceHandle(s_Voice->entity, m_VoiceHandleOffset);
        if (!s_Applied)
            WorldScript::StopPeerVoice(s_Voice->entity.m_pObj);
        if (s_Applied && !s_Voice->narration)
            WorldScript::TagPeerVoice(s_Voice->entity.m_pObj, s_Voice->handle);
        // Whether the line then starts here is told by the handle polling (UpdateScriptSync).
        s_Voice->replayed = s_Applied && !s_Voice->narration && m_PresenceSynced && m_VoiceHandleOffset;
        coop::Transform s_Local;
        const bool s_HaveLocal = GetLocalAvatar(s_Local);
        s_VoiceLog("%s %s; handle %d -> %d; speaker %s; %s", s_Voice->narration ? "Trigger" : "Start",
            s_Applied ? "signalled" : "refused", s_HandleBefore, s_Voice->narration ? -1 : s_Voice->handle,
            s_Binding ? "the partner's NPC, bound for the Start" :
                (s_Actor && !s_Voice->narration ? "given, but the line has no binding to swap it into" : "this game's own binding"),
            SpeakerDistance(s_Voice->narration ? nullptr : (s_Actor ? s_Actor.m_entityRef.QueryInterface<ZActor>() : ResolvedSpeaker(s_Voice->entity)),
                s_HaveLocal, s_Local.pos).c_str());
        if (!s_Binding)
            s_VoiceLog("this game's own binding: %s", s_OwnBinding);
    }
    else if (s_Replay == WorldScript::Replay::Input && (s_TargetPin == WorldScript::PinId("SetTrue") ||
        s_TargetPin == WorldScript::PinId("SetFalse") || s_TargetPin == WorldScript::PinId("SetCurrent"))) {
        const auto s_Current = ReadScriptBool(s_Ref, s_TargetPin == WorldScript::PinId("SetCurrent") ? "m_bIsCurrent" : "m_bValue");
        const bool s_Wanted = s_TargetPin != WorldScript::PinId("SetFalse");
        s_Applied = s_Current == s_Wanted || SignalMissionPin(s_Ref, s_TargetPin, {}, true);
        if (!s_Applied && s_TargetPin != WorldScript::PinId("SetCurrent"))
            if (const auto s_Writers = m_ValueWriters.find(s_Ref.m_pObj); s_Writers != m_ValueWriters.end())
                for (const auto& s_Writer : s_Writers->second) {
                    if ((s_Writer.pin == WorldScript::PinId("SetTrue") && !s_Wanted) ||
                        (s_Writer.pin == WorldScript::PinId("SetFalse") && s_Wanted))
                        continue;
                    const bool s_Values = s_Writer.pin == WorldScript::PinId("SetValue");
                    if (!s_Values && s_Writer.pin != s_TargetPin)
                        continue;
                    ZObjectRef s_PinData;
                    if (s_Values)
                        s_PinData.Replace(s_Wanted);
                    if (SignalMissionPin(s_Writer.entity, s_Writer.pin, s_PinData, true)) {
                        s_Applied = true;
                        break;
                    }
                }
    }
    else {
        s_Applied = SignalMissionPin(s_Ref, s_TargetPin, s_Data, s_Replay == WorldScript::Replay::Input);
    }

    if (s_Applied) {
        WorldScript::CommitReplay(p_Pin);
        RememberScriptPin(p_Pin);
        BlackBox::Note("script", "replayed partner's %s of '%s'", WorldScript::PinName(p_Pin.pin).c_str(), s_Name.c_str());
    }
    return s_Applied;
}

void SdkWorld::UpdatePeerVoices() {
    if (!m_InScene || !m_DoorsFound)
        return;
    std::erase_if(m_PendingVoices, [&](PendingVoice& p_Pending) {
        if (m_Now >= p_Pending.until) {
            CoopLog::Fmt(coop::LogLevel::Debug, "voice", "partner's line %016llx (speaker %016llx): dropped after 1.5 s: %s",
                static_cast<unsigned long long>(p_Pending.cue.pin.key), static_cast<unsigned long long>(p_Pending.cue.speaker), p_Pending.waiting);
            return true;
        }
        if (ApplyPeerScriptPin(p_Pending.cue.pin, false, p_Pending.cue.speaker))
            return true;
        p_Pending.waiting = m_VoiceWait ? m_VoiceWait : "not applied";
        return false;
    });
}

void SdkWorld::UpdatePeerMissionActions() {
    // The reliable stream preserves ordering. Keep the interaction behind its item while the
    // inventory request is pending, so conditions in the mission script see the newly granted item.
    for (size_t i = 0; i < 32 && m_InScene && !m_PendingMissionActions.empty(); ++i) {
        if (m_PendingMissionActions.front().retryAt > m_Now)
            break;
        auto s_Action = std::move(m_PendingMissionActions.front());
        m_PendingMissionActions.pop_front();

        if (m_Now >= s_Action.until) {
            if (s_Action.requested) {
                // Some rewards are virtual. The inventory API accepted these even if no world
                // item was available to confirm, so commit the placed prop and its story effects.
                CompletePeerQuestPickup(s_Action);
            }
            else if (!s_Action.questItem.empty()) {
                BlackBox::Note("quest", "timed out waiting for pickup %s", s_Action.questItem.c_str());
            }
            else {
                BlackBox::Note("script", "timed out replaying %s on %016llx", WorldScript::PinName(s_Action.pin.pin).c_str(),
                    static_cast<unsigned long long>(s_Action.pin.key));
            }

            continue;
        }

        const bool s_Done = s_Action.questItem.empty() ? ApplyPeerScriptPin(s_Action.pin, s_Action.restoring) : ApplyPeerQuestItem(s_Action);

        if (!s_Done && m_InScene) {
            s_Action.retryAt = m_Now + 0.1;
            m_PendingMissionActions.push_front(std::move(s_Action));
            break;
        }
    }
}

// Test channel. script list [n] | goto <key> | fire <key> <pin> | stats | share 0/1
//   | lines [n]: the nearest dialogue lines and narration, keys in hex, with how each speaker resolves here
//   | voice <key> [speaker]: as if the partner's game had sent that line's cue (hex, as the voice log prints them)
std::string SdkWorld::ScriptTest(const std::string& p_Arg) {
    std::istringstream s_Args(p_Arg);
    std::string s_What;
    s_Args >> s_What;

    if (!m_DoorsFound && m_InScene)
        FindDoors();

    coop::Transform s_Local;
    const bool s_Have = GetLocalAvatar(s_Local);

    if (s_What == "list") {
        size_t s_Max = 12;
        s_Args >> s_Max;
        auto s_List = WorldScript::List();
        const auto s_Dist = [&](const WorldScript::Watched& w) {
            return w.hasPos && s_Have ? coop::Distance({ w.pos[0], w.pos[1], w.pos[2] }, s_Local.pos) : 1e6f;
        };
        std::sort(s_List.begin(), s_List.end(), [&](const auto& a, const auto& b) { return s_Dist(a) < s_Dist(b); });
        std::string s_Out = "script: " + WorldScript::Describe();

        for (size_t i = 0; i < s_List.size() && i < s_Max; ++i) {
            char s_Text[200];
            std::snprintf(s_Text, sizeof(s_Text), "\nscript: #%zu key %llu type %x %s '%s' %.1f m", i, static_cast<unsigned long long>(s_List[i].key),
                s_List[i].type, s_List[i].shared ? "shared" : "own-sync", s_List[i].name, s_Dist(s_List[i]));
            s_Out += s_Text;
        }

        return s_Out;
    }

    if (s_What == "lines") {
        size_t s_Max = 12;
        s_Args >> s_Max;
        auto s_List = WorldScript::List();
        std::erase_if(s_List, [&](const WorldScript::Watched& w) { return !m_VoiceEmitters.contains(w.key); });
        const auto s_Dist = [&](const WorldScript::Watched& w) {
            return w.hasPos && s_Have ? coop::Distance({ w.pos[0], w.pos[1], w.pos[2] }, s_Local.pos) : 1e6f;
        };
        std::sort(s_List.begin(), s_List.end(), [&](const auto& a, const auto& b) { return s_Dist(a) < s_Dist(b); });
        std::string s_Out = "script: " + std::to_string(s_List.size()) + " lines and narrations watched";

        for (size_t i = 0; i < s_List.size() && i < s_Max; ++i) {
            const auto& s_Voice = m_VoiceEmitters.at(s_List[i].key);
            ZActor* s_Actor = s_Voice.narration ? nullptr : ResolvedSpeaker(s_Voice.entity);
            char s_Text[300];
            std::snprintf(s_Text, sizeof(s_Text), "\nscript: #%zu %s %016llx %.1f m, handle %d, speaker %016llx (%s)", i,
                s_Voice.narration ? "narration" : "line", static_cast<unsigned long long>(s_List[i].key), s_Dist(s_List[i]),
                s_Voice.narration ? -1 : ReadVoiceHandle(s_Voice.entity, m_VoiceHandleOffset), static_cast<unsigned long long>(NpcIdOf(s_Actor)),
                s_Voice.narration ? "none for narration" : SpeakerBindingKind(s_Voice.entity));
            s_Out += s_Text;
        }

        return s_Out;
    }

    if (s_What == "voice") {
        unsigned long long s_Key = 0, s_Speaker = 0;
        s_Args >> std::hex >> s_Key;
        if (!(s_Args >> s_Speaker))
            s_Speaker = 0;
        const auto s_Voice = m_VoiceEmitters.find(s_Key);
        if (s_Voice == m_VoiceEmitters.end())
            return "script: no line or narration with that key here (script lines lists them)";
        const WorldScript::VoiceCue s_Cue { { s_Key, WorldScript::PinId(s_Voice->second.narration ? "OnUnlocked" : "OnStart") }, s_Speaker };
        OnPeerWorldEvent("Coop_Voice", WorldScript::EncodeVoice(s_Cue));
        return "script: the line's cue was received as the partner's; what became of it is in the log (category voice)";
    }

    if (s_What == "goto") {
        unsigned long long s_Key = 0;
        s_Args >> s_Key;
        auto s_Player = SDK()->GetLocalPlayer();

        for (const auto& s_Watched : WorldScript::List()) {
            if (s_Watched.key != s_Key || !s_Watched.hasPos || !s_Player)
                continue;

            if (auto* s_Spatial = s_Player.m_entityRef.QueryInterface<ZSpatialEntity>()) {
                SMatrix s_To = s_Spatial->GetObjectToWorldMatrix();
                s_To.Trans.x = s_Watched.pos[0] + 0.8f;
                s_To.Trans.y = s_Watched.pos[1];
                s_To.Trans.z = s_Watched.pos[2];
                s_Spatial->SetObjectToWorldMatrixFromEditor(s_To);
                return "script: went to '" + std::string(s_Watched.name) + "'";
            }
        }

        return "script: no such interaction with a place";
    }

    if (s_What == "fire") {
        std::string s_Rest;
        std::getline(s_Args, s_Rest);
        const auto s_Before = WorldScript::Stats();
        if (WorldScript::Fired s_Pin; WorldScript::Decode(s_Rest, s_Pin))
            ApplyPeerScriptPin(s_Pin, false, WorldScript::IsVoice(s_Pin) ? std::optional<uint64_t>(0) : std::nullopt);
        const auto s_After = WorldScript::Stats();
        return std::string("script: fired as the partner's: ") + (s_After.applied > s_Before.applied ? "applied" : "not applied");
    }

    if (s_What == "share") {
        int s_On = 1;
        s_Args >> s_On;
        if (m_PresenceSynced)
            return "script sharing is negotiated at mission sync";
        WorldScript::SetShared(s_On != 0);
    }

    return "script: " + WorldScript::Describe();
}

// Test channel. pins yaw <degrees> | on | off | (nothing: where things stand)
std::string SdkWorld::PinTest(const std::string& p_Arg) {
    std::istringstream s_Args(p_Arg);
    std::string s_What;
    s_Args >> s_What;

    if (s_What == "yaw")
        s_Args >> m_PinTestYaw;
    else if (s_What == "on" || s_What == "off")
        PoseHook::SetPinsOn(s_What == "on");

    char s_Text[200];
    std::snprintf(s_Text, sizeof(s_Text), "pins: %s, %zu NPCs placed, bodies put down turned by %.0f deg; %s", PoseHook::PinsOn() ? "on" : "off",
        m_NpcPins.size(), m_PinTestYaw, DescribeNpcIds().c_str());
    return s_Text;
}

// Every 20 s, into the flight recorder: the NPCs nearest our 47, each with who runs it, how alert
// it is and where it stands. With both players' recorders side by side, an NPC that stood wrong
// or did nothing can be followed back to the moment it changed hands.
void SdkWorld::NoteNpcTable() {
    if (!m_InScene || m_Now < m_NextNpcTable)
        return;

    m_NextNpcTable = m_Now + 20.0;
    coop::Transform s_Local;

    if (!GetLocalAvatar(s_Local) || m_NpcsById.empty())
        return;

    struct Row {
        float distance;
        uint64_t id;
        ZActor* actor;
        coop::Transform xf;
    };
    std::vector<Row> s_Rows;

    for (const auto& [s_Id, s_Actor] : m_NpcsById) {
        coop::Transform s_Xf;

        if (s_Actor && s_Actor != m_PartnerActor && ActorTransform(s_Actor, s_Xf))
            s_Rows.push_back({ coop::Distance(s_Xf.pos, s_Local.pos), s_Id, s_Actor, s_Xf });
    }

    std::sort(s_Rows.begin(), s_Rows.end(), [](const Row& a, const Row& b) { return a.distance < b.distance; });
    BlackBox::Note("npctable", "%zu NPCs, %zu puppets, %zu pinned; our 47 at %.1f %.1f %.1f; the nearest:", s_Rows.size(), CrashGuards::PuppetCount(),
        m_NpcPins.size(), s_Local.pos.x, s_Local.pos.y, s_Local.pos.z);

    for (size_t i = 0; i < s_Rows.size() && i < 24; ++i) {
        const Row& r = s_Rows[i];
        BlackBox::Note("npctable", "%016llx %-22.22s %s%s alert %d, %.1f m off at %.1f %.1f %.1f", static_cast<unsigned long long>(r.id),
            r.actor->m_sActorName.c_str() ? r.actor->m_sActorName.c_str() : "", CrashGuards::IsPuppet(r.actor) ? "puppet" : "ours  ",
            r.actor->IsDead() ? (Pacified(r.actor) ? " (out)" : " (dead)") : "", CrashGuards::TensionOf(r.actor->m_pKnowledge), r.distance, r.xf.pos.x,
            r.xf.pos.y, r.xf.pos.z);
    }
}

// Test channel. goto <x> <y> <z> [face x y]: our 47 there (facing that point).
// Test: a real pickup by our 47. "find": the nearest loose item on 47's floor (its id and place, and
// a spot 0.7 m from it to stand at); "check <id>": whether 47 holds it now.
std::string SdkWorld::PickupTest(const std::string& p_Arg) {
    coop::Transform s_Local;

    if (!GetLocalAvatar(s_Local))
        return "pickup: no 47";

    const auto s_Player = SDK()->GetLocalPlayer();
    uint64_t s_Want = 0;
    const bool s_Check = std::sscanf(p_Arg.c_str(), "check %llu", reinterpret_cast<unsigned long long*>(&s_Want)) == 1;
    const bool s_Bring = p_Arg == "bring";
    float s_Best = 40.f;
    uint64_t s_BestId = 0;
    coop::Vec3 s_At {};
    std::string s_Name, s_Result = "pickup: " + std::to_string(s_Want) + " not found";

    ForEachItem([&](uint64_t p_Id, ZHM5Item* p_Item, const ZEntityRef& p_Ref) {
        const std::string s_Title = p_Item->m_pItemConfigDescriptor ? p_Item->m_pItemConfigDescriptor->m_sTitle.c_str() : "?";

        if (s_Check) {
            if (p_Id == s_Want)
                s_Result = "pickup: " + s_Title + (s_Player && p_Item->m_pOwner == s_Player.m_entityRef ? " held by 47" : p_Item->m_pOwner ? " held by someone else" : " not held");
            return;
        }

        const auto* s_Spatial = p_Ref.QueryInterface<ZSpatialEntity>();

        if (!s_Spatial || p_Item->m_pOwner)
            return;

        const coop::Transform s_Xf = ToTransform(s_Spatial->GetObjectToWorldMatrix());

        if (!s_Bring && std::fabs(s_Xf.pos.z - s_Local.pos.z) > 1.2f)
            return;

        if (const float s_D = coop::Distance(s_Xf.pos, s_Local.pos); s_D < s_Best) {
            s_Best = s_D;
            s_BestId = p_Id;
            s_At = s_Xf.pos;
            s_Name = s_Title;
        }
    });

    if (s_Check)
        return s_Result;

    if (!s_BestId)
        return "pickup: no loose item on this floor within 40 m";

    // "bring": the item laid on the floor 0.6 m in front of 47 (47's forward is -Y in his own
    // space), dropped from a little above so it settles.
    if (s_Bring) {
        ZEntityRef s_Found;

        ForEachItem([&](uint64_t p_Id, ZHM5Item*, const ZEntityRef& p_Ref) {
            if (p_Id == s_BestId)
                s_Found = p_Ref;
        });

        auto* s_Spatial = s_Found ? s_Found.QueryInterface<ZSpatialEntity>() : nullptr;

        if (!s_Spatial)
            return "pickup: the item went away";

        const coop::Quat q = s_Local.rot;
        const coop::Vec3 v { 0.f, -1.f, 0.f };
        const coop::Vec3 u { q.x, q.y, q.z };
        const coop::Vec3 t { 2.f * (u.y * v.z - u.z * v.y), 2.f * (u.z * v.x - u.x * v.z), 2.f * (u.x * v.y - u.y * v.x) };
        const coop::Vec3 s_Fwd { v.x + q.w * t.x + (u.y * t.z - u.z * t.y), v.y + q.w * t.y + (u.z * t.x - u.x * t.z), 0.f };
        coop::Transform s_Xf = ToTransform(s_Spatial->GetObjectToWorldMatrix());
        s_Xf.pos = { s_Local.pos.x + s_Fwd.x * 0.6f, s_Local.pos.y + s_Fwd.y * 0.6f, s_Local.pos.z + 0.25f };
        s_Spatial->SetObjectToWorldMatrixFromEditor(ToMatrix(s_Xf));
        char s_Text[200];
        std::snprintf(s_Text, sizeof(s_Text), "pickup: %llu %s brought to %.2f %.2f %.2f", static_cast<unsigned long long>(s_BestId), s_Name.c_str(),
            s_Xf.pos.x, s_Xf.pos.y, s_Xf.pos.z);
        return s_Text;
    }

    // Stand 0.7 m from it on the side 47 comes from, at 47's floor height.
    coop::Vec3 s_Dir = s_Local.pos - s_At;
    s_Dir.z = 0.f;
    const float s_Len = std::sqrt(s_Dir.x * s_Dir.x + s_Dir.y * s_Dir.y);
    s_Dir = s_Len > 0.01f ? s_Dir * (0.7f / s_Len) : coop::Vec3 { 0.7f, 0.f, 0.f };
    char s_Text[256];
    std::snprintf(s_Text, sizeof(s_Text), "pickup: %llu %s at %.2f %.2f %.2f stand %.2f %.2f %.2f", static_cast<unsigned long long>(s_BestId), s_Name.c_str(),
        s_At.x, s_At.y, s_At.z, s_At.x + s_Dir.x, s_At.y + s_Dir.y, s_Local.pos.z);
    return s_Text;
}

std::string SdkWorld::GotoTest(const std::string& p_Arg) {
    float x = 0.f, y = 0.f, z = 0.f, fx = 0.f, fy = 0.f;
    const int s_Read = std::sscanf(p_Arg.c_str(), "%f %f %f %f %f", &x, &y, &z, &fx, &fy);
    auto s_Player = SDK()->GetLocalPlayer();

    if (s_Read < 3 || !s_Player)
        return "goto: give x y z";

    auto* s_Spatial = s_Player.m_entityRef.QueryInterface<ZSpatialEntity>();

    if (!s_Spatial)
        return "goto: no 47";

    coop::Transform s_Xf = ToTransform(s_Spatial->GetObjectToWorldMatrix());
    s_Xf.pos = { x, y, z };

    if (s_Read >= 5) {
        // 47's forward is -Y in his own space (see the stand-in's facing).
        const float s_Yaw = std::atan2(-(fx - x), fy - y) + 3.14159265f;
        s_Xf.rot = { 0.f, 0.f, std::sin(s_Yaw * 0.5f), std::cos(s_Yaw * 0.5f) };
    }

    s_Spatial->SetObjectToWorldMatrixFromEditor(ToMatrix(s_Xf));
    return "goto: at " + std::to_string(x) + " " + std::to_string(y) + " " + std::to_string(z);
}

// --- the test channel's probe: one placed mission entity, looked at and poked ---------------------
//
// probe <what> <entity> [...]. An entity is named as the game's data names it:
// <blueprint resource id>:<member id>[/<member id>...], all hex; each further id steps into the
// template the member before it is an instance of (tools/prompt-coverage.py reads the same ids).
//   find    how many placed entities that is, and its types
//   members the members of the template it is an instance of
//   dump    its types, properties (with the values that can be read plainly) and pins
//   get <property>            a bool, number or entity property
//   set <property> <number>   written as its own type (bool, int32, uint32), and read back
//   pin <name> [out] [0|1]    signals an input pin (or fires an output), with a bool when given
//   cond                      its answer as a condition, and its getter's first bytes
//   force 0|1|off             makes the condition answer that (its class must fit the hook)
//   table <interface> [n]     the first methods of that interface of it (IBoolConditionListener, ...)
//   hook <interface> <slot>   routes that method of its class through SceneHold, to see its calls
//   hold <interface> on|off   that interface of it is no longer told (its calls are withheld)
// probe scenes: every scene (DramaSituation) running now, by where it is placed.
// probe calls: the latest calls the hooked method got.
// For experiments only: nothing here is used in play, and nothing is sent to a partner.
namespace {
bool ProbeSignal(const ZEntityRef* p_Ref, uint32_t p_Pin, const ZObjectRef* p_Data, bool p_Input) noexcept {
    __try {
        if (p_Input)
            p_Ref->SignalInputPin(p_Pin, *p_Data);
        else
            p_Ref->SignalOutputPin(p_Pin, *p_Data);
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool ProbeSet(ZEntityRef* p_Ref, uint32_t p_Property, const ZObjectRef* p_Value) noexcept {
    __try {
        return p_Ref->SetProperty(p_Property, *p_Value, true);
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool ProbeBytes(const void* p_At, uint8_t* p_Out, size_t p_Size) noexcept {
    __try {
        std::memcpy(p_Out, p_At, p_Size);
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool ProbePropertyFlags(const SPropertyData* p_Property, bool& p_Getter) noexcept {
    __try {
        p_Getter = (p_Property->GetPropertyInfo()->m_propertyInfo.m_Flags & EPropertyInfoFlags::E_HAS_GETTER_SETTER) != 0;
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool ProbeTypeName(const STypeID* p_Type, char* p_Out, size_t p_Size) noexcept {
    __try {
        const auto* s_Info = p_Type ? p_Type->GetTypeInfo() : nullptr;
        const char* s_Name = s_Info ? s_Info->pszTypeName : nullptr;
        size_t i = 0;
        for (; s_Name && i + 1 < p_Size && s_Name[i]; ++i)
            p_Out[i] = s_Name[i];
        p_Out[i] = 0;
        return i > 0;
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {
        p_Out[0] = 0;
        return false;
    }
}

// Pin names the experiments meet: a live entity's pin table holds ids only.
std::string ProbePinName(uint32_t p_Pin) {
    static constexpr const char* c_Names[] = {
        "SetTrue", "SetFalse", "SetValue", "Toggle", "SetCurrent", "Reset", "Done", "Start", "Stop", "Enable", "Disable",
        "Activate", "Deactivate", "Terminate", "In", "Out", "Poll", "Pause", "Unpause", "Skip", "Trigger", "Abort", "Cancel",
        "Resume", "Restart", "OnTrue", "OnFalse", "OnValue", "OnCurrent", "OnDone", "OnStart", "OnStop", "OnEnabled",
        "OnDisabled", "OnTerminated", "OnReset", "OnPause", "OnUnpause", "NextState", "PreviousState", "SetState", "Clear",
        "Set", "Increment", "Decrement", "Completed", "Out01", "Out02", "Out03", "PollTrue", "PollFalse", "OnChanged",
        "OnSet", "OnLeaving", "OnEntering", "OnEntered", "OnLeft", "TransmitEvent", "EventReceived", "StopSpeak", "Unlock",
    };
    for (const char* s_Name : c_Names)
        if (WorldScript::PinId(s_Name) == p_Pin)
            return s_Name;
    char s_Hex[16];
    std::snprintf(s_Hex, sizeof(s_Hex), "%08x", p_Pin);
    return s_Hex;
}

std::string ProbePins(const TArray<SPinData>* p_Pins) {
    std::string s_Out;
    if (!p_Pins)
        return s_Out;
    for (const auto& s_Entry : *p_Pins) {
        uint32_t s_Id = 0;
        std::memcpy(&s_Id, reinterpret_cast<const uint8_t*>(&s_Entry) + 0x20, sizeof(s_Id));
        s_Out += " " + ProbePinName(s_Id);
    }
    return s_Out;
}

std::string ProbeTypes(const ZEntityRef& p_Ref) {
    std::string s_Out;
    const auto* s_Type = p_Ref ? p_Ref->GetType() : nullptr;
    if (!s_Type || !s_Type->m_pInterfaceData)
        return "no type";
    for (const auto& s_Interface : *s_Type->m_pInterfaceData) {
        char s_Name[96];
        if (ProbeTypeName(s_Interface.m_Type, s_Name, sizeof(s_Name)))
            s_Out += (s_Out.empty() ? "" : ",") + std::string(s_Name);
    }
    return s_Out.empty() ? "no named type" : s_Out;
}

// A property's value as text: plain fields by their type's name, the rest through the engine's getter.
std::string ProbeValue(const ZEntityRef& p_Ref, const SPropertyData& p_Property, const char* p_TypeName, uint16_t p_Size) {
    bool s_Getter = true;
    if (!ProbePropertyFlags(&p_Property, s_Getter))
        return "?";
    const std::string_view s_Type = p_TypeName;
    char s_Text[64];
    if (s_Getter) {
        if (s_Type == "bool") {
            const auto s_Value = p_Ref.GetProperty<bool>(p_Property.m_nPropertyID);
            if (const auto* s_Bool = s_Value.As<bool>())
                return *s_Bool ? "1 (getter)" : "0 (getter)";
        }
        return "(getter)";
    }
    uint8_t s_Raw[8] {};
    const auto* s_At = reinterpret_cast<const uint8_t*>(p_Ref.m_pObj) + p_Property.m_nPropertyOffset;
    if (p_Size == 0 || p_Size > 8 && !(s_Type == "ZEntityRef" || s_Type.starts_with("TEntityRef<")))
        return "";
    if (!ProbeBytes(s_At, s_Raw, std::min<size_t>(p_Size, sizeof(s_Raw))))
        return "?";
    if (s_Type == "bool")
        return s_Raw[0] ? "1" : "0";
    if (s_Type == "float32") {
        float s_Float = 0;
        std::memcpy(&s_Float, s_Raw, sizeof(s_Float));
        std::snprintf(s_Text, sizeof(s_Text), "%.3f", s_Float);
        return s_Text;
    }
    if (s_Type == "ZEntityRef" || s_Type.starts_with("TEntityRef<")) {
        uint64_t s_Pointer = 0;
        std::memcpy(&s_Pointer, s_Raw, sizeof(s_Pointer));
        return s_Pointer ? "set" : "null";
    }
    if (p_Size == 1 || p_Size == 2 || p_Size == 4) {
        int32_t s_Number = 0;
        std::memcpy(&s_Number, s_Raw, p_Size);
        std::snprintf(s_Text, sizeof(s_Text), "%d", s_Number);
        return s_Text;
    }
    return "";
}
}

std::string SdkWorld::ProbeTest(const std::string& p_Arg) {
    std::istringstream s_Args(p_Arg);
    std::string s_What, s_Address;
    s_Args >> s_What >> s_Address;
    if (!m_InScene)
        return "probe: not in a mission";

    if (s_What == "scenes") {
        size_t s_All = 0;
        std::string s_Running;
        ForEachSceneEntity([&](uint64_t, const ZEntityRef& p_Ref, const ScenePlacement& p_Placement) {
            if (!p_Placement.blueprint || p_Placement.blueprint->m_ridResource.GetID() != MissionGraph::c_DramaSituation)
                return;
            ++s_All;
            if (!ReadScriptBool(p_Ref, "m_bIsRunning").value_or(false))
                return;
            char s_Place[48];
            std::snprintf(s_Place, sizeof(s_Place), " %016llx:%016llx", static_cast<unsigned long long>(p_Placement.parentBlueprint),
                static_cast<unsigned long long>(p_Placement.member));
            s_Running += s_Place;
        });
        return "probe: scenes " + std::to_string(s_All) + " placed, running:" + s_Running;
    }

    if (s_What == "calls") {
        SceneHold::Call s_Calls[24];
        const size_t s_Count = SceneHold::Recent(s_Calls, std::size(s_Calls));
        std::string s_Out = "probe: calls " + std::to_string(s_Count);
        for (size_t i = 0; i < s_Count; ++i) {
            char s_Line[160];
            std::snprintf(s_Line, sizeof(s_Line), "\nprobe: call %p (%llx, %llx, %llx)%s", s_Calls[i].listener,
                static_cast<unsigned long long>(s_Calls[i].a), static_cast<unsigned long long>(s_Calls[i].b),
                static_cast<unsigned long long>(s_Calls[i].c), s_Calls[i].withheld ? " withheld" : "");
            s_Out += s_Line;
        }
        return s_Out;
    }

    // <blueprint>:<member>[/<member>...]
    const size_t s_Colon = s_Address.find(':');
    if (s_What.empty() || s_Colon == std::string::npos)
        return "probe: probe <find|members|dump|get|set|pin|cond|force> <blueprint>:<member>[/<member>...] [...]";
    const uint64_t s_Blueprint = std::strtoull(s_Address.substr(0, s_Colon).c_str(), nullptr, 16);
    std::vector<uint64_t> s_Path;
    for (size_t s_At = s_Colon + 1; s_At <= s_Address.size();) {
        const size_t s_End = std::min(s_Address.find('/', s_At), s_Address.size());
        s_Path.push_back(std::strtoull(s_Address.substr(s_At, s_End - s_At).c_str(), nullptr, 16));
        s_At = s_End + 1;
    }
    if (!s_Blueprint || s_Path.empty() || !s_Path.front())
        return "probe: an entity is <blueprint>:<member>[/<member>...], in hex";

    ZEntityRef s_Ref;
    ZEntityBlueprintFactoryBase* s_Factory = nullptr;
    size_t s_Placed = 0;
    ForEachSceneEntity([&](uint64_t, const ZEntityRef& p_Ref, const ScenePlacement& p_Placement) {
        if (p_Placement.parentBlueprint != s_Blueprint || p_Placement.member != s_Path.front())
            return;
        if (!s_Placed++) {
            s_Ref = p_Ref;
            s_Factory = p_Placement.blueprint;
        }
    });
    if (!s_Ref)
        return "probe: no placed entity " + s_Address;
    for (size_t i = 1; i < s_Path.size(); ++i) {
        const int s_Index = s_Factory ? s_Factory->GetSubEntityIndex(s_Path[i]) : -1;
        if (s_Index < 0)
            return "probe: " + s_Address + " has no member at step " + std::to_string(i);
        s_Ref = ZEntityRef(s_Factory->GetSubEntity(s_Ref.m_pObj, s_Index));
        s_Factory = s_Factory->GetSubEntityBlueprint(s_Index);
        if (!s_Ref)
            return "probe: " + s_Address + " has no entity at step " + std::to_string(i);
    }

    char s_Text[256];
    const std::string s_Head = "probe: " + s_What + " " + s_Address + " ";
    const auto* s_Type = s_Ref->GetType();

    if (s_What == "find") {
        std::snprintf(s_Text, sizeof(s_Text), "placed %zu, factory %016llx, types ", s_Placed,
            s_Factory ? static_cast<unsigned long long>(s_Factory->m_ridResource.GetID()) : 0ull);
        return s_Head + s_Text + ProbeTypes(s_Ref);
    }

    if (s_What == "members") {
        if (!s_Factory)
            return s_Head + "is no template instance";
        std::string s_Out = s_Head + std::to_string(s_Factory->GetSubEntitiesCount()) + " members";
        for (int i = 0; i < s_Factory->GetSubEntitiesCount(); ++i) {
            auto* s_Child = s_Factory->GetSubEntityBlueprint(i);
            std::snprintf(s_Text, sizeof(s_Text), "\nprobe: #%d %016llx factory %016llx ", i,
                static_cast<unsigned long long>(s_Factory->GetSubEntityId(i)),
                s_Child ? static_cast<unsigned long long>(s_Child->m_ridResource.GetID()) : 0ull);
            s_Out += s_Text + ProbeTypes(ZEntityRef(s_Factory->GetSubEntity(s_Ref.m_pObj, i)));
        }
        return s_Out;
    }

    if (s_What == "dump") {
        // (Input pins only: the live output table does not hold its ids where the input table does.)
        std::string s_Out = s_Head + "types " + ProbeTypes(s_Ref) + "\nprobe: inputs" + ProbePins(s_Type ? s_Type->m_pInputPins : nullptr) +
            "\nprobe: properties";
        if (s_Type && s_Type->m_pPropertyData) {
            for (uint32_t i = 0; i < s_Type->m_pPropertyData->size(); ++i) {
                const SPropertyData& s_Property = (*s_Type->m_pPropertyData)[i];
                char s_Name[96], s_TypeName[96];
                uint16_t s_Size = 0;
                if (!ReadPropertyNames(&s_Property, s_Name, sizeof(s_Name), s_TypeName, sizeof(s_TypeName), s_Size)) {
                    std::snprintf(s_Text, sizeof(s_Text), " [%08x]", s_Property.m_nPropertyID);
                    s_Out += s_Text;
                    continue;
                }
                const std::string s_Value = ProbeValue(s_Ref, s_Property, s_TypeName, s_Size);
                s_Out += " " + std::string(s_Name) + ":" + s_TypeName + (s_Value.empty() ? "" : "=" + s_Value);
            }
        }
        return s_Out;
    }

    if (s_What == "get" || s_What == "set") {
        std::string s_Name;
        s_Args >> s_Name;
        if (s_Name.empty())
            return s_Head + "needs a property name";
        const uint32_t s_Id = WorldScript::PinId(s_Name.c_str());
        if (!s_Type || !s_Type->FindProperty(s_Id))
            return s_Head + s_Name + " is no property of it";

        // By the property's own type: a bool, a 32-bit number or enum, a float.
        char s_PropertyName[96], s_TypeName[96] {};
        uint16_t s_Size = 0;
        ReadPropertyNames(s_Type->FindProperty(s_Id), s_PropertyName, sizeof(s_PropertyName), s_TypeName, sizeof(s_TypeName), s_Size);
        const std::string_view s_Kind = s_TypeName;
        const bool s_IsBool = s_Kind == "bool", s_IsFloat = s_Kind == "float32", s_IsUnsigned = s_Kind == "uint32";
        const bool s_IsNumber = !s_IsBool && !s_IsFloat && s_Size == 4;
        const auto s_Read = [&]() -> std::string {
            if (s_IsBool) {
                const auto s_Bool = ReadScriptBool(s_Ref, s_Name.c_str());
                return s_Bool ? std::string(*s_Bool ? "1 bool" : "0 bool") : "unreadable bool";
            }
            if (s_IsFloat) {
                const auto s_Value = s_Ref.GetProperty<float32>(s_Id);
                const auto* s_Float = s_Value.As<float32>();
                return s_Float ? std::to_string(*s_Float) + " float32" : "unreadable float32";
            }
            if (s_IsNumber) {
                uint8_t s_Raw[4] {};
                if (const auto* s_At = PropertyAddress(s_Ref, s_Name.c_str()); s_At && ProbeBytes(s_At, s_Raw, sizeof(s_Raw))) {
                    uint32_t s_Number = 0;
                    std::memcpy(&s_Number, s_Raw, sizeof(s_Number));
                    return std::to_string(s_Number) + " " + s_TypeName;
                }
                if (s_IsUnsigned) {
                    const auto s_Value = s_Ref.GetProperty<uint32>(s_Id);
                    if (const auto* s_Number = s_Value.As<uint32>())
                        return std::to_string(*s_Number) + " uint32";
                }
                else {
                    const auto s_Value = s_Ref.GetProperty<int32>(s_Id);
                    if (const auto* s_Number = s_Value.As<int32>())
                        return std::to_string(*s_Number) + " " + s_TypeName;
                }
            }
            return std::string("unreadable ") + s_TypeName;
        };
        const std::string s_Before = s_Read();
        if (s_What == "get")
            return s_Head + s_Name + " = " + s_Before;

        long long s_Wanted = 0;
        if (!(s_Args >> s_Wanted))
            return s_Head + "needs a number to set";
        bool s_Sent = false;
        if (s_IsBool) {
            const ZVariant<bool> s_Value(s_Wanted != 0);
            s_Sent = ProbeSet(&s_Ref, s_Id, &s_Value);
        }
        else if (s_IsUnsigned) {
            const ZVariant<uint32> s_Value(static_cast<uint32>(s_Wanted));
            s_Sent = ProbeSet(&s_Ref, s_Id, &s_Value);
        }
        else if (s_Kind == "int32") {
            const ZVariant<int32> s_Value(static_cast<int32>(s_Wanted));
            s_Sent = ProbeSet(&s_Ref, s_Id, &s_Value);
        }
        else {
            return s_Head + s_Name + " = " + s_Before + ": no type to write it as";
        }
        return s_Head + s_Name + " was " + s_Before + ", set " + (s_Sent ? "accepted" : "refused") + ", now " + s_Read();
    }

    if (s_What == "pin") {
        std::string s_Name, s_Word;
        s_Args >> s_Name;
        bool s_Input = true;
        std::optional<bool> s_Data;
        while (s_Args >> s_Word) {
            if (s_Word == "out")
                s_Input = false;
            else if (s_Word == "0" || s_Word == "1")
                s_Data = s_Word == "1";
        }
        if (s_Name.empty())
            return s_Head + "needs a pin name";
        const uint32_t s_Pin = WorldScript::PinId(s_Name.c_str());
        const bool s_Has = !s_Input || HasMissionInput(s_Ref, s_Pin);
        ZObjectRef s_Value;
        const ZVariant<bool> s_Bool(s_Data.value_or(false));
        // As the game's own script would signal it: outside a replay, and let through the mod's
        // Talk To gate, which would otherwise hold a press on an activation back.
        const WorldScript::TalkGrant s_Grant(s_Ref.m_pObj);
        const bool s_Sent = s_Has && ProbeSignal(&s_Ref, s_Pin, s_Data ? static_cast<const ZObjectRef*>(&s_Bool) : &s_Value, s_Input);
        return s_Head + s_Name + (s_Input ? " in" : " out") + (s_Data ? (*s_Data ? " 1" : " 0") : "") +
            (!s_Has ? ": no such input" : s_Sent ? ": signalled" : ": the game threw");
    }

    if (s_What == "cond" || s_What == "force") {
        const STypeID* s_ConditionType = (*Globals::TypeRegistry)->GetTypeID(ZString("IBoolCondition"));
        void* s_Condition = s_ConditionType ? s_Ref.QueryInterface(s_ConditionType) : nullptr;
        if (!s_Condition)
            return s_Head + "is no condition (types " + ProbeTypes(s_Ref) + ")";
        uint8_t s_Code[12] {};
        const size_t s_Got = MissionPresence::GetterCode(s_Condition, s_Code, sizeof(s_Code));
        std::string s_Bytes;
        for (size_t i = 0; i < s_Got; ++i) {
            std::snprintf(s_Text, sizeof(s_Text), "%02x", s_Code[i]);
            s_Bytes += s_Text;
        }
        if (s_What == "cond")
            return s_Head + "answers " + (MissionPresence::Evaluate(s_Condition) ? "1" : "0") + ", getter " + s_Bytes;

        std::string s_Mode;
        s_Args >> s_Mode;
        if (s_Mode == "off") {
            MissionPresence::Force(s_Condition, -1);
            return s_Head + "off, answers " + (MissionPresence::Evaluate(s_Condition) ? "1" : "0");
        }
        if (s_Mode != "0" && s_Mode != "1")
            return s_Head + "needs 0, 1 or off";
        // A class the mod hooks already is forced through that hook. Otherwise the probe's own
        // hook takes it, one class at a time: an earlier one gives way.
        if (!MissionPresence::Hooked(s_Condition) && !MissionPresence::Register(s_Condition, MissionPresence::Kind::Probe)) {
            MissionPresence::Release(MissionPresence::Kind::Probe);
            if (!MissionPresence::Register(s_Condition, MissionPresence::Kind::Probe))
                return s_Head + "cannot be hooked (getter " + s_Bytes + "), answers " + (MissionPresence::Evaluate(s_Condition) ? "1" : "0");
        }
        MissionPresence::Force(s_Condition, s_Mode == "1");
        return s_Head + s_Mode + ", answers " + (MissionPresence::Evaluate(s_Condition) ? "1" : "0") + ", getter was " + s_Bytes;
    }

    if (s_What == "table" || s_What == "hook" || s_What == "hold") {
        std::string s_Interface;
        s_Args >> s_Interface;
        const STypeID* s_InterfaceType = s_Interface.empty() ? nullptr : (*Globals::TypeRegistry)->GetTypeID(ZString(std::string_view(s_Interface)));
        void* s_Object = s_InterfaceType ? s_Ref.QueryInterface(s_InterfaceType) : nullptr;
        if (!s_Object)
            return s_Head + "has no interface '" + s_Interface + "' (types " + ProbeTypes(s_Ref) + ")";
        std::snprintf(s_Text, sizeof(s_Text), "%s at %p ", s_Interface.c_str(), s_Object);
        const std::string s_Where = s_Head + s_Text;

        if (s_What == "table") {
            size_t s_Wanted = 8;
            s_Args >> s_Wanted;
            SceneHold::Slot s_Slots[16];
            const size_t s_Count = SceneHold::Table(s_Object, s_Slots, std::min(s_Wanted, std::size(s_Slots)));
            std::string s_Out = s_Where + std::to_string(s_Count) + " slots";
            for (size_t i = 0; i < s_Count; ++i) {
                std::snprintf(s_Text, sizeof(s_Text), "\nprobe: slot %zu %s+%llx ", i, s_Slots[i].inGame ? "game" : "elsewhere",
                    static_cast<unsigned long long>(s_Slots[i].offset));
                s_Out += s_Text;
                for (const uint8_t s_Byte : s_Slots[i].code) {
                    std::snprintf(s_Text, sizeof(s_Text), "%02x", s_Byte);
                    s_Out += s_Text;
                }
            }
            return s_Out;
        }
        if (s_What == "hook") {
            size_t s_Slot = 0;
            if (!(s_Args >> s_Slot) || s_Slot < 5 || s_Slot > 15)
                return s_Where + "needs a slot from 5 to 15";
            return s_Where + "slot " + std::to_string(s_Slot) + (SceneHold::Install(s_Object, s_Slot) ? " hooked" : " cannot be hooked");
        }
        std::string s_Mode;
        s_Args >> s_Mode;
        if (s_Mode != "on" && s_Mode != "off")
            return s_Where + "needs on or off";
        SceneHold::Hold(s_Object, s_Mode == "on");
        return s_Where + (s_Mode == "on" ? "held" : "let go");
    }

    return s_Head + "is no probe";
}
