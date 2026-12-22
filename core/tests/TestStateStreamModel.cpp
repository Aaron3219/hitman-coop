#include "TestFramework.h"
#include "coop/StateStream.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <functional>
#include <string>
#include <unordered_set>
#include <utility>
#include <variant>

using namespace coop::state;

// An exhaustive check of the state stream against two simulated games (docs/sync-design.md, 4.6):
// every order of the events below up to a depth. The host's game changes keys by its own deeds and
// by applying the guest's outputs (or refusing them); the guest's game changes keys by outputs it
// sends to the host, by its own logic (a scene or timer of its own: no message tells of it, so the guest
// offers it in the end), by deeds it only tells of later (a death), and by applying what the host sends.
// One ordered stream each way. A snapshot starts at any time and goes out one value a tick, so everything
// can happen between two parts of it.
// Checked on every apply and after every drain:
//   - a host value that does not reflect an own change of the guest's is never applied over it;
//   - once play stops and the network drains, every key that is not contested is equal (I10), within
//     three checkpoints of the last delivery; one the guest's game changed alone, once it was offered too;
//   - an own change the host took is not rolled back;
//   - a change of the guest's own logic that has come to rest is not taken back while the host has not
//     moved lately and has not been asked, unless the key was given up;
//   - the host takes what is offered only over the value the guest changed;
//   - the guest's belief of a key is what its game holds, also where the game ignores an apply;
//   - a key is repaired at most three times for one host value before it has settled again, whatever
//     takes it back, and is contested only after that many; then only after ever longer waits;
//   - a key whose game takes applies again ends equal, contested or not.

namespace {

constexpr int c_Keys = 2;
constexpr int c_Values = 3;

struct ToGuest {
    std::variant<StateMsg, CheckpointMsg> msg;
};

struct ToHost {
    uint64_t seq = 0;
    int key = 0;
    int value = 0;
    int base = -1; // an offer: taken only while the host holds this
};

struct Scenario {
    const char* name;
    bool refusals = true;    // the host may refuse an output (a lapsed lease)
    bool predictions = true; // the guest's own timers
    bool snapshots = true;
    int depth = 8;
    bool wiring = false;     // an output's wiring also writes the other key, in both games
    bool deaf = false;       // the guest's game may stop taking applies to a key, and take them again
    bool late = false;       // the guest may change a key and tell of it only later
    int values = c_Values;
};

struct Model {
    const Scenario* scenario = nullptr;
    static constexpr int c_Settled = 2;
    static constexpr int c_Retry = 3, c_RetryMax = 6;
    static constexpr int c_Own = 2, c_OwnMax = 4, c_HostMoved = 3;
    static Config GuestConfig() {
        Config c;
        c.settledCheckpoints = c_Settled;
        c.contestedRetry = c_Retry;
        c.contestedRetryMax = c_RetryMax;
        c.ownCheckpoints = c_Own;
        c.ownCheckpointsMax = c_OwnMax;
        c.hostMovedCheckpoints = c_HostMoved;
        return c;
    }
    static Config HostConfig() {
        Config c;
        c.valuesPerMsg = 1; // every value its own message: every order of them is seen
        return c;
    }
    StateHost host{ HostConfig() };
    StateGuest guest{ GuestConfig() };
    double now = 0.0;

    std::array<int, c_Keys> hostVal{};
    std::array<int, c_Keys> guestVal{};
    std::deque<ToGuest> toGuest;
    std::deque<ToHost> toHost;
    uint64_t guestSeq = 0;

