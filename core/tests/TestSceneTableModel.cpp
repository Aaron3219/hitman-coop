#include "TestFramework.h"
#include "coop/SceneTable.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <functional>
#include <string>
#include <unordered_set>

using namespace coop::scene;

// An exhaustive check of the scene table against two simulated games (docs/sync-design.md, 4.3
// and section 7): every order of the events below up to a depth, as a model checker would.
//
// Each game has, per scene, whether its own conditions hold and its copy of the scene (held, let
// go under a grant, running, escaped). The guest talks to the host over one ordered stream each
// way, which can stall: first the guest's lease runs out (it always does first, section 7), then
// possibly the host's, then the guest reconnects. Checked after every step:
//   - a scene runs in at most one game at a time (I4), an NPC's scenes in one game (I5), one Talk
//     To at a time (rule 5);
//   - a scene completes at most once per rise of `H or G` (I4);
// and from every reached state, once the players stop and the network drains: nothing is stuck
// granted or ending, and no scene whose conditions hold is left without a run.

namespace {

enum class Copy : uint8_t { Held, LetGo, Running, Escaped };

enum class Conn : uint8_t { Up, GuestLeaseOut, BothOut, Gone };

struct Msg {
    enum class Kind : uint8_t {
        // host to guest
        Grant, End, StopEscape,
        // guest to host
        Ask, Started, NotStarted, Release, Escape,
    } kind = Kind::Grant;
    uint8_t scene = 0;
    uint32_t revision = 0;
    bool flag = false; // Ask: asks
    bool match = true; // Ask: the values match the host's
    ReleaseKind release = ReleaseKind::Done;
};

constexpr uint64_t c_Butler = 0x100;
constexpr uint64_t c_Maid = 0x200;
constexpr int c_MaxScenes = 3;

struct Scenario {
    const char* name;
    std::vector<Info> scenes;
    bool predictions = false; // the guest may ask on values the host does not share
    bool escapes = true;
    bool leases = true;
    bool contact = true;
    int depth = 7;
    std::vector<std::string> from = {}; // events that have happened when the check begins, by name
};

struct Model {
    const Scenario* scenario = nullptr;
    Table table{ Timings{ 1.0, 1.0 } };
    double now = 0.0;

    std::array<std::array<bool, c_MaxScenes>, 2> cond{};
    std::array<std::array<Copy, c_MaxScenes>, 2> copy{};
    std::array<std::array<uint32_t, c_MaxScenes>, 2> copyRev{};
    std::deque<Msg> toGuest;
    std::array<uint32_t, c_MaxScenes> guestView{}; // the latest revision of each scene the guest learnt from the stream
    std::deque<Msg> toHost;
    Conn conn = Conn::Up;
    std::optional<Peer> butlerContact;

    std::array<int, c_MaxScenes> rises{};
    std::array<int, c_MaxScenes> completions{}; // copies that finished, in either game
    std::array<int, c_MaxScenes> committed{};   // runs that finished with their outputs committed on the host
    std::array<int, c_MaxScenes> committedAtRise{}; // committed, as of the last rise
    std::array<bool, c_MaxScenes> guestShared{}; // the guest's ask rests on values the host shares
    std::array<bool, c_MaxScenes> outside{};     // H or G as the players' deeds make it, not as the table sees it
    std::array<bool, c_MaxScenes> deliveredG{};  // the guest's ask by the spec's rule, from the asks that reached the host
    std::array<int, c_MaxScenes> wireFires{};   // Start-wire firings into a follow-on scene
    std::array<bool, c_MaxScenes> level{};

    std::string failure;

    size_t Count() const { return scenario->scenes.size(); }
    uint64_t Key(size_t s) const { return scenario->scenes[s].key; }
    int Index(uint64_t p_Key) const {
        for (size_t i = 0; i < Count(); ++i)
            if (Key(i) == p_Key)
                return static_cast<int>(i);
        return -1;
    }
    static int G(Peer p) { return p == Peer::Host ? 0 : 1; }

    void Fail(const std::string& p_What) {
        if (failure.empty())
            failure = p_What;
    }

    // --- The host's side: actions from the table ------------------------------------------------

    void SendToGuest(const Msg& m) { toGuest.push_back(m); }
    void SendToHost(const Msg& m) { toHost.push_back(m); }

