#include "WorldScript.h"
#include "BlackBox.h"

#include <Windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <shared_mutex>
#include <sstream>
#include <unordered_map>

namespace {
using WorldScript::PinId;
std::shared_mutex g_Mutex;
std::unordered_map<void*, WorldScript::Watched> g_ByObject;
std::unordered_map<uint64_t, void*> g_ByKey;
// One bit per hashed pointer: nearly every pin in the game is turned away here, without a lock.
std::atomic<uint8_t> g_Filter[8192] {};
std::atomic<bool> g_Any { false };
std::atomic<bool> g_Shared { true };
bool g_TalkAuthority = false;
thread_local void* g_GrantedActivation = nullptr;
std::vector<uint64_t> g_TalkRequests;
std::vector<WorldScript::TalkCompletion> g_TalkCompletions;
uint64_t g_CompletionSequence = 0;
std::unordered_map<void*, void*> g_TalkButtons;
std::unordered_map<void*, uint64_t> g_ResetRoots, g_ResetForks;
std::unordered_map<uint64_t, uint64_t> g_TalkResets;
struct TalkAttempt {
    uint32_t serial;
    bool started;
};
std::unordered_map<uint64_t, TalkAttempt> g_Attempts;

std::atomic<float> g_HeroX { 0.f }, g_HeroY { 0.f }, g_HeroZ { 0.f };
std::atomic<void*> g_Hero { nullptr };

std::mutex g_FiredMutex;
std::vector<WorldScript::Fired> g_Pending;
struct PinSeen {
    uint64_t last = 0;
    uint64_t applied = 0;
    uint64_t fromPeer = 0;
    uint32_t count = 0;
    int kind = WorldScript::Value_Other;
    uint32_t bits = 0;
    bool repeating = false;
};
std::unordered_map<uint64_t, PinSeen> g_PinSeen; // (key, pin) -> when last, and whether it repeats
struct PeerVoice {
    uint64_t until;
    bool narration;
    uint64_t since = 0;   // when the partner's cue (or the partner's line that set it off) started it here
    bool chained = false; // started here by what a partner's line set off, not by its own cue
    bool own = false;     // this game's own scene started it too (its Start was dropped as a repeat)
    bool started = false;
    int32_t handle = -1;  // the replay's voice handle, when known
};
std::atomic<WorldScript::LineHandleReader> g_LineHandle { nullptr };
std::unordered_map<void*, PeerVoice> g_PeerVoices;
// Lines this game's scene took back from a partner's replay, when: the handle polling that sees
// the new handle a frame later then knows not to tell the partner.
std::unordered_map<void*, uint64_t> g_TakenOver;
constexpr uint64_t c_TakenOverMs = 3000;
// A replayed line not yet seen starting is the partner's for this long; one the game took (it has
// a voice handle) or that started, until it ends or for this long.
constexpr uint64_t c_PeerVoiceWaitMs = 1500;
constexpr uint64_t c_PeerVoiceMs = 120000;
// This game's own Start of a line the partner's cue started that long ago at most is the same
// start (the two games' scenes reach a line within moments of each other); a later one is new.
constexpr uint64_t c_RepeatStartMs = 3000;
// Our voice cues the caller could not send, told once it can if their lines still play.
struct HeldVoice {
    WorldScript::Fired fired;
    void* object;
    bool narration;
    uint64_t since;
};
std::vector<HeldVoice> g_Held;
// Narration whose OnUnlocked was seen and whose AudioDone wasn't yet: still playing.
std::unordered_map<void*, uint64_t> g_Narrating;
// How long a held line counts as playing when its voice handle can't be read, and a narration
// whose AudioDone never came.
constexpr uint64_t c_HeldLineMs = 10000;
constexpr uint64_t c_HeldNarrationMs = 60000;
constexpr size_t c_HeldMax = 64;
std::array<uint8_t, static_cast<size_t>(WorldScript::StoryTrack::Count)> g_StoryStages {};
std::atomic<uint32_t> g_Repeating { 0 };
constexpr uint64_t c_DuplicateMs = 250;
constexpr uint64_t c_ReplayEchoMs = 1000;
constexpr uint64_t c_ConversationDuplicateMs = 1500;

thread_local int t_Replaying = 0;
std::atomic<uint32_t> g_Seen { 0 }, g_Told { 0 }, g_Applied { 0 }, g_Unknown { 0 }, g_Far { 0 }, g_WithData { 0 };

size_t Slot(void* p_Object) {
    return static_cast<size_t>((reinterpret_cast<uintptr_t>(p_Object) >> 4) * 0x9E3779B97F4A7C15ull >> 48);
}

uint64_t QuietKey(uint64_t p_Key, uint32_t p_Pin) {
    return p_Key * 0x9E3779B97F4A7C15ull ^ p_Pin;
}

// Each source has an explicit set of shared outcomes. Generic actions also emit local
// prompt and animation events, including through pins with names chosen by the level.
bool IsMilestone(WorldScript::Source p_Source, uint32_t p_Pin) {
    switch (p_Source) {
        case WorldScript::Source::Pickup: return p_Pin == PinId("OnPickup");
        case WorldScript::Source::LevelObjective:
        case WorldScript::Source::Breadcrumb: return p_Pin == PinId("Completed");
        case WorldScript::Source::Objective: return p_Pin == PinId("SetCompleted");
        case WorldScript::Source::CameraScan: return p_Pin == PinId("Out");
        case WorldScript::Source::CameraHack: return p_Pin == PinId("Out06");
        case WorldScript::Source::Conversation: return p_Pin == PinId("OnStart");
        case WorldScript::Source::Narrator: return p_Pin == PinId("OnUnlocked");
        case WorldScript::Source::ProgressFlag: return p_Pin == PinId("OnTrue");
        case WorldScript::Source::StoryState: return p_Pin == PinId("OnCurrent");
        case WorldScript::Source::MissionValue: return p_Pin == PinId("OnValue");
        case WorldScript::Source::StoryReveal: return p_Pin == PinId("OnTrue");
        case WorldScript::Source::LocalPresentation:
        case WorldScript::Source::LocalStoryActivation: return false;
        case WorldScript::Source::StoryScene: return p_Pin == PinId("OnStart") || WorldScript::SceneCompleted(p_Pin);
        case WorldScript::Source::Action: return WorldScript::ActionCompleted(p_Pin);
    }

    return false;
}

bool CapturesInput(WorldScript::Source p_Source) {
    return p_Source == WorldScript::Source::LevelObjective || p_Source == WorldScript::Source::Objective ||
        p_Source == WorldScript::Source::Breadcrumb;
}

bool PlaysOnce(WorldScript::Source p_Source) {
    return CapturesInput(p_Source) || p_Source == WorldScript::Source::ProgressFlag || p_Source == WorldScript::Source::StoryReveal;
}

uint32_t ReplayInput(WorldScript::Source p_Source) {
    switch (p_Source) {
        case WorldScript::Source::CameraScan:
        case WorldScript::Source::CameraHack: return PinId("In");
        case WorldScript::Source::Conversation: return PinId("Start");
        case WorldScript::Source::Narrator: return PinId("Trigger");
        case WorldScript::Source::ProgressFlag: return PinId("SetTrue");
        case WorldScript::Source::StoryState: return PinId("SetCurrent");
        case WorldScript::Source::MissionValue: return PinId("SetTrue");
        case WorldScript::Source::StoryReveal: return PinId("Unlock");
        default: return 0;
    }
}

uint32_t CaptureOutput(WorldScript::Source p_Source) {
    switch (p_Source) {
        case WorldScript::Source::CameraScan: return PinId("Out");
        case WorldScript::Source::CameraHack: return PinId("Out06");
        default: return 0;
    }
}

uint64_t DuplicateWindow(WorldScript::Source p_Source) {
    return p_Source == WorldScript::Source::Conversation || p_Source == WorldScript::Source::Narrator ||
        p_Source == WorldScript::Source::StoryScene
        ? c_ConversationDuplicateMs : c_DuplicateMs;
}

bool IsVoiceSource(WorldScript::Source p_Source) {
    return p_Source == WorldScript::Source::Conversation || p_Source == WorldScript::Source::Narrator;
}

bool HasReplayPayload(WorldScript::Source p_Source, const WorldScript::Fired& p_Fired) {
    if (p_Source == WorldScript::Source::MissionValue)
        return p_Fired.kind == WorldScript::Value_Bool && p_Fired.bits <= 1;
    if (ReplayInput(p_Source))
        return p_Fired.kind == WorldScript::Value_None && !p_Fired.bits;
    return p_Fired.kind != WorldScript::Value_Other;
}

// Pin ids are the CRC32 of their names; these are the ones interactions are likely to use.
constexpr const char* c_PinNames[] = {
    "Activated", "OnActivated", "ActionActivated", "OnActionActivated", "Activate", "OnActivate", "Triggered", "OnTriggered", "Trigger",
    "Used", "OnUsed", "Use", "OnUse", "Completed", "OnCompleted", "Aborted", "OnAborted", "Started", "OnStarted", "Start", "Stop",
    "OnHoldStarted", "OnHoldAborted", "OnHoldCompleted", "HoldStarted", "HoldCompleted", "Enabled", "Disabled", "OnEnabled", "OnDisabled",
    "OnVisible", "OnHidden", "Visible", "Hidden", "InRange", "OutOfRange", "OnInRange", "OnOutOfRange", "Done", "OnDone", "Executed",
    "OnExecuted", "Interact", "OnInteract", "Interacted", "OnInteracted", "Pressed", "OnPressed", "Released", "OnReleased", "Success",
    "OnSuccess", "Failed", "OnFailed", "Cancelled", "OnCancelled", "Canceled", "OnCanceled", "Interrupted", "OnInterrupted", "Begin", "End",
    "OnBegin", "OnEnd", "Selected", "OnSelected", "Picked", "OnPicked", "Open", "Close", "OnOpen", "OnClose", "On", "Off", "Toggle",
    "OnToggle", "SetVisible", "SetEnabled", "Enable", "Disable", "Show", "Hide", "ActionStarted", "ActionCompleted", "ActionAborted",
    "OnActionStarted", "OnActionCompleted", "OnActionAborted", "SubactionActivated", "OnSubactionActivated", "ItemUsed", "OnItemUsed",
    "PromptExecuted", "PromptPositionIndex", "SwipeActivated", "ActivatedVoid", "ActivatedInputAction", "ExecutedData", "ExecutedLH",
    "ExecutedRH", "OnPickup", "SetCompleted", "Out", "Out06", "OnTrue", "OnCurrent", "OnValue", "OnUnlocked", "PhotoTaken", "OnUnlock", "HackCompleted",
};
}

