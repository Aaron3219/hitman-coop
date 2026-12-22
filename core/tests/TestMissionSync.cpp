#include "TestFramework.h"
#include "coop/MissionSync.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <deque>
#include <map>
#include <random>
#include <set>

using namespace coop;
using state::Value;

// Two MissionSyncs, one per game (docs/sync-design.md), joined by an in-order message pipe that encodes and decodes every message as the real connection would.

namespace {

struct FakeMission final : IMissionWorld {
    std::vector<catalogue::BrickDigest> bricks;
    std::vector<MissionCatalogueEntry> entries;
    std::vector<Value> values;
    bool ready = true;

    // A brick of p_Count bools with keys p_First.., all false.
    void AddBrick(uint64_t p_Brick, uint64_t p_First, int p_Count) {
        std::vector<catalogue::Entry> digest;
        for (int i = 0; i < p_Count; ++i) {
            entries.push_back({ p_First + i, static_cast<uint32_t>(bricks.size()), Value::Kind::Bool });
            values.push_back(Value::Bool(false));
            digest.push_back({ p_First + i, static_cast<uint8_t>(Value::Kind::Bool) });
        }
        bricks.push_back({ p_Brick, catalogue::Digest(digest) });
    }
    void Set(uint64_t p_Key, bool p_Value) {
        for (size_t i = 0; i < entries.size(); ++i)
            if (entries[i].key == p_Key)
                values[i] = Value::Bool(p_Value);
    }

    int walked = 0, read = 0; // how often this game's catalogue was asked for, and its values
    bool MissionCatalogue(std::vector<catalogue::BrickDigest>& p_Bricks, std::vector<MissionCatalogueEntry>& p_Entries) override {
        ++walked;
        if (!ready)
            return false;
        p_Bricks = bricks;
        p_Entries = entries;
        return true;
    }
    bool ReadMissionValues(std::vector<Value>& p_Values) override {
        ++read;
        if (!ready)
            return false;
        p_Values = values;
        return true;
    }
    ApplyOutcome ApplyMissionValue(size_t p_Entry, const Value& p_Value, Value& p_Back) override {
        if (p_Entry >= values.size() || gone.contains(entries[p_Entry].key))
            return ApplyOutcome::Gone;
        ++asked;
        p_Back = values[p_Entry];
        if (values[p_Entry] == p_Value)
            return ApplyOutcome::Already;
        if (refuses.contains(entries[p_Entry].key))
            return ApplyOutcome::Refused;
        ++applies;
        if (!ignores.contains(entries[p_Entry].key))
            values[p_Entry] = p_Value;
        if (const auto s_Count = counts.find(entries[p_Entry].key); s_Count != counts.end())
            for (size_t i = 0; i < entries.size(); ++i)
                values[i].i += entries[i].key == s_Count->second;
        if (const auto s_Wire = wires.find(entries[p_Entry].key); s_Wire != wires.end())
            Set(s_Wire->second, p_Value.i != 0);
        p_Back = values[p_Entry];
        return ApplyOutcome::Applied;
    }
    std::set<uint64_t> refuses, ignores, gone;   // keys this game cannot set, sets without effect, cannot reach
    std::map<uint64_t, uint64_t> wires;          // applying the first also writes the second
    std::map<uint64_t, uint64_t> counts;         // or counts it up
    int asked = 0;

    // Acts: the game holds the output, asks, and runs it when told.
    std::vector<MissionAct> held;
    std::vector<std::pair<MissionAct, ActVerdict>> answers;
    std::vector<uint64_t> performed;
    int readAtAct = 0; // how often the values had been read when the last act ran
    std::set<uint64_t> impossible, alreadySo;
    bool busy = false;                       // host: something before the act is not done
    std::map<uint64_t, uint64_t> actWrites;  // act key -> the value its output writes
    std::vector<bool> taken;
    bool actsTaken = false;
    void MissionSyncTakes(const std::vector<bool>& p_Entries, bool p_Acts) override {
        taken = p_Entries;
        actsTaken = p_Acts;
        if (!p_Acts)
            held.clear();
    }
    bool carrying = false; // host: something the guest asked for is still on its way
    bool CarryingOut() override { return carrying; }
    void TakeActs(std::vector<MissionAct>& p_Acts) override { p_Acts.swap(held); held.clear(); }
    ActResult PerformAct(const MissionAct& p_Act) override {
        if (busy)
            return ActResult::Later;
        if (impossible.contains(p_Act.key))
            return ActResult::Impossible;
        if (alreadySo.contains(p_Act.key))
            return ActResult::AlreadySo;
        performed.push_back(p_Act.key);
        readAtAct = read;
        if (const auto s_It = actWrites.find(p_Act.key); s_It != actWrites.end())
            Set(s_It->second, true);
        return ActResult::Done;
    }
    void ResolveAct(const MissionAct& p_Act, ActVerdict p_Verdict) override {
        answers.emplace_back(p_Act, p_Verdict);
        if (const auto s_It = actWrites.find(p_Act.key); p_Verdict == ActVerdict::Done && s_It != actWrites.end())
            Set(s_It->second, true);
    }
    bool Get(uint64_t p_Key) const {
        for (size_t i = 0; i < entries.size(); ++i)
            if (entries[i].key == p_Key)
                return values[i].i != 0;
        return false;
    }
    int applies = 0;
};

struct Pair {
    FakeMission hostWorld, guestWorld;
    MissionSync host;
    MissionSync guest;
    std::deque<std::pair<MsgType, std::vector<uint8_t>>> toHost, toGuest;
    double t = 0.0;
    std::vector<std::string> guestLog, hostLog;
    std::vector<std::string> guestTold, hostTold; // what each player was shown
    int guestTrouble = 0;                         // and how much of the guest's was trouble
    size_t pending = 0; // the host connection's queued reliable messages, as the test says
    uint32_t sent = 0, taken = 0; // the guest's messages that can change the mission (Connection counts them)

    explicit Pair(MissionSync::Config p_Guest = Shadow(), MissionSync::Config p_Host = {}) :
        host(&hostWorld, p_Host, [this] { return MissionSync::GuestChanges { taken, taken }; }, [this](LogLevel, const std::string& l) { hostLog.push_back(l); },
            [this](const std::string& l, MissionSync::Tone) { hostTold.push_back(l); }),
        guest(&guestWorld, p_Guest, [this] { return MissionSync::GuestChanges { sent, 0 }; }, [this](LogLevel, const std::string& l) { guestLog.push_back(l); },
            [this](const std::string& l, MissionSync::Tone t) { guestTold.push_back(l); guestTrouble += t == MissionSync::Tone::Trouble; }) {}

    static MissionSync::Config Shadow() {
        MissionSync::Config c;
        c.shadow = true;
        return c;
    }

    void Deliver(MissionSync& p_To, std::deque<std::pair<MsgType, std::vector<uint8_t>>>& p_Queue) {
        while (!p_Queue.empty()) {
            auto [type, payload] = std::move(p_Queue.front());
            p_Queue.pop_front();
            taken += &p_To == &host && ChangesMission(type);
            if (type == MsgType::CatalogueDigest) {
                MsgCatalogueDigest m;
                if (Decode(payload, m))
                    p_To.OnDigest(m, t);
            }
            else if (type == MsgType::MissionState) {
                MsgMissionState m;
                if (Decode(payload, m))
                    p_To.OnState(m, t);
            }
            else if (type == MsgType::MissionCheckpoint) {
                MsgMissionCheckpoint m;
                if (Decode(payload, m))
                    p_To.OnCheckpoint(m, t);
            }
            else if (type == MsgType::MissionRequest) {
                MsgMissionRequest m;
                if (Decode(payload, m))
                    p_To.OnRequest(m, t);
            }
            else if (type == MsgType::MissionAnswer) {
                MsgMissionAnswer m;
                if (Decode(payload, m))
                    p_To.OnAnswer(m, t);
            }
            else if (type == MsgType::MissionOffer) {
                MsgMissionOffer m;
                if (Decode(payload, m))
                    p_To.OnOffer(m, t);
            }
        }
    }

    void Start() {
        host.Start(true, 1, t);
        guest.Start(false, 1, t);
    }

    // What the guest's connection does with a message.
    void Post(MsgType p_Type, std::vector<uint8_t> p_Payload = {}) {
        sent += ChangesMission(p_Type);
        toHost.emplace_back(p_Type, std::move(p_Payload));
    }

    void Step(double p_Seconds) {
        const double end = t + p_Seconds;
        while (t < end) {
            t += 0.05;
            host.Tick(t, pending, [this](MsgType ty, std::vector<uint8_t> p) { toGuest.emplace_back(ty, std::move(p)); });
            guest.Tick(t, 0, [this](MsgType ty, std::vector<uint8_t> p) { Post(ty, std::move(p)); });
            Deliver(host, toHost);
            Deliver(guest, toGuest);
        }
    }
};
}

TEST(MissionSync_MessagesSurviveEncoding) {
    MsgMissionState m { 7, 2, 4, { { 1, Value::Bool(true) }, { 2, Value::Int(-5) }, { 3, Value::Int(70000) } } };
    MsgMissionState back;
    REQUIRE(Decode(Encode(m), back));
    CHECK(back.epoch == 7 && back.snapshot == 2 && back.guestApplied == 4 && back.values.size() == 3);
    CHECK(back.values[1].second.i == -5 && back.values[2].second == Value::Int(70000));

    MsgCatalogueDigest d { 7, 3, CatalogueFlag_Shadow, 0, 1, { { 10, 20 }, { 30, 40 } } };
    MsgCatalogueDigest dback;
    REQUIRE(Decode(Encode(d), dback));
    CHECK(dback.run == 3 && dback.flags == CatalogueFlag_Shadow && dback.bricks.size() == 2 && dback.bricks[1].digest == 40);

    const MsgMissionOffer o { 7, { { 1, Value::Bool(true), Value::Bool(false) }, { 2, Value::Int(-5), Value::Int(70000) } } };
    MsgMissionOffer oback;
    auto s_Bytes = Encode(o);
    REQUIRE(Decode(s_Bytes, oback));
    CHECK(oback.epoch == 7 && oback.offers.size() == 2 && oback.offers[1].key == 2 && oback.offers[1].value == Value::Int(-5) && oback.offers[1].base == Value::Int(70000));
    s_Bytes[4] = static_cast<uint8_t>(kMaxOffersPerMsg + 1); // more than a message holds
    CHECK(!Decode(s_Bytes, oback));
}

