#pragma once

#include <algorithm>
#include <cstdint>
#include <optional>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace StoryAuthority {

class Cast {
    std::unordered_set<uint64_t> m_Actors;
public:
    void Include(uint64_t p_Id) {
        if (p_Id)
            m_Actors.insert(p_Id);
    }
    bool Contains(uint64_t p_Id) const { return m_Actors.contains(p_Id); }
    bool operator==(const Cast&) const = default;
    template<class Ready>
    bool AllReady(Ready p_Ready) const {
        return !m_Actors.empty() && std::ranges::all_of(m_Actors, p_Ready);
    }
    bool Overlaps(const Cast& p_Other) const {
        for (auto s_Id : m_Actors)
            if (p_Other.Contains(s_Id))
                return true;
        return false;
    }
};

// Only part of a complete host revision. Restoring a choice never plays a scene.
struct ConsumedPrompt {
    uint64_t actor, key;
    std::string Encode() const { return "U " + std::to_string(actor) + " " + std::to_string(key); }
    static std::optional<ConsumedPrompt> Parse(const std::string& p_Line) {
        std::istringstream s_Input(p_Line);
        ConsumedPrompt s_Item {};
        char s_Command;
        if (p_Line.find('-') != std::string::npos || !(s_Input >> s_Command >> s_Item.actor >> s_Item.key) ||
            s_Command != 'U' || !s_Item.actor || !s_Item.key || !s_Input.eof())
            return {};
        return s_Item;
    }
};

// R requests a grant. N refuses that press token without advancing the serial.
// G/H identify the approved initiator. D/C report
// completion or cancellation. Host results travel inside a full gate revision.
// S resynchronizes an idle client that missed a grant during scene discovery.
struct Message {
    char command;
    uint64_t request, actor;
    uint32_t serial;
    uint32_t token = 0;

    static std::optional<Message> Parse(const std::string& p_Data, bool p_Host) {
        Message s_Event {};
        std::istringstream s_In(p_Data);
        if (p_Data.find('-') != std::string::npos ||
            !(s_In >> s_Event.command >> s_Event.request >> s_Event.actor >> s_Event.serial) ||
            !s_Event.request || !s_Event.actor)
            return {};
        if ((s_Event.command == 'R' || s_Event.command == 'G' || s_Event.command == 'N') &&
            (!(s_In >> s_Event.token) || !s_Event.token))
            return {};
        if (!s_In.eof())
            return {};
        if (!p_Host && s_Event.command == 'N')
            return s_Event;
        if (p_Host && (s_Event.command == 'R' || (s_Event.command == 'A' && s_Event.serial)))
            return s_Event;
        if (s_Event.serial && (s_Event.command == 'D' || s_Event.command == 'C' ||
            (!p_Host && (s_Event.command == 'H' || s_Event.command == 'G' || s_Event.command == 'S'))))
            return s_Event;
        return {};
    }
};

// Include the missed announcement in the same complete revision as its
// result. Accept's serial check makes repeated announcements harmless.
struct SnapshotResult {
    uint64_t key = 0;
    uint32_t serial = 0;
    bool done = false;
    bool needsGrant = false;

    void Acknowledge(uint64_t p_Key, uint32_t p_Serial) {
        if (key == p_Key && serial == p_Serial)
            needsGrant = false;
    }

    std::string Encode(uint64_t p_Actor) const {
        const auto s_Fields = " " + std::to_string(key) + " " + std::to_string(p_Actor) + " " + std::to_string(serial);
        if (!done)
            return "C" + s_Fields;
        return needsGrant ? "H" + s_Fields + "\nD" + s_Fields : "D" + s_Fields;
    }
};

// Distances are relative to the native press to preserve mission-specific ranges.
struct Press {
    uint64_t key = 0;
    uint32_t token = 0;
    double at = 0;
    float distance = 0;

