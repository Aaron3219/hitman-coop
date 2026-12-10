#pragma once

#include "Protocol.h"

namespace coop {

// Tracks the player's interaction with the body. The caller confirms rest from the evaluated
// ragdoll, since the actor's position can already be still while the limbs are falling.
class BodyHandling {
public:
    const BodyChange& Latest() const { return m_Latest; }

    bool ConfirmHidden(BodyChange p_Body) {
        if (m_ConfirmedHidden && (!p_Body.container || m_Latest.container == p_Body.container))
            return false;

        m_ConfirmedHidden = true;
        p_Body.phase = BodyPhase::Hidden;
        if (p_Body.container)
            p_Body.overEdge = false;
        m_Latest = p_Body;
        return true;
    }

    bool Observe(const BodyChange& p_Body, double p_Now) {
        if (m_ConfirmedHidden)
            return false;

        if (p_Body.Held()) {
            const bool s_Started = m_Latest.phase != p_Body.phase || m_Latest.overEdge != p_Body.overEdge;
            m_Latest = p_Body;
            return s_Started;
        }

        if (!m_Latest.id || m_Latest.phase == BodyPhase::Hidden)
            return false;

        if (p_Body.phase == BodyPhase::Hidden) {
            if (!m_Latest.Held() && m_Latest.phase != BodyPhase::Released && !RecentDump(p_Now))
                return false;

            m_Latest = p_Body;
            return true;
        }

        if (m_Latest.Held()) {
            m_WasDumped = m_Latest.phase == BodyPhase::Dumping && !m_Latest.overEdge;
            const bool s_OverEdge = m_Latest.overEdge;
            m_Latest = p_Body;
            m_Latest.overEdge = s_OverEdge;
            m_ReleasedAt = p_Now;
            return true;
        }

        return false;
    }

    void ConfirmSettled(const BodyChange& p_Body) {
        if (m_Latest.id && m_Latest.phase == BodyPhase::Released) {
            m_Latest = p_Body;
            m_Latest.phase = BodyPhase::Settled;
        }
    }

    // Container disposal can remove the actor entirely, including the frame that set BodyHidden.
    bool ObserveMissing(bool p_Disabled, double p_Now) {
        const bool s_Held = m_Latest.Held();
        const bool s_Stored = (m_Latest.phase == BodyPhase::Dumping && !m_Latest.overEdge) || RecentDump(p_Now) ||
            (p_Disabled && (s_Held || m_Latest.phase == BodyPhase::Released));

        if (!s_Stored && !s_Held)
            return false;

        auto s_Change = m_Latest;
        s_Change.phase = s_Stored ? BodyPhase::Hidden : BodyPhase::Released;
        return Observe(s_Change, p_Now);
    }

private:
    bool RecentDump(double p_Now) const {
        return m_WasDumped && !m_Latest.Held() && p_Now - m_ReleasedAt <= 2.5;
    }

    BodyChange m_Latest;
    double m_ReleasedAt = 0.0;
    bool m_WasDumped = false;
    bool m_ConfirmedHidden = false;
};

// Compare to the last published pose, so slow movement accumulates while small
// solver fluctuations can come to rest.
inline bool LooseBodyMoved(const BodyFrame& p_Last, const BodyFrame& p_Now) {
    constexpr float c_RotationDot = 0.99966f; // about three degrees
    const auto& s_A = p_Last.pose;
    const auto& s_B = p_Now.pose;
    if (s_A.rotations.size() != s_B.rotations.size())
        return true;
    if (s_A.rotations.empty())
        return Distance(p_Last.change.xf.pos, p_Now.change.xf.pos) > 0.05f;
    if (Distance(s_A.rootPos, s_B.rootPos) > 0.02f ||
        Distance(s_A.pelvisPos, s_B.pelvisPos) > 0.012f)
        return true;

    for (size_t i = 0; i < s_A.rotations.size(); ++i)
        if (std::fabs(Dot(s_A.rotations[i], s_B.rotations[i])) < c_RotationDot)
            return true;
    return false;
}

// During a ledge action the model can already be on the next floor while the
// gameplay origin is still upstairs. Prefer the normal actor origin again once they agree.
inline Vec3 EdgeBodyPosition(const BodyChange& p_Change, const Pose& p_Pose) {
    if (!p_Pose.rotations.empty() && Distance(p_Pose.rootPos, p_Change.xf.pos) > 1.25f)
        return p_Pose.rootPos;
    return p_Change.xf.pos;
}

}