    // Judged here, independently of the module.
    std::array<uint64_t, c_Keys> ownSeq{};       // the guest's last own change of each key
    std::array<int, c_Keys> ownValue{};
    uint64_t ackSeen = 0;                        // the newest acknowledgement the guest received
    std::array<uint64_t, c_Keys> tookOwn{};      // the guest message whose change the host took, per key
    std::array<bool, c_Keys> hostChangedSince{}; // the host changed it by its own deed after taking it
    std::array<int, c_Keys> timers{};            // the guest's own predictions of each key
    std::array<int, c_Keys> lastHost{};          // the last host value the guest received for each key
    std::array<bool, c_Keys> deaf{};             // the guest's game ignores applies to it now
    std::array<bool, c_Keys> wasDeaf{};
    std::array<int, c_Keys> spell{};             // repairs since it last settled
    std::array<int, c_Keys> equalRun{};          // checkpoints in a row it was equal at
    std::array<int, c_Keys> sinceRepair{};       // checkpoints since its last repair
    std::array<int, c_Keys> alone{ -1, -1 };     // what the guest's own logic made of a key, from the host's value,
    std::array<bool, c_Keys> asked{};            // and whether the host has been offered something for it
    std::array<int, c_Keys> sinceMoved{ 9, 9 };  // checkpoints since the host's own game last moved it, as the guest saw it,
    std::array<int, c_Keys> rested{};            // and since the guest's own logic did
    int untold = -1, untoldValue = 0;            // the key of a deed the guest has not told of yet

    std::string failure;

    // Both games start in sync: the first snapshot is delivered, and the start of the run is over.
    Model() {
        for (int k = 0; k < c_Keys; ++k) {
            host.Changed(k, Value::Int(0));
            guest.Local(k, Value::Int(0));
        }
        for (int s_Checked = 0; s_Checked <= c_HostMoved; now += 0.5) {
            const auto out = host.Tick(now);
            for (const auto& st : out.states)
                guest.OnState(st);
            if (out.checkpoint)
                guest.OnCheckpoint(*out.checkpoint);
            s_Checked += out.checkpoint.has_value();
        }
        guest.TakeApplies();
    }

    void Fail(const std::string& p_What) {
        if (failure.empty())
            failure = p_What;
    }

    // --- The guest's game -------------------------------------------------------------------

    void ApplyGuest() {
        const auto s_Applies = guest.TakeApplies();
        for (int k = 0; k < c_Keys; ++k)
            if (guest.Contested(k) && timers[k] <= 3 && !wasDeaf[k])
                Fail("key " + std::to_string(k) + " contested after " + std::to_string(timers[k]) + " predictions of it");
        const bool s_Pending = !toHost.empty(); // a guest message the host has not applied yet
        for (const auto& [k, v] : s_Applies) {
            const int key = static_cast<int>(k);
            // A key that differs here from the last host value received is a local change; the
            // host's value replaces it only once the host has applied everything that may cause
            // or change it.
            if (s_Pending && guestVal[key] != m_HostBefore[key])
                Fail("overwrote a local change of key " + std::to_string(key) + " while a guest message was unapplied");
            // Never over an own change the host has not acknowledged.
            if (ownSeq[key] > ackSeen)
                Fail("applied the host's " + std::to_string(v.i) + " over own change " + std::to_string(ownSeq[key])
                    + " (acknowledged " + std::to_string(ackSeen) + ") to key " + std::to_string(key));
            // An own change the host took, and has not changed since, stays.
            if (tookOwn[key] && tookOwn[key] == ownSeq[key] && !hostChangedSince[key] && v.i != ownValue[key])
                Fail("rolled back own change " + std::to_string(ownSeq[key]) + " the host took, key " + std::to_string(key));
            if (untold == key)
                Fail("applied the host's " + std::to_string(v.i) + " over key " + std::to_string(key) + ", whose change it was not told of yet");
            if (alone[key] >= 0 && !asked[key] && rested[key] >= c_Own && sinceMoved[key] > c_HostMoved && !guest.Contested(k))
                Fail("took back key " + std::to_string(key) + ", which the host has not been asked about");
            alone[key] = -1;
            if (!deaf[key])
                guestVal[key] = static_cast<int>(v.i);
            guest.Applied(k, Value::Int(guestVal[key])); // read back
        }
        for (const auto& o : guest.TakeOffers()) {
            const int key = static_cast<int>(o.key);
            if (o.value.i != guestVal[key] || o.base.i != lastHost[key])
                Fail("offered " + std::to_string(o.value.i) + " from " + std::to_string(o.base.i) + " for key " + std::to_string(key));
            asked[key] = true;
            guest.Sent(++guestSeq, untold >= 0);
            toHost.push_back({ guestSeq, key, static_cast<int>(o.value.i), static_cast<int>(o.base.i) });
            ownSeq[key] = guestSeq;
            ownValue[key] = static_cast<int>(o.value.i);
            tookOwn[key] = 0;
        }
        for (int k = 0; k < c_Keys; ++k)
            if ((guest.Report(k) == StateGuest::Compare::Equal) != (guestVal[k] == lastHost[k]))
                Fail("key " + std::to_string(k) + " is reported " + (guestVal[k] == lastHost[k] ? "different" : "equal") + ", its game says otherwise");
    }

