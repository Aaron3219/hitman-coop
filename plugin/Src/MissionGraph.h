#pragma once

#include <array>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "WorldScript.h"

// Blueprint resource IDs and the members that implement the stock game's script effects.
// Member IDs only have meaning within their blueprint. The scene walk supplies the instance.
namespace MissionGraph {

// A state reports OnCurrent, never which state it superseded. When a prompt
// depends on A, the transition to B is what removes the prompt.
inline void IncludeControllerStates(std::unordered_set<const void*>& p_Gates, std::span<const void* const> p_States) {
    for (const auto* s_State : p_States)
        if (p_Gates.contains(s_State)) {
            p_Gates.insert(p_States.begin(), p_States.end());
            return;
        }
}

enum class Flow { Other, Action, Relay, Predicate, LocalPresentation };

// Footprint effects use ordinary character volumes. Dartmoor polls Outside through
// ShouldDoFootsteps. Hawke's Bay wires OnTrue/OnFalse straight to a flag. Check the
// effect group so mission volumes with the same names can still be shared.
inline bool InFootprintGroup(const auto& p_Entities, const auto& p_Parent) {
    if (p_Parent.externalSceneIndex != -1 || p_Parent.entityIndex < 0 ||
        static_cast<size_t>(p_Parent.entityIndex) >= p_Entities.size())
        return false;

    const std::string_view s_Group = p_Entities[p_Parent.entityIndex].entityName;
    return s_Group == "FX_Footsteps" || s_Group == "FX_Footsteps_01" || s_Group == "FX_Footprints";
}

// A factory can outlive its TBLU. Own only the data the mission walk needs, never
// the game's strings, object references, or constant pin payloads.
struct Wiring {
    struct Member {
        uint64_t entityId;
        bool footprint;
    };
    struct Link {
        int fromID, toID;
        std::string fromPinName, toPinName;
    };
    int rootEntityIndex = -1;
    std::vector<Member> subEntities;
    std::vector<Link> pinConnections, inputPinForwardings, outputPinForwardings;

    // Pin endpoints are indices into the original TBLU. Match live slots by member id
    // before dereferencing any of them, including in nested action forwarding.
    std::vector<int> FactoryIndices(int64_t p_Count, auto p_IdAt) const {
        if (p_Count != static_cast<int64_t>(subEntities.size()))
            return {};
        std::vector<int> s_Result(subEntities.size());
        for (int i = 0; i < p_Count; ++i) {
            if (p_IdAt(i) == subEntities[i].entityId) {
                s_Result[i] = i;
                continue;
            }
            std::unordered_map<uint64_t, int> s_Slots;
            for (int j = 0; j < p_Count; ++j)
                if (!s_Slots.emplace(p_IdAt(j), j).second)
                    return {};
            for (int j = 0; j < p_Count; ++j) {
                const auto s_It = s_Slots.find(subEntities[j].entityId);
                if (s_It == s_Slots.end())
                    return {};
                s_Result[j] = s_It->second;
                s_Slots.erase(s_It);
            }
            break;
        }
        return s_Result;
    }

    // A mismatch elsewhere in a brick must not erase unrelated prompt links.
    // Never use a positional fallback or bind an ambiguous ID on either side.
    std::vector<int> MatchedSlots(int64_t p_Count, auto p_IdAt) const {
        std::unordered_map<uint64_t, int> s_Live;
        for (int i = 0; i < p_Count; ++i) {
            auto [s_It, s_New] = s_Live.emplace(p_IdAt(i), i);
            if (!s_New)
                s_It->second = -1;
        }
        std::vector<int> s_Result(subEntities.size(), -1);
        std::unordered_map<uint64_t, size_t> s_Seen;
        for (size_t i = 0; i < subEntities.size(); ++i) {
            const auto s_Id = subEntities[i].entityId;
            const auto s_It = s_Live.find(s_Id);
            if (!s_Id || s_Id == UINT64_MAX || s_It == s_Live.end() || s_It->second < 0)
                continue;
            auto [s_First, s_New] = s_Seen.emplace(s_Id, i);
            if (s_New)
                s_Result[i] = s_It->second;
            else
                s_Result[s_First->second] = -1;
        }
        for (int s_Slot : s_Result)
            if (s_Slot >= 0)
                return s_Result;
        return {};
    }