TEST(MissionSync_TheSameMissionComparesEqual) {
    Pair p;
    p.hostWorld.AddBrick(100, 1000, 200);
    p.guestWorld.AddBrick(100, 1000, 200);
    p.Start();
    p.Step(5.0);
    const auto s = p.guest.Summarize(p.t);
    CHECK(s.snapshotDone);
    CHECK(s.bricksSynced == 1);
    CHECK(s.keys == 200 && s.equal == 200 && s.different == 0 && s.notReceived == 0);
}

TEST(MissionSync_AHostChangeArrives) {
    Pair p;
    p.hostWorld.AddBrick(100, 1000, 10);
    p.guestWorld.AddBrick(100, 1000, 10);
    p.Start();
    p.Step(3.0);
    p.hostWorld.Set(1003, true);
    p.Step(1.0);
    CHECK(p.guest.Summarize(p.t).settling == 1); // arrived, not settled yet
    p.guestWorld.Set(1003, true); // the guest's own copy follows (as its wiring would)
    p.Step(3.0);
    CHECK(p.guest.Summarize(p.t).equal == 10);
}

TEST(MissionSync_ADifferenceIsReportedOnceItHasLasted) {
    Pair p;
    p.hostWorld.AddBrick(100, 1000, 10);
    p.guestWorld.AddBrick(100, 1000, 10);
    p.Start();
    p.Step(3.0);
    p.guestWorld.Set(1004, true); // only here
    p.Step(1.0);
    CHECK(p.guest.Summarize(p.t).different == 0);
    p.Step(2.0);
    const auto s = p.guest.Summarize(p.t);
    CHECK(s.different == 1 && s.equal == 9);
    CHECK(p.guest.Dump(p.t).find("00000000000003ec") != std::string::npos);
}

// A paired run is read from the two log files alone: each value that stays different is named once,
// with both games' values, and named again when it is equal.
TEST(MissionSync_ALastingDifferenceIsLoggedByKeyAndItsEndToo) {
    Pair p;
    p.hostWorld.AddBrick(100, 1000, 10);
    p.guestWorld.AddBrick(100, 1000, 10);
    p.Start();
    p.Step(3.0);
    const auto count = [&](const char* text) {
        return std::count_if(p.guestLog.begin(), p.guestLog.end(), [&](const std::string& l) { return l.find(text) != std::string::npos; });
    };
    p.guestWorld.Set(1004, true);
    p.Step(1.0);
    CHECK(count("00000000000003ec") == 0); // may be a change on its way
    p.Step(30.0);
    CHECK(count("differs: 00000000000003ec here 1, host 0") == 1);
    p.guestWorld.Set(1004, false);
    p.Step(1.0);
    CHECK(count("equal again: 00000000000003ec") == 1);
    // A mission that has nothing in common must not fill the log.
    p.hostWorld.AddBrick(200, 5000, 1200);
    p.guestWorld.AddBrick(200, 5000, 1200);
    for (uint64_t k = 5000; k < 6200; ++k)
        p.guestWorld.Set(k, true);
    p.host.Stop();
    p.guest.Stop();
    p.Start();
    p.Step(10.0);
    CHECK_MSG(count("differs: ") == 1001, "%d lines", static_cast<int>(count("differs: ")));
    CHECK(count("no more values are named") == 1);
    // Every value that was named gets its end, or it would count as different until the log ends.
    for (uint64_t k = 5000; k < 6200; ++k)
        p.guestWorld.Set(k, false);
    p.Step(3.0);
    CHECK_MSG(count("equal again: ") == 1001, "%d lines", static_cast<int>(count("equal again: ")));
}

TEST(MissionSync_ABrickWithAnotherDigestIsNotCompared) {
    Pair p;
    p.hostWorld.AddBrick(100, 1000, 10);
    p.hostWorld.AddBrick(200, 2000, 5);
    p.guestWorld.AddBrick(100, 1000, 10);
    p.guestWorld.AddBrick(200, 2000, 6); // one more key here
    p.Start();
    p.Step(4.0);
    const auto s = p.guest.Summarize(p.t);
    CHECK(s.bricksSynced == 1 && s.bricksMine == 2 && s.bricksTheirs == 2);
    CHECK(s.keys == 10 && s.equal == 10);
    CHECK(p.host.Summarize(p.t).valuesSent == 10);
}

// Most players: every switch off. Neither game looks at the mission; one word each way settles it.
TEST(MissionSync_WithEverySwitchOffNothingIsDone) {
    Pair p(MissionSync::Config {});
    p.hostWorld.AddBrick(100, 1000, 10);
    p.guestWorld.AddBrick(100, 1000, 10);
    p.Start();
    p.Step(4.0);
    for (const auto* w : { &p.hostWorld, &p.guestWorld })
        CHECK_MSG(w->walked == 0 && w->read == 0, "%d walks, %d reads", w->walked, w->read);
    CHECK(p.host.Summarize(p.t).valuesSent == 0 && p.guest.Summarize(p.t).valuesReceived == 0);
    CHECK(p.host.Status().empty() && p.guest.Status().empty() && p.hostTold.empty() && p.guestTold.empty());
}

namespace {
bool Has(const std::vector<std::string>& p_Lines, const char* p_Text) {
    return std::any_of(p_Lines.begin(), p_Lines.end(), [&](const std::string& l) { return l.find(p_Text) != std::string::npos; });
}
}

// Two players who set the switch differently both learn that it does nothing, and why.
TEST(MissionSync_ASwitchOnlyOneGameHasIsSaidInBoth) {
    MissionSync::Config s_On;
    s_On.full = s_On.acts = true;
    for (const bool s_Host : { true, false }) {
        Pair p(s_Host ? MissionSync::Config {} : s_On, s_Host ? s_On : MissionSync::Config {});
        p.hostWorld.AddBrick(100, 1000, 10);
        p.guestWorld.AddBrick(100, 1000, 10);
        p.Start();
        p.Step(2.0);
        CHECK(p.host.Summarize(p.t).valuesSent == 0); // and no value is sent for nothing
        CHECK(p.hostWorld.walked == 0);
        for (const bool h : { true, false }) {
            const auto& s_Told = h ? p.hostTold : p.guestTold;
            REQUIRE(s_Told.size() == 1);
            CHECK_MSG(s_Told[0] == (h == s_Host ? "Mission sync is off: only your game has it switched on ([sync] full in HitmanCoop.ini)." :
                "Mission sync is off: only your partner's game has it switched on ([sync] full in HitmanCoop.ini)."), "%s", s_Told[0].c_str());
            CHECK((h ? p.host : p.guest).Status().starts_with("off: only your"));
            CHECK(Has(h ? p.hostLog : p.guestLog, "off: only your"));
        }
        // Said once, not at every mission.
        p.host.Start(true, 2, p.t);
        p.guest.Start(false, 2, p.t);
        p.Step(2.0);
        CHECK(p.hostTold.size() == 1 && p.guestTold.size() == 1 && p.guestTrouble == 1);
    }
}

// The test bot joins every kind of game with every switch on: no reason to bother the player.
TEST(MissionSync_TheTestBotsSwitchesAreNotSaid) {
    MissionSync::Config s_Bot;
    s_Bot.shadow = s_Bot.full = s_Bot.acts = s_Bot.listener = true;
    Pair p(s_Bot, MissionSync::Config {});
    p.hostWorld.AddBrick(100, 1000, 10);
    p.guestWorld.ready = false;
    p.Start();
    p.Step(2.0);
    CHECK(p.hostTold.empty() && p.guest.Summarize(p.t).keysReceived == 10);

    Pair q(MissionSync::Config {}, s_Bot); // and as the host
    q.guestWorld.AddBrick(100, 1000, 10);
    q.Start();
    q.Step(2.0);
    CHECK(q.guestTold.empty() && q.guest.Status().starts_with("off"));
}

TEST(MissionSync_TheActsSwitchAloneIsSaidToo) {
    MissionSync::Config s_Full, s_Acts;
    s_Full.full = s_Acts.full = s_Acts.acts = true;
    Pair p(s_Acts, s_Full);
    p.hostWorld.AddBrick(100, 1000, 10);
    p.guestWorld.AddBrick(100, 1000, 10);
    p.Start();
    p.Step(2.0);
    CHECK(p.guest.Full() && p.guest.Status().starts_with("on, but") && p.host.Status().starts_with("on, but"));
    CHECK(p.guestTold.size() == 1 && p.hostTold.size() == 1);
}