std::string WorldScript::PinName(uint32_t p_Pin) {
    static std::unordered_map<uint32_t, const char*> s_Names;
    static std::once_flag s_Once;
    std::call_once(s_Once, [] {
        for (const char* s_Name : c_PinNames)
            s_Names.emplace(PinId(s_Name), s_Name);
    });

    char s_Text[64];

    if (const auto s_It = s_Names.find(p_Pin); s_It != s_Names.end())
        std::snprintf(s_Text, sizeof(s_Text), "%s (%08x)", s_It->second, p_Pin);
    else
        std::snprintf(s_Text, sizeof(s_Text), "pin %08x", p_Pin);

    return s_Text;
}

void WorldScript::SetWatched(std::vector<Watched> p_List) {
    std::unique_lock s_Lock(g_Mutex);
    g_ByObject.clear();
    g_TalkButtons.clear();
    g_ResetRoots.clear();
    g_ResetForks.clear();
    g_TalkResets.clear();
    g_Attempts.clear();
    g_TalkRequests.clear();
    g_TalkCompletions.clear();
    g_TalkAuthority = false;
    g_ByKey.clear();
    for (auto& s_Byte : g_Filter)
        s_Byte.store(0, std::memory_order_relaxed);

    for (auto& s_Entry : p_List) {
        if (!s_Entry.object || !s_Entry.key || g_ByObject.contains(s_Entry.object))
            continue;

        // Two entities with one key (the walk met a template twice) could be told apart in
        // neither game: watched, never shared.
        if (const auto [s_Existing, s_Unique] = g_ByKey.emplace(s_Entry.key, s_Entry.object); !s_Unique) {
            g_ByObject.at(s_Existing->second).shared = false;
            s_Entry.shared = false;
        }

        const size_t s_Slot = Slot(s_Entry.object);
        g_Filter[s_Slot >> 3].fetch_or(static_cast<uint8_t>(1 << (s_Slot & 7)), std::memory_order_relaxed);
        g_ByObject.emplace(s_Entry.object, s_Entry);
    }

    g_Any = !g_ByObject.empty();
    std::lock_guard s_FiredLock(g_FiredMutex);
    g_Pending.clear();
    g_PinSeen.clear();
    g_PeerVoices.clear();
    g_TakenOver.clear();
    g_Held.clear();
    g_Narrating.clear();
    g_StoryStages.fill(0);
}