    static std::shared_ptr<const Wiring> Copy(const auto& p_Data) {
        if (!p_Data.pinConnections.size() && !p_Data.inputPinForwardings.size() && !p_Data.outputPinForwardings.size())
            return {};
        auto s_Data = std::make_shared<Wiring>();
        s_Data->rootEntityIndex = p_Data.rootEntityIndex;
        const auto& s_Members = p_Data.subEntities;
        s_Data->subEntities.reserve(s_Members.size());
        for (const auto& s_Member : s_Members)
            s_Data->subEntities.push_back({ s_Member.entityId, InFootprintGroup(s_Members, s_Member.logicalParent) });
        const auto s_Copy = [&](const auto& p_Links, std::vector<Link>& p_Out) {
            p_Out.reserve(p_Links.size());
            for (const auto& s_Link : p_Links) {
                if (s_Link.fromID < 0 || s_Link.toID < 0 || static_cast<size_t>(s_Link.fromID) >= s_Data->subEntities.size() ||
                    static_cast<size_t>(s_Link.toID) >= s_Data->subEntities.size())
                    continue;
                p_Out.push_back({ s_Link.fromID, s_Link.toID, std::string(std::string_view(s_Link.fromPinName)),
                    std::string(std::string_view(s_Link.toPinName)) });
            }
        };
        s_Copy(p_Data.pinConnections, s_Data->pinConnections);
        s_Copy(p_Data.inputPinForwardings, s_Data->inputPinForwardings);
        s_Copy(p_Data.outputPinForwardings, s_Data->outputPinForwardings);
        return s_Data;
    }
};

class WiringCatalog {
public:
    void Capture(uint64_t p_Resource, const auto& p_Data) {
        auto s_Wiring = Wiring::Copy(p_Data);
        std::lock_guard s_Lock(m_Mutex);
        if (s_Wiring)
            m_Wiring.insert_or_assign(p_Resource, std::move(s_Wiring));
        else
            m_Wiring.erase(p_Resource);
    }

    std::shared_ptr<const Wiring> Find(uint64_t p_Resource) const {
        std::lock_guard s_Lock(m_Mutex);
        const auto s_It = m_Wiring.find(p_Resource);
        return s_It == m_Wiring.end() ? nullptr : s_It->second;
    }

private:
    mutable std::mutex m_Mutex;
    std::unordered_map<uint64_t, std::shared_ptr<const Wiring>> m_Wiring;
};

constexpr bool FollowsOutcome(Flow p_From, Flow p_To, bool p_PrivateFrom, bool p_PrivateTo, bool p_Completed) {
    return p_To != Flow::LocalPresentation && !p_PrivateTo &&
        (p_Completed || (p_From != Flow::LocalPresentation && !p_PrivateFrom));
}

struct Connection {
    size_t from;
    size_t to;
};

inline std::vector<bool> LocalSources(std::span<const Flow> p_Nodes, std::span<const Connection> p_Connections) {
    std::vector<bool> s_Sources(p_Nodes.size()), s_Seen(p_Nodes.size());
    std::vector<std::vector<size_t>> s_Incoming(p_Nodes.size());
    std::vector<size_t> s_Pending;

    for (const auto& s_Link : p_Connections)
        if (s_Link.from < p_Nodes.size() && s_Link.to < p_Nodes.size() && p_Nodes[s_Link.to] != Flow::Other)
            s_Incoming[s_Link.to].push_back(s_Link.from);

    for (size_t i = 0; i < p_Nodes.size(); ++i)
        if (p_Nodes[i] == Flow::LocalPresentation)
            s_Pending.push_back(i);

    while (!s_Pending.empty()) {
        const size_t s_Node = s_Pending.back();
        s_Pending.pop_back();
        if (s_Seen[s_Node])
            continue;
        s_Seen[s_Node] = true;

        for (const size_t s_Source : s_Incoming[s_Node]) {
            if (p_Nodes[s_Source] == Flow::Relay || p_Nodes[s_Source] == Flow::Predicate)
                s_Pending.push_back(s_Source);
            if (p_Nodes[s_Source] == Flow::Action || p_Nodes[s_Source] == Flow::Predicate)
                s_Sources[s_Source] = true;
        }
    }

    return s_Sources;
}

enum class Side { Input, Output };

struct Pin {
    const void* entity;
    uint32_t id;
    Side side;