TEST(MissionSync_BricksLeftOutAreNamed) {
    Pair p;
    p.hostWorld.AddBrick(0x100, 1000, 10);
    p.hostWorld.AddBrick(0x200, 2000, 5);
    p.hostWorld.AddBrick(0x300, 3000, 5);
    p.guestWorld.AddBrick(0x100, 1000, 10);
    p.guestWorld.AddBrick(0x200, 2000, 6);
    p.guestWorld.AddBrick(0x400, 4000, 5);
    p.Start();
    p.Step(2.0);
    CHECK(Has(p.guestLog, "different here: 0000000000000200; only here: 0000000000000400; only in the partner's game: 0000000000000300"));
    CHECK(Has(p.hostLog, "only here: 0000000000000300; only in the partner's game: 0000000000000400"));
    // Two copies of the game with other content (Steam and Epic, two versions): the players can see it.
    CHECK_MSG(p.guest.Status() == "off, values are compared, 3 of the mission's 4 parts left out (11 of this game's 21 values): they are not the same in both games", "%s", p.guest.Status().c_str());
    CHECK_MSG(p.host.Status().find("3 of the mission's 4 parts left out (10 of this game's 20 values)") != std::string::npos, "%s", p.host.Status().c_str());
    CHECK(Has(p.guestLog, "3 of the mission's 4 parts left out (11 of"));
}

TEST(MissionSync_AListenerGetsEveryBrick) {
    MissionSync::Config c = Pair::Shadow();
    c.listener = true;
    Pair p(c);
    p.hostWorld.AddBrick(100, 1000, 30);
    p.hostWorld.AddBrick(200, 2000, 20);
    p.guestWorld.ready = false; // no catalogue of its own
    p.Start();
    p.Step(4.0);
    const auto s = p.guest.Summarize(p.t);
    CHECK(s.snapshotDone);
    CHECK(s.keysReceived == 50);
}

TEST(MissionSync_TheSnapshotWaitsForTheConnection) {
    Pair p;
    p.hostWorld.AddBrick(100, 1000, 400);
    p.guestWorld.AddBrick(100, 1000, 400);
    p.pending = 1000; // the connection is busy
    p.Start();
    p.Step(3.0);
    CHECK(p.host.Summarize(p.t).valuesSent == 0);
    p.pending = 0;
    p.Step(3.0);
    CHECK(p.guest.Summarize(p.t).equal == 400);
}

// A change while the snapshot is still being sent goes after it, so the guest never ends on the
// snapshot's older value.
TEST(MissionSync_AChangeDuringTheSnapshotGoesAfterIt) {
    MissionSync::Config c = Pair::Shadow();
    Pair p(c);
    p.hostWorld.AddBrick(100, 1000, 2000); // 25 messages: several ticks
    p.guestWorld.AddBrick(100, 1000, 2000);
    p.Start();
    p.Step(0.6); // the snapshot has begun
    p.hostWorld.Set(1999, true);
    p.guestWorld.Set(1999, true);
    p.Step(4.0);
    const auto s = p.guest.Summarize(p.t);
    CHECK(s.snapshotDone);
    CHECK(s.equal == 2000);
}

TEST(MissionSync_AnotherEpochIsIgnoredAndStopForgets) {
    Pair p;
    p.hostWorld.AddBrick(100, 1000, 10);
    p.guestWorld.AddBrick(100, 1000, 10);
    p.Start();
    MsgMissionState stale { 99, 0, 0, { { 1000, Value::Bool(true) } } };
    p.guest.OnState(stale, p.t);
    CHECK(p.guest.Summarize(p.t).valuesReceived == 0);
    p.Step(3.0);
    p.guest.Stop();
    CHECK(!p.guest.Running());
    CHECK(p.guest.Summarize(p.t).valuesReceived == 0);
}

// Found through the session test: the guest counts itself in sync a moment before the host, and its
// digest (with the shadow request) reached a host whose run had not started.
TEST(MissionSync_ADigestBeforeTheRunStartsIsKept) {
    Pair p;
    p.hostWorld.AddBrick(100, 1000, 10);
    p.guestWorld.AddBrick(100, 1000, 10);
    p.guest.Start(false, 1, p.t);
    p.guest.Tick(p.t, 0, [&](MsgType ty, std::vector<uint8_t> pl) { p.Post(ty, std::move(pl)); });
    p.Deliver(p.host, p.toHost); // the host's run has not started yet
    p.host.Start(true, 1, p.t);
    p.Step(4.0);
    CHECK(p.guest.Summarize(p.t).equal == 10);
}

// Found in Dartmoor: two scene parts named by the same id merged on the other side. A brick id a
// game has twice is not compared at all (the mod names bricks by their unique keys).
TEST(MissionSync_ABrickIdTwiceIsNotCompared) {
    Pair p;
    p.hostWorld.AddBrick(100, 1000, 10);
    p.hostWorld.AddBrick(100, 2000, 5);
    p.hostWorld.AddBrick(300, 3000, 4);
    p.guestWorld.AddBrick(100, 1000, 10);
    p.guestWorld.AddBrick(100, 2000, 5);
    p.guestWorld.AddBrick(300, 3000, 4);
    p.Start();
    p.Step(4.0);
    const auto s = p.guest.Summarize(p.t);
    CHECK(s.bricksSynced == 1);
    CHECK(s.keys == 4 && s.equal == 4);
}

// --- Full mode: the guest applies ----------------------------------------------------------------

namespace {
constexpr double c_Joined = 34.0; // a run this old: what the guest changes now is no after-effect of the snapshot

MissionSync::Config Full() {
    MissionSync::Config c;
    c.full = true;
    return c;
}
}

TEST(MissionSync_InFullModeTheGuestTakesTheHostsValues) {
    Pair p(Full(), Full());
    p.hostWorld.AddBrick(100, 1000, 10);
    p.guestWorld.AddBrick(100, 1000, 10);
    p.hostWorld.Set(1002, true);
    p.hostWorld.Set(1007, true);
    p.guestWorld.Set(1005, true); // only here
    p.Start();
    p.Step(4.0);
    CHECK(p.host.Full() && p.guest.Full());
    for (uint64_t k = 1000; k < 1010; ++k)
        CHECK_MSG(p.guestWorld.Get(k) == p.hostWorld.Get(k), "key %llu", static_cast<unsigned long long>(k));
    const auto s = p.guest.Summarize(p.t);
    CHECK(s.full && s.equal == 10 && s.different == 0 && s.contested == 0);

    p.hostWorld.Set(1003, true); // a change on the host arrives and is applied
    p.Step(1.5);
    CHECK(p.guestWorld.Get(1003));
}

// What the guest's game did alone and the host's does not take is put back.
TEST(MissionSync_InFullModeWhatTheHostDoesNotTakeIsRepaired) {
    Pair p(Full(), Full());
    p.hostWorld.AddBrick(100, 1000, 10);
    p.guestWorld.AddBrick(100, 1000, 10);
    p.Start();
    p.Step(c_Joined);
    p.hostWorld.refuses.insert(1004);
    p.guestWorld.Set(1004, true);
    p.Step(2.5);
    CHECK(p.guestWorld.Get(1004)); // not at once
    p.Step(3.0);
    CHECK(!p.guestWorld.Get(1004) && !p.hostWorld.Get(1004)); // repaired
    CHECK(p.guest.Summarize(p.t).offered == 1 && p.host.Summarize(p.t).offered == 1 && p.host.Summarize(p.t).taken == 0);
    CHECK(Has(p.hostLog, "00000000000003ec went from 0 to 1: not taken, this game does not accept it (0 here now)"));
    CHECK(p.guest.Summarize(p.t).repairs >= 1);
}

// --- What only the guest's game did (docs/sync-design.md, 4.6) ---------------------------------------

namespace {
// Both games run the scenes of the mission, each on its own clock.
struct OfferPair : Pair {
    explicit OfferPair(MissionSync::Config p_Guest = Full(), MissionSync::Config p_Host = Full()) : Pair(p_Guest, p_Host) {
        for (auto* w : { &hostWorld, &guestWorld })
            w->AddBrick(100, 1000, 6);
        Start();
        Step(c_Joined);
    }
    // Steps, and says whether the guest's game held the value all the time.
    bool Kept(uint64_t p_Key, bool p_Value, double p_Seconds) {
        bool s_Kept = true;
        for (const double s_End = t + p_Seconds; t < s_End;) {
            Step(0.05);
            s_Kept &= guestWorld.Get(p_Key) == p_Value;
        }
        return s_Kept;
    }
};
}

// The guest's copy of a scene ends a little before the host's: what it did stays.
TEST(MissionSync_AGuestAheadOfTheHostIsNotSetBack) {
    for (const double s_Ahead : { 0.3, 1.0, 2.0, 2.8, 5.0 })
        for (int s_Phase = 0; s_Phase < 10; ++s_Phase) { // against the checkpoints' half second
            OfferPair p;
            p.Step(0.05 * s_Phase);
            p.guestWorld.Set(1004, true);
            bool s_Kept = p.Kept(1004, true, s_Ahead);
            p.hostWorld.Set(1004, true);
            s_Kept &= p.Kept(1004, true, 8.0);
            CHECK_MSG(s_Kept && p.guestWorld.applies == 0, "%.1f s ahead, phase %d: set back", s_Ahead, s_Phase);
            CHECK(p.hostWorld.Get(1004) && p.guest.Summarize(p.t).equal == 6);
        }
}

// Something only the guest's 47 saw, or an NPC only the guest's game runs: it counts for both.
TEST(MissionSync_WhatOnlyTheGuestDidReachesTheHost) {
    OfferPair p;
    p.guestWorld.Set(1004, true);
    CHECK(p.Kept(1004, true, 2.0));
    CHECK(!p.hostWorld.Get(1004)); // it gets a moment to come to it by itself
    CHECK(p.Kept(1004, true, 8.0));
    CHECK(p.hostWorld.Get(1004) && p.hostWorld.applies == 1 && p.guestWorld.applies == 0);
    p.guestWorld.Set(1004, false); // and the guest can take back what it set
    CHECK(p.Kept(1004, false, 8.0));
    CHECK(!p.hostWorld.Get(1004) && p.guest.Summarize(p.t).equal == 6);
}