void WorldScript::Clear() {
    SetWatched({});
    g_Hero = nullptr;
}

void WorldScript::SetHero(float p_X, float p_Y, float p_Z, void* p_Hero) {
    g_HeroX = p_X;
    g_HeroY = p_Y;
    g_HeroZ = p_Z;
    g_Hero = p_Hero;
}

bool WorldScript::IsHero(void* p_Object) {
    return p_Object && p_Object == g_Hero.load(std::memory_order_relaxed);
}

void WorldScript::SetShared(bool p_On) {
    g_Shared = p_On;
}

bool WorldScript::Shared() {
    return g_Shared;
}

WorldScript::ValueKind WorldScript::KindOf(const char* p_TypeName) {
    if (!p_TypeName)
        return Value_None;

    if (std::strcmp(p_TypeName, "int32") == 0)
        return Value_Int32;

    if (std::strcmp(p_TypeName, "bool") == 0)
        return Value_Bool;

    if (std::strcmp(p_TypeName, "float32") == 0)
        return Value_Float;

    if (std::strcmp(p_TypeName, "uint32") == 0)
        return Value_UInt32;

    return Value_Other;
}

bool WorldScript::MightWatch(void* p_Object) {
    if (!p_Object || !g_Any.load(std::memory_order_relaxed))
        return false;

    const size_t s_Slot = Slot(p_Object);
    return (g_Filter[s_Slot >> 3].load(std::memory_order_relaxed) & (1 << (s_Slot & 7))) != 0;
}

void WorldScript::SetPeerTalkBlocked(void* p_Activation, bool p_Blocked) {
    std::unique_lock s_Lock(g_Mutex);
    const auto s_It = g_ByObject.find(p_Activation);
    if (s_It != g_ByObject.end() && s_It->second.source == Source::LocalStoryActivation)
        s_It->second.peerTalkBlocked = p_Blocked;
}

WorldScript::TalkGrant::TalkGrant(void* p_Activation) : m_Previous(g_GrantedActivation) {
    g_GrantedActivation = p_Activation;
}

WorldScript::TalkGrant::~TalkGrant() {
    g_GrantedActivation = m_Previous;
}

void WorldScript::SetTalkResolved(void* p_Activation, bool p_Resolved) {
    std::unique_lock s_Lock(g_Mutex);
    const auto s_It = g_ByObject.find(p_Activation);
    if (s_It != g_ByObject.end() && s_It->second.source == Source::LocalStoryActivation)
        s_It->second.talkResolved = p_Resolved;
}

uint64_t WorldScript::TalkActivationKey(void* p_Object) {
    if (!MightWatch(p_Object))
        return 0;
    std::shared_lock s_Lock(g_Mutex);
    const auto s_It = g_ByObject.find(p_Object);
    return s_It != g_ByObject.end() && s_It->second.source == Source::LocalStoryActivation ? s_It->second.key : 0;
}

void WorldScript::BindTalkReset(void* p_Root, void* p_Fork, uint64_t p_Key) {
    std::unique_lock s_Lock(g_Mutex);
    if (p_Root)
        g_ResetRoots[p_Root] = p_Key;
    if (p_Fork)
        g_ResetForks[p_Fork] = p_Key;
}

void WorldScript::ObserveTalkReset(void* p_Object, uint32_t p_Pin, bool p_Input) {
    const bool s_Root = p_Input && p_Pin == PinId("Reset");
    if (!s_Root && p_Pin != (p_Input ? PinId("In") : PinId("Out01")))
        return;
    std::shared_lock s_Lock(g_Mutex);
    const auto& s_Map = s_Root ? g_ResetRoots : g_ResetForks;
    if (const auto s_It = s_Map.find(p_Object); g_TalkAuthority && s_It != s_Map.end()) {
        std::lock_guard s_QueueLock(g_FiredMutex);
        g_TalkResets[s_It->second] = ++g_CompletionSequence;
    }
}

std::unordered_map<uint64_t, uint64_t> WorldScript::TakeTalkResets() {
    std::unique_lock s_Lock(g_Mutex);
    std::unordered_map<uint64_t, uint64_t> s_Result;
    s_Result.swap(g_TalkResets);
    return s_Result;
}

void WorldScript::BindTalkPress(void* p_Button, void* p_Activation) {
    if (!p_Button || !p_Activation)
        return;
    std::unique_lock s_Lock(g_Mutex);
    g_TalkButtons[p_Button] = p_Activation;
}

bool WorldScript::InterceptTalkPress(void* p_Button, uint64_t* p_Key) {
    void* s_Activation;
    {
        std::shared_lock s_Lock(g_Mutex);
        auto s_Button = g_TalkButtons.find(p_Button);
        if (s_Button == g_TalkButtons.end())
            return false;
        s_Activation = s_Button->second;
    }
    if (p_Key)
        *p_Key = TalkActivationKey(s_Activation);
    return BlocksReplay(s_Activation, PinId("SetTrue"));
}

void WorldScript::ObserveTalkPlaying(uint64_t p_Scene, uint32_t p_Serial) {
    std::unique_lock s_Lock(g_Mutex);
    const auto s_It = g_Attempts.find(p_Scene);
    if (s_It != g_Attempts.end() && s_It->second.serial == p_Serial)
        s_It->second.started = true;
}