    bool operator==(const Pin&) const = default;
};

struct PinHash {
    size_t operator()(const Pin& p_Pin) const noexcept {
        return std::hash<const void*>{}(p_Pin.entity) ^ (static_cast<size_t>(p_Pin.id) << 1) ^ static_cast<size_t>(p_Pin.side);
    }
};

// One setter may reference both a single flag and a list. A correction must
// never dispatch a writer that also affects an unrelated or private flag.
struct Effects {
    std::vector<const void*> targets;
    bool stage = false;
    bool incomplete = false;

    void Add(const void* p_Target, bool p_Stage = false) {
        if (!p_Target || (!targets.empty() && stage != p_Stage)) {
            incomplete = true;
            return;
        }
        stage = p_Stage;
        for (auto* s_Existing : targets)
            if (s_Existing == p_Target)
                return;
        targets.push_back(p_Target);
    }

    const void* SingleWriter() const {
        return !stage && !incomplete && targets.size() == 1 ? targets.front() : nullptr;
    }
    const void* SingleState() const {
        return stage && !incomplete && targets.size() == 1 ? targets.front() : nullptr;
    }
};

enum class Relay { None, Fork, Poll, StateProxy };

// Template forwards connect ports on the same live entity across blueprint boundaries.
// Keeping the port and its direction distinguishes completion from playback and reset.
class OutcomeGraph {
public:
    void Connect(Pin p_From, Pin p_To) { m_Outgoing[p_From].push_back(p_To); }
    void CompleteAt(Pin p_Pin) { m_Origins.insert(p_Pin); }
    void Writes(Pin p_Input, const void* p_Value) { m_Writes.emplace(p_Input, p_Value); }

    // Both live reflection and offline resources supply the same port graph.
    // Timer and scene inputs never imply their corresponding completion.
    void Wire(Pin p_From, Pin p_To, const Effects& p_Effects, Relay p_Relay, bool p_ForkOutput, bool p_Completed) {
        using WorldScript::PinId;
        Connect(p_From, p_To);
        if (p_From.side == Side::Output) {
            if (p_Completed)
                CompleteAt(p_From);
            uint32_t s_Input = 0;
            const bool s_Result = p_From.id == PinId("OnTrue") || p_From.id == PinId("OnFalse");
            if (p_Relay == Relay::Fork && p_ForkOutput)
                s_Input = PinId("In");
            else if (p_Relay == Relay::Poll && (s_Result || p_From.id == PinId("PollTrue") || p_From.id == PinId("PollFalse")))
                s_Input = PinId("Poll");
            else if ((p_Relay == Relay::StateProxy && s_Result) ||
                (p_Relay == Relay::Poll && (p_From.id == PinId("GetTrue") || p_From.id == PinId("GetFalse"))))
                s_Input = PinId("Get");
            if (s_Input)
                Connect({ p_From.entity, s_Input, Side::Input }, p_From);
        }
        if (p_To.side != Side::Input)
            return;
        const bool s_Write = p_Effects.stage ? p_To.id == PinId("SetCurrent") || p_To.id == PinId("SetTrue") :
            p_To.id == PinId("SetTrue") || p_To.id == PinId("SetFalse") || p_To.id == PinId("SetValue") || p_To.id == PinId("Toggle");
        if (s_Write)
            for (const auto* s_Target : p_Effects.targets)
                Writes(p_To, s_Target);
    }

    struct CompletionScan {
        std::unordered_set<const void*> values;
        std::vector<Pin> outputs;
    };

    CompletionScan CompletionOutputs() const {
        CompletionScan s_Scan;
        s_Scan.values = Collect({ m_Origins.begin(), m_Origins.end() }, &s_Scan.outputs);
        return s_Scan;
    }