    void TakeActions(std::vector<Action> p_Actions) {
        for (const auto& a : p_Actions) {
            const int s = Index(a.key);
            switch (a.kind) {
            case Action::Kind::Grant:
                if (a.peer == Peer::Host) {
                    HostReceivesGrant(s, a.revision);
                    SendToGuest({ Msg::Kind::Grant, static_cast<uint8_t>(s), a.revision, true }); // mirrored
                }
                else
                    SendToGuest({ Msg::Kind::Grant, static_cast<uint8_t>(s), a.revision });
                break;
            case Action::Kind::End:
                if (a.peer == Peer::Host)
                    RunnerReceivesEnd(0, s, a.revision);
                else
                    SendToGuest({ Msg::Kind::End, static_cast<uint8_t>(s), a.revision });
                break;
            case Action::Kind::StopEscape:
                if (a.peer == Peer::Host)
                    StopEscaped(0, s);
                else
                    SendToGuest({ Msg::Kind::StopEscape, static_cast<uint8_t>(s), 0 });
                break;
            }
        }
    }

    void After() {
        TakeActions(table.TakeActions());
        CountCauses();
        CheckSafety();
    }

    void CountCauses() {
        // Causes are counted from the players' deeds as the host can observe them, not from the
        // table: the host's own conditions, and the guest's asks as they arrive (counted once its
        // values matched, until it withdraws; a reconnect or a lost lease is not a deed). Which of
        // two deeds within one message delay came first cannot be observed (section 9).
        for (size_t s = 0; s < Count(); ++s) {
            const bool l = cond[0][s] || deliveredG[s];
            if (l && !outside[s]) {
                ++rises[s];
                committedAtRise[s] = committed[s];
            }
            outside[s] = l;
        }
    }

    // A game told it runs a scene under a revision: let go, or adopt an escaped copy.
    void ReceivesGrant(int g, int s, uint32_t rev) {
        if (copy[g][s] == Copy::Escaped) {
            copy[g][s] = Copy::Running;
            copyRev[g][s] = rev;
            Report(g, { Msg::Kind::Started, static_cast<uint8_t>(s), rev });
            return;
        }
        if (copy[g][s] != Copy::Held)
            return;
        copy[g][s] = Copy::LetGo;
        copyRev[g][s] = rev;
    }
    void HostReceivesGrant(int s, uint32_t rev) {
        const Record* r = table.Find(Key(s));
        if (r->state == State::Running && r->runner == Peer::Host && copy[0][s] == Copy::Escaped) {
            copy[0][s] = Copy::Running;
            copyRev[0][s] = rev;
            return;
        }
        ReceivesGrant(0, s, rev);
    }

    // The runner answers every SceneEnd with SceneRelease, also when its copy is already held (the
    // grant was lost, or the copy lapsed or finished first).
    void RunnerReceivesEnd(int g, int s, uint32_t rev) {
        if ((copy[g][s] == Copy::LetGo || copy[g][s] == Copy::Running) && copyRev[g][s] == rev)
            copy[g][s] = Copy::Held;
        Report(g, { Msg::Kind::Release, static_cast<uint8_t>(s), rev, false, true, ReleaseKind::Stopped });
    }

    void StopEscaped(int g, int s) {
        if (copy[g][s] == Copy::Escaped)
            copy[g][s] = Copy::Held;
    }

    // A report from a game's runner: direct on the host, over the stream from the guest.
    void Report(int g, const Msg& m) {
        if (g == 0)
            HostHandles(m, Peer::Host);
        else
            SendToHost(m);
    }

    void HostHandles(const Msg& m, Peer from) {
        const uint64_t k = Key(m.scene);
        switch (m.kind) {
        case Msg::Kind::Ask:
            if (!m.flag)
                deliveredG[m.scene] = false;
            else if (m.match)
                deliveredG[m.scene] = true;
            CountCauses(); // several asks can arrive in one step (a reconnect)
            table.GuestAsk(k, m.flag, m.match);
            break;
        case Msg::Kind::Started:
            table.CopyStarted(k, from, m.revision);
            break;
        case Msg::Kind::NotStarted:
            table.CopyNotStarted(k, from, m.revision, now);
            break;
        case Msg::Kind::Release: {
            // Judged here, not by the table: a run whose last report the host takes under the
            // current revision had its outputs committed (4.4).
            const Record* r = table.Find(k);
            if (m.release == ReleaseKind::Done && r->Busy() && r->runner == from && r->revision == m.revision)
                ++committed[m.scene];
            table.Release(k, from, m.revision, m.release);
            break;
        }
        case Msg::Kind::Escape: {
            std::vector<std::pair<uint64_t, uint32_t>> s_Known;
            for (const uint64_t src : scenario->scenes[m.scene].startedBy)
                s_Known.push_back({ src, m.revision });
            table.Escape(k, from, now, s_Known);
            break;
        }
        default:
            break;
        }
    }