void WorldScript::ArmTalk(uint64_t p_Scene, uint32_t p_Serial) {
    std::unique_lock s_Lock(g_Mutex);
    if (p_Serial)
        g_Attempts[p_Scene] = { p_Serial, false };
    else
        g_Attempts.erase(p_Scene);
}

void WorldScript::SetTalkAuthority(bool p_On) {
    std::unique_lock s_Lock(g_Mutex);
    g_TalkAuthority = p_On;
    if (!p_On) {
        g_TalkResets.clear();
        g_Attempts.clear();
        g_TalkRequests.clear();
        g_TalkCompletions.clear();
    }
}

uint64_t WorldScript::TalkCompletionCursor() {
    std::unique_lock s_Lock(g_Mutex);
    return g_CompletionSequence;
}

std::vector<WorldScript::TalkCompletion> WorldScript::TakeTalkCompletions() {
    std::unique_lock s_Lock(g_Mutex);
    std::vector<TalkCompletion> s_Result;
    s_Result.swap(g_TalkCompletions);
    return s_Result;
}

std::vector<uint64_t> WorldScript::TakeTalkRequests() {
    std::unique_lock s_Lock(g_Mutex);
    std::vector<uint64_t> s_Result;
    s_Result.swap(g_TalkRequests);
    return s_Result;
}

bool WorldScript::BlocksReplay(void* p_Object, uint32_t p_Pin, bool p_True) {
    // Talk To activators may be set through either SetTrue or SetValue. A
    // SetValue(false) reset must still reach the game, also inside a replay
    // that is finishing a conversation. The pinned activator is a cheap
    // pre-filter; MightWatch rejects every unrelated entity.
    const bool s_Press = TalkActivationInput(p_Pin, p_True);
    if ((!Replaying() && !s_Press) || !MightWatch(p_Object))
        return false;

    std::shared_lock s_Lock(g_Mutex);
    const auto s_It = g_ByObject.find(p_Object);

    if (s_It == g_ByObject.end())
        return false;
    const auto s_Source = s_It->second.source;
    if (!Replaying()) {
        if (s_Source != Source::LocalStoryActivation || !Shared() || g_GrantedActivation == p_Object)
            return false;
        if (s_It->second.peerTalkBlocked)
            return true;
        if (!g_TalkAuthority || !s_It->second.talkResolved)
            return false;
        // Never dispatch SDK calls from an input hook. Drain on the game thread.
        std::lock_guard s_QueueLock(g_FiredMutex);
        const uint64_t s_Key = s_It->second.key;
        if (g_TalkRequests.size() < 32 && std::ranges::find(g_TalkRequests, s_Key) == g_TalkRequests.end())
            g_TalkRequests.push_back(s_Key);
        return true;
    }
    return (s_Source == Source::LocalPresentation && LocalPresentationInput(p_Pin)) ||
        (s_Source == Source::LocalStoryActivation && s_Press);
}

void WorldScript::StartPeerVoice(void* p_Object, bool p_Narration) {
    std::lock_guard s_Lock(g_FiredMutex);
    const uint64_t s_Now = GetTickCount64();
    g_PeerVoices.insert_or_assign(p_Object, PeerVoice { s_Now + c_PeerVoiceWaitMs, p_Narration, s_Now });
}

void WorldScript::TagPeerVoice(void* p_Object, int32_t p_Handle) {
    std::lock_guard s_Lock(g_FiredMutex);
    if (const auto s_Voice = g_PeerVoices.find(p_Object); s_Voice != g_PeerVoices.end()) {
        s_Voice->second.handle = p_Handle;
        // The game took the line: it stays the partner's until it ends, however long the speaker
        // takes to begin it.
        if (p_Handle >= 0)
            s_Voice->second.until = GetTickCount64() + c_PeerVoiceMs;
    }
}

void WorldScript::SetLineHandleReader(LineHandleReader p_Reader) {
    g_LineHandle.store(p_Reader, std::memory_order_relaxed);
}

WorldScript::PeerVoicePhase WorldScript::PeerVoiceState(void* p_Object) {
    std::lock_guard s_Lock(g_FiredMutex);
    const auto s_Voice = g_PeerVoices.find(p_Object);
    if (s_Voice == g_PeerVoices.end() || GetTickCount64() >= s_Voice->second.until)
        return PeerVoicePhase::None;
    return s_Voice->second.started ? PeerVoicePhase::Started : PeerVoicePhase::Waiting;
}

void WorldScript::StopPeerVoice(void* p_Object) {
    if (!MightWatch(p_Object))
        return;
    std::lock_guard s_Lock(g_FiredMutex);
    g_PeerVoices.erase(p_Object);
}

bool WorldScript::PeerVoiceActive(void* p_Object) {
    std::lock_guard s_Lock(g_FiredMutex);
    const auto s_Voice = g_PeerVoices.find(p_Object);
    return s_Voice != g_PeerVoices.end() && GetTickCount64() < s_Voice->second.until;
}

bool WorldScript::TellsLineStart(void* p_Object, int32_t p_Handle) {
    std::lock_guard s_Lock(g_FiredMutex);
    const uint64_t s_Now = GetTickCount64();
    if (const auto s_Taken = g_TakenOver.find(p_Object); s_Taken != g_TakenOver.end()) {
        const bool s_Recent = s_Now - s_Taken->second < c_TakenOverMs;
        g_TakenOver.erase(s_Taken);
        if (s_Recent)
            return false;
    }
    const auto s_Voice = g_PeerVoices.find(p_Object);
    if (s_Voice == g_PeerVoices.end())
        return true;
    auto& s_Replay = s_Voice->second;
    if (s_Now < s_Replay.until && !s_Replay.narration) {
        // Started here by what a partner's line set off: the partner says it itself.
        if (s_Replay.chained && s_Replay.handle < 0) {
            s_Replay.handle = p_Handle;
            s_Replay.until = s_Now + c_PeerVoiceMs;
            return false;
        }
        // The replay's own voice handle, seen late: still the partner's.
        if (s_Replay.handle >= 0 && s_Replay.handle == p_Handle)
            return false;
    }
    // The partner's cue landed first and started the line; this game's scene starting it too owns
    // it from now on: its outputs go to that scene, and the partner already played it.
    const bool s_Live = s_Now < s_Voice->second.until;
    g_PeerVoices.erase(s_Voice);
    return !s_Live;
}

