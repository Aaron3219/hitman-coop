#include "coop/SceneTable.h"

#include <algorithm>

namespace coop::scene {

namespace {
bool Shares(const std::vector<uint64_t>& p_A, const std::vector<uint64_t>& p_B) {
    for (const uint64_t a : p_A)
        if (std::find(p_B.begin(), p_B.end(), a) != p_B.end())
            return true;
    return false;
}

bool Has(const std::vector<uint64_t>& p_List, uint64_t p_Value) {
    return std::find(p_List.begin(), p_List.end(), p_Value) != p_List.end();
}
}

void Table::Add(const Info& p_Info) {
    auto [s_It, s_New] = m_Entries.try_emplace(p_Info.key);
    s_It->second.info = p_Info;
    if (s_New)
        m_Order.push_back(p_Info.key);
}

void Table::Clear() {
    m_Entries.clear();
    m_Order.clear();
    m_Contact.clear();
    m_Pending.clear();
}

// --- Asks -----------------------------------------------------------------------------------------

void Table::SetLevel(Entry& p_Entry, bool p_HostAsk, bool p_GuestAsk) {
    Record& r = p_Entry.record;
    const bool s_Was = r.Level();
    const bool s_Changed = r.hostAsk != p_HostAsk || r.guestAsk != p_GuestAsk;
    r.hostAsk = p_HostAsk;
    r.guestAsk = p_GuestAsk;
    const bool s_Now = r.Level();

    // A scene runs once per rise of `H or G`; whenever it is false a pending edge is dropped.
    if (!s_Was && s_Now) {
        ++r.rises;
        if (!r.endedForGood)
            r.edgePending = true;
    }
    if (!s_Now)
        r.edgePending = false;
    if (s_Changed)
        Wake(p_Entry);
}

void Table::HostAsk(uint64_t p_Key, bool p_Asks, Peer p_Origin, double p_Now) {
    const auto s_It = m_Entries.find(p_Key);
    if (s_It == m_Entries.end())
        return;
    Record& r = s_It->second.record;
    if (p_Asks && !r.hostAsk) {
        r.hostRiseOrigin = p_Origin;
        r.hostRiseAt = p_Now;
    }
    SetLevel(s_It->second, p_Asks, r.guestAsk);
}

void Table::GuestAsk(uint64_t p_Key, bool p_Asks, bool p_ValuesMatch) {
    const auto s_It = m_Entries.find(p_Key);
    if (s_It == m_Entries.end())
        return;
    Record& r = s_It->second.record;
    r.guestAsking = p_Asks && m_GuestPresent;

    // Counted the first time its values match the host's; after that only a withdraw ends it.
    bool s_G = false;
    if (r.guestAsking)
        s_G = r.guestAsk || p_ValuesMatch;
    if (s_G && !r.guestAsk)
        r.guestRiseTick = m_Tick + 1;
    SetLevel(s_It->second, r.hostAsk, s_G);
}

// --- The guest's presence -------------------------------------------------------------------------

void Table::GuestLost(double /*p_Now*/) {
    m_GuestPresent = false;
    for (const uint64_t s_Key : m_Order) {
        Entry& e = m_Entries.at(s_Key);
        Record& r = e.record;
        if (r.Busy() && r.runner == Peer::Guest) {
            m_Pending.push_back({ Action::Kind::End, s_Key, Peer::Guest, r.revision });
            EndRun(e, r.started);
        }
    }
}

void Table::GuestBack() {
    m_GuestPresent = true;
}

void Table::GuestGone() {
    m_GuestPresent = false;
    for (const uint64_t s_Key : m_Order) {
        Entry& e = m_Entries.at(s_Key);
        e.record.guestAsking = false;
        SetLevel(e, e.record.hostAsk, false);
    }
}

// --- What the runner reports ----------------------------------------------------------------------

void Table::CopyStarted(uint64_t p_Key, Peer p_From, uint32_t p_Revision) {
    const auto s_It = m_Entries.find(p_Key);
    if (s_It == m_Entries.end())
        return;
    Record& r = s_It->second.record;
    if (r.state != State::Granted || r.runner != p_From || r.revision != p_Revision)
        return;
    r.state = State::Running;
    r.started = true;
    r.edgePending = false; // the edge is used by a run that started
    r.lapses = 0;
    r.lapseWaiting = false;
}

void Table::CopyNotStarted(uint64_t p_Key, Peer p_From, uint32_t p_Revision, double p_Now) {
    const auto s_It = m_Entries.find(p_Key);
    if (s_It == m_Entries.end())
        return;
    Entry& e = s_It->second;
    Record& r = e.record;
    if (!r.Busy() || r.runner != p_From || r.revision != p_Revision)
        return;
    if (r.state != State::Granted) {
        // Running (an adopted escape whose copy is gone) or Ending: the runner has no copy, so
        // the record ends here, as an interrupted run.
        EndRun(e, true);
        return;
    }
    m_Pending.push_back({ Action::Kind::End, p_Key, p_From, r.revision });
    r.state = State::Idle;
    r.started = false;
    // The edge stays pending, but waits for a change that could let the copy start.
    r.edgePending = r.edgePending && r.Level() && !r.endedForGood;
    r.lapseWaiting = true;
    r.lapseUntil = p_Now + m_Timings.lapseRetry;
    ++r.lapses;
}

void Table::EndRun(Entry& p_Entry, bool p_Interrupted) {
    Record& r = p_Entry.record;
    r.state = State::Idle;
    r.interrupted = p_Interrupted;
    r.started = false;
    // A run that did not end by itself does not count: its edge is pending again.
    r.edgePending = r.Level() && !r.endedForGood;
}

void Table::Release(uint64_t p_Key, Peer p_From, uint32_t p_Revision, ReleaseKind p_Kind) {
    const auto s_It = m_Entries.find(p_Key);
    if (s_It == m_Entries.end())
        return;
    Entry& e = s_It->second;
    Record& r = e.record;
    if (!r.Busy() || r.runner != p_From || r.revision != p_Revision)
        return;

    if (p_Kind != ReleaseKind::Done) {
        EndRun(e, r.state == State::Ending || r.started);
        return;
    }

    // The copy stopped by itself, also when the host had already ended the run: the run counts
    // and used its edge. A rise during the run stays
    // pending, so the scene runs once more.
    const bool s_Reported = r.started;
    ++r.completions;
    r.state = State::Idle;
    r.started = false;
    r.interrupted = false;
    if (!s_Reported)
        r.edgePending = false;
    if (e.info.endsForGood) {
        r.endedForGood = true;
        r.edgePending = false;
    }
}

void Table::CastLeft(uint64_t p_Npc) {
    for (const uint64_t s_Key : m_Order) {
        Entry& e = m_Entries.at(s_Key);
        Record& r = e.record;
        if ((r.state == State::Granted || r.state == State::Running) && Has(e.info.cast, p_Npc)) {
            // The runner stops its copy and answers with SceneRelease; until then the record is
            // Ending, so no other game is granted the scene while a copy may still run.
            r.state = State::Ending;
            m_Pending.push_back({ Action::Kind::End, s_Key, r.runner, r.revision });
        }
    }
}

void Table::Escape(uint64_t p_Key, Peer p_Where, double p_Now,
    const std::vector<std::pair<uint64_t, uint32_t>>& p_SourceRevisions) {
    const auto s_It = m_Entries.find(p_Key);
    if (s_It == m_Entries.end())
        return;
    Entry& e = s_It->second;
    Record& r = e.record;

    if (r.Busy()) {
        if (r.runner == p_Where) {
            if (r.state == State::Granted)
                CopyStarted(p_Key, p_Where, r.revision);
            return;
        }
        m_Pending.push_back({ Action::Kind::StopEscape, p_Key, p_Where, 0 });
        return;
    }

    // Decided once, here: a follow-on goes to its source's runner; otherwise the game the grant
    // rule would pick; otherwise no game.
    std::optional<Peer> s_Chosen;
    bool s_FollowOn = false;
    for (const uint64_t s_Source : e.info.startedBy) {
        const auto s_Src = m_Entries.find(s_Source);
        if (s_Src == m_Entries.end())
            continue;
        const Record& sr = s_Src->second.record;
        bool s_SameRun = false;
        for (const auto& [s_K, s_Rev] : p_SourceRevisions)
            s_SameRun |= s_K == s_Source && s_Rev == sr.revision;
        if ((sr.state == State::Running || sr.state == State::Ending) && s_SameRun) {
            s_Chosen = sr.runner;
            s_FollowOn = true;
            break;
        }
    }
    if (!s_FollowOn)
        s_Chosen = Choose(e, p_Now, true);

    if (s_Chosen == p_Where && !r.endedForGood) {
        Grant(e, p_Where, true);
        return;
    }
    m_Pending.push_back({ Action::Kind::StopEscape, p_Key, p_Where, 0 });
}

// --- The NPCs -------------------------------------------------------------------------------------

void Table::SetContact(uint64_t p_Npc, std::optional<Peer> p_Player) {
    if (p_Player)
        m_Contact[p_Npc] = *p_Player;
    else
        m_Contact.erase(p_Npc);
    CastChanged(p_Npc);
}

void Table::CastChanged(uint64_t p_Npc) {
    for (const uint64_t s_Key : m_Order) {
        Entry& e = m_Entries.at(s_Key);
        if (Has(e.info.cast, p_Npc))
            Wake(e);
    }
}

void Table::Wake(Entry& p_Entry) {
    p_Entry.record.lapseWaiting = false;
}

// --- The grant rule -------------------------------------------------------------------------------

bool Table::Asks(const Record& p_Record, Peer p_Peer) const {
    return p_Peer == Peer::Host ? p_Record.hostAsk : p_Record.guestAsk && m_GuestPresent;
}

Table::BusyCast Table::CastBusyIn(const Entry& p_Entry) const {
    BusyCast s_Busy;
    if (!p_Entry.info.castKnown)
        return s_Busy;
    for (const uint64_t s_Key : m_Order) {
        if (s_Key == p_Entry.info.key)
            continue;
        const Entry& o = m_Entries.at(s_Key);
        if (o.record.Busy() && o.info.castKnown && Shares(o.info.cast, p_Entry.info.cast))
            (o.record.runner == Peer::Host ? s_Busy.host : s_Busy.guest) = true;
    }
    return s_Busy;
}

bool Table::TalkToBusy(const Entry& p_Entry) const {
    for (const uint64_t s_Key : m_Order) {
        if (s_Key == p_Entry.info.key)
            continue;
        const Entry& o = m_Entries.at(s_Key);
        if (o.info.talkTo && o.record.Busy())
            return true;
    }
    return false;
}

bool Table::InContactWith(const Entry& p_Entry, Peer p_Player) const {
    for (const uint64_t s_Npc : p_Entry.info.cast) {
        const auto s_It = m_Contact.find(s_Npc);
        if (s_It != m_Contact.end() && s_It->second == p_Player)
            return true;
    }
    return false;
}

std::optional<Peer> Table::Choose(const Entry& p_Entry, double p_Now, bool p_IgnoreTickWait) const {
    const Record& r = p_Entry.record;
    if (r.Busy() || r.endedForGood || !r.edgePending || !r.Level())
        return std::nullopt;
    if (r.lapseWaiting && p_Now < r.lapseUntil)
        return std::nullopt;

    // An absent guest's ask keeps the level up but chooses nothing: it is not granted to.
    const bool s_H = r.hostAsk;
    const bool s_G = r.guestAsk && m_GuestPresent;
    if (!s_H && !s_G)
        return std::nullopt;
    Peer s_Runner = Peer::Host;
    if (s_G && !s_H) {
        // Rule 1. A rise of G alone waits one tick, so an H rising with it wins.
        if (!p_IgnoreTickWait && r.guestRiseTick >= m_Tick)
            return std::nullopt;
        s_Runner = Peer::Guest;
    }
    else if (s_H && r.hostRiseOrigin == Peer::Guest) {
        // Rule 2: the guest's deed set it off in the host's game.
        if (s_G)
            s_Runner = Peer::Guest;
        else if (p_Now - r.hostRiseAt <= m_Timings.originWindow)
            return std::nullopt;
    }
    // Rule 3: otherwise the host (D1).

    // Rule 4: a scene whose cast cannot be known runs on the host; one with a busy NPC only in
    // the game that runs its other scene, and only while that game asks; none while its NPCs are
    // busy in both games, or one of them is in contact with the other game's player.
    if (!p_Entry.info.castKnown)
        s_Runner = Peer::Host;
    if (const BusyCast s_Busy = CastBusyIn(p_Entry); s_Busy.host || s_Busy.guest) {
        s_Runner = s_Busy.host ? Peer::Host : Peer::Guest;
        if ((s_Busy.host && s_Busy.guest) || !Asks(r, s_Runner))
            return std::nullopt;
    }
    if (InContactWith(p_Entry, Other(s_Runner)))
        return std::nullopt;
    // Rule 5: one Talk To at a time across both games.
    if (p_Entry.info.talkTo && TalkToBusy(p_Entry))
        return std::nullopt;
    if (s_Runner == Peer::Guest && !m_GuestPresent)
        return std::nullopt;
    return s_Runner;
}

void Table::Grant(Entry& p_Entry, Peer p_Runner, bool p_Started) {
    Record& r = p_Entry.record;
    ++r.revision;
    r.state = p_Started ? State::Running : State::Granted;
    r.runner = p_Runner;
    r.started = p_Started;
    r.interrupted = false;
    r.lapseWaiting = false;
    if (p_Started)
        r.edgePending = false;
    m_Pending.push_back({ Action::Kind::Grant, p_Entry.info.key, p_Runner, r.revision });
}

std::vector<Action> Table::Tick(double p_Now) {
    ++m_Tick;
    for (const uint64_t s_Key : m_Order) {
        Entry& e = m_Entries.at(s_Key);
        if (const auto s_Runner = Choose(e, p_Now, false))
            Grant(e, *s_Runner, false);
    }
    return TakeActions();
}

std::vector<Action> Table::TakeActions() {
    std::vector<Action> s_Out;
    s_Out.swap(m_Pending);
    return s_Out;
}

const Record* Table::Find(uint64_t p_Key) const {
    const auto s_It = m_Entries.find(p_Key);
    return s_It == m_Entries.end() ? nullptr : &s_It->second.record;
}

const Info* Table::FindInfo(uint64_t p_Key) const {
    const auto s_It = m_Entries.find(p_Key);
    return s_It == m_Entries.end() ? nullptr : &s_It->second.info;
}

} // namespace coop::scene