    void GuestHandles(const Msg& m) {
        switch (m.kind) {
        case Msg::Kind::Grant:
            guestView[m.scene] = m.revision;
            if (!m.flag)
                ReceivesGrant(1, m.scene, m.revision);
            break;
        case Msg::Kind::End:
            RunnerReceivesEnd(1, m.scene, m.revision);
            break;
        case Msg::Kind::StopEscape:
            StopEscaped(1, m.scene);
            break;
        default:
            break;
        }
    }

    // --- Safety ---------------------------------------------------------------------------------

    bool Runs(int g, size_t s) const { return copy[g][s] == Copy::Running; }

    void CheckSafety() {
        int s_TalkTos = 0;
        for (size_t s = 0; s < Count(); ++s) {
            if (Runs(0, s) && Runs(1, s))
                Fail("I4: scene " + std::to_string(s) + " runs in both games");
            // A scene runs once per rise of `H or G`, and a follow-on also once per firing of its
            // Start wire.
            const int s_Causes = rises[s] + wireFires[s];
            if (committed[s] > s_Causes)
                Fail("I4: scene " + std::to_string(s) + " completed " + std::to_string(committed[s]) + " times for "
                    + std::to_string(rises[s]) + " rises and " + std::to_string(wireFires[s]) + " Start firings");
            if (scenario->scenes[s].endsForGood && committed[s] > 1)
                Fail("scene " + std::to_string(s) + " ended for good ran twice");
            if (scenario->scenes[s].talkTo)
                s_TalkTos += Runs(0, s) + Runs(1, s);
            for (size_t o = s + 1; o < Count(); ++o) {
                const auto& a = scenario->scenes[s].cast;
                const auto& b = scenario->scenes[o].cast;
                bool s_Shared = false;
                for (auto n : a)
                    for (auto m : b)
                        s_Shared |= n == m;
                if (s_Shared && ((Runs(0, s) && Runs(1, o)) || (Runs(1, s) && Runs(0, o))))
                    Fail("I5: scenes " + std::to_string(s) + " and " + std::to_string(o) + " share an NPC across games");
            }
        }
        if (s_TalkTos > 1)
            Fail("rule 5: two Talk Tos run at once");
    }

    // --- Events ---------------------------------------------------------------------------------

    void HostCond(int s, bool on, Peer origin) {
        cond[0][s] = on;
        table.HostAsk(Key(s), on, origin, now);
        After();
    }

    void GuestCond(int s, bool on, bool match) {
        cond[1][s] = on;
        guestShared[s] = on && match;
        SendToHost({ Msg::Kind::Ask, static_cast<uint8_t>(s), 0, on, match });
        After();
    }

    void GuestValuesMatch(int s) {
        guestShared[s] = true;
        SendToHost({ Msg::Kind::Ask, static_cast<uint8_t>(s), 0, true, true });
        After();
    }

    // The host's values move on after the guest's ask was counted; the guest re-sends its values.
    void GuestValuesMoveOn(int s) {
        SendToHost({ Msg::Kind::Ask, static_cast<uint8_t>(s), 0, true, false });
        After();
    }

    void CopyStarts(int g, int s) {
        copy[g][s] = Copy::Running;
        Report(g, { Msg::Kind::Started, static_cast<uint8_t>(s), copyRev[g][s] });
        After();
    }

    void CopyLapses(int g, int s) {
        copy[g][s] = Copy::Held;
        Report(g, { Msg::Kind::NotStarted, static_cast<uint8_t>(s), copyRev[g][s] });
        After();
    }

    void CopyFinishes(int g, int s) {
        copy[g][s] = Copy::Held;
        ++completions[s];
        Report(g, { Msg::Kind::Release, static_cast<uint8_t>(s), copyRev[g][s], false, true, ReleaseKind::Done });
        After();
    }

