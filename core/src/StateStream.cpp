#include "coop/StateStream.h"

namespace coop::state {

// --- The host's side ------------------------------------------------------------------------------

void StateHost::Changed(Key p_Key, Value p_Value) {
    auto [s_It, s_New] = m_Keys.try_emplace(p_Key);
    if (s_New)
        m_Order.push_back(p_Key);
    Entry& e = s_It->second;
    e.current = p_Value;
    if (!e.due && !(e.sent && e.current == *e.sent)) {
        e.due = true;
        m_Due.push_back(p_Key);
    }
}

void StateHost::GuestApplied(uint64_t p_Count) {
    m_GuestApplied = std::max(m_GuestApplied, p_Count);
}

void StateHost::StartSnapshot() {
    m_SnapshotNext = 0;
}

void StateHost::Put(StateMsg& p_Msg, Key p_Key) {
    Entry& e = m_Keys.at(p_Key);
    p_Msg.values.emplace_back(p_Key, e.current);
    e.sent = e.current;
    ++m_SentCount;
}

StateHost::Out StateHost::Tick(double p_Now, size_t p_SnapshotParts) {
    using Snapshot = StateMsg::Snapshot;
    Out s_Out;
    if (m_SnapshotNext) {
        for (size_t n = 0; n < p_SnapshotParts && m_SnapshotNext; ++n) {
            StateMsg s_Part { {}, m_GuestApplied, Snapshot::Part };
            while (*m_SnapshotNext < m_Order.size() && s_Part.values.size() < m_Config.valuesPerMsg)
                Put(s_Part, m_Order[(*m_SnapshotNext)++]);
            if (*m_SnapshotNext >= m_Order.size()) {
                s_Part.snapshot = Snapshot::Last;
                m_SnapshotNext.reset();
            }
            s_Out.states.push_back(std::move(s_Part));
        }
        return s_Out;
    }

    for (const Key s_Key : m_Due) {
        Entry& e = m_Keys.at(s_Key);
        e.due = false;
        if (e.sent && e.current == *e.sent)
            continue; // back to what the guest has, or sent with a snapshot since
        if (s_Out.states.empty() || s_Out.states.back().values.size() >= m_Config.valuesPerMsg)
            s_Out.states.push_back({ {}, m_GuestApplied, Snapshot::No });
        Put(s_Out.states.back(), s_Key);
    }
    m_Due.clear();
    // After the values: whatever applying a guest message changed has been sent by now.
    if (p_Now >= m_NextCheckpoint) {
        s_Out.checkpoint = CheckpointMsg { m_GuestApplied };
        m_NextCheckpoint = p_Now + m_Config.checkpointInterval;
    }
    return s_Out;
}

namespace {
void Print(std::string& p_Out, const std::optional<Value>& p_Value) {
    if (!p_Value) {
        p_Out += "-,";
        return;
    }
    p_Out += std::to_string(static_cast<int>(p_Value->kind)) + ":" + std::to_string(p_Value->i) + ",";
}
}

std::string StateHost::Fingerprint(double p_Now) const {
    std::string s_Out = std::to_string(m_GuestApplied) + "," + std::to_string(m_NextCheckpoint > p_Now) + ",";
    for (const Key s_Key : m_Order) {
        const Entry& e = m_Keys.at(s_Key);
        s_Out += std::to_string(s_Key) + "=";
        Print(s_Out, e.current);
        Print(s_Out, e.sent);
    }
    s_Out += m_SnapshotNext ? "n" + std::to_string(*m_SnapshotNext) : "";
    for (const Key s_Key : m_Due)
        s_Out += "d" + std::to_string(s_Key);
    return s_Out;
}

// --- The guest's side -----------------------------------------------------------------------------

StateGuest::Entry& StateGuest::At(Key p_Key) {
    auto [s_It, s_New] = m_Keys.try_emplace(p_Key);
    if (s_New)
        m_Order.push_back(p_Key);
    return s_It->second;
}

bool StateGuest::Passed(const Entry& e, const Value& p_Value) const {
    return std::any_of(e.passed.begin(), e.passed.end(), [&](const auto& p) { return p.first == p_Value && p.second >= m_Checkpoints; });
}

void StateGuest::Local(Key p_Key, Value p_Value) {
    Entry& e = At(p_Key);
    const bool s_Changed = e.local && *e.local != p_Value;
    e.touched |= s_Changed;
    e.local = p_Value;
    if (s_Changed && e.offered == e.local) {
        // Undone and done again since it was offered: the answer on its way is about the first time.
        e.offered.reset();
        e.ownBase.reset();
    }
    // Back at the host's value; or at one the host has been through: this game's copy runs behind.
    if (e.local == e.host || Passed(e, p_Value))
        e.ownBase.reset();
    else if (s_Changed && e.host && !e.ownBase && !e.contested && e.lost < m_Config.offersLost) {
        e.ownBase = e.host;
        e.ownFor = 0;
    }
}

void StateGuest::Applied(Key p_Key, Value p_Value) {
    Entry& e = At(p_Key);
    if (e.local && *e.local != p_Value) {
        e.touched = true;
        e.ownBase.reset();
    }
    e.local = p_Value;
}

void StateGuest::Apply(Key p_Key, Entry& e) {
    e.held = false;
    e.ownBase.reset();
    if (!e.host || e.local == e.host)
        return;
    std::erase_if(m_Applies, [p_Key](const auto& p_Apply) { return p_Apply.first == p_Key; });
    m_Applies.emplace_back(p_Key, *e.host);
    e.local = e.host; // until the read-back says otherwise
    ++m_AppliedCount;
}

// What was disputed about a key is over.
void StateGuest::Settle(Entry& e) {
    e.repairs = 0;
    e.settled = 0;
    e.contested = false;
}

void StateGuest::Repair(Key p_Key, Entry& e) {
    ++e.repairsAll;
    ++m_RepairCount;
    Apply(p_Key, e);
}

// The host's value is another than before.
void StateGuest::News(Entry& e, const std::optional<Value>& p_Before) {
    // The repairs were about the value before: whatever took that one back may not mind this one.
    Settle(e);
    const bool s_Took = e.offered == e.host;
    const bool s_WasHostLed = e.hostLed;
    e.hostLed = !s_Took && !(e.ownBase && e.local == e.host);
    // It has been through the last one, and left it by itself: found here again, that is this game's copy
    // running behind. (One it left for this game's change can come back from here like any other.)
    if (p_Before && s_WasHostLed && e.hostLed) {
        std::erase_if(e.passed, [&](const auto& p) { return p.first == *p_Before || p.second < m_Checkpoints; });
        e.passed.emplace_back(*p_Before, m_Checkpoints + m_Config.passedCheckpoints);
    }
    if (s_Took) {
        e.tookOver = p_Before;
        e.offered.reset();
        // This game has gone on since it offered that: a new change, from what the host holds now.
        if (e.local && e.local != e.host) {
            e.ownBase = e.host;
            e.ownFor = 0;
        }
    }
    else {
        e.lost += e.tookOver && e.tookOver == e.host; // took it, and took it back
        e.tookOver.reset();
    }
    if (e.local == e.host)
        e.ownBase.reset();
}

// A host value that reflects every guest message up to p_Applied.
void StateGuest::TakeHostValue(Key p_Key, Entry& e, Value p_Value, uint64_t p_Applied) {
    const std::optional<Value> s_Before = e.host;
    e.host = p_Value;
    if (s_Before != e.host)
        News(e, s_Before);
    if (CaughtUp(p_Applied))
        e.touched = false;
    // A key that changed here waits for the host to apply whatever this game sent: that may have been
    // the cause, or will change it again. So does one that still differs from an earlier change.
    else if (e.touched || (e.local && s_Before && e.local != s_Before)) {
        e.held = true;
        return;
    }
    if (Waiting(e)) {
        e.held = true; // the host may be on its way to what this game has already
        return;
    }
    Apply(p_Key, e);
}

void StateGuest::OnState(const StateMsg& p_Msg) {
    // Only these keys are known to reflect the acknowledged messages: other keys wait for the
    // checkpoint, which comes after everything applying them changed on the host.
    const uint64_t s_Applied = std::max(m_HostApplied, p_Msg.guestApplied);
    for (const auto& [s_Key, s_Value] : p_Msg.values)
        TakeHostValue(s_Key, At(s_Key), s_Value, s_Applied);
}

void StateGuest::Acknowledged(uint64_t p_GuestApplied) {
    m_HostApplied = std::max(m_HostApplied, p_GuestApplied);
    if (!CaughtUp(m_HostApplied))
        return;
    // Whatever changed here changed before the host caught up: a value that waited for that stands.
    for (const Key s_Key : m_Order) {
        Entry& e = m_Keys.at(s_Key);
        e.touched = false;
        if (e.held && !Waiting(e))
            Apply(s_Key, e);
    }
}

void StateGuest::OnCheckpoint(const CheckpointMsg& p_Msg) {
    ++m_Checkpoints;
    Acknowledged(p_Msg.guestApplied);

    const bool s_CaughtUp = CaughtUp(m_HostApplied);
    std::vector<Key> s_Offers, s_Steps;
    for (const Key s_Key : m_Order) {
        Entry& e = m_Keys.at(s_Key);
        if (!e.host || !e.local)
            continue;
        if (e.local == e.host) {
            e.differedAtLast = false;
            if (s_CaughtUp)
                e.offered.reset();
            // Equal once is not settled: this game may take it back every second, and each repair
            // fires the key's wiring. Its repairs are forgotten once it has stayed equal.
            if ((e.repairs || e.contested || e.lost) && ++e.settled >= m_Config.settledCheckpoints) {
                Settle(e);
                e.lost = 0;
            }
            continue;
        }
        e.settled = 0;
        if (e.ownBase || e.offered) {
            if (!s_CaughtUp)
                continue;
            if (e.ownBase && e.offered && e.offered != e.local) {
                // Not taken, and this game has gone on since: what it holds now is yet to be offered.
                e.offered.reset();
                e.ownFor = 0;
            }
            if (!e.offered && ++e.ownFor < m_Config.ownCheckpoints)
                continue;
            if (!e.offered && e.host == e.ownBase) {
                (e.steps ? s_Steps : s_Offers).push_back(s_Key);
                continue;
            }
            // The host has answered with its values: it did not take this one, or has moved on by itself.
            e.lost += e.offered.has_value();
            e.offered.reset();
            e.ownBase.reset();
            e.differedAtLast = true;
        }
        // Tried again ever more rarely: the host may never send this value again, and what kept this
        // game from taking it (a scene of its own, a machine disabled for a while) can be over.
        if (e.contested) {
            if (e.retryIn > 0)
                --e.retryIn;
            if (e.retryIn > 0 || !s_CaughtUp)
                continue;
            e.retryWait = std::min(e.retryWait * 2, m_Config.contestedRetryMax);
            e.retryIn = e.retryWait;
            Repair(s_Key, e);
            continue;
        }
        if (!e.differedAtLast) {
            e.differedAtLast = true;
            continue;
        }
        // Different at two checkpoints in a row; repaired once the host has caught up.
        if (!s_CaughtUp)
            continue;
        e.differedAtLast = false;
        if (e.repairs >= m_Config.repairsBeforeContested) {
            e.contested = true;
            e.retryWait = e.retryIn = m_Config.contestedRetry;
            continue;
        }
        ++e.repairs;
        Repair(s_Key, e);
    }

    for (const Key s_Key : s_Offers.empty() ? s_Steps : s_Offers) {
        Entry& e = m_Keys.at(s_Key);
        e.offered = e.local;
        e.touched = true; // as with any message about it: no older value of the host's in between
        e.held = false;   // a value of the host's that waited was the one this change began from
        m_Offers.push_back({ s_Key, *e.local, *e.ownBase });
    }
}

std::vector<Offer> StateGuest::TakeOffers() {
    std::vector<Offer> s_Out;
    s_Out.swap(m_Offers);
    return s_Out;
}

std::vector<std::pair<Key, Value>> StateGuest::TakeApplies() {
    std::vector<std::pair<Key, Value>> s_Out;
    s_Out.swap(m_Applies);
    return s_Out;
}

StateGuest::Compare StateGuest::Report(Key p_Key) const {
    const auto s_It = m_Keys.find(p_Key);
    if (s_It == m_Keys.end() || !s_It->second.host)
        return Compare::NotReceived;
    return s_It->second.local == s_It->second.host ? Compare::Equal : Compare::Different;
}

bool StateGuest::Contested(Key p_Key) const {
    const auto s_It = m_Keys.find(p_Key);
    return s_It != m_Keys.end() && s_It->second.contested;
}

int StateGuest::Repairs(Key p_Key) const {
    const auto s_It = m_Keys.find(p_Key);
    return s_It == m_Keys.end() ? 0 : s_It->second.repairsAll;
}

size_t StateGuest::ContestedCount() const {
    size_t n = 0;
    for (const auto& [s_Key, e] : m_Keys)
        n += e.contested;
    return n;
}

std::string StateGuest::Fingerprint() const {
    std::string s_Out = std::to_string(m_HostApplied) + "," + std::to_string(m_Sent) + (m_Untold ? "u," : ",");
    for (const Key s_Key : m_Order) {
        const Entry& e = m_Keys.at(s_Key);
        s_Out += std::to_string(s_Key) + "=";
        Print(s_Out, e.local);
        Print(s_Out, e.host);
        s_Out += std::to_string(e.touched) + std::to_string(e.held) + std::to_string(e.differedAtLast) + ","
            + std::to_string(e.repairs) + "." + std::to_string(e.settled) + std::to_string(e.contested)
            + (e.contested ? std::to_string(e.retryWait) + "." + std::to_string(e.retryIn) : "") + "l" + std::to_string(e.lost) + (e.hostLed ? "h" : "g");
        if (e.ownBase) {
            Print(s_Out, e.ownBase);
            s_Out += std::to_string(e.ownFor);
        }
        s_Out += "o";
        Print(s_Out, e.offered);
        Print(s_Out, e.tookOver);
        for (const auto& [s_Value, s_Until] : e.passed)
            if (s_Until >= m_Checkpoints) {
                Print(s_Out, s_Value);
                s_Out += std::to_string(s_Until - m_Checkpoints);
            }
        s_Out += ";";
    }
    for (const auto& [s_Key, s_Value] : m_Applies) {
        s_Out += "a" + std::to_string(s_Key);
        Print(s_Out, s_Value);
    }
    return s_Out;
}

} // namespace coop::state
