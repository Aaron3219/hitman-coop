#pragma once

#include "coop/MissionAct.h"

// Why something the guest's player did did not run, in words for the player and the log. For all but
// AlreadySo, where nothing failed, the player reads it after "That didn't take: ".
inline const char* ActNotice(coop::ActVerdict p_Verdict) {
    switch (p_Verdict) {
    case coop::ActVerdict::Impossible: return "your partner's game had already moved on";
    case coop::ActVerdict::Busy: return "your partner's game was busy";
    case coop::ActVerdict::AlreadySo: return "that was already done";
    case coop::ActVerdict::TooMany: return "your partner's game has not caught up yet";
    case coop::ActVerdict::Ended: return "you were no longer in the mission together";
    case coop::ActVerdict::Done: break;
    }
    return "";
}