// Both games' copies of a scene count up the same number, or move the same machine to its next state: each
// game's own step comes on top of what it holds, also where that is the host's value already.
TEST(MissionSync_AStepBothGamesTakeCountsOnce) {
    for (const bool s_Known : { true, false }) // the wiring says it is stepped; or it does not show
        for (const double s_Behind : { -5.0, -1.0, 0.1, 1.0, 5.0, 25.0, 60.0 })
            for (int s_Phase = 0; s_Phase < 10; ++s_Phase) {
                if (!s_Known && (s_Behind < -3.0 || s_Behind > 30.0))
                    continue; // (docs/sync-design.md, section 9)
                Pair p(Full(), Full());
                for (auto* w : { &p.hostWorld, &p.guestWorld }) {
                    w->AddBrick(100, 1000, 1);
                    w->entries[0].kind = Value::Kind::Int;
                    w->entries[0].steps = s_Known;
                    w->values[0] = Value::Int(3);
                }
                p.Start();
                p.Step(c_Joined + 0.05 * s_Phase);
                auto &s_First = s_Behind < 0 ? p.guestWorld : p.hostWorld, &s_Second = s_Behind < 0 ? p.hostWorld : p.guestWorld;
                ++s_First.values[0].i;
                p.Step(std::abs(s_Behind));
                ++s_Second.values[0].i;
                p.Step(12.0);
                CHECK_MSG(p.hostWorld.values[0].i == 4 && p.guestWorld.values[0].i == 4, "known %d, guest %.1f s behind, phase %d: %lld there, %lld here", s_Known, s_Behind,
                    s_Phase, static_cast<long long>(p.hostWorld.values[0].i), static_cast<long long>(p.guestWorld.values[0].i));
            }
}

// A scene that goes through several stages, the guest's copy ahead by less than the moment the host has: neither goes back.
TEST(MissionSync_AGuestAheadThroughSeveralStagesIsNotSetBack) {
    for (const double s_Stage : { 0.5, 1.0, 2.0, 5.0 })
        for (const double s_Ahead : { 0.5, 1.5, 2.4 })
            for (int s_Phase = 0; s_Phase < 10; ++s_Phase) {
                Pair p(Full(), Full());
                for (auto* w : { &p.hostWorld, &p.guestWorld }) {
                    w->AddBrick(100, 1000, 1);
                    w->entries[0].kind = Value::Kind::Int;
                    w->values[0] = Value::Int(0);
                }
                p.Start();
                p.Step(c_Joined + 0.05 * s_Phase);
                const double s_Began = p.t;
                int64_t s_Last[2] = {};
                int s_Back = 0, s_Told[2] = {};
                for (; p.t < s_Began + 6 * s_Stage + 10.0; p.Step(0.05)) {
                    for (const int g : { 0, 1 }) { // the host's scene, the guest's
                        auto& v = (g ? p.guestWorld : p.hostWorld).values[0];
                        const int s_Now = std::clamp(static_cast<int>((p.t - s_Began - (g ? 0.0 : s_Ahead)) / s_Stage + 1.0), 0, 6);
                        if (s_Now > s_Told[g])
                            v = Value::Int(s_Told[g] = s_Now);
                        s_Back += v.i < s_Last[g];
                        s_Last[g] = v.i;
                    }
                }
                CHECK_MSG(!s_Back && p.guestWorld.applies == 0 && p.hostWorld.values[0].i == 6, "stages of %.1f s, %.1f s ahead, phase %d: went back %d times", s_Stage, s_Ahead, s_Phase, s_Back);
            }
}

// The guest was away for a moment while the two copies of a scene were some seconds apart: what the host had moved
// before is still not the guest's to set back.
TEST(MissionSync_AGuestBehindDoesNotTakeTheHostBackAfterAReconnectEither) {
    Pair p(Full(), Full());
    for (auto* w : { &p.hostWorld, &p.guestWorld }) {
        w->AddBrick(100, 1000, 1);
        w->entries[0].kind = Value::Kind::Int;
        w->values[0] = Value::Int(0);
    }
    p.Start();
    p.Step(c_Joined);
    for (const int v : { 1, 2 }) {
        p.hostWorld.values[0] = Value::Int(v);
        p.Step(2.0);
    }
    REQUIRE(p.guestWorld.values[0].i == 2);
    p.host.Stop();
    p.guest.Stop();
    p.toHost.clear();
    p.toGuest.clear();
    p.sent = p.taken = 0;
    p.Start();
    p.Step(4.0);
    p.guestWorld.values[0] = Value::Int(1); // its own copy
    p.Step(10.0);
    CHECK_MSG(p.hostWorld.values[0].i == 2 && p.guestWorld.values[0].i == 2, "%lld there, %lld here", static_cast<long long>(p.hostWorld.values[0].i),
        static_cast<long long>(p.guestWorld.values[0].i));
}

// A number both games keep counting, and the guest is one ahead: it is put right while they go on.
TEST(MissionSync_ACountThatKeepsMovingIsPutRight) {
    Pair p(Full(), Full());
    for (auto* w : { &p.hostWorld, &p.guestWorld }) {
        w->AddBrick(100, 1000, 1);
        w->entries[0].kind = Value::Kind::Int;
        w->entries[0].steps = true;
        w->values[0] = Value::Int(0);
    }
    p.Start();
    p.Step(c_Joined);
    ++p.guestWorld.values[0].i;
    int s_Equal = 0;
    for (int i = 0; i < 30; ++i) {
        ++p.hostWorld.values[0].i;
        ++p.guestWorld.values[0].i;
        p.Step(2.0);
        s_Equal += p.hostWorld.values[0] == p.guestWorld.values[0];
    }
    CHECK_MSG(s_Equal > 20 && p.hostWorld.values[0].i == 30, "equal %d times of 30", s_Equal);
}

// The guest's copy of a scene runs behind the host's, whose story has moved on: nothing goes back.
TEST(MissionSync_AGuestBehindTheHostDoesNotTakeItBack) {
    OfferPair p;
    p.hostWorld.Set(1004, true);
    p.Step(4.0);
    REQUIRE(p.guestWorld.Get(1004));
    p.guestWorld.Set(1004, false); // the start of the scene here clears what its end has set there
    p.Step(4.0);
    CHECK(p.guestWorld.Get(1004));
    p.Step(10.0);
    CHECK(p.hostWorld.Get(1004) && p.hostWorld.applies == 0);
}

// Taking the first of two in the host's game counts up the second there: the guest's own count is not added to it.
TEST(MissionSync_ANumberTheGuestCountedIsNotCountedTwice) {
    for (const bool s_Wired : { true, false }) { // in the host's game too, or only in the guest's
        Pair p(Full(), Full());
        for (auto* w : { &p.hostWorld, &p.guestWorld }) {
            w->AddBrick(100, 1000, 2);
            w->entries[0].kind = Value::Kind::Int; // the count comes first in the catalogue
            w->entries[0].steps = true;
            w->values[0] = Value::Int(3);
        }
        if (s_Wired)
            p.hostWorld.counts[1001] = 1000;
        p.Start();
        p.Step(c_Joined);
        p.guestWorld.Set(1001, true); // a clue found, and counted
        p.guestWorld.values[0] = Value::Int(4);
        p.Step(8.0);
        const int64_t s_Count = s_Wired ? 4 : 3; // the host's count stands: what stepped it only here is not known
        CHECK_MSG(p.hostWorld.values[0].i == s_Count && p.guestWorld.values[0].i == s_Count && p.hostWorld.Get(1001), "wired %d: %lld there, %lld here", s_Wired,
            static_cast<long long>(p.hostWorld.values[0].i), static_cast<long long>(p.guestWorld.values[0].i));
        CHECK(p.guestWorld.applies == (s_Wired ? 0 : 1));
    }
}

// What a partner sends is not trusted: a key the host has not, of another kind, or from a value it no longer has.
TEST(MissionSync_AnOfferThatDoesNotFitIsNotTaken) {
    OfferPair p;
    p.hostWorld.Set(1003, true);
    p.host.OnOffer({ 1, { { 99, Value::Bool(true), Value::Bool(false) }, { 1002, Value::Int(1), Value::Int(0) }, { 1003, Value::Bool(false), Value::Bool(false) },
        { 1001, Value::Bool(true), Value::Bool(true) } } }, p.t);
    p.host.OnOffer({ 2, { { 1001, Value::Bool(true), Value::Bool(false) } } }, p.t); // another mission
    Pair s(Full(), Full()); // one this game steps by itself: a guest does not offer it, and it is not taken from one that does
    for (auto* w : { &s.hostWorld, &s.guestWorld }) {
        w->AddBrick(100, 1000, 1);
        w->entries[0].steps = true;
    }
    s.Start();
    s.Step(c_Joined);
    s.host.OnOffer({ 1, { { 1000, Value::Bool(true), Value::Bool(false) } } }, s.t);
    CHECK(s.hostWorld.applies == 0 && Has(s.hostLog, "not taken, each game steps it by itself"));
    CHECK(p.hostWorld.applies == 0 && p.host.Summarize(p.t).taken == 0);
    p.host.OnOffer({ 1, { { 1001, Value::Bool(true), Value::Bool(false) } } }, p.t);
    CHECK(p.hostWorld.Get(1001) && p.host.Summarize(p.t).taken == 1);
}

// The host reads its game before it takes anything, and again after each: a value it changed a moment ago, or one that
// taking the last has set, is not the one the guest changed.
TEST(MissionSync_AnOfferIsHeldAgainstWhatTheHostHoldsNow) {
    OfferPair p;
    p.hostWorld.Set(1001, true); // not read yet
    p.hostWorld.wires[1002] = 1003;
    p.host.OnOffer({ 1, { { 1001, Value::Bool(false), Value::Bool(false) }, { 1002, Value::Bool(true), Value::Bool(false) }, { 1003, Value::Bool(true), Value::Bool(false) } } }, p.t);
    CHECK(p.hostWorld.Get(1001) && p.hostWorld.applies == 1);
    CHECK(Has(p.hostLog, "00000000000003e9 went from 0 to 0: not taken, this game's has changed since (1 here now)"));
    CHECK(Has(p.hostLog, "00000000000003eb went from 0 to 1: so already (1 here now)"));
}

