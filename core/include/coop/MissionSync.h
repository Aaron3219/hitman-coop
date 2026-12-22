#pragma once

#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "Log.h"
#include "MissionWorld.h"
#include "Protocol.h"

namespace coop {

// Mission sync between the two games (docs/sync-design.md). It owns a sync run's messages and what
// each game may do in it, drives the state stream (StateStream.h) and carries the guest's acts to the
// host and the answers back. Session owns it, feeds it the messages and sends what it returns.
//
// A run begins with the guest's digest: what it has switched on, and which mission values it knows.
// The host answers with its own, and the run does what both allow:
//   - full, on in both: the guest takes the host's values and offers it those its own game changed,
//     and with acts its actions go as requests;
//   - shadow, on in the guest: the guest compares its values with the host's and takes none;
//   - otherwise nothing: neither game reads its mission, and nothing more is sent. Where the two
//     games' switches differ, both players are told.
//
// All of it goes over one reliable ordered stream, so nothing in a run is lost, repeated or out of
// order; whatever breaks the stream ends the run, and the next begins with every value again. Every
// act of the guest's gets exactly one verdict, and runs at most once in each game.
class MissionSync {
public:
    struct Config {
        bool full = false;            // this game's mission sync switch: the guest applies the
                                      // host's values only where both games have it on
        bool acts = false;            // and the guest's acts go as requests the host answers (needs full)
        bool shadow = false;          // guest: ask the host for its values
        double actPatience = 10.0;    // an act the host's game cannot run yet is refused after this long
        size_t maxHeldActs = 8;       // acts without an answer at once: the guest asks no more, the host keeps no more
        double sayWaitingAfter = 1.5; // the player hears that an act waits for the partner's game
        bool listener = false;        // the test bot: as the guest without a catalogue, takes every brick
        double readInterval = 0.1;    // how often each game reads its values (as often as main's sharing does)
        double reportInterval = 10.0; // how often the guest logs its comparison
        double settle = 2.0;          // a difference counts once it has lasted this long
        size_t maxPendingReliable = 256; // the snapshot waits while the connection has this many queued
        int snapshotPerTick = 8;      // snapshot messages sent per tick at most
    };

    using Send = std::function<void(MsgType, std::vector<uint8_t>)>;
    using LogFn = std::function<void(LogLevel, const std::string&)>;

    // Shows the player a line. Trouble: something they expect does not happen.
    enum class Tone : uint8_t { Info, Trouble };
    using NotifyFn = std::function<void(const std::string&, Tone)>;
    // The guest's messages that can change the mission (ChangesMission), acts among them.
    struct GuestChanges {
        uint32_t count = 0;      // sent so far (in the guest's game), or taken from it (in the host's)
        uint32_t carriedOut = 0; // host: all up to this one are done, or never will be (a kill can wait for its NPC)
        bool untold = false;     // guest: its game has noticed one more it will only tell later (a death, a takedown under way)
    };
    using GuestChangesFn = std::function<GuestChanges()>;

    MissionSync(IMissionWorld* p_World, Config p_Config, GuestChangesFn p_GuestChanges, LogFn p_Log, NotifyFn p_Notify = {}) :
        m_World(p_World), m_Config(p_Config), m_GuestChanges(std::move(p_GuestChanges)), m_Log(std::move(p_Log)), m_Notify(std::move(p_Notify)) {}

    // A sync run starts (both games in the same mission, this epoch) or ends.
    void Start(bool p_Host, uint32_t p_Epoch, double p_Now);
    // p_Tell: this player hears of acts that were still without an answer.
    void Stop(bool p_Tell = true);
    bool Running() const { return m_Running; }

    // Once a tick while running. p_PendingReliable: messages the connection still has queued.
    void Tick(double p_Now, size_t p_PendingReliable, const Send& p_Send);

    void OnDigest(const MsgCatalogueDigest& p_Msg, double p_Now);
    void OnState(const MsgMissionState& p_Msg, double p_Now);
    void OnCheckpoint(const MsgMissionCheckpoint& p_Msg, double p_Now);
    void OnRequest(const MsgMissionRequest& p_Msg, double p_Now);
    void OnAnswer(const MsgMissionAnswer& p_Msg, double p_Now);
    void OnOffer(const MsgMissionOffer& p_Msg, double p_Now);
    // Both games have the switch on: the guest applies the host's values (docs/sync-design.md, 4.6).
    bool Full() const { return m_Full; }
    bool Acts() const { return m_Acts; }
    // What this run does, in words for the player ("on", "off: ..."). Empty while nobody asked for anything.
    std::string Status() const;

