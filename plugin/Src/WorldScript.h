#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

// Scripted interactions, shared between the two games.
//
// A mission's own logic runs in each game by itself. When a player uses something that only the
// mission script cares about (signs a paper, sabotages a machine, pours a drink), the level's
// interaction entity (ZHM5Action) signals an output pin and the script takes it from there:
// objectives advance, an NPC is sent to talk. In the partner's game nobody pressed anything, so
// its script stayed where it was, and whichever game ran the NPC, the mission was stuck (a target
// who never spoke again after the NDA was signed, 0.13.95).
//
// Each replay targets the matching entity in the partner's scene. The voice of a
// conversation and the state changes made by its script have separate lifetimes.
namespace WorldScript {

enum class Source {
    Action, Pickup, LevelObjective, Objective, Breadcrumb, CameraScan, CameraHack,
    Conversation, Narrator, ProgressFlag, StoryState, MissionValue, StoryReveal, LocalPresentation,
    StoryScene, LocalStoryActivation
};

enum class StoryTrack { None, StaffEscort, Butler, Ingram, Count };

constexpr uint32_t PinId(const char* p_Name) {
    uint32_t s_Hash = 0xFFFFFFFF;

    for (; *p_Name; ++p_Name) {
        s_Hash ^= static_cast<uint8_t>(*p_Name);

        for (int i = 0; i < 8; ++i)
            s_Hash = (s_Hash >> 1) ^ (0xEDB88320 & (0 - (s_Hash & 1)));
    }

    return ~s_Hash;
}

// The input pins a Talk To activator can receive when a prompt is pressed,
// or reset with SetValue(false). Other inputs (SetFalse, reset/stop pins) pass.
constexpr bool TalkActivationInput(uint32_t p_Pin, bool p_True = true) {
    return p_Pin == PinId("SetTrue") || (p_Pin == PinId("SetValue") && p_True) ||
        p_Pin == PinId("SetCurrent") || p_Pin == PinId("Activate") ||
        p_Pin == PinId("Trigger") || p_Pin == PinId("Start");
}

constexpr bool ActionCompleted(uint32_t p_Pin) {
    switch (p_Pin) {
        case PinId("Activated"):
        case PinId("ActivatedVoid"):
        case PinId("Completed"):
        case PinId("OnCompleted"):
        case PinId("ActionCompleted"):
        case PinId("OnActionCompleted"):
        case PinId("Executed"):
        case PinId("ExecutedData"):
        case PinId("OnExecuted"):
        case PinId("ItemUsed"):
        case PinId("OnUsed"):
        case PinId("OnSuccess"): return true;
        default: return false;
    }
}

constexpr bool SceneCompleted(uint32_t p_Pin) {
    switch (p_Pin) {
        case PinId("Done"):
        case PinId("OnDone"):
        case PinId("Completed"):
        case PinId("OnCompleted"):
        case PinId("Finished"):
        case PinId("AudioDone"):
        case PinId("OnFinished"): return true;
        default: return false;
    }
}

constexpr bool LocalPresentationInput(uint32_t p_Pin) {
    switch (p_Pin) {
        case PinId("Enter"):
        case PinId("Leave"):
        case PinId("EnterCloset"):
        case PinId("ExitCloset"):
        case PinId("EnterSafeZone"):
        case PinId("ExitSafeZone"):
        case PinId("EnterSafeZoneNoAnim"):
        case PinId("ExitSafeZoneNoAnim"):
        case PinId("DEBUG_EnterSafeZone"):
        case PinId("DEBUG_ExitSafeZone"):
        case PinId("Activate"):
        case PinId("Teleport"):
        case PinId("TeleportTo"):
        case PinId("OverrideCamera"):
        case PinId("OriginalCamera"):
        case PinId("DefaultCamera"):
        case PinId("IntroCutStart"):
        case PinId("IntroCutEnd"):
        case PinId("GiveOutfit"):
        case PinId("BlendIn"):
        case PinId("BlendOut"):
        case PinId("Play"):
        case PinId("PlayFrom"):
        case PinId("Start"):
        case PinId("StartAndSkipToEnd"):
        case PinId("Skip"):
        case PinId("SkipTo"):
        case PinId("SkipToEnd"):
        case PinId("Pause"):
        case PinId("Unpause"):
        case PinId("Resume"):
        case PinId("Abort"):
        case PinId("Stop"):
        case PinId("Reset"):
        case PinId("Time"): return true;
        default: return false;
    }
}

struct Watched {
    void* object = nullptr;  // the entity (ZEntityRef::m_pObj)
    uint64_t key = 0;        // its place in the scene: the same in both games
    int32_t type = 0;        // EActionType
    bool shared = false;     // of a kind that is told to the partner
    bool hasPos = false;
    float pos[3] {};
    char name[40] {};
    Source source = Source::Action;
    StoryTrack storyTrack = StoryTrack::None;
    uint8_t storyStage = 0;
    bool peerTalkBlocked = false;
    bool talkResolved = false;
};

// The level's interactions, set when a mission is ready (replaces the last list).
void SetWatched(std::vector<Watched> p_List);
void Clear();
// Where our 47 stands (each frame).
void SetHero(float p_X, float p_Y, float p_Z, void* p_Hero);
bool IsHero(void* p_Object);
// [sync] scripted_actions: told and applied, or only watched (the flight recorder still gets them).
void SetShared(bool p_On);
bool Shared();

// What a pin carries: nothing, or a simple value that can be sent (anything else is never shared).
enum ValueKind : int {
    Value_None = 0, Value_Int32 = 1, Value_Bool = 2, Value_Float = 3, Value_UInt32 = 4,
    Value_Hero = 5, Value_NullEntity = 6, Value_Other = -1
};
ValueKind KindOf(const char* p_TypeName);

// Called from the pin hooks, on whichever thread signals the pin.
bool MightWatch(void* p_Object);
void OnPin(void* p_Object, uint32_t p_Pin, ValueKind p_Kind, uint32_t p_Bits, const char* p_TypeName, bool p_Input);
bool BlocksReplay(void* p_Object, uint32_t p_Pin, bool p_True = true);
void SetPeerTalkBlocked(void* p_Activation, bool p_Blocked);
uint64_t TalkActivationKey(void* p_Object);
void SetTalkAuthority(bool p_On);
void SetTalkResolved(void* p_Activation, bool p_Resolved);
std::vector<uint64_t> TakeTalkRequests();
void BindTalkPress(void* p_Button, void* p_Activation);
void BindTalkReset(void* p_Root, void* p_Fork, uint64_t p_Key);
void ObserveTalkReset(void* p_Object, uint32_t p_Pin, bool p_Input);
std::unordered_map<uint64_t, uint64_t> TakeTalkResets(); // last native event sequence per prompt
bool InterceptTalkPress(void* p_Button, uint64_t* p_Key = nullptr);
void ObserveTalkPlaying(uint64_t p_Scene, uint32_t p_Serial);
void ArmTalk(uint64_t p_Scene, uint32_t p_Serial);
struct TalkCompletion {
    uint32_t serial;
    bool ForGrant(uint64_t p_Scene, uint32_t p_Serial) const {
        return p_Serial && serial == p_Serial && scene == p_Scene;
    }
    uint64_t scene, sequence;
    bool Matches(uint64_t p_Scene, uint64_t p_Cursor) const {
        return scene == p_Scene && sequence > p_Cursor;
    }
};
uint64_t TalkCompletionCursor();
std::vector<TalkCompletion> TakeTalkCompletions();
struct TalkGrant {
    explicit TalkGrant(void* p_Activation);
    ~TalkGrant();
    TalkGrant(const TalkGrant&) = delete;
    TalkGrant& operator=(const TalkGrant&) = delete;
private:
    void* m_Previous;
};
void StartPeerVoice(void* p_Object, bool p_Narration);
// The voice handle the partner's replayed line got here (-1 when unknown). A line whose handle then
// changes was started again by this game's own scene, and its outputs are this game's.
void TagPeerVoice(void* p_Object, int32_t p_Handle);
// How a dialogue line's current voice handle is read (set once the handle's place is known).
// It returns the handle, -1 when the line isn't playing, or c_HandleUnknown when the handle's
// place in the entity is not known on this game build.
using LineHandleReader = int32_t (*)(void* p_Line);
inline constexpr int32_t c_HandleUnknown = -2;
void SetLineHandleReader(LineHandleReader p_Reader);
void StopPeerVoice(void* p_Object);
bool PeerVoiceActive(void* p_Object);
// This game's own scene started a dialogue line (its voice handle changed to p_Handle): true when
// the start is ours to tell the partner; false when it is the partner's (its replay, or started
// here by what a partner's line set off) or takes over a line the partner's cue had started here.
bool TellsLineStart(void* p_Object, int32_t p_Handle);
// Whose a start or end of a line is: this game's own; the partner's (a line replayed here from the
// partner's cue, or set off by it): what it sets off here (a flag, an actor one-liner's state, a
// condition) is the partner's line's and is not told back; or both games' scenes' (this game's own
// scene started it too), dispatched as this game's own. See DispatchPeerVoiceOutput.
enum class LineOutput { Ours, Partners, Shared };
LineOutput PeerVoiceOutput(void* p_Object, uint32_t p_Pin);
// This game's own scene starting a line (Start, or Trigger for narration) that already plays here
// from the partner's cue: the input hook drops it, so the line doesn't start twice, and its end
// still reaches this game's scene (as both games', see LineOutput::Shared). Only within moments of
// the partner's cue, unless a partner's replayed action starts it while the cue's playback still
// holds the line: a later Start is new.
bool RepeatsPeerVoice(void* p_Object, uint32_t p_Pin);
// A line started (Start, or Trigger for narration) while a partner's line or action is replayed
// here: what the partner's line set off. The line is the partner's like its cue would be (its start
// isn't told back, its start and end are dispatched as the partner's), so a chain of lines doesn't
// bounce between the games.
void ChainPeerVoice(void* p_Object, uint32_t p_Pin);
// Where a partner's line replayed here stands (for the logs): its start not seen yet, started,
// or nothing (never replayed, ended, or the window passed).
enum class PeerVoicePhase { None, Waiting, Started };
PeerVoicePhase PeerVoiceState(void* p_Object);

struct Fired {
    uint64_t key = 0;
    uint32_t pin = 0;
    int kind = Value_None;
    uint32_t bits = 0; // the value's bytes (int32, bool, float32, uint32)
};
std::string Encode(const Fired& p_Fired);
bool Decode(const std::string& p_Text, Fired& p_Out);
struct VoiceCue {
    Fired pin;
    uint64_t speaker = 0; // the actor resolved by the running screenplay, 0 for a local voice binding
};
std::string EncodeVoice(const VoiceCue& p_Cue);
bool DecodeVoice(const std::string& p_Text, VoiceCue& p_Out);
// What our player set off since the last call (the game's main thread).
bool Take(std::vector<Fired>& p_Out);
// A voice cue Take handed out that the caller could not send (the games not in sync, or too many
// lines at once): it no longer counts as told, and TellHeld tells it once the caller can send again
// if the line is still playing.
void Unsent(const Fired& p_Fired);
// Queues the held voice cues whose lines still play (a line's voice handle is set; a narration's
// AudioDone not seen), for the next Take; the others are dropped.
void TellHeld();
bool IsVoice(const Fired& p_Fired);
bool Restorable(const Fired& p_Fired);

enum class Replay { Missing, Skip, Input, Output };
Replay PrepareReplay(const Fired& p_Fired, std::string& p_Name, uint32_t& p_TargetPin);
void CommitReplay(const Fired& p_Fired);

class ReplayScope {
public:
    ReplayScope();
    ~ReplayScope();
    ReplayScope(const ReplayScope&) = delete;
    ReplayScope& operator=(const ReplayScope&) = delete;
};
bool Replaying();

// The output hook's dispatch of a line's start or end: a partner's goes to this game's scene with
// what it sets off inside a ReplayScope (p_Dispatch calls the game's own dispatch and returns its
// result); nullopt when it is this game's own (or both games'), for the hook to let through as usual.
template <typename Dispatch>
std::optional<bool> DispatchPeerVoiceOutput(void* p_Object, uint32_t p_Pin, Dispatch&& p_Dispatch) {
    if (PeerVoiceOutput(p_Object, p_Pin) != LineOutput::Partners)
        return std::nullopt;
    const ReplayScope s_Scope;
    return p_Dispatch();
}

struct Counts {
    size_t watched = 0, shared = 0;
    uint32_t seen = 0, told = 0, applied = 0, unknown = 0, scripted = 0, withData = 0, repeating = 0;
};
Counts Stats();
std::string Describe();
// The key of a watched entity (0 when not watched), for the logs.
uint64_t KeyOf(void* p_Object);
// A copy of what is watched (the test channel's list).
std::vector<Watched> List();
// A name for a pin id when it is one of the usual ones (for the logs), else its number.
std::string PinName(uint32_t p_Pin);

} // namespace WorldScript