    // The output is queued and numbered before the game's function runs (4.4); then its wiring
    // writes the key, and the other key too (a prediction, not sent).
    void GuestOwn(int k, int v) {
        ++guestSeq;
        guest.Sent(guestSeq, untold >= 0);
        toHost.push_back({ guestSeq, k, v });
        guestVal[k] = v;
        alone[k] = -1;
        if (scenario->wiring)
            alone[1 - k] = -1;
        ownSeq[k] = guestSeq;
        ownValue[k] = v;
        tookOwn[k] = 0;
        guest.Local(k, Value::Int(v));
        if (scenario->wiring) {
            guestVal[1 - k] = v;
            guest.Local(1 - k, Value::Int(v));
        }
    }

    // A deed whose message goes out later (GuestTells): someone is dead here, and it is not sure yet.
    void GuestDeed(int k, int v) {
        untold = k;
        untoldValue = v;
        guest.Sent(guestSeq, true);
        guestVal[k] = v;
        alone[k] = -1;
        guest.Local(k, Value::Int(v));
    }

    void GuestTells() {
        const int k = std::exchange(untold, -1);
        guest.Sent(++guestSeq);
        toHost.push_back({ guestSeq, k, untoldValue });
        if (guestVal[k] == untoldValue) {
            ownSeq[k] = guestSeq;
            ownValue[k] = untoldValue;
            tookOwn[k] = 0;
        }
    }

    void GuestPredict(int k, int v) {
        if (guestVal[k] == lastHost[k]) {
            alone[k] = v;
            asked[k] = false;
        }
        else if (alone[k] >= 0)
            alone[k] = v == lastHost[k] ? -1 : v;
        rested[k] = 0;
        ++timers[k];
        guestVal[k] = v;
        guest.Local(k, Value::Int(v));
    }

    std::array<int, c_Keys> m_HostBefore{};

    void DeliverToGuest() {
        const ToGuest m = toGuest.front();
        toGuest.pop_front();
        m_HostBefore = lastHost;
        if (const auto* st = std::get_if<StateMsg>(&m.msg))
            for (const auto& [k, v] : st->values)
                lastHost[k] = static_cast<int>(v.i);
        for (int k = 0; k < c_Keys; ++k)
            if (lastHost[k] != m_HostBefore[k]) {
                spell[k] = equalRun[k] = timers[k] = 0; // a new value of the host's: a new start
                alone[k] = -1;
                if (!asked[k] || lastHost[k] != ownValue[k])
                    sinceMoved[k] = 0;
            }
        if (const auto* s = std::get_if<StateMsg>(&m.msg)) {
            ackSeen = std::max(ackSeen, s->guestApplied);
            guest.OnState(*s);
        }
        else if (const auto* c = std::get_if<CheckpointMsg>(&m.msg)) {
            ackSeen = std::max(ackSeen, c->guestApplied);
            std::array<int, c_Keys> s_Repairs{};
            for (int k = 0; k < c_Keys; ++k) {
                s_Repairs[k] = guest.Repairs(k);
                sinceMoved[k] = std::min(sinceMoved[k] + 1, c_HostMoved + 1);
                rested[k] = std::min(rested[k] + 1, c_Own);
            }
            guest.OnCheckpoint(*c);
            for (int k = 0; k < c_Keys; ++k) {
                equalRun[k] = guestVal[k] == lastHost[k] ? std::min(equalRun[k] + 1, c_Settled) : 0;
                if (equalRun[k] >= c_Settled)
                    spell[k] = 0;
                sinceRepair[k] = std::min(sinceRepair[k] + 1, c_RetryMax);
                if (guest.Repairs(k) == s_Repairs[k])
                    continue;
                spell[k] = std::min(spell[k] + 1, 6);
                const int s_Least = spell[k] <= 3 ? 0 : spell[k] == 4 ? c_Retry : c_RetryMax;
                if (sinceRepair[k] < s_Least)
                    Fail("key " + std::to_string(k) + " repaired again after " + std::to_string(sinceRepair[k]) + " checkpoints, without settling");
                sinceRepair[k] = 0;
            }
        }
        ApplyGuest();
    }