    bool Valid(uint64_t p_Key, uint32_t p_Token, double p_Now, float p_Distance, bool p_Available) const {
        return key && key == p_Key && token && token == p_Token && p_Available &&
            p_Now >= at && p_Now - at <= 2.0 && p_Distance >= 0 && p_Distance <= distance + 0.5f;
    }
};

struct Report {
    char command = 0;
    double retryAt = 0, expires = 0;

    void Start(bool p_Done, double p_Now) {
        command = p_Done ? 'D' : 'C';
        retryAt = p_Now + 0.5;
        expires = p_Now + 3.0;
    }
    bool Waiting(double p_Now) const { return command && p_Now < expires; }
    bool Retry(double p_Now) {
        if (!Waiting(p_Now) || p_Now < retryAt)
            return false;
        retryAt = p_Now + 0.5;
        return true;
    }
};

// World events are ordered but can be discarded by the receiver's rate limit.
// Never expose part of a revision. A newer first fragment supersedes a gap.
class GateReceiver {
    uint64_t m_Revision = 0;
    unsigned m_Next = 0, m_Count = 0;
    std::string m_Buffer;
public:
    std::optional<std::string> Take(const std::string& p_Data) {
        std::istringstream s_In(p_Data);
        uint64_t s_Revision;
        unsigned s_Index, s_Count;
        if (!(s_In >> s_Revision >> s_Index >> s_Count) || s_In.get() != '\n' ||
            !s_Revision || s_Count > 4096 || s_Index >= s_Count || p_Data.find('-') < p_Data.find('\n'))
            return {};
        if (!s_Index && s_Revision > m_Revision) {
            m_Revision = s_Revision;
            m_Count = s_Count;
            m_Next = 0;
            m_Buffer.clear();
        }
        if (s_Revision != m_Revision || s_Count != m_Count || s_Index != m_Next)
            return {};
        m_Buffer.append(p_Data, static_cast<size_t>(s_In.tellg()));
        if (++m_Next == m_Count)
            return std::move(m_Buffer);
        return {};
    }
};

// OnTrue and OnFalse describe the source edge. The target decides polarity.
constexpr bool WriterValue(uint32_t p_TargetPin, uint32_t p_SetTrue) {
    return p_TargetPin == p_SetTrue;
}

enum class Outcome { Waiting, Complete, Failed };

// A condition can reflect local range or disguise. Only an authored
// completion target is evidence that the game intends to write this value.
constexpr bool CanWriteOutcomeProperty(bool p_PlainBool, bool p_Outcome, bool p_Dispatched) {
    return p_PlainBool && p_Outcome && !p_Dispatched;
}

// Static reachability includes other controllers and untaken branches.
// Ambiguous transitions cannot safely retain ownership or suppress a prompt.
class DestinationChange {
    std::optional<size_t> m_Index;
    bool m_Ambiguous = false;
public:
    void Observe(size_t p_Index, std::optional<bool> p_Before, std::optional<bool> p_After) {
        if (p_Before == false && p_After == true) {
            m_Ambiguous |= m_Index.has_value();
            m_Index = p_Index;
        }
    }
    std::optional<size_t> Unique() const {
        return m_Ambiguous ? std::nullopt : m_Index;
    }
};

// Done can precede cleanup. Reachable effects are only candidates: a branch
// may skip them or write the same value. Allow time for delayed transitions.
constexpr Outcome VerifyOutcome(bool p_Active, bool p_HasCandidates, bool p_Changed, bool p_Expired) {
    if (p_Active)
        return p_Expired ? Outcome::Failed : Outcome::Waiting;
    return p_HasCandidates && !p_Changed && !p_Expired ? Outcome::Waiting : Outcome::Complete;
}

class Protection {
    std::unordered_set<const void*> m_Values;
    std::unordered_set<uintptr_t> m_Controllers;
public:
    void Include(const void* p_Value, uintptr_t p_Controller) {
        if (p_Controller)
            m_Controllers.insert(p_Controller);
        else
            m_Values.insert(p_Value);
    }

