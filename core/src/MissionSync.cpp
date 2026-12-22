#include "coop/MissionSync.h"

#include <algorithm>
#include <cstdio>

namespace coop {

namespace {
std::string Text(const std::optional<state::Value>& p_Value) {
    return p_Value ? std::to_string(p_Value->i) : "-";
}

const char* KindName(state::Value::Kind p_Kind) {
    return p_Kind == state::Value::Kind::Bool ? "bool" : "int";
}
}

void MissionSync::Start(bool p_Host, uint32_t p_Epoch, double p_Now) {
    Forget(true);
    m_Running = true;
    m_Host = p_Host;
    m_Epoch = p_Epoch;
    if (!p_Host)
        ++m_Run;
    m_NextRead = p_Now;
    m_NextReport = p_Now + m_Config.reportInterval;
    auto s_Early = std::move(m_Early);
    m_Early.clear();
    for (const auto& m : s_Early)
        if (m.epoch == p_Epoch)
            OnDigest(m, p_Now);
}

void MissionSync::Stop(bool p_Tell) {
    Forget(p_Tell);
    m_Early.clear();
}

void MissionSync::Forget(bool p_Tell) {
    // Acts without an answer did not happen here, and may have on the host. The world may hold some
    // that were not even sent.
    std::vector<MissionAct> s_Open;
    for (const auto& [s_Id, s_Held] : m_HeldActs)
        s_Open.push_back(s_Held.act);
    if (m_Acts && !m_Host && m_World) {
        std::vector<MissionAct> s_Unsent;
        m_World->TakeActs(s_Unsent);
        s_Open.insert(s_Open.end(), s_Unsent.begin(), s_Unsent.end());
    }
    for (const auto& s_Act : s_Open)
        if (p_Tell)
            ResolveAct(s_Act, ActVerdict::Ended);
    m_HeldActs.clear();
    m_SaidWaiting = false;
    if (m_WorldTold && m_World)
        m_World->MissionSyncTakes({}, false);
    m_WorldTold = false;
    m_Acts = false;
    m_WaitingActs.clear();
    m_ActsAsked = m_ActsAccepted = m_ActsAlreadySo = m_ActsRefused = 0;
    m_Running = false;
    m_Active = false;
    m_Full = false;
    m_SwitchesDiffer = false;
    m_Status.clear();
    m_LeftOut.clear();
    m_Share = Share::All;
    m_Guest.reset();
    m_Prev.clear();
    m_Primed = false;
    m_Applied = 0;
    m_Refused = 0;
    m_Offered = m_Taken = 0;
    m_Contested = 0;
    m_GuestApplied = 0;
    m_HaveCatalogue = false;
    m_Bricks.clear();
    m_Entries.clear();
    m_Values.clear();
    m_Index.clear();
    m_BrickSynced.clear();
    m_DigestSent = false;
    m_HaveTheirs = false;
    m_TheirFlags = 0;
    m_TheirBricks.clear();
    m_TheirNextPart = 0;
    m_HaveRead = false;
    m_Stream.reset();
    m_HostValues.clear();
    m_DifferentSince.clear();
    m_Named.clear();
    m_NamedLines = 0;
    m_Unmatched.clear();
    m_ValuesReceived = 0;
    m_SnapshotDone = false;
}

bool MissionSync::LoadCatalogue() {
    if (m_HaveCatalogue)
        return true;
    if (!m_World || !m_World->MissionCatalogue(m_Bricks, m_Entries))
        return false;
    m_Index.clear();
    m_Index.reserve(m_Entries.size());
    for (size_t i = 0; i < m_Entries.size(); ++i)
        m_Index.emplace(m_Entries[i].key, i);
    m_Values.assign(m_Entries.size(), state::Value {});
    m_HostValues.assign(m_Entries.size(), std::nullopt);
    m_DifferentSince.assign(m_Entries.size(), -1.0);
    m_Named.assign(m_Entries.size(), false);
    m_BrickSynced.assign(m_Bricks.size(), false);
    m_HaveCatalogue = true;
    if (m_Active)
        ComputeSynced();
    return true;
}

namespace {
void List(std::string& p_Out, const char* p_What, const std::vector<uint64_t>& p_Bricks) {
    constexpr size_t c_Most = 12;
    for (size_t i = 0; i < std::min(p_Bricks.size(), c_Most); ++i) {
        char s_Id[24];
        std::snprintf(s_Id, sizeof(s_Id), " %016llx", static_cast<unsigned long long>(p_Bricks[i]));
        p_Out += (i ? "," : (p_Out.empty() ? std::string() : std::string("; ")) + p_What + ":") + s_Id;
    }
    if (p_Bricks.size() > c_Most)
        p_Out += " and " + std::to_string(p_Bricks.size() - c_Most) + " more";
}
}

// Only bricks both games name the same way are synced; a listener takes every brick it can name.
void MissionSync::ComputeSynced() {
    const auto s_Found = catalogue::Compare(m_Bricks, m_TheirBricks);
    const bool s_Every = m_Host && (m_TheirFlags & CatalogueFlag_Listener);
    for (size_t b = 0; b < m_Bricks.size(); ++b)
        m_BrickSynced[b] = s_Every ? !std::binary_search(s_Found.twice.begin(), s_Found.twice.end(), m_Bricks[b].brick)
            : std::binary_search(s_Found.synced.begin(), s_Found.synced.end(), m_Bricks[b].brick);
    std::string s_Left;
    if (!s_Every) {
        List(s_Left, "different here", s_Found.differing);
        List(s_Left, "only here", s_Found.onlyMine);
        List(s_Left, "only in the partner's game", s_Found.onlyTheirs);
    }
    List(s_Left, "the same id twice", s_Found.twice);
    if (!s_Left.empty())
        Log(LogLevel::Warn, "bricks left out of the sync: " + s_Left);
    m_LeftOut.clear();
    m_Share = Share::All;
    const size_t s_Parts = s_Found.synced.size() + s_Found.differing.size() + s_Found.onlyMine.size() + s_Found.onlyTheirs.size() + s_Found.twice.size();
    if (!s_Every && s_Parts != s_Found.synced.size()) {
        // One of them can hold most of the mission's story, so how many values it is says more.
        size_t s_Values = 0;
        for (size_t i = 0; i < m_Entries.size(); ++i)
            s_Values += !Synced(i);
        // A part only the partner has is missing here too, unless there is nothing in it.
        const bool s_TheirsMissing = std::any_of(m_TheirBricks.begin(), m_TheirBricks.end(), [&](const catalogue::BrickDigest& b) {
            return b.digest != catalogue::Digest({}) && std::binary_search(s_Found.onlyTheirs.begin(), s_Found.onlyTheirs.end(), b.brick);
        });
        m_Share = s_Found.synced.empty() || (s_Values && s_Values == m_Entries.size()) ? Share::None : s_Values || s_TheirsMissing ? Share::Some : Share::All;
        m_LeftOut = std::to_string(s_Parts - s_Found.synced.size()) + " of the mission's " + std::to_string(s_Parts) + " parts left out (" + std::to_string(s_Values) +
            " of this game's " + std::to_string(m_Entries.size()) + " values): they are not the same in both games";
        Log(LogLevel::Warn, m_LeftOut);
    }
    // Said here rather than in Agree, so that both are one line.
    if (m_Full && (m_SwitchesDiffer || m_Share != Share::All))
        Tell();
    TellWorld();
}

// What this game's other sharing leaves to mission sync from now on.
void MissionSync::TellWorld() {
    if (!m_World || !m_Full || !m_HaveCatalogue)
        return;
    std::vector<bool> s_Entries(m_Entries.size());
    for (size_t i = 0; i < m_Entries.size(); ++i)
        s_Entries[i] = Synced(i);
    m_World->MissionSyncTakes(s_Entries, m_Acts);
    m_WorldTold = true;
}

void MissionSync::SendDigest(const Send& p_Send) {
    // The host answers: whether there is anything to do depends on what the guest has switched on.
    if (m_DigestSent || (m_Host && !m_HaveTheirs))
        return;
    const bool s_WithBricks = m_Host ? m_Active : !m_Config.listener && (m_Config.shadow || m_Config.full);
    if (s_WithBricks && !LoadCatalogue())
        return;

    const uint8_t s_Flags = (m_Config.shadow ? CatalogueFlag_Shadow : 0) | (m_Config.listener ? CatalogueFlag_Listener : 0) |
        (m_Config.full ? CatalogueFlag_Full : 0) | (m_Config.acts ? CatalogueFlag_Acts : 0);
    const std::vector<catalogue::BrickDigest> s_None;
    const auto& s_Bricks = s_WithBricks ? m_Bricks : s_None;
    const size_t s_Parts = std::max<size_t>(1, (s_Bricks.size() + kMaxDigestsPerMsg - 1) / kMaxDigestsPerMsg);
    for (size_t p = 0; p < s_Parts; ++p) {
        MsgCatalogueDigest s_Msg { m_Epoch, m_Run, s_Flags, static_cast<uint8_t>(p), static_cast<uint8_t>(s_Parts), {} };
        const size_t s_From = p * kMaxDigestsPerMsg;
        const size_t s_To = std::min(s_Bricks.size(), s_From + kMaxDigestsPerMsg);
        s_Msg.bricks.assign(s_Bricks.begin() + static_cast<std::ptrdiff_t>(s_From), s_Bricks.begin() + static_cast<std::ptrdiff_t>(s_To));
        p_Send(MsgType::CatalogueDigest, Encode(s_Msg));
    }
    m_DigestSent = true;
    if (s_WithBricks)
        Log(LogLevel::Info, "catalogue sent: " + std::to_string(s_Bricks.size()) + " bricks, " + std::to_string(m_Entries.size()) + " state holders");
}

void MissionSync::OnDigest(const MsgCatalogueDigest& p_Msg, double p_Now) {
    if (!m_Running || p_Msg.epoch != m_Epoch) {
        if (m_Early.size() < 16)
            m_Early.push_back(p_Msg);
        return;
    }
    // Guest: an answer to a run it has left. The answer to this one is still to come.
    if (!m_Host && p_Msg.run != m_Run)
        return;
    // The parts of a digest come in order, and the first starts it over.
    if (p_Msg.part != 0 && p_Msg.part != m_TheirNextPart)
        return;
    // Host: the guest left and came back before this game noticed. Its numbers start over and what
    // it had asked is gone, so the host's side starts over with it.
    if (m_Host && m_HaveTheirs)
        Start(true, m_Epoch, p_Now);
    if (p_Msg.part == 0) {
        m_TheirFlags = p_Msg.flags;
        m_TheirBricks.clear();
    }
    m_TheirNextPart = static_cast<uint8_t>(p_Msg.part + 1);
    m_TheirBricks.insert(m_TheirBricks.end(), p_Msg.bricks.begin(), p_Msg.bricks.end());
    if (p_Msg.part + 1 < p_Msg.parts)
        return;
    m_TheirNextPart = 0; // complete
    if (m_Host)
        m_Run = p_Msg.run;
    m_HaveTheirs = true;
    Agree();
}

// Both games' switches are known: what this run does, and what the players should know about it.
void MissionSync::Agree() {
    const auto Theirs = [this](CatalogueFlags p_Flag) { return (m_TheirFlags & p_Flag) != 0; };
    const auto Only = [](bool p_Mine, const char* p_Switch) {
        return std::string("only your ") + (p_Mine ? "game" : "partner's game") + " has it switched on ([sync] " + p_Switch + " in HitmanCoop.ini)";
    };
    m_Full = m_Config.full && Theirs(CatalogueFlag_Full);
    m_Acts = m_Full && m_Config.acts && Theirs(CatalogueFlag_Acts);
    const bool s_Compare = m_Host ? Theirs(CatalogueFlag_Shadow) : m_Config.shadow;
    m_Active = m_Full || s_Compare;

    if (m_Full) {
        m_SwitchesDiffer = m_Config.acts != Theirs(CatalogueFlag_Acts);
        m_Status = m_SwitchesDiffer ? "on, but not for actions: " + Only(m_Config.acts, "acts") : "on";
    }
    else if (m_Config.full != Theirs(CatalogueFlag_Full)) {
        m_SwitchesDiffer = true;
        m_Status = "off: " + Only(m_Config.full, "full");
    }
    else if (m_Config.acts || Theirs(CatalogueFlag_Acts)) {
        m_SwitchesDiffer = true;
        m_Status = std::string("off") + (s_Compare ? ", values are compared" : "") + ": actions need the mission's values too ([sync] full in both games' HitmanCoop.ini)";
    }
    else if (s_Compare) {
        m_Status = "off, values are compared";
    }
    else if (m_Config.shadow) {
        m_SwitchesDiffer = true;
        m_Status = "off, values are not compared: your partner's game has that switched off";
    }
    if (!m_Status.empty())
        Log(LogLevel::Info, "mission sync is " + m_Status);
    if (m_SwitchesDiffer && !m_Full) // on, it is said with what the comparison of the missions finds
        Tell();

    if (m_Host && m_Active)
        m_Stream = std::make_unique<state::StateHost>();
    if (!m_Host && m_Full)
        m_Guest = std::make_unique<state::StateGuest>();
    if (m_Active && m_HaveCatalogue)
        ComputeSynced();
}

// Shows the player what this run does. Once: the same line is not repeated at every mission. The test bot has
// every switch on and no mission of its own, which is no news to anyone.
void MissionSync::Tell() {
    const std::string s_Line = "Mission sync is " + Status() + ".";
    if (s_Line == m_Told || (m_TheirFlags & CatalogueFlag_Listener))
        return;
    m_Told = s_Line;
    if (m_Notify)
        m_Notify(s_Line, Tone::Trouble);
}

std::string MissionSync::Status() const {
    // What the switches allow is not what happens where the two games' missions differ.
    std::string s_Status = m_Status;
    if (m_Full && m_Share == Share::None)
        s_Status = m_Acts ? "on for actions only" : "off";
    else if (m_Full && m_Share == Share::Some)
        s_Status = "partly " + m_Status;
    return s_Status + (m_LeftOut.empty() ? "" : ", " + m_LeftOut) +
        (m_Contested ? ", " + std::to_string(m_Contested) + " values still differ (the games disagree)" : "");
}

void MissionSync::Compare(size_t i, double p_Now) {
    if (!m_HostValues[i] || m_Values[i] == *m_HostValues[i])
        m_DifferentSince[i] = -1.0;
    // This game's own change, which the host is yet to come to or to take: no disagreement so far.
    else if (m_DifferentSince[i] < 0.0 || (m_Guest && m_Guest->Open(m_Entries[i].key)))
        m_DifferentSince[i] = p_Now;
    if (Lasting(i, p_Now) ? !m_Named[i] : m_Named[i] && m_DifferentSince[i] < 0.0)
        Name(i, p_Now);
}

// A paired run is read from its log files: which value, both games' answers, and when it was over.
void MissionSync::Name(size_t i, double p_Now) {
    constexpr int c_MaxNamed = 1000;
    char s_Line[200];
    if (m_Named[i]) {
        std::snprintf(s_Line, sizeof(s_Line), "equal again: %016llx, %s", static_cast<unsigned long long>(m_Entries[i].key), Text(m_Values[i]).c_str());
    }
    else {
        if (m_NamedLines > c_MaxNamed)
            return;
        if (++m_NamedLines > c_MaxNamed) {
            Log(LogLevel::Info, "no more values are named in this run");
            return;
        }
        std::snprintf(s_Line, sizeof(s_Line), "differs: %016llx here %s, host %s (for %.1f s)", static_cast<unsigned long long>(m_Entries[i].key),
            Text(m_Values[i]).c_str(), Text(m_HostValues[i]).c_str(), p_Now - m_DifferentSince[i]);
    }
    m_Named[i] = !m_Named[i];
    Log(LogLevel::Info, s_Line);
}

// Guest: what changes here from now on may come from anything this game has sent.
void MissionSync::NoteSent() {
    if (!m_Guest)
        return;
    const GuestChanges s_Changes = m_GuestChanges();
    m_Guest->Sent(s_Changes.count, s_Changes.untold);
}

void MissionSync::ReadValues(double p_Now, bool p_OfApplied) {
    NoteSent();
    if (!LoadCatalogue())
        return;
    if (!m_World->ReadMissionValues(m_Values) || m_Values.size() != m_Entries.size()) {
        // The scene changed under us: the catalogue is gone until the next sync run.
        m_HaveCatalogue = false;
        return;
    }
    m_HaveRead = true;
    if (m_Host) {
        for (size_t i = 0; i < m_Entries.size(); ++i)
            if (Synced(i))
                m_Stream->Changed(m_Entries[i].key, m_Values[i]);
        m_Stream->GuestApplied(m_GuestApplied);
        return;
    }
    if (m_Guest) {
        // This game's own changes to what it holds (a scene, a timer, its wiring): the state stream's
        // predictions, until the host comes to them, takes them or puts its own value back.
        if (m_Prev.size() != m_Values.size())
            m_Prev.assign(m_Values.size(), state::Value {});
        for (size_t i = 0; i < m_Entries.size(); ++i) {
            if (!Synced(i) || (m_Primed && m_Values[i] == m_Prev[i]))
                continue;
            if (!m_Primed && m_Entries[i].steps)
                m_Guest->Steps(m_Entries[i].key);
            p_OfApplied ? m_Guest->Applied(m_Entries[i].key, m_Values[i]) : m_Guest->Local(m_Entries[i].key, m_Values[i]);
        }
        m_Prev = m_Values;
        m_Primed = true;
    }
    for (size_t i = 0; i < m_Entries.size(); ++i)
        if (Synced(i))
            Compare(i, p_Now);
}

void MissionSync::HostSend(const Send& p_Send, size_t p_PendingReliable, double p_Now) {
    if (!m_Stream || !m_HaveRead)
        return;
    // The snapshot is paced by the connection, so it does not crowd out everything else.
    const size_t s_Room = p_PendingReliable < m_Config.maxPendingReliable ? m_Config.maxPendingReliable - p_PendingReliable : 0;
    auto s_Out = m_Stream->Tick(p_Now, std::min<size_t>(s_Room, m_Config.snapshotPerTick));
    for (auto& s_Msg : s_Out.states) {
        p_Send(MsgType::MissionState, Encode(MsgMissionState { m_Epoch, static_cast<uint8_t>(s_Msg.snapshot), static_cast<uint32_t>(s_Msg.guestApplied),
            std::move(s_Msg.values) }));
        if (s_Msg.snapshot == state::StateMsg::Snapshot::Last) {
            m_SnapshotDone = true;
            Log(LogLevel::Info, "snapshot sent, " + std::to_string(m_Stream->Sent()) + " values");
        }
    }
    if (m_Full && s_Out.checkpoint)
        p_Send(MsgType::MissionCheckpoint, Encode(MsgMissionCheckpoint { m_Epoch, static_cast<uint32_t>(s_Out.checkpoint->guestApplied) }));
}

void MissionSync::ApplyPending(double p_Now) {
    bool s_Signalled = false;
    for (const auto& [s_Key, s_Value] : m_Guest->TakeApplies()) {
        const auto s_It = m_Index.find(s_Key);
        if (s_It == m_Index.end())
            continue;
        state::Value s_Back;
        const auto s_Outcome = m_World ? m_World->ApplyMissionValue(s_It->second, s_Value, s_Back) : ApplyOutcome::Gone;
        // The stream took it for done: what this game holds is said for every outcome, or a key it
        // did not take would be reported equal and never repaired.
        if (s_Outcome == ApplyOutcome::Gone)
            s_Back = m_Values[s_It->second];
        m_Applied += s_Outcome == ApplyOutcome::Applied;
        m_Refused += s_Outcome == ApplyOutcome::Refused || s_Outcome == ApplyOutcome::Gone;
        s_Signalled |= s_Outcome == ApplyOutcome::Applied;
        m_Values[s_It->second] = s_Back;
        if (s_It->second < m_Prev.size())
            m_Prev[s_It->second] = s_Back;
        m_Guest->Applied(s_Key, s_Back); // read back
    }
    // What the applied values' own wiring changed.
    if (s_Signalled)
        ReadValues(p_Now, true);
}

void MissionSync::OnCheckpoint(const MsgMissionCheckpoint& p_Msg, double p_Now) {
    if (!m_Running || m_Host || !m_Guest || p_Msg.epoch != m_Epoch)
        return;
    ReadValues(p_Now); // what changed here since the last read is this game's own change
    m_Guest->OnCheckpoint({ p_Msg.guestApplied });
    m_Contested = m_Guest->ContestedCount();
    ApplyPending(p_Now);
}

// Host: the guest's messages count as applied up to the first act still waiting, and not while
// anything they asked for is still being carried out: the values here do not show it yet.
void MissionSync::AcknowledgeGuest() {
    if (m_World && m_World->CarryingOut())
        return;
    const uint32_t s_Done = m_GuestChanges().carriedOut;
    m_GuestApplied = std::max(m_GuestApplied, m_WaitingActs.empty() ? s_Done : std::min(s_Done, m_WaitingActs.front().change - 1));
}

void MissionSync::OnRequest(const MsgMissionRequest& p_Msg, double p_Now) {
    if (!m_Running || !m_Host || !m_Acts || p_Msg.epoch != m_Epoch)
        return;
    // A guest has no more than that without an answer. One that asks for more gets none.
    if (m_WaitingActs.size() >= m_Config.maxHeldActs)
        return;
    m_WaitingActs.push_back({ p_Msg.id, { p_Msg.key, p_Msg.pin, p_Msg.kind, p_Msg.bits }, p_Now, m_GuestChanges().count });
}

namespace {
std::pair<ActVerdict, const char*> Answer(ActResult p_Result) {
    switch (p_Result) {
    case ActResult::Done: return { ActVerdict::Done, "done" };
    case ActResult::AlreadySo: return { ActVerdict::AlreadySo, "nothing to do, it is so already" };
    case ActResult::Later: return { ActVerdict::Busy, "refused, this game could not get to it" };
    default: return { ActVerdict::Impossible, "refused, not possible here (any more)" };
    }
}
}

void MissionSync::Count(ActVerdict p_Verdict) {
    ++(p_Verdict == ActVerdict::Done ? m_ActsAccepted : p_Verdict == ActVerdict::AlreadySo ? m_ActsAlreadySo : m_ActsRefused);
}

// Host: the guest's acts in the order they were done. One that cannot run yet holds back those after it.
void MissionSync::AnswerActs(const Send& p_Send, double p_Now) {
    bool s_Ran = false;
    while (!m_WaitingActs.empty()) {
        const WaitingAct s_Waiting = m_WaitingActs.front();
        const ActResult s_Result = m_World ? m_World->PerformAct(s_Waiting.act) : ActResult::Impossible;
        if (s_Result == ActResult::Later && p_Now - s_Waiting.since < m_Config.actPatience)
            break;
        m_WaitingActs.pop_front();
        ++m_ActsAsked;
        s_Ran |= s_Result == ActResult::Done;
        const auto [s_Verdict, s_What] = Answer(s_Result);
        Count(s_Verdict);
        char s_Line[160];
        std::snprintf(s_Line, sizeof(s_Line), "act %u, %016llx pin %08x: %s after %.1f s", s_Waiting.id, static_cast<unsigned long long>(s_Waiting.act.key), s_Waiting.act.pin,
            s_What, p_Now - s_Waiting.since);
        Log(LogLevel::Info, s_Line);
        p_Send(MsgType::MissionAnswer, Encode(MsgMissionAnswer { m_Epoch, s_Waiting.id, static_cast<uint8_t>(s_Verdict) }));
    }
    AcknowledgeGuest();
    // What the acts changed goes out with the acknowledgement of them, not at some read after it.
    if (s_Ran)
        ReadValues(p_Now);
}

void MissionSync::ResolveAct(const MissionAct& p_Act, ActVerdict p_Verdict) {
    Count(p_Verdict);
    if (m_World)
        m_World->ResolveAct(p_Act, p_Verdict);
}

// Guest: what its player did since the last tick, held in this game until answered.
void MissionSync::SendActs(const Send& p_Send, double p_Now) {
    if (!m_World)
        return;
    std::vector<MissionAct> s_Acts;
    m_World->TakeActs(s_Acts);
    for (const auto& s_Act : s_Acts) {
        ++m_ActsAsked;
        if (m_HeldActs.size() >= m_Config.maxHeldActs) {
            ResolveAct(s_Act, ActVerdict::TooMany);
            continue;
        }
        m_HeldActs[++m_LastAct] = { s_Act, p_Now };
        p_Send(MsgType::MissionRequest, Encode(MsgMissionRequest { m_Epoch, m_LastAct, s_Act.key, s_Act.pin, s_Act.kind, s_Act.bits }));
    }
    // What the player did shows nothing until then.
    if (!m_SaidWaiting && !m_HeldActs.empty() && p_Now - m_HeldActs.begin()->second.since >= m_Config.sayWaitingAfter) {
        m_SaidWaiting = true;
        if (m_Notify)
            m_Notify("Waiting for your partner's game...", Tone::Info);
    }
}

// Guest: what only its own game changed, for the host to take.
void MissionSync::SendOffers(const Send& p_Send) {
    auto s_Offers = m_Guest->TakeOffers();
    for (size_t i = 0; i < s_Offers.size(); i += kMaxOffersPerMsg) {
        const auto s_From = s_Offers.begin() + static_cast<std::ptrdiff_t>(i);
        p_Send(MsgType::MissionOffer, Encode(MsgMissionOffer { m_Epoch, { s_From, s_From + static_cast<std::ptrdiff_t>(std::min(s_Offers.size() - i, kMaxOffersPerMsg)) } }));
    }
    m_Offered += s_Offers.size();
}

// Host: takes what the guest's game changed, unless this game's own value is no longer the one the guest
// changed it from. Each is read anew: the wiring of the one before may have set it, or counted it up.
void MissionSync::OnOffer(const MsgMissionOffer& p_Msg, double p_Now) {
    if (!m_Running || !m_Host || !m_Full || p_Msg.epoch != m_Epoch)
        return;
    ReadValues(p_Now);
    for (const auto& o : p_Msg.offers) {
        ++m_Offered;
        const auto s_It = m_HaveCatalogue ? m_Index.find(o.key) : m_Index.end();
        const char* s_What = "not taken, this game has no such value";
        state::Value s_Here;
        if (s_It != m_Index.end() && Synced(s_It->second)) {
            s_Here = m_Values[s_It->second];
            if (s_Here == o.value) {
                s_What = "so already";
            }
            else if (m_Entries[s_It->second].steps) {
                s_What = "not taken, each game steps it by itself";
            }
            else if (s_Here != o.base) {
                s_What = "not taken, this game's has changed since";
            }
            else if (m_World->ApplyMissionValue(s_It->second, o.value, s_Here) == ApplyOutcome::Applied) {
                s_What = "taken";
                ++m_Taken;
                ReadValues(p_Now);
            }
            else {
                s_What = "not taken, this game does not accept it";
            }
        }
        char s_Line[200];
        std::snprintf(s_Line, sizeof(s_Line), "the partner's %016llx went from %lld to %lld: %s (%lld here now)", static_cast<unsigned long long>(o.key),
            static_cast<long long>(o.base.i), static_cast<long long>(o.value.i), s_What, static_cast<long long>(s_Here.i));
        Log(LogLevel::Info, s_Line);
    }
}

void MissionSync::OnAnswer(const MsgMissionAnswer& p_Msg, double p_Now) {
    if (!m_Running || m_Host || p_Msg.epoch != m_Epoch)
        return;
    const auto s_It = m_HeldActs.find(p_Msg.id);
    if (s_It == m_HeldActs.end())
        return; // asked in a run it has left
    const MissionAct s_Act = s_It->second.act;
    m_HeldActs.erase(s_It);
    if (m_HeldActs.empty())
        m_SaidWaiting = false;
    const auto s_Verdict = static_cast<ActVerdict>(p_Msg.verdict);
    ResolveAct(s_Act, s_Verdict);
    if (s_Verdict == ActVerdict::Done)
        ReadValues(p_Now); // what its output changed here
}

void MissionSync::Tick(double p_Now, size_t p_PendingReliable, const Send& p_Send) {
    if (!m_Running)
        return;
    SendDigest(p_Send);
    if (m_Acts)
        m_Host ? AnswerActs(p_Send, p_Now) : SendActs(p_Send, p_Now);
    if (m_Guest)
        SendOffers(p_Send);
    if (m_Host && m_Full)
        AcknowledgeGuest();
    if (m_Active && p_Now >= m_NextRead) {
        m_NextRead = p_Now + m_Config.readInterval;
        ReadValues(p_Now);
    }
    if (m_Host)
        HostSend(p_Send, p_PendingReliable, p_Now);
    if (!m_Host && m_Active && p_Now >= m_NextReport) {
        m_NextReport = p_Now + m_Config.reportInterval;
        Report(p_Now);
    }
}

void MissionSync::OnState(const MsgMissionState& p_Msg, double p_Now) {
    if (!m_Running || m_Host || !m_Active || p_Msg.epoch != m_Epoch)
        return;
    m_ValuesReceived += p_Msg.values.size();
    // What this game holds first: a host value equal to it is then left alone, not applied again
    // (applying fires the key's wiring), and a change since the last read is known as this game's own.
    if (m_Guest)
        ReadValues(p_Now);
    state::StateMsg s_Known { {}, p_Msg.guestApplied, static_cast<state::StateMsg::Snapshot>(p_Msg.snapshot) };
    for (const auto& [s_Key, s_Value] : p_Msg.values) {
        const auto s_It = m_HaveCatalogue ? m_Index.find(s_Key) : m_Index.end();
        if (s_It == m_Index.end() || !Synced(s_It->second)) {
            m_Unmatched[s_Key] = s_Value;
            continue;
        }
        m_HostValues[s_It->second] = s_Value;
        s_Known.values.emplace_back(s_Key, s_Value);
        if (!m_Guest && m_HaveRead)
            Compare(s_It->second, p_Now);
    }
    if (m_Guest) {
        m_Guest->OnState(s_Known);
        ApplyPending(p_Now);
    }
    if (s_Known.snapshot == state::StateMsg::Snapshot::Last)
        m_SnapshotDone = true;
}

MissionSync::Summary MissionSync::Summarize(double p_Now) const {
    Summary s;
    s.bricksMine = m_Bricks.size();
    s.bricksTheirs = m_TheirBricks.size();
    s.bricksSynced = static_cast<size_t>(std::count(m_BrickSynced.begin(), m_BrickSynced.end(), true));
    s.valuesSent = m_Stream ? m_Stream->Sent() : 0;
    s.valuesReceived = m_ValuesReceived;
    s.snapshotDone = m_SnapshotDone;
    s.keysReceived = m_Unmatched.size();
    s.full = m_Full;
    s.offered = m_Offered;
    s.taken = m_Taken;
    s.actsAsked = m_ActsAsked;
    s.actsAccepted = m_ActsAccepted;
    s.actsAlreadySo = m_ActsAlreadySo;
    s.actsRefused = m_ActsRefused;
    if (m_Guest) {
        s.applied = m_Applied;
        s.refused = m_Refused;
        s.repairs = m_Guest->Repairs();
        s.contested = m_Contested;
        for (size_t i = 0; i < m_Entries.size(); ++i) {
            if (!Synced(i))
                continue;
            ++s.keys;
            switch (m_Guest->Report(m_Entries[i].key)) {
            case state::StateGuest::Compare::Equal: ++s.equal; ++s.keysReceived; break;
            case state::StateGuest::Compare::Different: ++(Lasting(i, p_Now) ? s.different : s.settling); ++s.keysReceived; break;
            default: ++s.notReceived; break;
            }
        }
        return s;
    }
    for (size_t i = 0; i < m_Entries.size(); ++i) {
        if (!Synced(i))
            continue;
        ++s.keys;
        if (m_Host)
            continue;
        if (!m_HostValues[i]) {
            ++s.notReceived;
            continue;
        }
        ++s.keysReceived;
        if (m_DifferentSince[i] < 0.0)
            ++s.equal;
        else
            ++(Lasting(i, p_Now) ? s.different : s.settling);
    }
    return s;
}

// The keys repaired most: what the two games' own logic disagrees on.
std::string MissionSync::MostRepaired() const {
    std::vector<std::pair<int, uint64_t>> s_Keys;
    for (const auto& e : m_Entries)
        if (const int n = m_Guest->Repairs(e.key); n > 1)
            s_Keys.emplace_back(n, e.key);
    std::sort(s_Keys.rbegin(), s_Keys.rend());
    std::string s_Out;
    for (size_t i = 0; i < std::min<size_t>(s_Keys.size(), 4); ++i) {
        char s_Text[48];
        std::snprintf(s_Text, sizeof(s_Text), "%s%016llx x%d", i ? ", " : "; most repaired: ", static_cast<unsigned long long>(s_Keys[i].second), s_Keys[i].first);
        s_Out += s_Text;
    }
    return s_Out;
}

void MissionSync::Report(double p_Now) {
    const Summary s = Summarize(p_Now);
    char s_Line[600];
    if (s.full) {
        std::snprintf(s_Line, sizeof(s_Line),
            "mission sync: %zu keys in %zu of %zu bricks: %zu equal, %zu different, %zu changing, %zu not received; %llu applied, %llu refused, %llu repaired, %zu contested, %llu offered; acts %llu asked, %llu accepted, %llu so already, %llu refused%s",
            s.keys, s.bricksSynced, s.bricksMine, s.equal, s.different, s.settling, s.notReceived, static_cast<unsigned long long>(s.applied),
            static_cast<unsigned long long>(s.refused), static_cast<unsigned long long>(s.repairs), s.contested, static_cast<unsigned long long>(s.offered), static_cast<unsigned long long>(s.actsAsked),
            static_cast<unsigned long long>(s.actsAccepted), static_cast<unsigned long long>(s.actsAlreadySo), static_cast<unsigned long long>(s.actsRefused), MostRepaired().c_str());
        Log(LogLevel::Info, s_Line);
        return;
    }
    std::snprintf(s_Line, sizeof(s_Line),
        "values compared: %zu keys in %zu of %zu bricks (%zu theirs): %zu equal, %zu different, %zu changing, %zu not received; %llu values received for %llu keys%s",
        s.keys, s.bricksSynced, s.bricksMine, s.bricksTheirs, s.equal, s.different, s.settling, s.notReceived,
        static_cast<unsigned long long>(s.valuesReceived), static_cast<unsigned long long>(s.keysReceived),
        s.snapshotDone ? "" : ", snapshot still arriving");
    Log(LogLevel::Info, s_Line);
}

std::string MissionSync::Dump(double p_Now) const {
    std::string s_Out = "key brick kind here host differs_for_s repaired contested\n";
    char s_Line[200];
    for (size_t i = 0; i < m_Entries.size(); ++i) {
        if (!Synced(i))
            continue;
        const double s_For = m_DifferentSince[i] < 0.0 ? 0.0 : p_Now - m_DifferentSince[i];
        std::snprintf(s_Line, sizeof(s_Line), "%016llx %016llx %s %s %s %.1f %d %d\n", static_cast<unsigned long long>(m_Entries[i].key),
            static_cast<unsigned long long>(m_Bricks[m_Entries[i].brick].brick), KindName(m_Entries[i].kind), Text(m_Values[i]).c_str(),
            Text(m_HostValues[i]).c_str(), s_For, m_Guest ? m_Guest->Repairs(m_Entries[i].key) : 0,
            m_Guest && m_Guest->Contested(m_Entries[i].key) ? 1 : 0);
        s_Out += s_Line;
    }
    for (const auto& [s_Key, s_Value] : m_Unmatched) {
        std::snprintf(s_Line, sizeof(s_Line), "%016llx - %s - %s 0 0 0\n", static_cast<unsigned long long>(s_Key), KindName(s_Value.kind), Text(s_Value).c_str());
        s_Out += s_Line;
    }
    return s_Out;
}

} // namespace coop