    uint32_t SourceRevision(int g, int s) const {
        const auto& by = scenario->scenes[s].startedBy;
        if (by.empty())
            return 0;
        const int src = Index(by[0]);
        return g == 0 ? table.Find(by[0])->revision : guestView[src];
    }

    void Escapes(int g, int s) {
        copy[g][s] = Copy::Escaped;
        Report(g, { Msg::Kind::Escape, static_cast<uint8_t>(s), SourceRevision(g, s) });
        After();
    }

    void StartWire(int g, int s) {
        ++wireFires[s];
        for (int w : { g, 1 - g }) {
            if (copy[w][s] != Copy::Held || (w == 1 && conn != Conn::Up))
                continue;
            copy[w][s] = Copy::Escaped;
            Report(w, { Msg::Kind::Escape, static_cast<uint8_t>(s), SourceRevision(w, s) });
        }
        After();
    }

    void Tick() {
        now += 0.5;
        TakeActions(table.Tick(now));
        After();
    }

    bool CanDeliver() const { return conn == Conn::Up; }

    void DeliverToGuest() {
        const Msg m = toGuest.front();
        toGuest.pop_front();
        GuestHandles(m);
        After();
    }

    void DeliverToHost() {
        const Msg m = toHost.front();
        toHost.pop_front();
        HostHandles(m, Peer::Guest);
        After();
    }

    void Contact(std::optional<Peer> p) {
        butlerContact = p;
        table.SetContact(c_Butler, p);
        if (p) {
            for (size_t s = 0; s < Count(); ++s) {
                const Record* r = table.Find(Key(s));
                const auto& cast = scenario->scenes[s].cast;
                if ((r->state == State::Granted || r->state == State::Running) && r->runner != *p
                    && std::find(cast.begin(), cast.end(), c_Butler) != cast.end()) {
                    table.CastLeft(c_Butler);
                    break;
                }
            }
        }
        After();
    }

    // The guest's lease runs out (it always does before the host's): it stops its copies and
    // queues an interrupted release for each.
    void GuestLeaseOut() {
        conn = Conn::GuestLeaseOut;
        for (size_t s = 0; s < Count(); ++s) {
            if (copy[1][s] == Copy::LetGo || copy[1][s] == Copy::Running) {
                copy[1][s] = Copy::Held;
                SendToHost({ Msg::Kind::Release, static_cast<uint8_t>(s), copyRev[1][s], false, true, ReleaseKind::LeaseLost });
            }
            else if (copy[1][s] == Copy::Escaped) {
                copy[1][s] = Copy::Held;
            }
        }
        After();
    }

    void HostLeaseOut() {
        conn = Conn::BothOut;
        table.GuestLost(now);
        After();
    }

    // The guest does not come back: its asks end on the host.
    void GuestGone() {
        conn = Conn::Gone;
        toHost.clear();
        toGuest.clear();
        for (size_t s = 0; s < Count(); ++s) {
            deliveredG[s] = false;
            cond[1][s] = false;
            copy[1][s] = Copy::Held;
        }
        CountCauses();
        table.GuestGone();
        After();
    }

    // A sync start: the host's stream starts over with a snapshot; the guest's queued reports go
    // first, then it sends its asks again.
    void Reconnect() {
        const bool s_HostLost = conn == Conn::BothOut;
        conn = Conn::Up;
        toGuest.clear();
        while (!toHost.empty()) {
            const Msg m = toHost.front();
            toHost.pop_front();
            if (s_HostLost && m.kind == Msg::Kind::Ask)
                continue; // asks are sent again below
            HostHandles(m, Peer::Guest);
        }
        TakeActions(table.TakeActions());
        if (s_HostLost)
            table.GuestBack();
        // The snapshot: the guest's copies follow the table.
        toGuest.clear();
        for (size_t s = 0; s < Count(); ++s) {
            const Record* r = table.Find(Key(s));
            const bool s_Runner = r->Busy() && r->runner == Peer::Guest;
            if (s_Runner) {
                if (r->state == State::Ending)
                    toGuest.push_back({ Msg::Kind::End, static_cast<uint8_t>(s), r->revision });
                else if (copy[1][s] == Copy::Held)
                    toGuest.push_back({ Msg::Kind::Grant, static_cast<uint8_t>(s), r->revision });
            }
            else if (copy[1][s] != Copy::Held) {
                copy[1][s] = Copy::Held;
            }
        }
        if (s_HostLost)
            for (size_t s = 0; s < Count(); ++s)
                toHost.push_back({ Msg::Kind::Ask, static_cast<uint8_t>(s), 0, cond[1][s], guestShared[s] });
        After();
    }