    bool Protects(const void* p_Value, uintptr_t p_Controller) const {
        return p_Controller ? m_Controllers.contains(p_Controller) : m_Values.contains(p_Value);
    }
};

// Keep the edges even when discovery has already visited a shared predicate
// through another prompt. Only freeze this prompt's reachable inputs.
class Dependencies {
    std::unordered_multimap<const void*, const void*> m_Inputs;
public:
    void Link(const void* p_From, const void* p_To) {
        if (p_From && p_To && p_From != p_To)
            m_Inputs.emplace(p_From, p_To);
    }

    void Protect(const void* p_Root, const std::unordered_map<const void*, uintptr_t>& p_Controllers,
        Protection& p_Protection) const {
        std::unordered_set<const void*> s_Seen;
        std::vector<const void*> s_Stack { p_Root };
        while (!s_Stack.empty()) {
            const auto* s_Value = s_Stack.back();
            s_Stack.pop_back();
            if (!s_Seen.insert(s_Value).second)
                continue;
            const auto s_Controller = p_Controllers.find(s_Value);
            p_Protection.Include(s_Value, s_Controller == p_Controllers.end() ? 0 : s_Controller->second);
            const auto [s_First, s_End] = m_Inputs.equal_range(s_Value);
            for (auto s_It = s_First; s_It != s_End; ++s_It)
                s_Stack.push_back(s_It->second);
        }
    }
};

// A talk prompt is blocked by an active grant/current destination even when
// discovery did not bind its native busy predicate.
inline bool ShouldBlockTalk(bool p_Synced, bool p_Share, bool p_Busy, bool p_PeerBlocked) {
    return p_Synced && p_Share && (p_Busy || p_PeerBlocked);
}

// One serial per NPC within a reliable, ordered mission epoch. A delayed request
// made before another player won the grant stays invalid after that talk ends.
struct Actor {
    uint64_t prompt = 0;
    uint32_t serial = 0;
    bool guest = false;
    bool completed = false;
    bool accepted = false;

    bool Acknowledge(uint64_t p_Key, uint32_t p_Serial) {
        if (!prompt || prompt != p_Key || serial != p_Serial)
            return false;
        accepted = true;
        return true;
    }
    Press press;

    // The controller can move on while the same AI is still walking its
    // route. Only an authored reset undoes a confirmed story choice.
    std::unordered_set<uint64_t> consumed;
    bool following = false;
    double idleSince = -1;
    void Consume(uint64_t p_Key) {
        consumed.insert(p_Key);
        following = true;
        idleSince = -1;
    }
    void ResetPrompt(uint64_t p_Key) {
        consumed.erase(p_Key);
        if (consumed.empty())
            following = false;
    }
    void ObserveContinuation(double p_Now, bool p_Active) {
        if (!following)
            return;
        if (p_Active || prompt)
            idleSince = -1;
        else if (idleSince < 0)
            idleSince = p_Now;
        else if (p_Now - idleSince >= 5.0)
            following = false;
    }
    bool Directs(bool p_DestinationCurrent) const {
        return prompt || following || (completed && p_DestinationCurrent);
    }

    bool IsRetryOfGrant(bool p_Guest, uint32_t p_Serial) const {
        return prompt && !accepted && guest == p_Guest && p_Serial < serial && p_Serial + 1 == serial;
    }

    bool AcceptsLateResult(uint32_t p_Serial) const { return !prompt && serial == p_Serial; }

    SnapshotResult Result(uint64_t p_Key) const {
        return { p_Key, serial, completed, completed && !guest && !accepted };
    }

    template<class Replay>
    bool Commit(uint64_t p_Key, uint32_t p_Serial, Replay p_Replay) {
        if (!prompt || prompt != p_Key || serial != p_Serial)
            return false;
        completed = p_Replay();
        End(p_Key, p_Serial);
        return completed;
    }