TEST(MissionSync_ManyOffersAtOnceAllArrive) {
    Pair p(Full(), Full());
    for (auto* w : { &p.hostWorld, &p.guestWorld })
        w->AddBrick(100, 1000, 100);
    p.Start();
    p.Step(c_Joined);
    for (uint64_t k = 1000; k < 1100; ++k)
        p.guestWorld.Set(k, true);
    p.Step(6.0);
    CHECK_MSG(p.hostWorld.applies == 100 && p.guestWorld.applies == 0, "%d taken", p.hostWorld.applies);
}

// What waits to be offered, or for the answer, is no value the games disagree on.
TEST(MissionSync_AnOfferedValueIsNotNamedAsDifferent) {
    OfferPair p;
    p.guestWorld.Set(1004, true);
    p.Step(2.8);
    CHECK(p.guest.Summarize(p.t).settling == 1 && p.guest.Summarize(p.t).different == 0);
    p.Step(4.0);
    CHECK(p.hostWorld.Get(1004) && !Has(p.guestLog, "differs"));
}

// Only comparing, or with the switch in one game only, nothing of the guest's reaches the host.
TEST(MissionSync_NothingIsOfferedWithoutTheSwitchInBothGames) {
    for (const bool s_HostOn : { true, false }) {
        OfferPair p(s_HostOn ? Pair::Shadow() : Full(), s_HostOn ? Full() : MissionSync::Config {});
        p.guestWorld.Set(1004, true);
        p.Step(10.0);
        CHECK(!p.hostWorld.Get(1004) && p.guestWorld.Get(1004) && p.guest.Summarize(p.t).offered == 0);
    }
}

// A paired run in full mode is read from the log too: which value the games could not agree on.
TEST(MissionSync_InFullModeAValueThatStaysDifferentIsNamed) {
    Pair p(Full(), Full());
    p.hostWorld.AddBrick(100, 1000, 10);
    p.guestWorld.AddBrick(100, 1000, 10);
    p.guestWorld.refuses.insert(1003);
    p.Start();
    p.Step(2.0);
    p.hostWorld.Set(1002, true); // taken at once: nothing to name
    p.hostWorld.Set(1003, true);
    p.Step(4.0);
    CHECK(Has(p.guestLog, "differs: 00000000000003eb here 0, host 1"));
    CHECK(!Has(p.guestLog, "differs: 00000000000003ea"));
    p.hostWorld.Set(1003, false);
    p.Step(1.0);
    CHECK(Has(p.guestLog, "equal again: 00000000000003eb"));
}

TEST(MissionSync_OneGamesSwitchAloneAppliesNothing) {
    MissionSync::Config g = Full();
    g.shadow = true;
    Pair p(g, {}); // the host's switch is off
    p.hostWorld.AddBrick(100, 1000, 10);
    p.guestWorld.AddBrick(100, 1000, 10);
    p.hostWorld.Set(1002, true);
    p.Start();
    p.Step(4.0);
    CHECK(!p.guest.Full());
    CHECK(!p.guestWorld.Get(1002));
    CHECK(p.guestWorld.applies == 0);
    CHECK(p.guest.Summarize(p.t).different == 1); // still compared, as shadow mode
}

// Found through real sessions: the host's snapshot reached a guest that had not read its own values
// yet, and every key was applied, equal or not (applying fires a key's wiring).
TEST(MissionSync_AValueAlreadyEqualIsNotApplied) {
    Pair p(Full(), Full());
    p.hostWorld.AddBrick(100, 1000, 30);
    p.guestWorld.AddBrick(100, 1000, 30);
    p.hostWorld.Set(1007, true);
    p.guestWorld.Set(1007, true);
    // The guest's run starts, and the host's snapshot arrives before its first read.
    p.guest.Start(false, 1, p.t);
    p.host.Start(true, 1, p.t);
    p.Step(4.0);
    CHECK(p.guest.Full());
    CHECK_MSG(p.guestWorld.applies == 0, "%d applied", p.guestWorld.applies);
}

// --- A game that does not do as it is told (the apply test, sync-evidence.md) ----------------------

// It was recorded as done: the key stayed wrong and was reported equal, for good.
TEST(MissionSync_ARefusedValueIsReportedDifferentAndLeftAlone) {
    for (const int how : { 0, 1, 2 }) { // refused, ignored, out of reach
        Pair p(Full(), Full());
        p.hostWorld.AddBrick(100, 1000, 5);
        p.guestWorld.AddBrick(100, 1000, 5);
        (how == 0 ? p.guestWorld.refuses : how == 1 ? p.guestWorld.ignores : p.guestWorld.gone).insert(1002);
        p.Start();
        p.Step(3.0);
        p.hostWorld.Set(1002, true);
        p.hostWorld.Set(1003, true);
        p.Step(1.0);
        auto s = p.guest.Summarize(p.t);
        CHECK_MSG(s.settling == 1 && s.equal == 4, "way %d: %zu changing, %zu equal", how, s.settling, s.equal);
        CHECK(p.guestWorld.Get(1003));
        p.Step(20.0);
        s = p.guest.Summarize(p.t);
        CHECK_MSG(s.different == 1 && s.contested == 1, "way %d: %zu different, %zu contested", how, s.different, s.contested);
        CHECK_MSG(p.guestWorld.asked <= 7, "way %d: asked %d times", how, p.guestWorld.asked); // two values, three repairs, one more try after 10 s
    }
}

// The guest's own logic takes a value back a second after each repair: it counted as settled in
// between, so the repairs (and the wiring each one fires) never ended.
TEST(MissionSync_RepairsOfAKeyThatKeepsGoingBackEnd) {
    Pair p(Full(), Full());
    p.hostWorld.AddBrick(100, 1000, 5);
    p.guestWorld.AddBrick(100, 1000, 5);
    p.hostWorld.refuses.insert(1004); // and the host's game does not take the guest's either
    p.Start();
    p.Step(3.0);
    for (int i = 0; i < 40; ++i) {
        p.guestWorld.Set(1004, true);
        p.Step(1.75);
    }
    const auto s = p.guest.Summarize(p.t);
    CHECK_MSG(s.repairs <= 6, "%llu repairs in 70 s", static_cast<unsigned long long>(s.repairs));
    CHECK(s.contested == 1);

    p.hostWorld.Set(1004, true); // the host's own change still arrives
    p.guestWorld.Set(1004, false);
    p.Step(1.0);
    CHECK(p.guestWorld.Get(1004));
    CHECK(p.guest.Summarize(p.t).contested == 0); // and is a new start: what was disputed is over
    p.guestWorld.Set(1004, false);
    p.Step(3.0);
    CHECK(p.guestWorld.Get(1004));
}

// Applying one value can write the next through the game's wiring: it is not signalled again.
TEST(MissionSync_AValueTheWiringAlreadySetIsNotSignalledAgain) {
    Pair p(Full(), Full());
    p.hostWorld.AddBrick(100, 1000, 5);
    p.guestWorld.AddBrick(100, 1000, 5);
    p.guestWorld.wires[1001] = 1002;
    p.Start();
    p.Step(3.0);
    p.hostWorld.Set(1001, true);
    p.hostWorld.Set(1002, true);
    p.Step(1.0);
    CHECK(p.guestWorld.Get(1001) && p.guestWorld.Get(1002));
    CHECK_MSG(p.guestWorld.applies == 1 && p.guest.Summarize(p.t).applied == 1, "%d applied", p.guestWorld.applies);
}

// What an applied value's wiring changed here is known at once, not at the next read.
TEST(MissionSync_WhatTheWiringOfAnAppliedValueChangedIsSeenAtOnce) {
    Pair p(Full(), Full());
    p.hostWorld.AddBrick(100, 1000, 5);
    p.guestWorld.AddBrick(100, 1000, 5);
    p.guestWorld.wires[1001] = 1002; // in this game only
    p.Start();
    p.Step(3.0);
    p.hostWorld.Set(1001, true);
    while (!p.guestWorld.Get(1001) && p.t < 5.0)
        p.Step(0.05);
    CHECK(p.guestWorld.Get(1001) && p.guestWorld.Get(1002));
    CHECK(p.guest.Summarize(p.t).settling == 1);
    p.Step(2.0);
    CHECK(!p.guestWorld.Get(1002)); // and repaired
    p.Step(6.0);
    CHECK(!p.hostWorld.Get(1002) && p.guest.Summarize(p.t).offered == 0); // the host's own doing, and no news to it
}

// Refused for a while (a machine disabled, "no state current"), then the host moves on to a value this
// game takes: a change of its own soon after is repaired like any other.
TEST(MissionSync_ADisputeEndsWithTheHostsNextValue) {
    Pair p(Full(), Full());
    p.hostWorld.AddBrick(100, 1000, 5);
    p.guestWorld.AddBrick(100, 1000, 5);
    p.guestWorld.refuses.insert(1002);
    p.Start();
    p.Step(3.0);
    p.hostWorld.Set(1002, true);
    p.Step(8.0);
    CHECK(p.guest.Summarize(p.t).contested == 1);
    p.guestWorld.refuses.clear();
    p.hostWorld.Set(1002, false);
    p.Step(2.0);
    p.guestWorld.Set(1002, true);
    p.Step(3.0);
    CHECK(!p.guestWorld.Get(1002));
}