WorldScript::LineOutput WorldScript::PeerVoiceOutput(void* p_Object, uint32_t p_Pin) {
    const bool s_LineEnd = p_Pin == PinId("OnCompleted") || p_Pin == PinId("OnAborted");
    const bool s_LineStart = p_Pin == PinId("OnStart");
    const bool s_NarrationEnd = p_Pin == PinId("AudioDone");
    const bool s_NarrationStart = p_Pin == PinId("OnUnlocked");
    if (!(s_LineStart || s_LineEnd || s_NarrationStart || s_NarrationEnd) || !MightWatch(p_Object))
        return LineOutput::Ours;

    std::lock_guard s_Lock(g_FiredMutex);
    const auto s_Voice = g_PeerVoices.find(p_Object);
    if (s_Voice == g_PeerVoices.end())
        return LineOutput::Ours;

    const uint64_t s_Now = GetTickCount64();
    if (s_Now >= s_Voice->second.until) {
        g_PeerVoices.erase(s_Voice);
        return LineOutput::Ours;
    }

    // This game's own scene started the line again (a new handle): its outputs are this game's.
    if (const auto s_Read = g_LineHandle.load(std::memory_order_relaxed);
        s_Read && !s_Voice->second.narration && s_Voice->second.handle >= 0) {
        const int32_t s_Handle = s_Read(p_Object);
        if (s_Handle >= 0 && s_Handle != s_Voice->second.handle) {
            g_PeerVoices.erase(s_Voice);
            g_TakenOver.insert_or_assign(p_Object, s_Now);
            return LineOutput::Ours;
        }
    }

    const bool s_Start = s_Voice->second.narration ? s_NarrationStart : s_LineStart;
    const bool s_End = s_Voice->second.narration ? s_NarrationEnd : s_LineEnd;
    const bool s_Own = s_Voice->second.own;
    if (s_End)
        g_PeerVoices.erase(s_Voice);
    else if (s_Start) {
        s_Voice->second.until = s_Now + c_PeerVoiceMs;
        s_Voice->second.started = true;
    }
    if (!(s_Start || s_End))
        return LineOutput::Ours;
    return s_Own ? LineOutput::Shared : LineOutput::Partners;
}

void WorldScript::ChainPeerVoice(void* p_Object, uint32_t p_Pin) {
    if (!Replaying() || !MightWatch(p_Object))
        return;

    bool s_Narration;
    {
        std::shared_lock s_WatchLock(g_Mutex);
        const auto s_It = g_ByObject.find(p_Object);
        if (s_It == g_ByObject.end() || !IsVoiceSource(s_It->second.source) || p_Pin != ReplayInput(s_It->second.source))
            return;
        s_Narration = s_It->second.source == Source::Narrator;
    }

    std::lock_guard s_Lock(g_FiredMutex);
    const uint64_t s_Now = GetTickCount64();
    // The partner's own cue for it (armed just before its Start) stays as it is.
    if (const auto s_Voice = g_PeerVoices.find(p_Object); s_Voice != g_PeerVoices.end() && s_Now < s_Voice->second.until)
        return;
    PeerVoice s_Chained { s_Now + c_PeerVoiceWaitMs, s_Narration, s_Now };
    s_Chained.chained = true;
    g_PeerVoices.insert_or_assign(p_Object, s_Chained);
}

bool WorldScript::RepeatsPeerVoice(void* p_Object, uint32_t p_Pin) {
    const bool s_LineStart = p_Pin == PinId("Start");
    if (!(s_LineStart || p_Pin == PinId("Trigger")) || !MightWatch(p_Object))
        return false;

    std::lock_guard s_Lock(g_FiredMutex);
    const auto s_Voice = g_PeerVoices.find(p_Object);
    if (s_Voice == g_PeerVoices.end() || GetTickCount64() >= s_Voice->second.until)
        return false;

    auto& s_Replay = s_Voice->second;
    if (s_LineStart == s_Replay.narration)
        return false;
    const auto s_Read = g_LineHandle.load(std::memory_order_relaxed);
    // The line still holds the replay's voice handle: it is that replay, still playing.
    const bool s_Holds = !s_Replay.narration && s_Replay.handle >= 0 && s_Read && s_Read(p_Object) == s_Replay.handle;
    bool s_Repeat;
    // A Start that a partner's replayed action set off while the cue's playback holds the line is
    // the same start, however late the action came.
    if (Replaying() && s_Holds)
        s_Repeat = true;
    else if (GetTickCount64() - s_Replay.since >= c_RepeatStartMs)
        s_Repeat = false;
    else if (s_Replay.narration || s_Replay.handle < 0)
        s_Repeat = s_Replay.started;
    else
        s_Repeat = !s_Read || s_Holds;
    // This game's own scene runs the line too: its end is that scene's as well (its player's camera
    // or hero sequence may go on from it), not only a consequence of the partner's line.
    if (s_Repeat && !Replaying())
        s_Replay.own = true;
    return s_Repeat;
}