    // --- The host's game --------------------------------------------------------------------

    void HostDeed(int k, int v) {
        hostVal[k] = v;
        hostChangedSince[k] = true;
        host.Changed(k, Value::Int(v));
    }

    void DeliverToHost(bool p_Refuse) {
        const ToHost m = toHost.front();
        toHost.pop_front();
        if (!p_Refuse && (m.base < 0 || m.base == hostVal[m.key])) {
            hostVal[m.key] = m.value;
            host.Changed(m.key, Value::Int(m.value));
            if (scenario->wiring && m.base < 0) {
                hostVal[1 - m.key] = m.value;
                hostChangedSince[1 - m.key] = true; // changed on the host after any own change it took
                host.Changed(1 - m.key, Value::Int(m.value));
            }
            if (ownSeq[m.key] == m.seq) {
                tookOwn[m.key] = m.seq;
                hostChangedSince[m.key] = false;
            }
            else
                hostChangedSince[m.key] = true; // a deed told of only after a later change here
        }
        host.GuestApplied(m.seq); // refused or not, it was applied
    }

    // Each tick is half a second: one checkpoint each.
    void HostTick() {
        now += 0.5;
        auto out = host.Tick(now, 1);
        for (auto& s : out.states)
            toGuest.push_back({ s });
        if (out.checkpoint)
            toGuest.push_back({ *out.checkpoint });
    }

    void HostSnapshot() { host.StartSnapshot(); }

    // --- Events ------------------------------------------------------------------------------

    struct Event {
        std::string name;
        std::function<void(Model&)> apply;
    };

    std::vector<Event> Events() const {
        std::vector<Event> e;
        for (int k = 0; k < c_Keys; ++k) {
            const std::string n = std::to_string(k);
            for (int v = 0; v < scenario->values; ++v) {
                const std::string w = std::to_string(v);
                if (hostVal[k] != v)
                    e.push_back({ "h" + n + "=" + w, [k, v](Model& m) { m.HostDeed(k, v); } });
                if (guestVal[k] != v) {
                    e.push_back({ "own" + n + "=" + w, [k, v](Model& m) { m.GuestOwn(k, v); } });
                    if (scenario->predictions)
                        e.push_back({ "timer" + n + "=" + w, [k, v](Model& m) { m.GuestPredict(k, v); } });
                }
            }
        }
        if (scenario->deaf)
            for (int k = 0; k < c_Keys; ++k)
                e.push_back({ (deaf[k] ? "hears" : "deaf") + std::to_string(k), [k](Model& m) { m.deaf[k] = !m.deaf[k]; m.wasDeaf[k] = true; } });
        if (scenario->late && untold < 0)
            for (int k = 0; k < c_Keys; ++k)
                for (int v = 0; v < scenario->values; ++v)
                    if (guestVal[k] != v)
                        e.push_back({ "deed" + std::to_string(k) + "=" + std::to_string(v), [k, v](Model& m) { m.GuestDeed(k, v); } });
        if (untold >= 0)
            e.push_back({ "tells", [](Model& m) { m.GuestTells(); } });
        e.push_back({ "tick", [](Model& m) { m.HostTick(); } });
        if (!toGuest.empty())
            e.push_back({ "toGuest", [](Model& m) { m.DeliverToGuest(); } });
        if (!toHost.empty()) {
            e.push_back({ "toHost", [](Model& m) { m.DeliverToHost(false); } });
            if (scenario->refusals)
                e.push_back({ "refuse", [](Model& m) { m.DeliverToHost(true); } });
        }
        if (scenario->snapshots)
            e.push_back({ "snapshot", [](Model& m) { m.HostSnapshot(); } });
        return e;
    }