// Something in this game holds a value back for a while; the host says it once and never again.
TEST(MissionSync_AValueHeldBackForAWhileIsTakenInTheEnd) {
    Pair p(Full(), Full());
    p.hostWorld.AddBrick(100, 1000, 5);
    p.guestWorld.AddBrick(100, 1000, 5);
    p.guestWorld.ignores.insert(1002);
    p.Start();
    p.Step(3.0);
    p.hostWorld.Set(1002, true);
    p.Step(8.0);
    CHECK(p.guest.Summarize(p.t).contested == 1 && !p.guestWorld.Get(1002));
    p.guestWorld.ignores.clear();
    p.Step(15.0);
    CHECK(p.guestWorld.Get(1002));
    p.Step(15.0);
    CHECK(p.guest.Summarize(p.t).contested == 0);
}

// The host's value may arrive between a change here and this game's next read of its own.
TEST(MissionSync_AChangeNotReadYetIsKeptToo) {
    for (const bool s_Checkpoint : { false, true }) {
        Pair p(Full(), Full());
        for (auto* w : { &p.hostWorld, &p.guestWorld }) {
            w->AddBrick(100, 1000, 1);
            w->entries[0].kind = Value::Kind::Int;
            w->values[0] = Value::Int(2);
        }
        p.Start();
        p.Step(c_Joined);
        p.Post(MsgType::MissionEvent); // its cause, on the way
        p.guestWorld.values[0] = Value::Int(3);
        if (s_Checkpoint) {
            // Seen only here, and counted from this checkpoint on.
            for (int c = 0; c < 6; ++c) {
                CHECK(p.guest.Summarize(p.t).offered == 0);
                p.guest.OnCheckpoint({ 1, 1 }, p.t);
            }
            p.Step(0.05);
            CHECK_MSG(p.guestWorld.applies == 0 && p.guest.Summarize(p.t).offered == 1, "%d applied", p.guestWorld.applies);
            continue;
        }
        p.guest.OnState({ 1, 0, 0, { { 1000, Value::Int(4) } } }, p.t); // the host's own, before it
        CHECK_MSG(p.guestWorld.applies == 0 && p.guestWorld.values[0].i == 3, "applied over a change of this game's");
    }
}

// Main's sharing reads the same values every 0.1 s: what this one takes over must not get slower.
TEST(MissionSync_AShortOrFreshHostValueArrives) {
    Pair p(Full(), Full());
    p.hostWorld.AddBrick(100, 1000, 5);
    p.guestWorld.AddBrick(100, 1000, 5);
    p.Start();
    p.Step(3.0);
    for (int i = 0; i < 8; ++i) {
        p.hostWorld.Set(1002, true);
        p.Step(0.25);
        CHECK(p.guestWorld.Get(1002));
        p.hostWorld.Set(1002, false);
        p.Step(0.3);
        CHECK(!p.guestWorld.Get(1002));
    }
}

// Both ways of counting mean the same: a value on its way is no difference yet.
TEST(MissionSync_InFullModeADifferenceCountsOnceItHasLastedToo) {
    Pair p(Full(), Full());
    p.hostWorld.AddBrick(100, 1000, 10);
    p.guestWorld.AddBrick(100, 1000, 10);
    p.Start();
    p.Step(3.0);
    p.guestWorld.ignores.insert(1004);
    p.hostWorld.refuses.insert(1004); // and the host does not take the guest's
    p.guestWorld.Set(1004, true);
    p.Step(0.5);
    auto s = p.guest.Summarize(p.t);
    CHECK_MSG(s.settling == 1 && s.different == 0, "%zu settling, %zu different", s.settling, s.different);
    p.Step(6.0); // offered, not taken, and the host's value not taken here
    s = p.guest.Summarize(p.t);
    CHECK_MSG(s.settling == 0 && s.different == 1, "%zu settling, %zu different", s.settling, s.different);
}

// The switches are on in both games, and the two copies of the game differ: "on" would be wrong.
TEST(MissionSync_WhatIsLeftOutIsSaidToThePlayers) {
    for (const bool s_Acts : { false, true }) {
        MissionSync::Config c = Full();
        c.acts = s_Acts;
        Pair p(c, c);
        p.hostWorld.AddBrick(100, 1000, 10);
        p.guestWorld.AddBrick(100, 1000, 9);
        p.Start();
        p.Step(3.0);
        const std::string s_None = s_Acts ? "on for actions only, " : "off, ";
        for (const auto* m : { &p.host, &p.guest })
            CHECK_MSG(m->Status().starts_with(s_None + "1 of the mission's 1 parts left out"), "%s", m->Status().c_str());
        CHECK(p.hostTold.size() == 1 && p.guestTold.size() == 1 && Has(p.guestTold, ("Mission sync is " + s_None).c_str()));
    }
    Pair p(Full(), Full());
    for (auto* w : { &p.hostWorld, &p.guestWorld })
        w->AddBrick(100, 1000, 10);
    p.hostWorld.AddBrick(200, 2000, 5);
    p.guestWorld.AddBrick(200, 2000, 6);
    p.Start();
    p.Step(3.0);
    CHECK_MSG(p.guest.Status().starts_with("partly on, 1 of the mission's 2 parts left out"), "%s", p.guest.Status().c_str());
    CHECK(p.hostTold.size() == 1 && p.guestTold.size() == 1);
}

// Also to the one whose game has all of its own parts in the sync.
TEST(MissionSync_APartOnlyThePartnerHasIsSaidToBoth) {
    for (const int s_Values : { 5, 0 }) { // a part without values is nothing to miss
        Pair p(Full(), Full());
        for (auto* w : { &p.hostWorld, &p.guestWorld })
            w->AddBrick(100, 1000, 10);
        p.hostWorld.AddBrick(200, 2000, s_Values);
        p.Start();
        p.Step(3.0);
        for (const auto* m : { &p.host, &p.guest })
            CHECK_MSG(m->Status().starts_with(s_Values ? "partly on" : "on"), "%s", m->Status().c_str());
        CHECK(p.hostTold.size() == (s_Values ? 1u : 0u) && p.guestTold.size() == p.hostTold.size());
    }
}

// Two things to say at once are one line, or each would push the other out and both come again every time.
TEST(MissionSync_WhatIsSaidIsSaidOnce) {
    Pair p(Full(), [] { auto c = Full(); c.acts = true; return c; }());
    for (auto* w : { &p.hostWorld, &p.guestWorld })
        w->AddBrick(100, 1000, 10);
    p.hostWorld.AddBrick(200, 2000, 5);
    p.guestWorld.AddBrick(200, 2000, 6);
    p.Start();
    for (uint32_t s_Epoch = 2; s_Epoch < 5; ++s_Epoch) {
        p.Step(3.0);
        p.host.Start(true, s_Epoch, p.t);
        p.guest.Start(false, s_Epoch, p.t);
    }
    p.Step(3.0);
    CHECK_MSG(p.hostTold.size() == 1 && p.guestTold.size() == 1, "%zu, %zu lines", p.hostTold.size(), p.guestTold.size());
    CHECK(Has(p.guestTold, "not for actions") && Has(p.guestTold, "parts left out"));
}

TEST(MissionSync_ActsWithoutValuesIsSaid) {
    for (const int s_Who : { 1, 2, 3 }) // the guest, the host, both
        for (const bool s_Shadow : { false, true }) {
            MissionSync::Config g, h;
            g.acts = s_Who & 1;
            h.acts = s_Who & 2;
            g.shadow = s_Shadow;
            Pair p(g, h);
            for (auto* w : { &p.hostWorld, &p.guestWorld })
                w->AddBrick(100, 1000, 10);
            p.Start();
            p.Step(2.0);
            for (const auto* m : { &p.host, &p.guest })
                CHECK_MSG(m->Status().starts_with("off") && m->Status().find("[sync] full") != std::string::npos, "%s", m->Status().c_str());
            CHECK(p.hostTold.size() == 1 && p.guestTold.size() == 1 && !p.guest.Acts() && !p.host.Acts());
            CHECK(p.guest.Summarize(p.t).equal == (s_Shadow ? 10u : 0u)); // still compared
        }
}

// Digest parts come in order. Anything else is no digest, and is not collected.
TEST(MissionSync_DigestPartsOutOfOrderAreNotCollected) {
    Pair p(Full(), Full());
    p.hostWorld.AddBrick(100, 1000, 5);
    p.host.Start(true, 1, p.t);
    const auto Part = [&](uint8_t n) { p.host.OnDigest({ 1, 1, CatalogueFlag_Full, n, 3, { { 100u + n, 1 } } }, p.t); };
    Part(2);
    CHECK(p.host.Summarize(p.t).bricksTheirs == 0);
    Part(0);
    for (int i = 0; i < 50; ++i)
        Part(1);
    Part(2);
    CHECK_MSG(p.host.Summarize(p.t).bricksTheirs == 3 && p.host.Full(), "%zu bricks", p.host.Summarize(p.t).bricksTheirs);
    Part(1); // and a stray one does not end the run
    CHECK(p.host.Full());
}

// --- Acts: requests the host answers (docs/sync-design.md, 4.5) --------------------------------------

namespace {
MissionSync::Config WithActs() {
    MissionSync::Config c = Full();
    c.acts = true;
    return c;
}

struct ActPair : Pair {
    explicit ActPair(MissionSync::Config p_Guest = WithActs(), MissionSync::Config p_Host = WithActs()) : Pair(p_Guest, p_Host) {
        for (auto* w : { &hostWorld, &guestWorld }) {
            w->AddBrick(100, 1000, 10);
            w->actWrites[7] = 1001;
        }
        Start();
        Step(3.0);
    }
};
}

