#pragma once

#include <cstdint>
#include <optional>
#include <unordered_map>
#include <vector>

namespace coop {

// The host's scene table (docs/sync-design.md, section 4.3): one record per story scene per
// mission run, deciding which game runs a scene and when. It knows nothing of the game or the
// network: the session feeds it what both games report and sends the actions it returns.
//
// When a scene runs is decided only here, from two levels, never by comparing edges across the
// two games: H, the host's ask, and G, the guest's ask counted from the first time the values
// its conditions read matched the host's. A scene runs once per rise of `H or G`; the edge is used
// only by a run that started, so a grant that lapses or a run the host ends is granted again.
//
// Tested on its own, and exhaustively against two simulated games (core/tests/TestSceneTable*.cpp).
namespace scene {

enum class Peer : uint8_t { Host, Guest };

constexpr Peer Other(Peer p_Peer) { return p_Peer == Peer::Host ? Peer::Guest : Peer::Host; }

enum class State : uint8_t { Idle, Granted, Running, Ending };

// Why a runner's copy stopped, as its SceneRelease says.
enum class ReleaseKind : uint8_t {
    Done,      // it stopped by itself: the run counts, even if a SceneEnd was on its way
    Stopped,   // the runner stopped it on a SceneEnd
    LeaseLost, // the runner's own lease ran out (section 7)
};

// What the catalogue knows of a story scene.
struct Info {
    uint64_t key = 0;
    std::vector<uint64_t> cast; // the NPCs its roles bind, when known
    bool castKnown = true;      // false: a role is filled at run time; the scene runs on the host only
    bool talkTo = false;        // a scene inside a Talk To (rule 5)
    bool endsForGood = false;   // authored to end for good after one run
    std::vector<uint64_t> startedBy; // story scenes with an output wired to this scene's `Start` pin
};

struct Timings {
    double originWindow = 1.0; // rule 2: how long a guest-origin rise of H waits for G
    double lapseRetry = 30.0;  // a lapsed grant is retried after this, or sooner on a change
};

struct Record {
    State state = State::Idle;
    Peer runner = Peer::Host;
    uint32_t revision = 0;
    bool started = false;       // the current grant's copy has started
    bool edgePending = false;   // a rise of `H or G` not yet used by a run that started
    bool endedForGood = false;
    bool interrupted = false;   // the last run was ended by the host or a lease, not by itself
    uint32_t rises = 0;         // rises of `H or G` so far, for the log and the exhaustive check
    uint32_t completions = 0;   // runs that ended by themselves, as the host accepted them

    bool hostAsk = false;
    Peer hostRiseOrigin = Peer::Host;
    double hostRiseAt = 0.0;

    bool guestAsking = false;   // what the guest reports
    bool guestAsk = false;      // G: counted on the host
    uint64_t guestRiseTick = 0; // the tick G became true (a rise of G alone waits one tick)

    bool lapseWaiting = false;  // a lapsed grant waits for a change, or lapseUntil
    double lapseUntil = 0.0;
    uint32_t lapses = 0;        // lapses in a row, for the log

    bool Level() const { return hostAsk || guestAsk; }
    bool Busy() const { return state != State::Idle; }
};

struct Action {
    enum class Kind : uint8_t {
        Grant,       // SceneGrant(key, runner, revision), sequenced; also sent for an adopted escape
        End,         // SceneEnd(key, revision), sequenced: the runner stops its copy, or holds it again
        StopEscape,  // the copy that escaped in `peer` is stopped there
    } kind = Kind::Grant;
    uint64_t key = 0;
    Peer peer = Peer::Host; // Grant: the runner; StopEscape: where the copy is stopped
    uint32_t revision = 0;
};

class Table {
public:
    explicit Table(Timings p_Timings = {}) : m_Timings(p_Timings) {}

    void Add(const Info& p_Info);
    // A new mission run: every record is forgotten.
    void Clear();