    // A nested dialogue can forward its completion through a condition or
    // fork to a custom output on the prompt. Never traverse every output
    // indiscriminately: startup and cancellation have separate effects.
    std::unordered_set<const void*> PromptValues(const void* p_Root, const CompletionScan& p_Scan) const {
        std::vector<Pin> s_Starts { { p_Root, WorldScript::PinId("OnDone"), Side::Output } };
        for (const auto& s_Pin : p_Scan.outputs)
            if (s_Pin.entity == p_Root && s_Pin.id != WorldScript::PinId("OnStart"))
                s_Starts.push_back(s_Pin);
        return Collect(std::move(s_Starts));
    }

    std::unordered_set<const void*> Values() const { return CompletionOutputs().values; }
    std::unordered_set<const void*> ValuesFrom(Pin p_Origin) const { return Collect({ p_Origin }); }

private:
    std::unordered_set<const void*> Collect(std::vector<Pin> s_Pending, std::vector<Pin>* p_Outputs = nullptr) const {
        std::unordered_set<const void*> s_Values;
        std::unordered_set<Pin, PinHash> s_Seen;
        while (!s_Pending.empty()) {
            const auto s_Pin = s_Pending.back();
            s_Pending.pop_back();
            if (!s_Seen.insert(s_Pin).second)
                continue;
            if (p_Outputs && s_Pin.side == Side::Output)
                p_Outputs->push_back(s_Pin);
            const auto [s_First, s_End] = m_Writes.equal_range(s_Pin);
            for (auto s_Write = s_First; s_Write != s_End; ++s_Write)
                s_Values.insert(s_Write->second);
            if (const auto s_Links = m_Outgoing.find(s_Pin); s_Links != m_Outgoing.end())
                s_Pending.insert(s_Pending.end(), s_Links->second.begin(), s_Links->second.end());
        }
        return s_Values;
    }