TEST(MissionSync_AnActRunsOnTheHostAndThenHere) {
    ActPair p;
    CHECK(p.guest.Acts() && p.host.Acts() && p.guestWorld.actsTaken);
    CHECK(std::count(p.guestWorld.taken.begin(), p.guestWorld.taken.end(), true) == 10);
    p.guestWorld.held.push_back({ 7, 42, 3, 1 });
    p.Step(2.0);
    CHECK(p.hostWorld.performed == std::vector<uint64_t> { 7 });
    CHECK(std::count_if(p.hostLog.begin(), p.hostLog.end(), [](const std::string& l) { return l.find("0000000000000007 pin 0000002a: done") != std::string::npos; }) == 1);
    REQUIRE(p.guestWorld.answers.size() == 1);
    const auto& [act, verdict] = p.guestWorld.answers[0];
    CHECK(verdict == ActVerdict::Done && act.pin == 42 && act.kind == 3 && act.bits == 1);
    CHECK(p.hostWorld.Get(1001) && p.guestWorld.Get(1001));
    CHECK_MSG(p.guestWorld.applies == 0, "%d applied over what the act did here", p.guestWorld.applies);
    CHECK(p.guest.Summarize(p.t).actsAccepted == 1 && p.host.Summarize(p.t).actsAccepted == 1);
}

TEST(MissionSync_AnActTheHostCannotDoIsRefused) {
    ActPair p;
    p.hostWorld.impossible.insert(7);
    p.guestWorld.held.push_back({ 7, 42 });
    p.Step(2.0);
    CHECK(p.hostWorld.performed.empty() && p.guestWorld.answers.size() == 1 && p.guestWorld.answers[0].second == ActVerdict::Impossible);
    CHECK(!p.guestWorld.Get(1001) && !p.hostWorld.Get(1001));
}

// Both players press the same thing, the host's first: nothing is left to do, and nothing was refused.
TEST(MissionSync_AnActThatIsSoAlreadyIsNoRefusal) {
    ActPair p;
    p.hostWorld.alreadySo.insert(7);
    p.guestWorld.held.push_back({ 7, 42 });
    p.Step(2.0);
    CHECK(p.hostWorld.performed.empty() && p.guestWorld.answers.size() == 1 && p.guestWorld.answers[0].second == ActVerdict::AlreadySo);
    for (const auto* m : { &p.host, &p.guest }) {
        const auto s = m->Summarize(p.t);
        CHECK(s.actsAsked == 1 && s.actsAlreadySo == 1 && s.actsRefused == 0 && s.actsAccepted == 0);
    }
    CHECK(Has(p.hostLog, "so already") && !Has(p.hostLog, "refused"));
}

// While an act waits on the host, nothing here that it may be the cause of is taken back.
TEST(MissionSync_AWaitingActHoldsRepairAndKeepsItsOrder) {
    ActPair p;
    p.Step(c_Joined);
    p.hostWorld.busy = true;
    p.guestWorld.held.push_back({ 7, 42 });
    p.guestWorld.held.push_back({ 8, 42 });
    p.guestWorld.Set(1002, true); // the act's own animation did this here, say
    p.Step(4.0);
    CHECK(p.guestWorld.answers.empty() && p.guestWorld.Get(1002));
    p.hostWorld.busy = false;
    p.Step(3.0);
    CHECK((p.hostWorld.performed == std::vector<uint64_t> { 7, 8 }));
    CHECK(p.guestWorld.answers.size() == 2);
    p.Step(2.0);
    CHECK(p.guestWorld.Get(1002) && p.hostWorld.Get(1002) && p.guestWorld.applies == 0); // the host did not do that by itself, and takes it
}

TEST(MissionSync_AnActThatStaysImpossibleIsRefusedInTheEnd) {
    ActPair p;
    p.hostWorld.busy = true;
    p.guestWorld.held.push_back({ 7, 42 });
    p.Step(9.0);
    CHECK(p.guestWorld.answers.empty());
    p.Step(2.0);
    CHECK(p.guestWorld.answers.size() == 1 && p.guestWorld.answers[0].second == ActVerdict::Busy);
}

TEST(MissionSync_TooManyActsAtOnceAreRefusedHere) {
    ActPair p;
    p.hostWorld.busy = true;
    for (uint64_t i = 0; i < 10; ++i)
        p.guestWorld.held.push_back({ 20 + i, 42 });
    p.Step(0.5);
    CHECK(p.guestWorld.answers.size() == 2 && p.guestWorld.answers[0].second == ActVerdict::TooMany && p.guestWorld.answers[1].first.key == 29);
}

// The limit is the guest's to keep; a game that does not keep it cannot fill the host's queue.
TEST(MissionSync_TheHostKeepsNoMoreActsThanAGuestMayHaveOpen) {
    ActPair p;
    p.hostWorld.busy = true;
    for (uint32_t i = 1; i <= 100; ++i)
        p.Post(MsgType::MissionRequest, Encode(MsgMissionRequest { 1, i, 7, 42, 0, 0 }));
    p.Step(1.0);
    p.hostWorld.busy = false;
    p.Step(1.0);
    CHECK_MSG(p.hostWorld.performed.size() == 8, "%zu performed", p.hostWorld.performed.size());
}

// What the player did shows nothing while the partner's game has not answered: after a moment they are
// told what it waits for, once for each time there is something to wait for.
TEST(MissionSync_AWaitingActIsSaidAfterAMoment) {
    ActPair p;
    p.guestWorld.held.push_back({ 7, 42 });
    p.Step(3.0);
    CHECK(p.guestTold.empty()); // answered at once
    p.hostWorld.busy = true;
    p.guestWorld.held.push_back({ 8, 42 });
    p.Step(1.0);
    CHECK(p.guestTold.empty());
    p.guestWorld.held.push_back({ 9, 42 });
    p.Step(4.0);
    CHECK(p.guestTold.size() == 1 && p.guestTold[0] == "Waiting for your partner's game..." && p.hostTold.empty());
    p.hostWorld.busy = false;
    p.Step(1.0);
    p.hostWorld.busy = true;
    p.guestWorld.held.push_back({ 8, 42 });
    p.Step(3.0);
    CHECK(p.guestTold.size() == 2);
}

// An act the game holds and core has not even taken yet is one the player did all the same.
TEST(MissionSync_AnActNotYetSentEndsWithTheRunToo) {
    ActPair p;
    p.guestWorld.held.push_back({ 7, 42 });
    p.guest.Stop();
    CHECK(p.guestWorld.answers.size() == 1 && p.guestWorld.answers[0].second == ActVerdict::Ended);
}

// The guest picks up an item: its game sets a value at once, and the host's only when the item has
// arrived there. The message about it is not an act, and with acts off there are none at all.
TEST(MissionSync_WhatAnyMessageCausedIsKeptUntilTheHostHasCarriedItOut) {
    for (const bool s_Acts : { true, false }) {
        Pair p(s_Acts ? WithActs() : Full(), s_Acts ? WithActs() : Full());
        for (auto* w : { &p.hostWorld, &p.guestWorld })
            w->AddBrick(100, 1000, 5);
        p.Start();
        p.Step(c_Joined);
        p.Post(MsgType::MissionEvent);
        p.guestWorld.Set(1002, true);
        p.hostWorld.carrying = true;
        p.Step(3.0);
        CHECK(p.guestWorld.Get(1002) && p.guestWorld.applies == 0);
        p.hostWorld.Set(1002, true);
        p.hostWorld.carrying = false;
        p.Step(3.0);
        CHECK_MSG(p.guestWorld.applies == 0 && p.guest.Summarize(p.t).equal == 5, "acts %d: %d applied", s_Acts, p.guestWorld.applies);

        p.Post(MsgType::MissionEvent); // and one that did not do all of it in the host's game
        p.guestWorld.Set(1003, true);
        p.Step(5.0);
        CHECK(p.guestWorld.Get(1003) && p.hostWorld.Get(1003) && p.guestWorld.applies == 0);
    }
}

// A player who leaves the mission has no use for the news that their last action did not take.
TEST(MissionSync_LeavingSaysNothingAboutOpenActs) {
    ActPair p;
    p.hostWorld.busy = true;
    p.guestWorld.held.push_back({ 7, 42 });
    p.Step(0.5);
    p.guest.Stop(false);
    CHECK(p.guestWorld.answers.empty() && !p.guestWorld.actsTaken);
}

