#pragma once

#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace coop::state {

// The mission state stream (docs/sync-design.md, 4.6): the host's game is the reference for every
// shared key. The host sends a key's value whenever it changes, over one ordered stream. The
// guest applies it at once to a key its own game has left alone; one that changed here (a timer, the
// wiring of an action) takes the host's value only once the host has applied every message the guest
// has sent, since any of them may be the cause or change the key again on the host (client-side
// prediction). Keys that drift apart without a change on the host are repaired: soon at first, and
// ever more rarely where this game keeps taking them back. Nothing here knows
// the game or the network: MissionSync feeds it and sends what it returns.
//
// Tested on its own, and exhaustively against two simulated games (core/tests/TestStateStream*.cpp).

using Key = uint64_t;

struct Value {
    enum class Kind : uint8_t { Bool, Int } kind = Kind::Bool;
    int64_t i = 0; // a state machine's: the index of its current state

    static Value Bool(bool p_Value) { return { Kind::Bool, p_Value ? 1 : 0 }; }
    static Value Int(int64_t p_Value) { return { Kind::Int, p_Value }; }
    bool operator==(const Value&) const = default;
};

struct Config {
    double checkpointInterval = 0.5; // how often the host sends a checkpoint
    int repairsBeforeContested = 3;  // a key still different after this many repairs is contested
    int contestedRetry = 20;         // a contested key is tried again after this many checkpoints,
    int contestedRetryMax = 120;     // then after twice as many each time, up to this many
    int settledCheckpoints = 20;     // equal at this many checkpoints in a row: its repairs are forgotten
    size_t valuesPerMsg = 80;        // a message holds at most this many values
};

// Values sent together: what changed since the last ones, or a part of a snapshot.
struct StateMsg {
    enum class Snapshot : uint8_t { No, Part, Last };
    std::vector<std::pair<Key, Value>> values;
    uint64_t guestApplied = 0; // how many of the guest's messages the host had applied when it read them
    Snapshot snapshot = Snapshot::No;
};

struct CheckpointMsg {
    uint64_t guestApplied = 0;
};

// --- The host's side ---------------------------------------------------------------------------

class StateHost {
public:
    explicit StateHost(Config p_Config = {}) : m_Config(p_Config) { StartSnapshot(); }

    // A shared key's value now. Sent if it differs from what was last sent.
    void Changed(Key p_Key, Value p_Value);
    // How many of the guest's messages this game has applied. Told together with the values read
    // since: every message from here on says those values reflect them.
    void GuestApplied(uint64_t p_Count);
    // Every key again, for a guest that knows nothing. How each run begins.
    void StartSnapshot();

    struct Out {
        std::vector<StateMsg> states;
        std::optional<CheckpointMsg> checkpoint;
    };
    // Once a tick. While a snapshot is going out: its next parts, at most p_SnapshotParts messages,
    // and nothing else, so no change is overtaken by an older value of its key. Otherwise the values
    // due, then a checkpoint when one is due.
    Out Tick(double p_Now, size_t p_SnapshotParts = SIZE_MAX);

    uint64_t Sent() const { return m_SentCount; }
    // Everything that decides what happens next, for the exhaustive check.
    std::string Fingerprint(double p_Now) const;

private:
    struct Entry {
        Value current;
        std::optional<Value> sent;
        bool due = false; // in m_Due
    };
    void Put(StateMsg& p_Msg, Key p_Key);

    Config m_Config;
    std::unordered_map<Key, Entry> m_Keys;
    std::vector<Key> m_Order;
    std::vector<Key> m_Due;               // changed since they were last sent, in that order
    std::optional<size_t> m_SnapshotNext; // the snapshot's next key in m_Order, while one goes out
    uint64_t m_GuestApplied = 0;
    double m_NextCheckpoint = 0.0;
    uint64_t m_SentCount = 0;
};

// --- The guest's side --------------------------------------------------------------------------

class StateGuest {
public:
    explicit StateGuest(Config p_Config = {}) : m_Config(p_Config) {}

    // What this game holds for a key now: on every change of it, and read back after every apply.
    void Local(Key p_Key, Value p_Value);
    // How many messages that can change state there this game has sent the host so far. To be said
    // before a change they may have caused.
    void Sent(uint64_t p_Count) { m_Sent = std::max(m_Sent, p_Count); }

    void OnState(const StateMsg& p_Msg);
    void OnCheckpoint(const CheckpointMsg& p_Msg);

    // Values to apply in this game, inside the apply scope; each is read back through Local().
    std::vector<std::pair<Key, Value>> TakeApplies();

    enum class Compare : uint8_t { Equal, Different, NotReceived };
    // Whether this game holds the host's value of a key.
    Compare Report(Key p_Key) const;
    bool Contested(Key p_Key) const;
    size_t ContestedCount() const;
    uint64_t Repairs() const { return m_RepairCount; }
    // How often one key was repaired in this sync run: what the log names when repairs do not settle.
    int Repairs(Key p_Key) const;
    uint64_t Applied() const { return m_AppliedCount; }

    // Everything that decides what happens next, for the exhaustive check.
    std::string Fingerprint() const;

private:
    struct Entry {
        std::optional<Value> local;
        std::optional<Value> host;
        bool touched = false;  // changed in this game, and the host has not caught up since
        bool held = false;     // a host value waits for the host to catch up
        bool differedAtLast = false; // repair: different at the last checkpoint too
        int repairs = 0;       // since it last settled
        int settled = 0;       // checkpoints in a row it has been equal at, while it has repairs
        bool contested = false;
        int retryWait = 0;     // contested: checkpoints between two tries,
        int retryIn = 0;       // and how many are left until the next
        int repairsAll = 0;    // in this sync run
    };

    Entry& At(Key p_Key);
    // The host has applied everything this game has sent.
    bool CaughtUp(uint64_t p_Applied) const { return p_Applied >= m_Sent; }
    void Apply(Key p_Key, Entry& e);
    void Repair(Key p_Key, Entry& e);
    static void Settle(Entry& e);
    void TakeHostValue(Key p_Key, Entry& e, Value p_Value, uint64_t p_Applied);
    void Acknowledged(uint64_t p_GuestApplied);

    Config m_Config;
    std::unordered_map<Key, Entry> m_Keys;
    std::vector<Key> m_Order;
    std::vector<std::pair<Key, Value>> m_Applies;
    uint64_t m_HostApplied = 0; // the newest acknowledgement
    uint64_t m_Sent = 0;
    uint64_t m_RepairCount = 0;
    uint64_t m_AppliedCount = 0;
};

} // namespace coop::state