void WorldScript::OnPin(void* p_Object, uint32_t p_Pin, ValueKind p_Kind, uint32_t p_Bits, const char* p_TypeName, bool p_Input) {
    // Input hooks observe dispatch before the game accepts it. The caller commits a successful replay.
    if (p_Input && Replaying())
        return;

    std::shared_lock s_WatchLock(g_Mutex);
    const auto s_It = g_ByObject.find(p_Object);

    if (s_It == g_ByObject.end())
        return;

    const auto& s_Entry = s_It->second;

    // A late Done from a previous attempt is not evidence that a retry started.
    if (g_TalkAuthority && s_Entry.source == Source::StoryScene && !p_Input && !Replaying() &&
        (p_Pin == PinId("OnStart") || p_Pin == PinId("OnDone"))) {
        std::lock_guard s_Lock(g_FiredMutex);
        const auto s_It = g_Attempts.find(s_Entry.key);
        if (p_Pin == PinId("OnStart")) {
            if (s_It != g_Attempts.end())
                s_It->second.started = true;
        }
        else if (g_TalkCompletions.size() < 64) {
            const bool s_Started = s_It != g_Attempts.end() && s_It->second.started;
            g_TalkCompletions.push_back({ s_Started ? s_It->second.serial : 0, s_Entry.key, ++g_CompletionSequence });
            if (s_Started)
                s_It->second.started = false;
        }
    }
    if (s_Entry.source == Source::Narrator && !p_Input && (p_Pin == PinId("OnUnlocked") || p_Pin == PinId("AudioDone"))) {
        std::lock_guard s_Lock(g_FiredMutex);
        if (p_Pin == PinId("OnUnlocked"))
            g_Narrating.insert_or_assign(p_Object, GetTickCount64());
        else
            g_Narrating.erase(p_Object);
    }

    if (s_Entry.source == Source::MissionValue && !p_Input && (p_Pin == PinId("OnTrue") || p_Pin == PinId("OnFalse"))) {
        p_Bits = p_Pin == PinId("OnTrue") ? 1u : 0u;
        p_Kind = Value_Bool;
        p_Pin = PinId("OnValue");
    }

    const uint32_t s_ReplayInput = ReplayInput(s_Entry.source);
    const uint32_t s_Capture = p_Input && p_Pin == s_ReplayInput ? CaptureOutput(s_Entry.source) : 0;

    if (s_Capture)
        p_Pin = s_Capture;
    else if (p_Input != CapturesInput(s_Entry.source))
        return;

    const uint64_t s_Now = GetTickCount64();
    const uint64_t s_Key = QuietKey(s_Entry.key, p_Pin);
    if (!IsMilestone(s_Entry.source, p_Pin)) {
        if (s_Entry.source == Source::Action && !Replaying()) {
            std::lock_guard s_Lock(g_FiredMutex);
            PinSeen& s_Seen = g_PinSeen[s_Key];
            if (s_Seen.last && s_Now - s_Seen.last < 1500 && !s_Seen.repeating) {
                s_Seen.repeating = true;
                g_Repeating.fetch_add(1, std::memory_order_relaxed);
            }
            s_Seen.last = s_Now;
            g_Far.fetch_add(1, std::memory_order_relaxed);
        }
        return;
    }

    if (s_Entry.source == Source::MissionValue) {
        if (p_Kind != Value_Bool || p_Bits > 1)
            return;
    }
    // The other replay inputs carry no arguments.
    else if (s_ReplayInput) {
        p_Kind = Value_None;
        p_Bits = 0;
    }

    float s_Distance = -1.f;

    if (s_Entry.hasPos && g_Hero.load(std::memory_order_relaxed)) {
        const float s_X = s_Entry.pos[0] - g_HeroX.load(std::memory_order_relaxed);
        const float s_Y = s_Entry.pos[1] - g_HeroY.load(std::memory_order_relaxed);
        const float s_Z = s_Entry.pos[2] - g_HeroZ.load(std::memory_order_relaxed);
        s_Distance = std::sqrt(s_X * s_X + s_Y * s_Y + s_Z * s_Z);
    }

    g_Seen.fetch_add(1, std::memory_order_relaxed);
    bool s_Note = false;
    const char* s_Why = nullptr;

    {
        std::lock_guard s_Lock(g_FiredMutex);
        PinSeen& s_Seen = g_PinSeen[s_Key];
        auto& s_Stage = g_StoryStages[static_cast<size_t>(s_Entry.storyTrack)];
        const bool s_Story = s_Entry.storyTrack != StoryTrack::None;

        if (s_Story && s_Entry.storyStage <= s_Stage)
            return;

        if (s_Story)
            s_Stage = s_Entry.storyStage;

        const bool s_Duplicate = s_Seen.applied && s_Seen.kind == p_Kind && s_Seen.bits == p_Bits &&
            (PlaysOnce(s_Entry.source) || s_Now - s_Seen.applied < DuplicateWindow(s_Entry.source) ||
                (s_Seen.fromPeer && s_Now - s_Seen.fromPeer < c_ReplayEchoMs));

        if (!s_Duplicate && p_Kind != Value_Other) {
            // Record the local execution even during replay: this pin may be a consequence
            // of an earlier replayed action and arrive from the partner in its own message.
            s_Seen.applied = s_Now;
            s_Seen.kind = p_Kind;
            s_Seen.bits = p_Bits;
            s_Seen.fromPeer = Replaying() ? s_Now : 0;
        }

        if (Replaying())
            return;

        s_Note = ++s_Seen.count <= 3;

        if (!s_Entry.shared || !Shared())
            s_Why = "sharing disabled";
        else if (p_Kind == Value_Other && s_Entry.source != Source::Pickup) {
            s_Why = "unsupported value type";
            g_WithData.fetch_add(1, std::memory_order_relaxed);
        }
        else if (s_Duplicate)
            s_Why = "duplicate pin";
        else if (g_Pending.size() < 256) {
            s_Why = "queued for the partner";
            g_Pending.push_back({ s_Entry.key, p_Pin, p_Kind, p_Bits });
        }
        else {
            s_Why = "script queue full";
        }
    }

    if (s_Note)
        BlackBox::Note("script", "%s of '%s' (type %x, key %016llx, %.1f m from our 47, %s value %08x): %s", PinName(p_Pin).c_str(), s_Entry.name, s_Entry.type,
            static_cast<unsigned long long>(s_Entry.key), s_Distance, p_TypeName ? p_TypeName : "", p_Bits, s_Why);
}

std::string WorldScript::Encode(const Fired& p_Fired) {
    return std::to_string(p_Fired.key) + " " + std::to_string(p_Fired.pin) + " " +
        std::to_string(p_Fired.kind) + " " + std::to_string(p_Fired.bits);
}