    // Play stops: everything is delivered, the host ticks on; within three checkpoints of that every key that is
    // not contested is equal. One the guest's game changed alone has its moment before, and the round an offer takes.
    void Drain() {
        if (untold >= 0)
            GuestTells();
        for (int i = 0; i < 40 && failure.empty() && (!toGuest.empty() || !toHost.empty()); ++i) {
            while (!toHost.empty())
                DeliverToHost(false);
            HostTick();
            while (!toGuest.empty())
                DeliverToGuest();
        }
        std::array<bool, c_Keys> s_Open{};
        for (int k = 0; k < c_Keys; ++k)
            s_Open[k] = guest.Open(k);
        const auto Equal = [&](int p_Within) {
            for (int k = 0; k < c_Keys; ++k)
                if (!guest.Contested(k) && !deaf[k] && guestVal[k] != hostVal[k] && !(p_Within == 3 && s_Open[k]))
                    Fail("I10: key " + std::to_string(k) + " still differs (" + std::to_string(guestVal[k]) + " here, "
                        + std::to_string(hostVal[k]) + " on the host) " + std::to_string(p_Within) + " checkpoints after play stopped");
        };
        int s_Checkpoints = 0;
        for (int i = 0; i < 40 && s_Checkpoints < 3 + c_Own + 1 && failure.empty(); ++i) {
            if (s_Checkpoints == 3)
                Equal(3);
            while (!toHost.empty())
                DeliverToHost(false);
            HostTick();
            while (!toGuest.empty()) {
                s_Checkpoints += std::holds_alternative<CheckpointMsg>(toGuest.front().msg);
                DeliverToGuest();
            }
        }
        Equal(3 + c_Own + 1);
        for (int i = 0; i < 2 * c_RetryMax && failure.empty() && guest.ContestedCount(); ++i) {
            while (!toHost.empty())
                DeliverToHost(false);
            HostTick();
            while (!toGuest.empty())
                DeliverToGuest();
        }
        for (int k = 0; k < c_Keys; ++k)
            if (!deaf[k] && guestVal[k] != hostVal[k])
                Fail("key " + std::to_string(k) + " is left different for good");
    }