    // --- Asks ---------------------------------------------------------------------------------
    // The host's own copy asks or stops asking. p_Origin: whose deed raised it (an apply scope
    // of the guest's act or presence makes it the guest's).
    void HostAsk(uint64_t p_Key, bool p_Asks, Peer p_Origin, double p_Now);
    // The guest asks or stops asking. p_ValuesMatch: the values of the shared keys the scene's
    // conditions read, as the guest sent them, equal the host's. G becomes true the first time
    // they match while the guest asks; after that only a withdraw makes it false.
    void GuestAsk(uint64_t p_Key, bool p_Asks, bool p_ValuesMatch);

    // --- The guest's presence -----------------------------------------------------------------
    // The host's lease on the guest ran out (section 7): every grant to the guest is ended (a
    // started run counts as interrupted) and nothing is granted to it until it is back. G stays
    // as it was: a lost connection is not a withdraw, and a reconnect is not a rise.
    void GuestLost(double p_Now);
    // A sync start: the guest sends its asks again after this.
    void GuestBack();
    // The guest will not come back (the session ended for it): its asks end.
    void GuestGone();

    // --- What the runner reports --------------------------------------------------------------
    void CopyStarted(uint64_t p_Key, Peer p_From, uint32_t p_Revision);
    // The runner's copy did not start 2 s after it was let go, or the runner withdrew it.
    void CopyNotStarted(uint64_t p_Key, Peer p_From, uint32_t p_Revision, double p_Now);
    // SceneRelease: why the runner's copy stopped.
    void Release(uint64_t p_Key, Peer p_From, uint32_t p_Revision, ReleaseKind p_Kind);
    // A cast NPC left the runner (contact, chase, knock-out, death): the run is ended.
    void CastLeft(uint64_t p_Npc);
    // A held copy started without a notification. The host decides once who keeps it.
    // p_SourceRevisions: for the scenes in `startedBy`, the revision the reporting game last knew
    // of each; a follow-on is adopted by its source's runner only under that same run.
    void Escape(uint64_t p_Key, Peer p_Where, double p_Now,
        const std::vector<std::pair<uint64_t, uint32_t>>& p_SourceRevisions = {});

    // --- The NPCs -----------------------------------------------------------------------------
    // Which player an NPC is in contact with or chasing, if any (rule 4).
    void SetContact(uint64_t p_Npc, std::optional<Peer> p_Player);
    // A cast NPC's driver, life, consciousness, contact, chase or investigation changed: a lapsed
    // grant that waits on it is tried again.
    void CastChanged(uint64_t p_Npc);

    // Once a tick, after the asks and reports of this tick: the grant rule. Returns what to send.
    std::vector<Action> Tick(double p_Now);
    // Actions decided outside Tick (ends, stopped escapes), taken by the next Tick or here.
    std::vector<Action> TakeActions();

    const Record* Find(uint64_t p_Key) const;
    const Info* FindInfo(uint64_t p_Key) const;
    uint64_t TickCount() const { return m_Tick; }

private:
    struct Entry {
        Info info;
        Record record;
    };

    void SetLevel(Entry& p_Entry, bool p_HostAsk, bool p_GuestAsk);
    void Wake(Entry& p_Entry);
    void EndRun(Entry& p_Entry, bool p_Interrupted);
    // Who the grant rule would pick now, or nothing if the scene waits.
    std::optional<Peer> Choose(const Entry& p_Entry, double p_Now, bool p_IgnoreTickWait) const;
    // The games that run another scene with one of this scene's NPCs.
    struct BusyCast {
        bool host = false, guest = false;
    };
    BusyCast CastBusyIn(const Entry& p_Entry) const;
    bool Asks(const Record& p_Record, Peer p_Peer) const;
    bool TalkToBusy(const Entry& p_Entry) const;
    bool InContactWith(const Entry& p_Entry, Peer p_Player) const;
    void Grant(Entry& p_Entry, Peer p_Runner, bool p_Started);

    Timings m_Timings;
    std::unordered_map<uint64_t, Entry> m_Entries;
    std::vector<uint64_t> m_Order; // insertion order, so decisions do not depend on hashing
    std::unordered_map<uint64_t, Peer> m_Contact;
    std::vector<Action> m_Pending;
    bool m_GuestPresent = true;
    uint64_t m_Tick = 0;
};

} // namespace scene
} // namespace coop