    // --- The list of enabled events -------------------------------------------------------------

    struct Event {
        std::string name;
        std::function<void(Model&)> apply;
    };

    std::vector<Event> Events() const {
        std::vector<Event> e;
        for (int s = 0; s < static_cast<int>(Count()); ++s) {
            const std::string n = std::to_string(s);
            if (!cond[0][s]) {
                e.push_back({ "H" + n + "+", [s](Model& m) { m.HostCond(s, true, Peer::Host); } });
                e.push_back({ "H" + n + "+g", [s](Model& m) { m.HostCond(s, true, Peer::Guest); } });
            }
            else
                e.push_back({ "H" + n + "-", [s](Model& m) { m.HostCond(s, false, Peer::Host); } });
            if (conn == Conn::Gone) {
            }
            else if (!cond[1][s]) {
                e.push_back({ "G" + n + "+", [s](Model& m) { m.GuestCond(s, true, true); } });
                if (scenario->predictions)
                    e.push_back({ "G" + n + "+p", [s](Model& m) { m.GuestCond(s, true, false); } });
            }
            else {
                e.push_back({ "G" + n + "-", [s](Model& m) { m.GuestCond(s, false, true); } });
                if (scenario->predictions) {
                    if (guestShared[s])
                        e.push_back({ "G" + n + "~", [s](Model& m) { m.GuestValuesMoveOn(s); } });
                    else
                        e.push_back({ "G" + n + "=", [s](Model& m) { m.GuestValuesMatch(s); } });
                }
            }
            for (int g = 0; g < 2; ++g) {
                const std::string w = g == 0 ? "h" : "g";
                if (copy[g][s] == Copy::LetGo) {
                    if (cond[g][s])
                        e.push_back({ "start" + w + n, [g, s](Model& m) { m.CopyStarts(g, s); } });
                    e.push_back({ "lapse" + w + n, [g, s](Model& m) { m.CopyLapses(g, s); } });
                }
                if (copy[g][s] == Copy::Running)
                    e.push_back({ "done" + w + n, [g, s](Model& m) { m.CopyFinishes(g, s); } });
                const bool s_FollowOn = !scenario->scenes[s].startedBy.empty();
                if (scenario->escapes && !s_FollowOn && copy[g][s] == Copy::Held && cond[g][s] && (g == 0 || conn == Conn::Up))
                    e.push_back({ "escape" + w + n, [g, s](Model& m) { m.Escapes(g, s); } });
                if (s_FollowOn && copy[g][s] == Copy::Held) {
                    const int src = Index(scenario->scenes[s].startedBy[0]);
                    if (src >= 0 && copy[g][src] == Copy::Running)
                        e.push_back({ "wire" + w + n, [g, s](Model& m) { m.StartWire(g, s); } });
                }
            }
        }
        e.push_back({ "tick", [](Model& m) { m.Tick(); } });
        if (CanDeliver() && !toGuest.empty())
            e.push_back({ "toGuest", [](Model& m) { m.DeliverToGuest(); } });
        if (CanDeliver() && !toHost.empty())
            e.push_back({ "toHost", [](Model& m) { m.DeliverToHost(); } });
        if (scenario->contact) {
            if (butlerContact != Peer::Host)
                e.push_back({ "contactH", [](Model& m) { m.Contact(Peer::Host); } });
            if (butlerContact != Peer::Guest)
                e.push_back({ "contactG", [](Model& m) { m.Contact(Peer::Guest); } });
            if (butlerContact)
                e.push_back({ "contact-", [](Model& m) { m.Contact(std::nullopt); } });
        }
        if (scenario->leases) {
            if (conn == Conn::Up)
                e.push_back({ "leaseG", [](Model& m) { m.GuestLeaseOut(); } });
            if (conn == Conn::GuestLeaseOut)
                e.push_back({ "leaseH", [](Model& m) { m.HostLeaseOut(); } });
            if (conn == Conn::GuestLeaseOut || conn == Conn::BothOut)
                e.push_back({ "reconnect", [](Model& m) { m.Reconnect(); } });
            if (conn == Conn::BothOut)
                e.push_back({ "gone", [](Model& m) { m.GuestGone(); } });
        }
        return e;
    }