    std::string Identity() const {
        std::string k = host.Fingerprint(now) + "|" + guest.Fingerprint() + "|";
        for (int i = 0; i < c_Keys; ++i)
            k += std::to_string(hostVal[i]) + std::to_string(guestVal[i]) + "," + std::to_string(ownSeq[i]) + ","
                + std::to_string(tookOwn[i]) + std::to_string(hostChangedSince[i]) + "," + std::to_string(std::min(timers[i], 4)) + ","
                + std::to_string(alone[i]) + std::to_string(asked[i]) + std::to_string(sinceMoved[i]) + std::to_string(rested[i]) + "." + std::to_string(lastHost[i]) + std::to_string(deaf[i]) + std::to_string(wasDeaf[i]) + std::to_string(spell[i]) + std::to_string(equalRun[i]) + std::to_string(sinceRepair[i]) + ";";
        for (const auto& m : toGuest) {
            if (const auto* s = std::get_if<StateMsg>(&m.msg))
                k += "s" + std::to_string(s->values[0].first) + ":" + std::to_string(s->values[0].second.i) + ":" + std::to_string(s->guestApplied);
            else
                k += "c" + std::to_string(std::get<CheckpointMsg>(m.msg).guestApplied);
        }
        k += "|";
        for (const auto& m : toHost)
            k += "o" + std::to_string(m.seq) + ":" + std::to_string(m.key) + ":" + std::to_string(m.value) + ":" + std::to_string(m.base);
        k += "|" + std::to_string(untold) + std::to_string(untoldValue) + "," + std::to_string(guestSeq) + "," + std::to_string(ackSeen);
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
    Result s_Result;
    std::unordered_set<std::string> s_Seen{ s_Start.Identity() };
    struct Node {
        Model model;
        std::vector<std::string> trace;
    };
    std::vector<Node> s_Frontier{ { s_Start, {} } };

    for (int d = 0; d <= p_Scenario.depth && !s_Frontier.empty(); ++d) {
        std::vector<Node> s_Next;
        for (const auto& n : s_Frontier) {
            Model s_Drained = n.model;
            s_Drained.Drain();
            if (!s_Drained.failure.empty()) {
                s_Result = { s_Result.states, s_Drained.failure, n.trace };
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
                    s_Result = { s_Result.states, c.model.failure, c.trace };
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

void Run(Scenario p_Scenario) {
    char* s_Extra = nullptr;
    size_t s_Len = 0;
    if (_dupenv_s(&s_Extra, &s_Len, "COOP_MODEL_DEPTH") == 0 && s_Extra) {
        p_Scenario.depth += std::atoi(s_Extra);
        std::free(s_Extra);
    }
    const Result r = Explore(p_Scenario);
    std::printf("    %s: %zu states\n", p_Scenario.name, r.states);
    std::string s_Trace;
    for (const auto& t : r.trace)
        s_Trace += t + " ";
    CHECK_MSG(r.failure.empty(), "%s: %s after: %s", p_Scenario.name, r.failure.c_str(), s_Trace.c_str());
}
}

TEST(StateStreamModel_Everything) {
    Run({ "state stream", true, true, true, 6 });
}

TEST(StateStreamModel_OutputsWithWiring) {
    Scenario s{ "outputs with wiring", true, true, false, 6 };
    s.wiring = true;
    Run(s);
}

TEST(StateStreamModel_NoPredictionsDeeper) {
    Run({ "state stream, no timers", true, false, false, 7 });
}

// The guest's own changes and those it tells of late, over two values, so that it goes far enough for an
// offer to be made, answered and undone.
TEST(StateStreamModel_OffersDeeper) {
    Scenario s{ "offers", true, true, false, 7 };
    s.values = 2;
    s.late = true;
    Run(s);
}

// The guest's game ignores applies to a key for a while (a disabled state machine, an input it does
// not take): it stays wrong, is said to be, and is not repaired for ever.
TEST(StateStreamModel_AGameThatIgnoresApplies) {
    Scenario s{ "ignored applies", false, false, false, 6 };
    s.deaf = true;
    Run(s);
}

// Long runs of one key: this game's own logic changes it again and again, at every spacing, and the host never
// takes it, or always takes it and goes back.
TEST(StateStreamModel_RepairsAreBounded) {
    for (const bool s_Takes : { false, true })
    for (int gap = 1; gap <= 6; ++gap) {
        Scenario s{ "taken back", false, true, false, 0 };
        Model m;
        m.scenario = &s;
        for (int i = 0; i < 30 && m.failure.empty(); ++i) {
            m.GuestPredict(0, 1);
            for (int c = 0; c < gap; ++c) {
                while (!m.toHost.empty()) {
                    m.DeliverToHost(!s_Takes);
                    if (s_Takes)
                        m.HostDeed(0, 0);
                }
                m.HostTick();
                while (!m.toGuest.empty())
                    m.DeliverToGuest();
            }
        }
        CHECK_MSG(m.failure.empty(), "every %d checkpoints: %s", gap, m.failure.c_str());
        CHECK_MSG(m.guest.Repairs() > 0, "every %d checkpoints: nothing was repaired", gap);
    }
}