    bool SyncIdle(uint32_t p_Serial) {
        if (p_Serial < serial)
            return false;
        serial = p_Serial;
        prompt = 0;
        press = {};
        return true;
    }

    // A full result can outlive a grant the guest never received. Don't wait
    // for the next press to be rejected before learning the host's serial.
    bool ObserveIdleCancellation(uint32_t p_Serial) {
        return !prompt && p_Serial > serial && SyncIdle(p_Serial);
    }

    bool Blocks(uint64_t p_Key, bool p_Host, bool p_AtDestination, bool p_NativeActive = false) const {
        if (prompt)
            return prompt != p_Key || guest == p_Host || p_NativeActive;
        return p_AtDestination || consumed.contains(p_Key);
    }

    bool Begin(uint64_t p_Key, bool p_Guest, uint32_t p_Expected) {
        if (!p_Key || prompt || consumed.contains(p_Key) || serial != p_Expected || serial == UINT32_MAX)
            return false;
        accepted = false;
        prompt = p_Key;
        guest = p_Guest;
        completed = false;
        ++serial;
        return true;
    }

    bool Accept(uint64_t p_Key, bool p_Guest, uint32_t p_Serial) {
        // A newly streamed actor may have missed an earlier grant.
        if (!p_Key || p_Serial <= serial)
            return false;
        accepted = false;
        prompt = p_Key;
        guest = p_Guest;
        completed = false;
        serial = p_Serial;
        return true;
    }

    bool End(uint64_t p_Key, uint32_t p_Serial) {
        if (!prompt || prompt != p_Key || serial != p_Serial)
            return false;
        prompt = 0;
        return true;
    }
};

enum class GrantDecision { Waiting, Granted, Refused };

// Host requests reserve the resolved cast before any serial is issued. This
// coordinator owns the attempt lifecycle. The adapter supplies live game
// conditions and performs native activation only after Granted.
struct InteractionCoordinator : Actor {
    struct RequestState {
        uint64_t key;
        bool guest;
        uint32_t expected, token;
        double at;
        float distance;
    };
    std::optional<RequestState> pending;
    Cast cast;
    double deadline = 0, inactiveSince = -1;
    Report report;
    uint32_t token = 0;
    double nextGrant = 0, grantExpires = 0;
    bool verifying = false;
    double verifyUntil = 0;
    SnapshotResult result;
    uint64_t timedOutRequest = 0;

    uint64_t ReservedKey() const { return pending ? pending->key : prompt; }
    bool Reserves(uint64_t p_Id) const { return ReservedKey() && cast.Contains(p_Id); }
    bool Conflicts(uint64_t p_Key, const Cast& p_Cast) const {
        return ReservedKey() && ReservedKey() != p_Key && cast.Overlaps(p_Cast);
    }

    bool Request(uint64_t p_Key, bool p_Guest, uint32_t p_Expected, uint32_t p_Token,
        const Cast& p_Cast, double p_Now, float p_Distance = 0) {
        if (!p_Key || ReservedKey() || consumed.contains(p_Key) || p_Expected != serial ||
            (p_Guest && !p_Token) || p_Distance < 0)
            return false;
        pending = RequestState { p_Key, p_Guest, p_Expected, p_Token, p_Now, p_Distance };
        cast = p_Cast;
        return true;
    }

    template<class Ready>
    GrantDecision Advance(double p_Now, bool p_Available, Ready p_Ready) {
        if (!pending)
            return GrantDecision::Refused;
        const auto s_Request = *pending;
        // Leave time for the grant to reach the guest within its two-second press window.
        if (p_Available && p_Now >= s_Request.at && p_Now - s_Request.at < 1.5) {
            if (!cast.AllReady(p_Ready))
                return GrantDecision::Waiting;
            pending.reset();
            if (Begin(s_Request.key, s_Request.guest, s_Request.expected))
                return GrantDecision::Granted;
        }
        pending.reset();
        return GrantDecision::Refused;
    }

