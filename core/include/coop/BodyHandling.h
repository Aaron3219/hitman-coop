#pragma once

#include "Protocol.h"

namespace coop {

// Translates observations of the player's interaction into announcements. The latest one is
// retained for a partner joining after the interaction, and updated while the body is held.
class BodyHandling {
public:
    const BodyChange& Latest() const { return m_Latest; }

    bool ConfirmHidden(BodyChange p_Body) {
        if (m_ConfirmedHidden && (!p_Body.container || m_Latest.container == p_Body.container))
            return false;

        m_ConfirmedHidden = true;
        p_Body.phase = BodyPhase::Hidden;
        m_Latest = p_Body;
        return true;
    }

    bool Observe(const BodyChange& p_Body, double p_Now) {
        if (m_ConfirmedHidden)
            return false;

        if (p_Body.Held()) {
            const bool s_Started = m_Latest.phase != p_Body.phase;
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
            m_WasDumped = m_Latest.phase == BodyPhase::Dumping;
            m_Latest = p_Body;
            m_ReleasedAt = m_LastMovementAt = p_Now;
            m_LastPosition = p_Body.xf.pos;
            return true;
        }

        if (m_Latest.phase != BodyPhase::Released)
            return false;

        if (Distance(m_LastPosition, p_Body.xf.pos) > 0.05f) {
            m_LastPosition = p_Body.xf.pos;
            m_LastMovementAt = p_Now;
        }

        if (p_Now - m_LastMovementAt < 0.6 && p_Now - m_ReleasedAt < 8.0)
            return false;

        m_Latest = p_Body;
        m_Latest.phase = BodyPhase::Settled;
        return true;
    }

    // Container disposal can remove the actor entirely, including the frame that set BodyHidden.
    bool ObserveMissing(bool p_Disabled, double p_Now) {
        const bool s_Held = m_Latest.Held();
        const bool s_Stored = m_Latest.phase == BodyPhase::Dumping || RecentDump(p_Now) ||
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
    Vec3 m_LastPosition {};
    double m_ReleasedAt = 0.0;
    double m_LastMovementAt = 0.0;
    bool m_WasDumped = false;
    bool m_ConfirmedHidden = false;
};

}