// Any order of: acts, a host that is busy or cannot do them, messages on their way, and runs that end
// or start over on either side. Every act gets exactly one verdict; one that says "done" ran on the
// host once, before it runs here; one refused by the host did not run there. Once play stops nothing
// waits any more.
TEST(MissionSync_EveryActEndsOnceWhateverTheOrder) {
    uint64_t s_Asked = 0, s_Verdicts[6] = {};
    for (uint32_t s_Seed = 1; s_Seed <= 1500; ++s_Seed) {
        std::mt19937 s_Rng(s_Seed);
        const auto Pick = [&](int n) { return std::uniform_int_distribution<int>(0, n - 1)(s_Rng); };
        Pair p(WithActs(), WithActs());
        for (auto* w : { &p.hostWorld, &p.guestWorld })
            w->AddBrick(100, 1000, 3);
        const auto HostTick = [&] { p.host.Tick(p.t += 0.05, 0, [&](MsgType ty, std::vector<uint8_t> pl) { p.toGuest.emplace_back(ty, std::move(pl)); }); };
        const auto GuestTick = [&] { p.guest.Tick(p.t += 0.05, 0, [&](MsgType ty, std::vector<uint8_t> pl) { p.Post(ty, std::move(pl)); }); };
        const auto DeliverOne = [&](MissionSync& to, auto& queue) {
            if (queue.empty())
                return;
            auto rest = std::move(queue);
            queue.clear();
            queue.push_back(std::move(rest.front()));
            rest.pop_front();
            p.Deliver(to, queue);
            queue = std::move(rest);
        };
        std::map<uint64_t, size_t> s_RanBefore; // how many verdicts there were when the host did it
        size_t s_Ran = 0;
        const auto Note = [&] {
            for (; s_Ran < p.hostWorld.performed.size(); ++s_Ran)
                s_RanBefore.emplace(p.hostWorld.performed[s_Ran], p.guestWorld.answers.size());
        };
        p.Start();
        uint64_t s_Next = 1;
        uint32_t s_Epoch = 1;
        for (int i = 0; i < 70; ++i) {
            switch (Pick(12)) {
            case 0: case 1: p.guestWorld.held.push_back({ s_Next++, 42 }); break;
            case 2: p.hostWorld.busy = !p.hostWorld.busy; break;
            case 3: (Pick(2) ? p.hostWorld.impossible : p.hostWorld.alreadySo).insert(s_Next + Pick(3)); break;
            case 4: if (Pick(6) == 0) { p.guest.Stop(); p.guest.Start(false, s_Epoch, p.t); } break; // back before the host noticed
            case 5: if (Pick(6) == 0) { ++s_Epoch; p.toHost.clear(); p.toGuest.clear(); p.sent = p.taken = 0; p.host.Start(true, s_Epoch, p.t); p.guest.Start(false, s_Epoch, p.t); } break;
            case 6: if (Pick(2) == 0) p.t += Pick(2) ? 6.0 : 12.0; break; // time passes for an act that waits
            case 7: case 8: HostTick(); Note(); break;
            case 9: GuestTick(); break;
            case 10: DeliverOne(p.host, p.toHost); break;
            default: DeliverOne(p.guest, p.toGuest); break;
            }
        }
        p.hostWorld.busy = false;
        for (int i = 0; i < 60; ++i) { // play stops
            HostTick();
            Note();
            GuestTick();
            p.Deliver(p.host, p.toHost);
            p.Deliver(p.guest, p.toGuest);
        }
        std::map<uint64_t, int> s_Count;
        for (size_t i = 0; i < p.guestWorld.answers.size(); ++i) {
            const auto& [s_Act, s_Verdict] = p.guestWorld.answers[i];
            ++s_Count[s_Act.key];
            ++s_Verdicts[static_cast<size_t>(s_Verdict)];
            const auto s_On = std::count(p.hostWorld.performed.begin(), p.hostWorld.performed.end(), s_Act.key);
            CHECK_MSG(s_On <= 1, "seed %u: act %llu ran %d times on the host", s_Seed, static_cast<unsigned long long>(s_Act.key), static_cast<int>(s_On));
            if (s_Verdict == ActVerdict::Done)
                CHECK_MSG(s_On == 1 && s_RanBefore.at(s_Act.key) <= i, "seed %u: act %llu done here before the host", s_Seed, static_cast<unsigned long long>(s_Act.key));
            else if (s_Verdict != ActVerdict::Ended)
                CHECK_MSG(s_On == 0, "seed %u: act %llu refused and done", s_Seed, static_cast<unsigned long long>(s_Act.key));
        }
        for (uint64_t k = 1; k < s_Next; ++k)
            CHECK_MSG(s_Count[k] == 1, "seed %u: act %llu has %d verdicts", s_Seed, static_cast<unsigned long long>(k), s_Count[k]);
        CHECK_MSG(s_Count.size() == s_Next - 1, "seed %u: verdicts for %zu acts of %llu", s_Seed, s_Count.size(), static_cast<unsigned long long>(s_Next - 1));
        s_Asked += s_Next - 1;
    }
    std::printf("    %llu acts: %llu done, %llu impossible, %llu busy, %llu so already, %llu too many, %llu ended\n", static_cast<unsigned long long>(s_Asked), static_cast<unsigned long long>(s_Verdicts[0]),
        static_cast<unsigned long long>(s_Verdicts[1]), static_cast<unsigned long long>(s_Verdicts[2]), static_cast<unsigned long long>(s_Verdicts[3]), static_cast<unsigned long long>(s_Verdicts[4]), static_cast<unsigned long long>(s_Verdicts[5]));
    for (const uint64_t n : s_Verdicts)
        CHECK(n > 20); // every way to end was seen
}

TEST(MissionSync_ActsNeedBothSwitches) {
    ActPair p(WithActs(), Full());
    CHECK(p.guest.Full() && !p.guest.Acts() && !p.guestWorld.actsTaken);
    p.guestWorld.held.push_back({ 7, 42 });
    p.Step(1.0);
    CHECK(p.guestWorld.held.size() == 1); // left to the game's other way of sharing them
}

TEST(MissionSync_TheEndOfARunDropsActsAndHandsTheValuesBack) {
    ActPair p;
    p.hostWorld.busy = true;
    p.guestWorld.held.push_back({ 7, 42 });
    p.Step(0.5);
    p.guest.Stop();
    CHECK(p.guestWorld.answers.size() == 1 && p.guestWorld.answers[0].second == ActVerdict::Ended);
    CHECK(p.guestWorld.taken.empty() && !p.guestWorld.actsTaken);
}

// The guest left and came back before the host's game noticed: its numbers start over in the same
// mission. The host starts over with it, or it would take the new acts for ones answered long ago.
TEST(MissionSync_AGuestThatStartsOverIsAnswered) {
    ActPair p;
    p.guestWorld.held.push_back({ 7, 42 });
    p.Step(1.0);
    REQUIRE(p.guestWorld.answers.size() == 1);
    p.hostWorld.Set(1005, true);
    p.host.Tick(p.t += 0.5, 0, [&](MsgType ty, std::vector<uint8_t> pl) { p.toGuest.emplace_back(ty, std::move(pl)); }); // on its way as it leaves
    p.guest.Stop();
    p.guest.Start(false, 1, p.t);
    p.guestWorld.Set(1005, false);
    p.Step(2.0);
    CHECK(p.guest.Acts() && p.guestWorld.Get(1005));
    p.guestWorld.answers.clear();
    p.guestWorld.held.push_back({ 7, 42 });
    p.Step(1.0);
    CHECK_MSG(p.guestWorld.answers.size() == 1 && p.guestWorld.answers[0].second == ActVerdict::Done, "%d answers", static_cast<int>(p.guestWorld.answers.size()));
    CHECK(p.guest.Summarize(p.t).equal == 10);
}

// And if the host had just answered the run the guest left: that answer, and what followed it, are
// not taken for the new run's.
TEST(MissionSync_AnAnswerToARunTheGuestLeftIsIgnored) {
    ActPair p; // (both past their first run)
    p.host.Start(true, 2, p.t);
    p.guest.Start(false, 2, p.t);
    p.hostWorld.Set(1005, true);
    p.guest.Tick(p.t += 0.05, 0, [&](MsgType ty, std::vector<uint8_t> pl) { p.Post(ty, std::move(pl)); });
    p.Deliver(p.host, p.toHost);
    p.host.Tick(p.t += 0.05, 0, [&](MsgType ty, std::vector<uint8_t> pl) { p.toGuest.emplace_back(ty, std::move(pl)); });
    REQUIRE(p.toGuest.size() >= 2); // its digest and the snapshot
    p.guest.Start(false, 2, p.t);
    p.Deliver(p.guest, p.toGuest);
    CHECK(!p.guest.Full() && p.guest.Summarize(p.t).valuesReceived == 0);
    p.Step(2.0);
    CHECK(p.guest.Acts() && p.guest.Summarize(p.t).equal == 10 && p.guestWorld.Get(1005));
}

// The guest lets go of what it changed once the host says it has applied it. Said before the host
// read its values again, that would put the guest's old value back, and its wiring with it.
TEST(MissionSync_TheHostSaysAppliedOnlyWithValuesReadAfterwards) {
    MissionSync::Config s_Host = WithActs();
    s_Host.snapshotPerTick = 1; // the snapshot ends between two reads, and checkpoints with it
    int s_Told = 0;
    for (int s_Wait = 0; s_Wait < 10; ++s_Wait) {
        Pair p(WithActs(), s_Host);
        for (auto* w : { &p.hostWorld, &p.guestWorld }) {
            w->AddBrick(100, 1000, 250);
            w->actWrites[7] = 1001;
        }
        p.Start();
        p.Step(3.0 + 0.05 * s_Wait);
        p.guestWorld.held.push_back({ 7, 42 });
        uint32_t s_Act = 0; // its number, once asked for
        for (int i = 0; i < 40; ++i) {
            p.t += 0.05;
            p.host.Tick(p.t, 0, [&](MsgType ty, std::vector<uint8_t> pl) {
                uint32_t s_Applied = 0;
                MsgMissionState m;
                MsgMissionCheckpoint k;
                if (ty == MsgType::MissionState && Decode(pl, m))
                    s_Applied = m.guestApplied;
                else if (ty == MsgType::MissionCheckpoint && Decode(pl, k))
                    s_Applied = k.guestApplied;
                if (s_Act && s_Applied >= s_Act) {
                    CHECK_MSG(!p.hostWorld.performed.empty() && p.hostWorld.read > p.hostWorld.readAtAct, "told %u after %d ticks, before reading again", s_Applied, i);
                    ++s_Told;
                }
                p.toGuest.emplace_back(ty, std::move(pl));
            });
            p.guest.Tick(p.t, 0, [&](MsgType ty, std::vector<uint8_t> pl) {
                if (MsgMissionRequest m; ty == MsgType::MissionRequest && Decode(pl, m))
                    s_Act = p.sent + 1; // the message it is
                p.Post(ty, std::move(pl));
            });
            p.Deliver(p.host, p.toHost);
            p.Deliver(p.guest, p.toGuest);
        }
        CHECK(p.guestWorld.applies == 0 && p.guestWorld.Get(1001));
    }
    CHECK(s_Told > 0);
}