bool WorldScript::Decode(const std::string& p_Text, Fired& p_Out) {
    std::istringstream s_In(p_Text);
    Fired s_Fired;

    if (!(s_In >> s_Fired.key >> s_Fired.pin) || !s_Fired.key || !s_Fired.pin)
        return false;

    // The test channel also accepts a key and pin for a signal with no data.
    if (!(s_In >> std::ws).eof() && (!(s_In >> s_Fired.kind >> s_Fired.bits) || !(s_In >> std::ws).eof()))
        return false;

    switch (s_Fired.kind) {
        case Value_None:
        case Value_Hero:
        case Value_NullEntity:
            if (s_Fired.bits)
                return false;
            break;
        case Value_Bool:
            if (s_Fired.bits > 1)
                return false;
            break;
        case Value_Float:
            if (!std::isfinite(std::bit_cast<float>(s_Fired.bits)))
                return false;
            break;
        case Value_Int32:
        case Value_UInt32: break;
        default: return false;
    }

    p_Out = s_Fired;
    return true;
}

std::string WorldScript::EncodeVoice(const VoiceCue& p_Cue) {
    return Encode(p_Cue.pin) + " " + std::to_string(p_Cue.speaker);
}

bool WorldScript::DecodeVoice(const std::string& p_Text, VoiceCue& p_Out) {
    const size_t s_Last = p_Text.rfind(' ');
    if (s_Last == std::string::npos)
        return false;
    VoiceCue s_Cue;
    const auto* s_End = p_Text.data() + p_Text.size();
    const auto s_Speaker = std::from_chars(p_Text.data() + s_Last + 1, s_End, s_Cue.speaker);
    if (s_Speaker.ec != std::errc() || s_Speaker.ptr != s_End ||
        !Decode(p_Text.substr(0, s_Last), s_Cue.pin) || s_Cue.pin.kind != Value_None)
        return false;
    p_Out = s_Cue;
    return true;
}

bool WorldScript::Take(std::vector<Fired>& p_Out) {
    std::lock_guard s_Lock(g_FiredMutex);
    p_Out.insert(p_Out.end(), g_Pending.begin(), g_Pending.end());
    g_Told.fetch_add(static_cast<uint32_t>(g_Pending.size()), std::memory_order_relaxed);
    g_Pending.clear();
    return !p_Out.empty();
}

namespace {
// Whether a held voice cue's line still plays here (g_FiredMutex held).
bool HeldPlaying(const HeldVoice& p_Held, uint64_t p_Now, WorldScript::LineHandleReader p_Read) {
    if (p_Held.narration) {
        const auto s_Narration = g_Narrating.find(p_Held.object);
        return s_Narration != g_Narrating.end() && p_Now - s_Narration->second < c_HeldNarrationMs;
    }
    // A line's voice handle goes back to -1 when it ends.
    const int32_t s_Handle = p_Read ? p_Read(p_Held.object) : WorldScript::c_HandleUnknown;
    return s_Handle >= 0 || (s_Handle == WorldScript::c_HandleUnknown && p_Now - p_Held.since < c_HeldLineMs);
}
}

void WorldScript::Unsent(const Fired& p_Fired) {
    std::shared_lock s_WatchLock(g_Mutex);
    const auto s_Key = g_ByKey.find(p_Fired.key);
    if (s_Key == g_ByKey.end())
        return;
    const auto& s_Entry = g_ByObject.at(s_Key->second);
    if (!IsVoiceSource(s_Entry.source))
        return;

    std::lock_guard s_Lock(g_FiredMutex);
    // The partner's own cue for the line was applied here meanwhile: the partner has it.
    const auto s_Seen = g_PinSeen.find(QuietKey(p_Fired.key, p_Fired.pin));
    if (s_Seen != g_PinSeen.end() && s_Seen->second.fromPeer)
        return;
    if (s_Seen != g_PinSeen.end())
        s_Seen->second.applied = 0;

    const uint64_t s_Now = GetTickCount64();
    std::erase_if(g_Held, [&](const HeldVoice& p_Held) { return p_Held.fired.key == p_Fired.key && p_Held.fired.pin == p_Fired.pin; });
    // A long time out of sync (playing alone, or before the partner joins) holds many lines that
    // ended long ago: they make room, then the oldest.
    if (g_Held.size() >= c_HeldMax) {
        const auto s_Read = g_LineHandle.load(std::memory_order_relaxed);
        std::erase_if(g_Held, [&](const HeldVoice& p_Held) { return !HeldPlaying(p_Held, s_Now, s_Read); });
    }
    if (g_Held.size() >= c_HeldMax)
        g_Held.erase(std::min_element(g_Held.begin(), g_Held.end(), [](const HeldVoice& a, const HeldVoice& b) { return a.since < b.since; }));
    g_Held.push_back({ p_Fired, s_Key->second, s_Entry.source == Source::Narrator, s_Now });
}

void WorldScript::TellHeld() {
    std::lock_guard s_Lock(g_FiredMutex);
    if (g_Held.empty())
        return;

    const uint64_t s_Now = GetTickCount64();
    const auto s_Read = g_LineHandle.load(std::memory_order_relaxed);
    for (const auto& s_Held : g_Held) {
        if (!HeldPlaying(s_Held, s_Now, s_Read))
            continue;

        // Told since (seen starting again), or the partner's cue for it applied here meanwhile.
        PinSeen& s_Seen = g_PinSeen[QuietKey(s_Held.fired.key, s_Held.fired.pin)];
        if (s_Seen.applied && s_Seen.applied >= s_Held.since)
            continue;

        s_Seen.applied = s_Now;
        s_Seen.kind = s_Held.fired.kind;
        s_Seen.bits = s_Held.fired.bits;
        s_Seen.fromPeer = 0;
        if (g_Pending.size() < 256)
            g_Pending.push_back(s_Held.fired);
    }
    g_Held.clear();
}

bool WorldScript::Restorable(const Fired& p_Fired) {
    std::shared_lock s_Lock(g_Mutex);
    const auto s_Key = g_ByKey.find(p_Fired.key);

    if (s_Key == g_ByKey.end())
        return false;

    const auto& s_Watch = g_ByObject.at(s_Key->second);
    return s_Watch.shared && !IsVoiceSource(s_Watch.source) && s_Watch.source != Source::StoryScene && p_Fired.kind != Value_Hero &&
        IsMilestone(s_Watch.source, p_Fired.pin) && HasReplayPayload(s_Watch.source, p_Fired);
}