    // --- Liveness: the players stop, the network drains -------------------------------------------

    void Drain() {
        if (butlerContact)
            Contact(std::nullopt);
        if (conn == Conn::GuestLeaseOut || conn == Conn::BothOut)
            Reconnect();
        for (int i = 0; i < 60 && failure.empty(); ++i) {
            while (!toGuest.empty())
                DeliverToGuest();
            while (!toHost.empty())
                DeliverToHost();
            for (int g = 0; g < 2; ++g)
                for (size_t s = 0; s < Count(); ++s) {
                    if (copy[g][s] == Copy::LetGo)
                        cond[g][s] ? CopyStarts(g, static_cast<int>(s)) : CopyLapses(g, static_cast<int>(s));
                    else if (copy[g][s] == Copy::Running)
                        CopyFinishes(g, static_cast<int>(s));
                }
            now += 0.6;
            TakeActions(table.Tick(now));
            After();
        }
        for (size_t s = 0; s < Count(); ++s) {
            const Record* r = table.Find(Key(s));
            if (r->Busy())
                Fail("liveness: scene " + std::to_string(s) + " stuck in state " + std::to_string(static_cast<int>(r->state)));
            else if (outside[s] && !r->endedForGood && committed[s] == committedAtRise[s])
                Fail("liveness: scene " + std::to_string(s) + " asked for but never run");
        }
    }

    // --- State identity, for not exploring a state twice ----------------------------------------

    std::string Identity() const {
        std::string k;
        auto put = [&k](int v) { k += std::to_string(v); k += ','; };
        const uint64_t tick = table.TickCount();
        for (size_t s = 0; s < Count(); ++s) {
            const Record* r = table.Find(Key(s));
            put(static_cast<int>(r->state));
            put(static_cast<int>(r->runner));
            put(static_cast<int>(r->revision));
            put(r->started);
            put(r->edgePending);
            put(r->endedForGood);
            put(r->hostAsk);
            put(static_cast<int>(r->hostRiseOrigin));
            put(std::min(3, static_cast<int>((now - r->hostRiseAt) * 2)));
            put(r->guestAsk);
            put(r->guestAsking);
            put(r->guestRiseTick >= tick);
            put(r->lapseWaiting);
            put(std::max(-1, std::min(3, static_cast<int>((r->lapseUntil - now) * 2))));
            for (int g = 0; g < 2; ++g) {
                put(cond[g][s]);
                put(g == 1 && guestShared[s]);
                put(g == 1 && deliveredG[s]);
                put(static_cast<int>(copy[g][s]));
                put(static_cast<int>(copyRev[g][s]));
                put(g == 1 ? static_cast<int>(guestView[s]) : 0);
            }
            put(rises[s]);
            put(committed[s]);
            put(committedAtRise[s]);
            put(wireFires[s]);
        }
        for (const auto& m : toGuest) {
            put(static_cast<int>(m.kind));
            put(m.scene);
            put(static_cast<int>(m.revision));
        }
        k += '|';
        for (const auto& m : toHost) {
            put(static_cast<int>(m.kind));
            put(m.scene);
            put(static_cast<int>(m.revision));
            put(m.flag);
            put(m.match);
            put(static_cast<int>(m.release));
        }
        put(static_cast<int>(conn));
        put(butlerContact ? static_cast<int>(*butlerContact) : -1);
        return k;
    }
};

struct Result {
    size_t states = 0;
    std::string failure;
    std::vector<std::string> trace;
};

Result Explore(const Scenario& p_Scenario) {
    Model s_Start;
    s_Start.scenario = &p_Scenario;
    for (const auto& i : p_Scenario.scenes)
        s_Start.table.Add(i);
    for (const auto& s_Name : p_Scenario.from) {
        const auto s_Events = s_Start.Events();
        const auto s_It = std::find_if(s_Events.begin(), s_Events.end(), [&](const auto& e) { return e.name == s_Name; });
        if (s_It == s_Events.end())
            return { 0, "the scenario starts with '" + s_Name + "', which cannot happen then", {} };
        s_It->apply(s_Start);
    }

    Result s_Result;
    std::unordered_set<std::string> s_Seen;
    struct Node {
        Model model;
        std::vector<std::string> trace;
    };
    std::vector<Node> s_Frontier{ { s_Start, {} } };
    s_Seen.insert(s_Start.Identity());

    for (int d = 0; d <= p_Scenario.depth && !s_Frontier.empty(); ++d) {
        std::vector<Node> s_Next;
        for (const auto& n : s_Frontier) {
            // Liveness from here.
            Model s_Drained = n.model;
            s_Drained.Drain();
            if (!s_Drained.failure.empty()) {
                s_Result.failure = s_Drained.failure;
                s_Result.trace = n.trace;
                s_Result.trace.push_back("(drain)");
                return s_Result;
            }
            if (d == p_Scenario.depth)
                continue;
            for (const auto& e : n.model.Events()) {
                Node c{ n.model, n.trace };
                e.apply(c.model);
                c.trace.push_back(e.name);
                if (!c.model.failure.empty()) {
                    s_Result.failure = c.model.failure;
                    s_Result.trace = c.trace;
                    return s_Result;
                }
                if (s_Seen.insert(c.model.Identity()).second)
                    s_Next.push_back(std::move(c));
            }
        }
        s_Result.states += s_Frontier.size();
        s_Frontier = std::move(s_Next);
    }
    return s_Result;
}

std::string Join(const std::vector<std::string>& p_Trace) {
    std::string s;
    for (const auto& t : p_Trace)
        s += t + " ";
    return s;
}

// COOP_MODEL_DEPTH adds to every scenario's depth, for a deeper run than the test suite's.
void Run(Scenario p_Scenario) {
    char* s_Extra = nullptr;
    size_t s_Len = 0;
    if (_dupenv_s(&s_Extra, &s_Len, "COOP_MODEL_DEPTH") == 0 && s_Extra) {
        p_Scenario.depth += std::atoi(s_Extra);
        std::free(s_Extra);
    }
    const Result r = Explore(p_Scenario);
    std::printf("    %s: %zu states\n", p_Scenario.name, r.states);
    CHECK_MSG(r.failure.empty(), "%s: %s after: %s", p_Scenario.name, r.failure.c_str(), Join(r.trace).c_str());
}

Info Scene(uint64_t p_Key, std::vector<uint64_t> p_Cast, bool p_TalkTo = false, bool p_ForGood = false,
    std::vector<uint64_t> p_StartedBy = {}) {
    Info i;
    i.key = p_Key;
    i.cast = std::move(p_Cast);
    i.talkTo = p_TalkTo;
    i.endsForGood = p_ForGood;
    i.startedBy = std::move(p_StartedBy);
    return i;
}
}

