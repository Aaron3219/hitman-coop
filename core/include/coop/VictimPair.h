#pragma once

#include <algorithm>
#include <cstdint>
#include <optional>

#include "Protocol.h"

namespace coop {

// A paired move (a takedown, a choke, a fist fight) as the game whose 47 makes it streams it: the
// victim's pose while the move lasts, then one reliable end that says how the victim was left.
// The watching game plays the pose on its own copy of the NPC and applies that outcome when its
// playback reaches the end, from the last frame it played. Nothing about the end is inferred from
// timing or from a separate message.
//
// These two classes are the whole lifecycle, without the game or the network, so it can be tested
// on its own (core/tests/TestVictimPair.cpp). Session feeds them and sends what they decide.

// What our game reads of our 47's paired move, once per send tick.
struct PairMove {
    uint64_t candidate = 0; // the NPC the move holds, when it could be read (0: none this tick)
    bool takedown = false;  // a move that ends with the NPC down; a plain fist fight isn't one
    uint64_t heldBody = 0;  // the body our 47 drags or dumps (0: none)
    uint64_t finishable = 0; // an NPC our 47 could finish now (dazed by a fight), 0: none
    uint64_t outcomeTold = 0; // an NPC whose outcome the partner's game told, not applied here yet (the session fills it)
};

struct PairTimings {
    // The victim can't be read for a frame or two mid-move (close combat clears its opponent at
    // impact, the selector moves for a moment): the pair holds through a gap this long.
    double readGrace = 0.2;
    // A fist fight let go with the NPC on its feet: how long to wait for the last blow's knock-out.
    double upWait = 0.35;
    // A fist fight that left the NPC dazed, so 47 can still finish it (a coup de grace): how long
    // its pair stays open for that finish at most. It ends as soon as the NPC can't be finished any
    // more; this only bounds a dazed flag that never clears (the game keeps it more than 3 s).
    double finishWait = 10.0;
    // After a takedown, how long the victim is streamed at most while its game settles the
    // knock-out or death (a knock-out reads as dead until the game's Pacify event).
    double tailMax = 1.0;
    // A death only counts once the NPC has read as dead this long (see SessionConfig::deathConfirm).
    double deathConfirm = 0.25;
};

class VictimPairSender {
public:
    struct Event {
        enum class Kind : uint8_t { None, Begin, End } kind = Kind::None;
        uint64_t id = 0;
        uint16_t pair = 0;
        PairOutcome outcome = PairOutcome::None;
        const char* reason = "";
        double tail = 0.0; // End: seconds from the move letting go to the end
        double waited = 0.0; // End: seconds the NPC could be finished while the pair waited for that
    };

    explicit VictimPairSender(PairTimings p_Timings = {}) : m_Timings(p_Timings) {}

    // The NPC streamed as our 47's victim (0: none). Held through read gaps and the tail.
    uint64_t Id() const { return m_Id; }
    uint16_t Pair() const { return m_Pair; }
    // The pair only waits for 47 to finish its dazed NPC (the move let go of it, a fight's victim
    // he can still finish), through gaps in reading that, until the move holds it again or it ends.
    bool WaitingForFinish() const { return m_Id && m_Waiting; }
    PairTimings& Timings() { return m_Timings; }

    // Once a tick: the move as read now, and the held NPC's NpcFlag_* (nullopt: not readable).
    // Ends one pair before another begins: a different NPC begins on a later call.
    Event Update(double p_Now, const PairMove& p_Move, std::optional<uint8_t> p_Flags) {
        const Event s_Event = Step(p_Now, p_Move, p_Flags);
        if (p_Move.candidate) {
            m_LastNamed = p_Move.candidate;
            m_LastNamedAt = p_Now;
        }
        return s_Event;
    }

    // Forget the pair without an end (the scene went, the session left).
    void Reset() {
        ForgetPair();
        m_EndedAt.reset();
        m_SwitchedTo = 0;
        m_LastNamed = 0;
    }

private:
    void ForgetPair() {
        m_Id = 0;
        m_Waiting = false;
        m_DeadSince.reset();
        m_WaitFrom.reset();
        m_Waited = 0.0;
    }

    // A stretch of ticks on which the NPC could be finished ends (the move holds it again, or the
    // pair ends): it counts towards Event::waited.
    void CloseWait() {
        if (m_WaitFrom) {
            m_Waited += m_WaitLast - *m_WaitFrom;
            m_WaitFrom.reset();
        }
    }