    void StartAttempt(const Cast& p_Cast, uint32_t p_Token, double p_Now, bool p_Solo) {
        cast = p_Cast;
        token = p_Token;
        accepted = p_Solo;
        deadline = p_Now + 120.0;
        nextGrant = p_Now + .4;
        grantExpires = p_Now + 3.0;
        timedOutRequest = 0;
        verifying = false;
        inactiveSince = -1;
        report = {};
        m_Reset = m_Done = 0;
    }

    bool RejectPress(uint64_t p_Key, uint32_t p_Token) {
        if (!p_Token || press.token != p_Token || press.key != p_Key)
            return false;
        press = {};
        return true;
    }

    bool ShowWaiting(double p_Now) const {
        return (press.key && p_Now - press.at >= .5) ||
            (pending && !pending->guest && p_Now - pending->at >= .5);
    }

    bool ExpirePress(double p_Now) {
        return press.key && p_Now - press.at > 2. && RejectPress(press.key, press.token);
    }

    void ObserveReset(uint64_t p_Key, uint64_t p_Sequence) {
        ResetPrompt(p_Key);
        if (prompt == p_Key)
            m_Reset = std::max(m_Reset, p_Sequence);
    }
    void ObserveDone(uint64_t p_Sequence) { m_Done = p_Sequence; }

    // Reachability alone cannot prove two questions are equivalent. Persist
    // only the executed choice, unless its authored reset already followed it.
    void ConfirmChoice(uint64_t p_Key) {
        if (completed && m_Reset <= m_Done)
            Consume(p_Key);
    }
private:
    uint64_t m_Reset = 0, m_Done = 0;
};

// Controller identities are local. Only the stable key of the selected member
// travels between games. The host can legitimately revisit a previous state.
class States {
    std::unordered_map<uintptr_t, uint64_t> m_Current;
public:
    bool Select(uintptr_t p_Controller, uint64_t p_Key) {
        auto& s_Current = m_Current[p_Controller];
        if (s_Current == p_Key)
            return false;
        s_Current = p_Key;
        return true;
    }

    bool Wanted(uintptr_t p_Controller, uint64_t p_Key) const {
        const auto s_It = m_Current.find(p_Controller);
        return s_It != m_Current.end() && s_It->second == p_Key;
    }
};

// A guest corrects a gate only while its result differs from the host's.
// Missing inputs cannot start working for that result; a handler that accepts
// without changing the value gets a short bounded retry window instead of
// being dispatched every half second forever.
struct GateCorrection {
    bool permanent = false;

    // A discovered writer can refuse while a prerequisite is temporarily false.
    // Retry on a subsequent full snapshot, never on every frame.
    void Refresh(double p_Now) {
        if (!permanent && Failed() && p_Now >= retryAt + 5.0)
            *this = {};
    }
    std::optional<bool> target, refused;
    unsigned attempts = 0;
    double retryAt = 0;

    bool Skipped(bool p_Wanted) const { return refused && *refused == p_Wanted; }
    bool Failed() const { return target && refused == target; }

    bool Due(bool p_Wanted, double p_Now) {
        if (Skipped(p_Wanted))
            return false;
        if (!target || *target != p_Wanted) {
            permanent = false;
            refused.reset();
            target = p_Wanted;
            attempts = 0;
            retryAt = 0;
        }
        return p_Now >= retryAt;
    }

    // True for the first attempt at this value (the one worth logging).
    bool Begin(double p_Now) {
        retryAt = p_Now + 0.5;
        return ++attempts == 1;
    }

    void Missing() { refused = target; permanent = true; }
    bool ApplyResult(bool p_Changed) {
        if (p_Changed) {
            target.reset();
            refused.reset();
            attempts = 0;
            retryAt = 0;
            return true;
        }
        if (attempts >= 6)
            refused = target;
        return false;
    }
};

}
