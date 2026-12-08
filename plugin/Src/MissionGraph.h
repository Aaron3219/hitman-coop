#pragma once

#include "WorldScript.h"

// Blueprint resource IDs and the members that implement the stock game's script effects.
// Member IDs only have meaning within their blueprint. The scene walk supplies the instance.
namespace MissionGraph {

inline constexpr uint64_t c_PeepingHelper = 0x00B1A420D1C26192;
inline constexpr uint64_t c_Peephole = 0x00D99F82CAD76FB0;
inline constexpr uint64_t c_DialogLine = 0x00DE2ABB239AEA06;
inline constexpr uint64_t c_DialogSpeaker = 0x342D3F1994B78C4E;
inline constexpr uint64_t c_StateTemplate = 0x00C361CD02B71F1E;
inline constexpr uint64_t c_StateEntity = 0x101C483D6AC6D733;
inline constexpr uint64_t c_DartmoorScenario = 0x0061ABD80908FB2A;

constexpr bool LocalPlayerOnly(uint64_t p_Blueprint) {
    return p_Blueprint == c_PeepingHelper || p_Blueprint == c_Peephole;
}

struct MemberSignal {
    uint64_t blueprint;
    uint64_t member;
    WorldScript::Source source;
    const char* name;
    uint64_t completionFlag = 0;
};

inline constexpr MemberSignal c_Signals[] = {
    // Both scan variants forward this signal to PhotoTaken, which also commits the local intel.
    { 0x003CB31FE4C35C5B, 0x83552C1FD225BC9A, WorldScript::Source::CameraScan, "camera scan", 0x1144F83E82EFF87C },
    { 0x00F9C2C00972A0A9, 0xFF9006D9E16ABEF7, WorldScript::Source::CameraScan, "camera scan (surface)" },
    // The other hack activator commits its cooldown and forwards HackCompleted from this fork.
    { 0x0089C5F3ABF1E5F2, 0x2C761CCE6714B2ED, WorldScript::Source::CameraHack, "camera hack" },
    { 0x00A101BA0A3A4296, 0x6C0BF832238BA9BD, WorldScript::Source::ProgressFlag, "mission story completion" },
    { c_DartmoorScenario, 0x2A9BBAD124E5B27B, WorldScript::Source::ProgressFlag, "butler consulted" },
};

struct StoryState {
    uint64_t member;
    WorldScript::StoryTrack track;
    uint8_t stage;
    const char* name;
};

inline constexpr StoryState c_DartmoorStates[] = {
    { 0x0C294513A3E6FCB4, WorldScript::StoryTrack::StaffEscort, 1, "staff escorting 47" },
    { 0xDD71C9C6B952C149, WorldScript::StoryTrack::StaffEscort, 2, "staff escort complete" },
    { 0xADEF7D67A0618E90, WorldScript::StoryTrack::Butler, 1, "butler ready to receive 47" },
    { 0xA1B8F7C78003A6C0, WorldScript::StoryTrack::Butler, 2, "butler escorting 47 to the room" },
    { 0x98973C545F8F1D3E, WorldScript::StoryTrack::Butler, 3, "butler started the investigation" },
    { 0x34B00C99B0BD10C3, WorldScript::StoryTrack::Butler, 4, "butler escorting 47 to the office" },
};

} // namespace MissionGraph
