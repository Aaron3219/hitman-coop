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
// prediction).
//
// A change of the guest's own that no message told of (its copy of a scene is ahead, an NPC only it
// runs, something only its 47 saw) stays for a moment, in which the host's game can come to it by
// itself. If it does not, the guest offers it, and the host takes it unless its own value has changed
// since. What the host does not take, what it had been through and left (the guest's copy is behind),
// and what applying the host's values changed here is no news to it: that is repaired, soon at first,
// and ever more rarely where this game keeps taking it back.
//
// Nothing here knows the game or the network: MissionSync feeds it and sends what it returns.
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
    int ownCheckpoints = 6;          // the host has this many to come to a change of the guest's by itself
    int passedCheckpoints = 60;      // a value the host left is not taken for news for this many
    int offersLost = 3;              // a key the host did not take, or took back, this often is offered no more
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

// A change of the guest's own, for the host to take: only while it still holds what the guest last had from it.
struct Offer {
    Key key = 0;
    Value value;
    Value base; // what the host held when the guest's game changed it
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

    // What this game holds for a key now, on every change its own logic made.
    void Local(Key p_Key, Value p_Value);
    // The same for what applying the host's values made of it: read back after every apply, and what
    // their wiring changed. The host's game has done all that itself, so it is never offered.
    void Applied(Key p_Key, Value p_Value);
    // A plain number, which the wiring of other values can step: offered after those, once the host's
    // game has run it, or it would be stepped twice there.
    void Steps(Key p_Key) { At(p_Key).steps = true; }
    // How many messages that can change state there this game has sent the host so far, and whether it has
    // noticed something it will only tell later (someone dead, but not told yet): the host has not applied
    // that either. To be said before a change they may have caused.
    void Sent(uint64_t p_Count, bool p_Untold = false) {
        m_Sent = std::max(m_Sent, p_Count);
        m_Untold = p_Untold;
    }

    void OnState(const StateMsg& p_Msg);
    void OnCheckpoint(const CheckpointMsg& p_Msg);

    // Values to apply in this game, inside the apply scope; each is read back through Local().
    std::vector<std::pair<Key, Value>> TakeApplies();
    // Changes of this game's own to offer the host, in order. To be sent at once as a message that counts
    // (Sent): the host's next values and checkpoints then say what became of them.
    std::vector<Offer> TakeOffers();

    enum class Compare : uint8_t { Equal, Different, NotReceived };
    // Whether this game holds the host's value of a key.
    Compare Report(Key p_Key) const;
    bool Contested(Key p_Key) const;
    size_t ContestedCount() const;
    uint64_t Repairs() const { return m_RepairCount; }
    // How often one key was repaired in this sync run: what the log names when repairs do not settle.
    int Repairs(Key p_Key) const;
    uint64_t AppliedCount() const { return m_AppliedCount; }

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
        // A change of this game's own that no message told of:
        std::optional<Value> ownBase; // what the host held when it began
        int ownFor = 0;               // checkpoints since, with the host caught up
        std::optional<Value> offered; // what the host was offered, until it says what became of it
        std::optional<Value> tookOver; // the host's value is one it took from here: what it held before
        int lost = 0;                 // offers it did not take, or took back, since the key last settled
        bool steps = false;
        // The host's value is its own, not one this game had first; and those of its own it has left, each
        // until a checkpoint.
        bool hostLed = false;
        std::vector<std::pair<Value, uint64_t>> passed;
    };

    Entry& At(Key p_Key);
    // The host has applied everything this game has done that it tells it of.
    bool CaughtUp(uint64_t p_Applied) const { return p_Applied >= m_Sent && !m_Untold && m_Offers.empty(); }
    // The host still has a moment to come to this game's change by itself.
    static bool Waiting(const Entry& e) { return e.ownBase && !e.offered; }
    bool Passed(const Entry& e, const Value& p_Value) const;
    void News(Entry& e, const std::optional<Value>& p_Before);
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
    bool m_Untold = false;
    std::vector<Offer> m_Offers;
    uint64_t m_Checkpoints = 0;
    uint64_t m_RepairCount = 0;
    uint64_t m_AppliedCount = 0;
};

} // namespace coop::state