    struct Summary {
        size_t keys = 0;          // state holders in the catalogue (guest: in synced bricks)
        size_t equal = 0;
        size_t different = 0;     // for at least `settle` seconds
        size_t settling = 0;      // different for less than that (a change on its way)
        size_t notReceived = 0;
        size_t bricksMine = 0, bricksTheirs = 0, bricksSynced = 0; // (none while a run has nothing to sync)
        uint64_t valuesSent = 0, valuesReceived = 0, keysReceived = 0;
        bool snapshotDone = false;
        bool full = false;            // applying, not only comparing
        uint64_t applied = 0, refused = 0, repairs = 0;
        size_t contested = 0;
        uint64_t actsAsked = 0, actsAccepted = 0, actsAlreadySo = 0, actsRefused = 0; // guest: its own; host: the guest's
        uint64_t offered = 0, taken = 0; // values the guest offered; host: and how many of them it took
    };
    Summary Summarize(double p_Now) const;
    // Every compared key: key, brick, kind, this game's value, the host's, and how long it differed.
    std::string Dump(double p_Now) const;

private:
    bool LoadCatalogue();
    void Forget(bool p_Tell);
    void Agree();
    void Tell();
    void SendDigest(const Send& p_Send);
    // p_OfApplied: what changed since the last read, applying the host's values did.
    void ReadValues(double p_Now, bool p_OfApplied = false);
    void HostSend(const Send& p_Send, size_t p_PendingReliable, double p_Now);
    void ApplyPending(double p_Now);
    void TellWorld();
    void SendActs(const Send& p_Send, double p_Now);
    void SendOffers(const Send& p_Send);
    void ResolveAct(const MissionAct& p_Act, ActVerdict p_Verdict);
    void Count(ActVerdict p_Verdict);
    void AnswerActs(const Send& p_Send, double p_Now);
    void AcknowledgeGuest();
    void NoteSent();
    std::string MostRepaired() const;
    void Report(double p_Now);
    bool Synced(size_t p_Entry) const { return m_BrickSynced[m_Entries[p_Entry].brick]; }
    void ComputeSynced();
    void Compare(size_t p_Entry, double p_Now);
    // Different for long enough to be more than a change on its way.
    bool Lasting(size_t p_Entry, double p_Now) const { return m_DifferentSince[p_Entry] >= 0.0 && p_Now - m_DifferentSince[p_Entry] >= m_Config.settle; }
    void Name(size_t p_Entry, double p_Now);
    void Log(LogLevel p_Level, const std::string& p_Text) const { if (m_Log) m_Log(p_Level, p_Text); }

    IMissionWorld* m_World;
    Config m_Config;
    GuestChangesFn m_GuestChanges;
    LogFn m_Log;
    NotifyFn m_Notify;
    std::string m_Told; // the last line the player was shown, so each is shown once

    bool m_Running = false;
    bool m_Host = false;
    uint32_t m_Epoch = 0;
    uint32_t m_Run = 0;     // guest: its count of runs; host: the guest's run it answered
    bool m_Active = false;  // both digests are known, and values are to be read and sent or compared
    bool m_Full = false;
    bool m_Acts = false;
    bool m_SwitchesDiffer = false; // a player expects what does not happen
    std::string m_Status;
    std::string m_LeftOut; // the bricks the two games do not share, in words; empty if there are none
    enum class Share : uint8_t { All, Some, None } m_Share = Share::All; // of this game's values, how many are synced
    bool m_WorldTold = false;

    // This game's catalogue and values, in its order.
    bool m_HaveCatalogue = false;
    std::vector<catalogue::BrickDigest> m_Bricks;
    std::vector<MissionCatalogueEntry> m_Entries;
    std::vector<state::Value> m_Values;
    std::unordered_map<uint64_t, size_t> m_Index;
    std::vector<bool> m_BrickSynced;

    bool m_DigestSent = false;
    bool m_HaveTheirs = false;
    uint8_t m_TheirFlags = 0;
    std::vector<catalogue::BrickDigest> m_TheirBricks;
    uint8_t m_TheirNextPart = 0; // of their digest
    // Host: digests that arrived before this game's sync run started (the guest counted itself in
    // sync a moment earlier); handled when the run of their epoch starts.
    std::vector<MsgCatalogueDigest> m_Early;
    double m_NextRead = 0.0;
    bool m_HaveRead = false;
    double m_NextReport = 0.0;

    // Host: what goes to the guest, and what came from it.
    std::unique_ptr<state::StateHost> m_Stream;
    uint32_t m_GuestApplied = 0; // how many of the guest's messages show in this game's values
    struct WaitingAct {
        uint32_t id = 0;
        MissionAct act;
        double since = 0.0;
        uint32_t change = 0; // which of the guest's messages it was
    };
    std::deque<WaitingAct> m_WaitingActs;

    // Guest: the host's values, and since when each key has differed.
    std::vector<std::optional<state::Value>> m_HostValues;
    std::vector<double> m_DifferentSince;
    std::vector<bool> m_Named;    // logged as different, and not yet as equal again
    int m_NamedLines = 0;
    std::unordered_map<uint64_t, state::Value> m_Unmatched; // received for keys this game has not (listener)
    uint64_t m_ValuesReceived = 0;
    bool m_SnapshotDone = false;

    // Guest, full: the state stream's guest side (prediction, rollback, repair), and this game's acts
    // the host has not answered.
    std::unique_ptr<state::StateGuest> m_Guest;
    struct HeldAct {
        MissionAct act;
        double since = 0.0;
    };
    std::map<uint32_t, HeldAct> m_HeldActs; // by id
    uint32_t m_LastAct = 0;
    bool m_SaidWaiting = false;
    uint64_t m_ActsAsked = 0, m_ActsAccepted = 0, m_ActsAlreadySo = 0, m_ActsRefused = 0;
    std::vector<state::Value> m_Prev;
    bool m_Primed = false;
    uint64_t m_Applied = 0;
    uint64_t m_Refused = 0;
    uint64_t m_Offered = 0, m_Taken = 0;
    size_t m_Contested = 0; // as of the last checkpoint
};

} // namespace coop
