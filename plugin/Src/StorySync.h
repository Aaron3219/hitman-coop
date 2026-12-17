#pragma once

#include "coop/Bytes.h"
#include "coop/Protocol.h"
#include "WorldScript.h"

#include <optional>
#include <span>

namespace StorySync {

// The surrounding reliable world event supplies ordering and the mission epoch.
// A request names the revision the player saw, including after an aborted attempt.
enum class Phase : uint8_t { Ready, Host, Guest, Used };
enum class Command : uint8_t { None, Request, Cancel, Done, Proceed, Success };

// Different roles sometimes advance the same controller. Only prompts on
// the same actor can be alternatives to one another.
inline bool SameTarget(const void* p_Actor, const void* p_OtherActor, const void* p_Provider, const void* p_OtherProvider) {
    if (p_Actor && p_OtherActor)
        return p_Actor == p_OtherActor;
    return p_Provider && p_Provider == p_OtherProvider;
}

struct Talk {
    uint64_t key = 0;
    uint32_t revision = 0;
    Phase phase = Phase::Ready;
    Command command = Command::None;
};

inline std::string Bytes(const coop::ByteWriter& p_Writer) {
    return { reinterpret_cast<const char*>(p_Writer.Data().data()), p_Writer.Size() };
}

inline std::string Encode(const Talk& p_Talk) {
    coop::ByteWriter s_Out;
    s_Out.U64(p_Talk.key);
    s_Out.U32(p_Talk.revision);
    s_Out.U8(static_cast<uint8_t>(p_Talk.phase));
    s_Out.U8(static_cast<uint8_t>(p_Talk.command));
    return Bytes(s_Out);
}

inline std::optional<Talk> Decode(const std::string& p_Data, bool p_Request) {
    coop::ByteReader s_In(reinterpret_cast<const uint8_t*>(p_Data.data()), p_Data.size());
    Talk s_Talk;
    uint8_t s_Phase, s_Command;
    if (p_Data.size() != 14 || !s_In.U64(s_Talk.key) || !s_Talk.key || !s_In.U32(s_Talk.revision) ||
        !s_In.U8(s_Phase) || s_Phase > static_cast<uint8_t>(Phase::Used) ||
        !s_In.U8(s_Command) || s_Command > static_cast<uint8_t>(Command::Success))
        return {};
    s_Talk.phase = static_cast<Phase>(s_Phase);
    s_Talk.command = static_cast<Command>(s_Command);
    if (p_Request) {
        if (s_Talk.phase != Phase::Ready || s_Talk.command == Command::None)
            return {};
    }
    else if (s_Talk.command == Command::Request || s_Talk.command == Command::Cancel ||
        (s_Talk.command != Command::None && s_Talk.phase != Phase::Used && s_Talk.phase != Phase::Ready))
        return {};
    return s_Talk;
}

struct Interaction {
    uint32_t revision = 0;
    Phase phase = Phase::Ready;

    bool Active() const { return phase == Phase::Host || phase == Phase::Guest; }

    bool Grant(Phase p_Player, uint32_t p_Revision) {
        if (phase != Phase::Ready || p_Revision != revision || (p_Player != Phase::Host && p_Player != Phase::Guest))
            return false;
        phase = p_Player;
        ++revision;
        return true;
    }

    bool Finish(Phase p_Player, uint32_t p_Revision, bool p_Consume) {
        if (!Active() || phase != p_Player || revision != p_Revision)
            return false;
        phase = p_Consume ? Phase::Used : Phase::Ready;
        ++revision;
        return true;
    }

    bool SetConsumed(bool p_Value) {
        const auto s_Target = p_Value ? Phase::Used : Phase::Ready;
        if (Active() || phase == s_Target)
            return false;
        phase = s_Target;
        ++revision;
        return true;
    }

    bool Apply(const Talk& p_State) {
        if (p_State.revision <= revision)
            return false;
        phase = p_State.phase;
        revision = p_State.revision;
        return true;
    }
};

// Only values with idempotent native setters belong in periodic snapshots.
// A state machine selects its current member with SetCurrent. Never invent
// a transition for an inactive member, or replay a scene to restore a value.
enum class Value : uint8_t { False, True, Current, Completed, Revealed };
inline std::optional<Value> Sample(WorldScript::Source p_Source, bool p_Active) {
    using WorldScript::Source;
    if (p_Source == Source::MissionValue)
        return p_Active ? Value::True : Value::False;
    if (p_Active) {
        if (p_Source == Source::StoryState)
            return Value::Current;
        if (p_Source == Source::ProgressFlag)
            return Value::Completed;
        if (p_Source == Source::StoryReveal)
            return Value::Revealed;
    }
    return {};
}

inline uint32_t Correction(WorldScript::Source p_Source, std::optional<bool> p_Actual, Value p_Wanted) {
    using WorldScript::PinId;
    const bool s_Expected = p_Wanted != Value::False;
    if (!p_Actual || *p_Actual == s_Expected || Sample(p_Source, s_Expected) != p_Wanted)
        return 0;
    return p_Wanted == Value::Current ? PinId("SetCurrent") : p_Wanted == Value::Revealed ? PinId("Unlock") :
        p_Wanted == Value::False ? PinId("SetFalse") : PinId("SetTrue");
}

struct Entry {
    uint64_t key;
    Value value;
};
inline constexpr size_t c_EntriesPerPacket = coop::kMaxEventJson / 9;

inline std::string EncodeValues(std::span<const Entry> p_Values) {
    if (p_Values.empty() || p_Values.size() > c_EntriesPerPacket)
        return {};
    coop::ByteWriter s_Out;
    for (const auto& s_Entry : p_Values) {
        s_Out.U64(s_Entry.key);
        s_Out.U8(static_cast<uint8_t>(s_Entry.value));
    }
    return Bytes(s_Out);
}

inline std::vector<Entry> DecodeValues(const std::string& p_Data) {
    if (p_Data.size() > coop::kMaxEventJson || p_Data.size() % 9)
        return {};
    coop::ByteReader s_In(reinterpret_cast<const uint8_t*>(p_Data.data()), p_Data.size());
    std::vector<Entry> s_Entries(p_Data.size() / 9);
    for (auto& s_Entry : s_Entries) {
        uint8_t s_Value;
        if (!s_In.U64(s_Entry.key) || !s_Entry.key || !s_In.U8(s_Value) || s_Value > static_cast<uint8_t>(Value::Revealed))
            return {};
        s_Entry.value = static_cast<Value>(s_Value);
    }
    return s_Entries;
}

} // namespace StorySync