    std::unordered_set<Pin, PinHash> m_Origins;
    std::unordered_map<Pin, std::vector<Pin>, PinHash> m_Outgoing;
    std::unordered_multimap<Pin, const void*, PinHash> m_Writes;
};

inline constexpr uint64_t c_PeepingHelper = 0x00B1A420D1C26192;
inline constexpr uint64_t c_Peephole = 0x00D99F82CAD76FB0;
inline constexpr uint64_t c_FocusedInteraction = 0x0037F9D1F087FDA0;
inline constexpr uint64_t c_DubaiMapTerminal = 0x00F808C19A4C34F6;
inline constexpr uint64_t c_DubaiServerTerminal = 0x001C6B2362B2064A;
inline constexpr uint64_t c_IngramPhotoSetpiece = 0x00E2F94A06763E36;
inline constexpr uint64_t c_DubaiScenario = 0x006DE61CDCE4C98D;
inline constexpr uint64_t c_ActorOneLiner = 0x0059C4DA2C277B37;
inline constexpr uint64_t c_DramaSituation = 0x00BD25C96EAAC850;
inline constexpr uint64_t c_DramaPlaying = 0xB65523F579EF6FF5;
inline constexpr uint64_t c_DramaScreenplay = 0xE1E547B67BE4198A;
inline constexpr uint64_t c_ScreenplayRole = 0x0064725514B34594;
inline constexpr uint64_t c_ScreenplayRoleEntity = 0x8CEC3FE1AF9B7887;
inline constexpr uint64_t c_DramaProxy = 0x00900EB78F2E0F5E;
inline constexpr uint64_t c_TalkTo = 0x00C0E761C7C18EA7;
inline constexpr uint64_t c_TalkToLambic = 0x0091B55E6C41F785;
inline constexpr uint64_t c_TalkToActivated = 0x429E3EE9D6F947CB;
inline constexpr uint64_t c_TalkToLambicActivated = 0x48AE16BC01D9B548;
// Both single-press activators require "No talk to playing", the negation
// of the busy value. Lambic has its own latch cleared by Reset.
// SinglePress.Completed and the fork that clears Activated, emits OnDone
// and performs the template-specific cleanup (including Lambic termination).
inline constexpr uint64_t c_TalkPress = 0x5B7AAE69FD82AC05;
inline constexpr uint64_t c_LambicPress = 0x3DEE1A10F0DA29E6;
inline constexpr uint64_t c_TalkFinish = 0x9CB6DB85D2379F35;
inline constexpr uint64_t c_LambicFinish = 0x75037C164A789C01;
inline constexpr uint64_t c_TalkReset = 0x2BC202070666D3C2;
inline constexpr uint64_t c_LambicReset = 0x9F00083C802AE3EB;
inline constexpr uint64_t c_TalkRole = 0x285F6567E9F4BDDE;
inline constexpr uint64_t c_LambicRole = 0x80D9A96814743510;
inline constexpr uint64_t c_TalkToBusy = 0xA07F171E7055C52A;
inline constexpr uint64_t c_TalkToLambicBusy = 0x083E01B7F1B1A8F6;
inline constexpr uint64_t c_TalkToDrama = 0x71344044EC7E18A0;
inline constexpr uint64_t c_TalkToLambicDrama = 0x6FBE8365E0104BF4;
inline constexpr uint64_t c_TalkToLambicTerminate = 0x500DD7662248DF94;
inline constexpr uint64_t c_Opportunity = 0x00F0DE6F7BD2126A;
inline constexpr uint64_t c_OpportunityTracked = 0xEFF872E2C5A6F284;
inline constexpr uint64_t c_OpportunityHintTracked = 0xDD12BBBB71E6B79F;
inline constexpr uint64_t c_OpportunityUnlocked = 0x25848D6C2CD1A7CD;
inline constexpr uint64_t c_OpportunityStep = 0x00A101BA0A3A4296;
inline constexpr uint64_t c_OpportunityStepCompleted = 0x6C0BF832238BA9BD;
inline constexpr uint64_t c_IntelSpeech = 0x00604782EE75F282;
inline constexpr uint64_t c_IntelSpeechEntity = 0x14FD3A954B47ED78;
inline constexpr uint64_t c_IngramPhotoReady = 0x3265B3D6B7AB1DE3;
inline constexpr uint64_t c_IngramPhotoTaken = 0x9E7F710685015252;
inline constexpr uint64_t c_IngramPhotoSpawner = 0xE9DD9ED2F547079F;
inline constexpr const char* c_IngramPhoto = "da0891c0-f599-4581-808f-7f1527c8f97f";
inline constexpr uint64_t c_DialogLine = 0x00DE2ABB239AEA06;
inline constexpr uint64_t c_StateTemplate = 0x00C361CD02B71F1E;
inline constexpr uint64_t c_StateEntity = 0x101C483D6AC6D733;
inline constexpr uint64_t c_StateSetTemplate = 0x00C854B2D821C680;
inline constexpr uint64_t c_StateSetProxy = 0xD6ED03FEB3794C79;
inline constexpr uint64_t c_DartmoorScenario = 0x0061ABD80908FB2A;
// FX_Footsteps_01. The shoe flag starts true and ShouldDoFootsteps normally
// updates it on an edge. Walking also depends on a cached operation.
inline constexpr uint64_t c_DartmoorFootprintZone = 0xFB0D807A9416C6CF;
inline constexpr uint64_t c_DartmoorShoeFlag = 0x6654C5DE57959FF9;
inline constexpr uint64_t c_DartmoorMovingSteps = 0x5B54011148F06629;

// In scenario_bulldog the highest of Outside's five boxes ends at z=0.6844.
// BuildingsHeight starts at z=1.5067. Above that gap we can reject even a stale
// trigger after a vault. Below it only the local native trigger can enable prints.
constexpr std::optional<bool> DartmoorFootprintUpdate(float p_FeetZ, std::optional<bool> p_LocalGround,
    bool p_ShoeFlag, std::optional<bool> p_LastAllowed) {
    const auto s_Allowed = p_FeetZ >= 1.5f ? std::optional(false) : p_LocalGround;
    if (s_Allowed == p_ShoeFlag && s_Allowed == p_LastAllowed)
        return std::nullopt;
    return s_Allowed;
}

// Set after the foyer greeting or the investigator's next approach, respectively.
inline constexpr uint64_t c_DartmoorFoyerReply = 0x2B4D67A758DBEFAD;
inline constexpr uint64_t c_DartmoorInvestigatorReply = 0xC5AE958822A064D9;

constexpr bool TalkTo(uint64_t p_Blueprint) {
    return p_Blueprint == c_TalkTo || p_Blueprint == c_TalkToLambic;
}

constexpr bool ScenePlayback(uint64_t p_Blueprint) {
    return p_Blueprint == c_DramaSituation || p_Blueprint == c_DramaProxy || TalkTo(p_Blueprint) ||
        p_Blueprint == c_ActorOneLiner || p_Blueprint == c_DialogLine || p_Blueprint == c_IntelSpeech;
}

constexpr bool LocalPlayerOnly(uint64_t p_Blueprint) {
    return p_Blueprint == c_PeepingHelper || p_Blueprint == c_Peephole || p_Blueprint == c_FocusedInteraction ||
        p_Blueprint == c_DubaiMapTerminal || p_Blueprint == c_DubaiServerTerminal || p_Blueprint == c_IngramPhotoSetpiece;
}

struct MemberSignal {
    uint64_t blueprint;
    uint64_t member;
    WorldScript::Source source;
    const char* name;
    uint64_t completionFlag = 0;
};

inline constexpr MemberSignal c_Signals[] = {
    // Both scan variants forward this signal to PhotoTaken, which also commits the local intel.
    { 0x003CB31FE4C35C5B, 0x83552C1FD225BC9A, WorldScript::Source::CameraScan, "camera scan", 0x1144F83E82EFF87C },
    { 0x00F9C2C00972A0A9, 0xFF9006D9E16ABEF7, WorldScript::Source::CameraScan, "camera scan (surface)" },
    // The other hack activator commits its cooldown and forwards HackCompleted from this fork.
    { 0x0089C5F3ABF1E5F2, 0x2C761CCE6714B2ED, WorldScript::Source::CameraHack, "camera hack" },
    { c_DartmoorScenario, 0x2A9BBAD124E5B27B, WorldScript::Source::ProgressFlag, "butler consulted" },
    { c_DubaiScenario, 0xBEC40A195162DDFA, WorldScript::Source::ProgressFlag, "map terminal used" },
    { c_DubaiScenario, 0xC26A7E57F244EA3B, WorldScript::Source::ProgressFlag, "default map terminal used" },
    { c_DubaiScenario, 0x88C69CBEA014E159, WorldScript::Source::ProgressFlag, "Dubai map revealed" },
    { c_DubaiScenario, 0x50E6126B21A4DAFE, WorldScript::Source::ProgressFlag, "server terminal used" },
    { c_DubaiScenario, 0xD12878ABF16D85E0, WorldScript::Source::ProgressFlag, "Ingram's assignment accepted" },
    { c_DubaiScenario, 0x76974FEB54CCCF70, WorldScript::Source::ProgressFlag, "Hans Lucht approached" },
    { c_DubaiScenario, 0xBE5363E48297078D, WorldScript::Source::ProgressFlag, "Hans Lucht photographed" },
    { c_DubaiScenario, 0xA36694104925C125, WorldScript::Source::ProgressFlag, "Hans Lucht photographed early" },
    { c_IngramPhotoSetpiece, c_IngramPhotoReady, WorldScript::Source::ProgressFlag, "Ingram's photo presented" },
    { c_IngramPhotoSetpiece, c_IngramPhotoTaken, WorldScript::Source::ProgressFlag, "Ingram's photo taken" },
};

struct StoryState {
    uint64_t member;
    WorldScript::StoryTrack track;
    uint8_t stage;
    const char* name;
};

inline constexpr StoryState c_DartmoorStates[] = {
    { 0x0C294513A3E6FCB4, WorldScript::StoryTrack::StaffEscort, 1, "staff escorting 47" },
    { 0xDD71C9C6B952C149, WorldScript::StoryTrack::StaffEscort, 2, "staff escort complete" },
    { 0xADEF7D67A0618E90, WorldScript::StoryTrack::Butler, 1, "butler ready to receive 47" },
    { 0xA1B8F7C78003A6C0, WorldScript::StoryTrack::Butler, 2, "butler escorting 47 to the room" },
    { 0x98973C545F8F1D3E, WorldScript::StoryTrack::Butler, 3, "butler started the investigation" },
    { 0x34B00C99B0BD10C3, WorldScript::StoryTrack::Butler, 4, "butler escorting 47 to the office" },
};

inline constexpr StoryState c_DubaiStates[] = {
    { 0xC36141095417FE45, WorldScript::StoryTrack::Ingram, 1, "Ingram's photo assignment" },
};

} // namespace MissionGraph