    Event Step(double p_Now, const PairMove& p_Move, std::optional<uint8_t> p_Flags) {
        // The move's read can be on another NPC for a single tick (close combat clears its
        // opponent at impact, the selector moves for a moment): one read never changes the pair.
        // Steady: read twice in a row within the read grace, a moment unread (0) not counting.
        const bool s_Steady = p_Move.candidate && p_Move.candidate == m_LastNamed && p_Now - m_LastNamedAt <= m_Timings.readGrace;

        if (!m_Id) {
            if (!p_Move.candidate)
                return {};
            // Just after a pair ended, only the NPC the move went on to (if that ended it) begins
            // on its first read; any other (the old victim read again, a bystander) needs a second.
            if (m_EndedAt && p_Now - *m_EndedAt <= m_Timings.readGrace && p_Move.candidate != m_SwitchedTo && !s_Steady)
                return {};

            m_Id = p_Move.candidate;
            ++m_Pair;
            m_SeenAt = p_Now;
            m_HeldAt = p_Now;
            m_ReadAt = p_Now;
            m_Takedown = p_Move.takedown;
            m_Waiting = false;
            m_DeadSince.reset();
            return { Event::Kind::Begin, m_Id, m_Pair };
        }

        const bool s_Seen = p_Move.candidate == m_Id;
        if (s_Seen) {
            m_SeenAt = p_Now;
            m_HeldAt = p_Now;
            m_Waiting = false;
            CloseWait();
            m_Takedown |= p_Move.takedown;
        }

        // The NPC itself can't be read for a moment (its transform, the NPC table refreshing).
        if (!p_Flags)
            return p_Now - m_ReadAt <= m_Timings.readGrace ? Event {} : End(p_Now, PairOutcome::None, "the victim can't be read");
        m_ReadAt = p_Now;

        // A death counts from the move letting go: while it holds the victim, a knock-out can read
        // dead too (until its Pacify event, which can come well after the move).
        const bool s_Alive = (*p_Flags & NpcFlag_Alive) != 0;
        if (s_Alive || s_Seen)
            m_DeadSince.reset();
        else if (!m_DeadSince)
            m_DeadSince = p_Now;
        const PairOutcome s_Settled = Settled(p_Now, *p_Flags);

        // Picked up: the body's own sync has it from here.
        if (p_Move.heldBody == m_Id)
            return End(p_Now, s_Settled, "its body was picked up");

        // Waiting for 47 to finish it, and the partner's game told its outcome (a shot, a thrown
        // object): no finish is coming. That outcome is held back while this pair lasts, so the
        // pair ends now and the outcome applies.
        if (m_Waiting && !s_Seen && p_Move.outcomeTold == m_Id)
            return End(p_Now, s_Settled, "the partner's game told its outcome");

        // Dazed by the fight, and 47 can still finish it: held for the finish (finishWait from the
        // fight at most), which is then part of this pair, so the watcher's copy doesn't get up in
        // between. The waits below count from when the move or this last held it.
        const bool s_Finishing = !s_Seen && s_Alive && !(*p_Flags & NpcFlag_Pacified) && p_Move.finishable == m_Id &&
            p_Now - m_SeenAt <= m_Timings.finishWait;
        if (s_Finishing) {
            m_HeldAt = p_Now;
            m_Waiting = true;
            if (!m_WaitFrom)
                m_WaitFrom = p_Now;
            m_WaitLast = p_Now;
        }
        if (s_Seen)
            return {};

        // A gap in reading the move or the finish (whatever state the victim is in: one down
        // already is still being animated): the pair goes on, unless the move is on another NPC.
        // That switch waits out the move's own read gap only: once the move let go of this one
        // (a fight's finish wait too), a move on another NPC for a second tick in a row ends it,
        // so that one's pair streams from (nearly) its start.
        const double s_Unseen = p_Now - m_HeldAt;
        const bool s_Switch = s_Steady && p_Move.candidate != m_Id && p_Now - m_SeenAt > m_Timings.readGrace;
        if (!s_Switch && s_Unseen <= m_Timings.readGrace)
            return {};

        // Ended because the move went on to another NPC (settled or not): that one begins next.
        const auto s_Ended = [&](Event p_End) {
            m_SwitchedTo = s_Switch ? p_Move.candidate : 0;
            return p_End;
        };

        if (s_Settled != PairOutcome::None)
            return s_Ended(End(p_Now, s_Settled, s_Settled == PairOutcome::Killed ? "killed" : "knocked out"));

        // The move went on to another NPC (a chain): that one's takedown streams from its start.
        // Nothing settled here yet, so the NPC scans tell this one's outcome.
        if (s_Switch)
            return s_Ended(End(p_Now, PairOutcome::None, "the move went on to another NPC"));
        if (s_Alive && !m_Takedown && s_Unseen > std::max(m_Timings.readGrace, m_Timings.upWait))
            return s_Ended(End(p_Now, PairOutcome::None, "let go on its feet"));

        // Reads as dead but not for long enough to count (a knock-out before its Pacify event),
        // or still up after a takedown: wait for the game to settle it, a while at most. Then no
        // outcome is guessed: the NPC scans tell it once it settles.
        if (s_Unseen > m_Timings.tailMax)
            return s_Ended(End(p_Now, PairOutcome::None, "the tail ran out"));
        return {};
    }