TEST(SceneTableModel_OneScene) {
    Scenario s{ "one scene", { Scene(1, { c_Butler }, true) } };
    s.predictions = true;
    s.depth = 9;
    Run(s);
}

TEST(SceneTableModel_OneSceneEndedForGood) {
    Scenario s{ "ended for good", { Scene(1, { c_Butler }, true, true) } };
    s.depth = 9;
    Run(s);
}

TEST(SceneTableModel_TwoScenesShareAnNpc) {
    Scenario s{ "shared NPC", { Scene(1, { c_Butler }, true), Scene(2, { c_Butler }) } };
    s.escapes = false;
    s.depth = 7;
    Run(s);
}

// The butler is in a scene in the host's game and the maid in one in the guest's: a scene that needs
// both has no game it could run in until one of them is done.
TEST(SceneTableModel_ASceneWhoseNpcsAreApart) {
    Scenario s{ "NPCs apart", { Scene(1, { c_Butler }), Scene(2, { c_Maid }), Scene(3, { c_Maid, c_Butler }) } };
    s.leases = false;
    s.escapes = false;
    s.contact = false;
    s.depth = 6;
    s.from = { "H0+", "G1+", "toHost", "tick", "tick", "toGuest", "toGuest", "starth0", "startg1", "toHost" };
    Run(s);
}

TEST(SceneTableModel_TwoTalkTos) {
    Scenario s{ "two Talk Tos", { Scene(1, { c_Butler }, true), Scene(2, { c_Maid }, true) } };
    s.leases = false;
    s.escapes = false;
    s.depth = 7;
    Run(s);
}

TEST(SceneTableModel_AFollowOn) {
    Scenario s{ "follow-on", { Scene(1, { c_Butler }), Scene(2, { c_Maid }, false, false, { 1 }) } };
    s.contact = false;
    s.depth = 7;
    Run(s);
}