bool WorldScript::IsVoice(const Fired& p_Fired) {
    std::shared_lock s_Lock(g_Mutex);
    const auto s_Key = g_ByKey.find(p_Fired.key);
    if (s_Key == g_ByKey.end())
        return false;
    const auto& s_Watch = g_ByObject.at(s_Key->second);
    return s_Watch.shared && IsVoiceSource(s_Watch.source) &&
        IsMilestone(s_Watch.source, p_Fired.pin) && HasReplayPayload(s_Watch.source, p_Fired);
}

WorldScript::Replay WorldScript::PrepareReplay(const Fired& p_Fired, std::string& p_Name, uint32_t& p_TargetPin) {
    std::shared_lock s_WatchLock(g_Mutex);
    const auto s_It = g_ByKey.find(p_Fired.key);

    if (s_It == g_ByKey.end()) {
        g_Unknown.fetch_add(1, std::memory_order_relaxed);
        return Replay::Missing;
    }

    const auto& s_Entry = g_ByObject.at(s_It->second);

    if (!Shared() || !s_Entry.shared || !IsMilestone(s_Entry.source, p_Fired.pin) || !HasReplayPayload(s_Entry.source, p_Fired))
        return Replay::Skip;

    const uint32_t s_ReplayInput = ReplayInput(s_Entry.source);

    const uint64_t s_Now = GetTickCount64();

    {
        std::lock_guard s_Lock(g_FiredMutex);
        const auto s_Stage = g_StoryStages[static_cast<size_t>(s_Entry.storyTrack)];
        if (s_Entry.storyTrack != StoryTrack::None && s_Entry.storyStage <= s_Stage)
            return Replay::Skip;

        // A narration still playing here (this game's own, or the partner's replayed earlier) is
        // not started over it: lines have their voice handle for that (ApplyPeerScriptPin).
        if (s_Entry.source == Source::Narrator) {
            if (const auto s_Narration = g_Narrating.find(s_It->second);
                s_Narration != g_Narrating.end() && s_Now - s_Narration->second < c_HeldNarrationMs)
                return Replay::Skip;
        }

        const auto s_Seen = g_PinSeen.find(QuietKey(p_Fired.key, p_Fired.pin));
        if (s_Entry.source != Source::MissionValue && s_Seen != g_PinSeen.end()) {
            const auto& s_Recent = s_Seen->second;
            if (s_Recent.applied && s_Recent.kind == p_Fired.kind && s_Recent.bits == p_Fired.bits &&
                (PlaysOnce(s_Entry.source) || s_Now - s_Recent.applied < DuplicateWindow(s_Entry.source)))
                return Replay::Skip;
        }
    }

    p_Name = s_Entry.name;
    p_TargetPin = s_Entry.source == Source::MissionValue ? (p_Fired.bits ? PinId("SetTrue") : PinId("SetFalse")) :
        (s_ReplayInput ? s_ReplayInput : p_Fired.pin);
    return s_ReplayInput || CapturesInput(s_Entry.source) ? Replay::Input : Replay::Output;
}

void WorldScript::CommitReplay(const Fired& p_Fired) {
    std::shared_lock s_WatchLock(g_Mutex);
    const auto s_Key = g_ByKey.find(p_Fired.key);
    if (s_Key == g_ByKey.end())
        return;

    const auto& s_Entry = g_ByObject.at(s_Key->second);
    std::lock_guard s_Lock(g_FiredMutex);
    const uint64_t s_Now = GetTickCount64();
    auto& s_Seen = g_PinSeen[QuietKey(p_Fired.key, p_Fired.pin)];
    s_Seen.applied = s_Seen.fromPeer = s_Now;
    s_Seen.kind = p_Fired.kind;
    s_Seen.bits = p_Fired.bits;
    if (s_Entry.storyTrack != StoryTrack::None) {
        auto& s_Stage = g_StoryStages[static_cast<size_t>(s_Entry.storyTrack)];
        s_Stage = std::max(s_Stage, s_Entry.storyStage);
    }
    g_Applied.fetch_add(1, std::memory_order_relaxed);
}

WorldScript::ReplayScope::ReplayScope() {
    ++t_Replaying;
}

WorldScript::ReplayScope::~ReplayScope() {
    --t_Replaying;
}

bool WorldScript::Replaying() {
    return t_Replaying > 0;
}

WorldScript::Counts WorldScript::Stats() {
    Counts s_Counts;
    {
        std::shared_lock s_Lock(g_Mutex);
        s_Counts.watched = g_ByObject.size();

        for (const auto& [s_Object, s_Entry] : g_ByObject)
            s_Counts.shared += s_Entry.shared ? 1 : 0;
    }

    s_Counts.seen = g_Seen;
    s_Counts.told = g_Told;
    s_Counts.applied = g_Applied;
    s_Counts.unknown = g_Unknown;
    s_Counts.scripted = g_Far;
    s_Counts.withData = g_WithData;
    s_Counts.repeating = g_Repeating;
    return s_Counts;
}

std::vector<WorldScript::Watched> WorldScript::List() {
    std::vector<Watched> s_Out;
    std::shared_lock s_Lock(g_Mutex);
    s_Out.reserve(g_ByObject.size());

    for (const auto& [s_Object, s_Entry] : g_ByObject)
        s_Out.push_back(s_Entry);

    return s_Out;
}

uint64_t WorldScript::KeyOf(void* p_Object) {
    std::shared_lock s_Lock(g_Mutex);
    const auto s_It = g_ByObject.find(p_Object);
    return s_It == g_ByObject.end() ? 0 : s_It->second.key;
}

std::string WorldScript::Describe() {
    const Counts c = Stats();
    char s_Text[256];
    std::snprintf(s_Text, sizeof(s_Text), "%zu interactions watched, %zu of a shared kind%s; %u pins seen, %u told, %u applied for the partner, "
        "%u of theirs not in this game, %u the script's own, %u repeating, %u with a value that can't be sent",
        c.watched, c.shared, g_Shared ? "" : " (sharing off)", c.seen, c.told, c.applied, c.unknown, c.scripted, c.repeating, c.withData);
    return s_Text;
}