    // Knocked out: alive and pacified. Killed: has read dead for deathConfirm (a knock-out reads
    // as dead until the game's Pacify event). Anything else isn't settled.
    PairOutcome Settled(double p_Now, uint8_t p_Flags) const {
        if ((p_Flags & NpcFlag_Alive) && (p_Flags & NpcFlag_Pacified))
            return PairOutcome::KnockedOut;
        if (!(p_Flags & NpcFlag_Alive) && m_DeadSince && p_Now - *m_DeadSince >= m_Timings.deathConfirm)
            return PairOutcome::Killed;
        return PairOutcome::None;
    }

    Event End(double p_Now, PairOutcome p_Outcome, const char* p_Reason) {
        CloseWait();
        const Event s_End { Event::Kind::End, m_Id, m_Pair, p_Outcome, p_Reason, p_Now - m_SeenAt, m_Waited };
        ForgetPair();
        m_EndedAt = p_Now;
        m_SwitchedTo = 0;
        return s_End;
    }

    PairTimings m_Timings;
    uint64_t m_Id = 0;
    uint16_t m_Pair = 0;
    double m_SeenAt = 0.0; // the move last held it
    double m_HeldAt = 0.0; // the move, or the wait for a finish, last held it
    double m_ReadAt = 0.0; // the NPC itself was last read
    bool m_Takedown = false;
    bool m_Waiting = false; // see WaitingForFinish
    std::optional<double> m_WaitFrom; // the first tick of the current stretch it could be finished
    double m_WaitLast = 0.0;          // and the last
    double m_Waited = 0.0;            // stretches closed so far this pair
    std::optional<double> m_EndedAt; // when the last pair ended
    uint64_t m_SwitchedTo = 0;       // the NPC the move went on to, when that ended it
    uint64_t m_LastNamed = 0;        // the move's last candidate read (not 0), and when
    double m_LastNamedAt = 0.0;
    std::optional<double> m_DeadSince;
};

// The watching side: which of the partner's victim messages to play, in what order. Frames of a
// pair that ended, or of an older pair, are stale and dropped. An older pair's end is not: it is
// reliable, and a resend can arrive after the next pair's first (unreliable) frames.
class VictimPairReceiver {
public:
    enum class Accept : uint8_t {
        Drop,  // stale or out of order
        Begin, // the first message of a new pair: a frame, or its end when every frame was lost
        Frame, // the next frame of the pair being played
        End,   // the end of the pair being played
        LateEnd, // the end of an older pair, overtaken by the next pair's frames: only its outcome counts
    };

    uint64_t Id() const { return m_Id; }
    uint16_t Pair() const { return m_Pair; }
    bool Ended() const { return m_Ended; }

    Accept Receive(const MsgVictimPose& p_Msg) {
        const auto s_Order = static_cast<int16_t>(static_cast<uint16_t>(p_Msg.pair - m_Pair));
        if (m_Known && s_Order < 0)
            return p_Msg.ended ? Accept::LateEnd : Accept::Drop;

        if (!m_Known || s_Order > 0) {
            m_Known = true;
            m_Id = p_Msg.id;
            m_Pair = p_Msg.pair;
            m_LastMs = p_Msg.body.timeMs;
            m_Ended = p_Msg.ended;
            return Accept::Begin;
        }

        if (m_Ended || p_Msg.id != m_Id || static_cast<int32_t>(p_Msg.body.timeMs - m_LastMs) < 0 ||
            (!p_Msg.ended && p_Msg.body.timeMs == m_LastMs))
            return Accept::Drop;

        m_LastMs = p_Msg.body.timeMs;
        m_Ended = p_Msg.ended;
        return p_Msg.ended ? Accept::End : Accept::Frame;
    }

    // A new scene or partner: the next message starts afresh.
    void Reset() {
        m_Known = false;
        m_Id = 0;
        m_Ended = false;
    }

private:
    bool m_Known = false;
    uint64_t m_Id = 0;
    uint16_t m_Pair = 0;
    uint32_t m_LastMs = 0;
    bool m_Ended = false;
};

} // namespace coop
