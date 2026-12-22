#pragma once

#include <cstdint>
#include <istream>
#include <string>
#include <vector>

#include "MissionWorld.h"

namespace coop::recording {

// A mission's state recorded over time, so a test can replay it into a game (the apply test,
// docs/sync-design.md): one game records what it holds while a player plays; the test bot, as the
// host, replays it into a fresh load of the same mission, and the guest applies it.
//
// The file is text, one record per line:
//   brick <brick key hex> <digest hex>
//   entry <key hex> <brick index> <kind: b, i or f>
//   v <seconds since the first read> <key hex> <value: integer, or a float for kind f>
// The first read writes every key at 0; later reads only what changed.

struct Change {
    double t = 0.0;
    uint64_t key = 0;
    state::Value value;
};

struct Recording {
    std::vector<catalogue::BrickDigest> bricks;
    std::vector<MissionCatalogueEntry> entries;
    std::vector<Change> changes; // in time order
};

// Writes what the game holds, read every so often.
class Recorder {
public:
    // The catalogue: its lines, once.
    std::string Begin(const std::vector<catalogue::BrickDigest>& p_Bricks, const std::vector<MissionCatalogueEntry>& p_Entries);
    // One read of every value, in the catalogue's order: the lines of what changed since the last.
    std::string Read(double p_Now, const std::vector<state::Value>& p_Values);
    uint64_t Changes() const { return m_Changes; }

private:
    std::vector<MissionCatalogueEntry> m_Entries;
    std::vector<state::Value> m_Last;
    bool m_First = true;
    double m_Start = 0.0;
    uint64_t m_Changes = 0;
};

// False, with the line that is wrong, if the text is not a recording.
bool Parse(std::istream& p_In, Recording& p_Out, std::string& p_Error);

// A mission world that plays a recording back: the catalogue as recorded, and each value as it was
// at the timeline's position, until something else sets it.
class ReplayWorld final : public IMissionWorld {
public:
    void Load(Recording p_Recording);
    bool Loaded() const { return m_Loaded; }
    // The timeline starts (or goes on) at this time; before, every value is as first read.
    void Play(double p_Now);
    void Pause(double p_Now);
    // Every change up to the timeline's position now.
    void Advance(double p_Now);
    double Position(double p_Now) const;
    double Length() const { return m_Recording.changes.empty() ? 0.0 : m_Recording.changes.back().t; }
    size_t Played() const { return m_Next; }
    size_t Total() const { return m_Recording.changes.size(); }

    bool MissionCatalogue(std::vector<catalogue::BrickDigest>& p_Bricks, std::vector<MissionCatalogueEntry>& p_Entries) override;
    bool ReadMissionValues(std::vector<state::Value>& p_Values) override;
    // The partner's: the host's values as the guest, or what the guest offers as the host.
    ApplyOutcome ApplyMissionValue(size_t p_Entry, const state::Value& p_Value, state::Value& p_ReadBack) override;
    // This mission's own change of a value. False if it has no such key.
    bool Set(uint64_t p_Key, int64_t p_Value);
    // The guest's acts: answered as told, and kept for the log. They change nothing in the recording.
    ActResult PerformAct(const MissionAct& p_Act) override {
        performed.push_back(p_Act);
        return accept ? ActResult::Done : ActResult::Impossible;
    }
    bool accept = true; // the partner's acts and values
    std::vector<MissionAct> performed;

private:
    void PlayUpTo(double p_Position);

    Recording m_Recording;
    std::vector<state::Value> m_Values;
    std::vector<size_t> m_Index; // per change, its entry
    bool m_Loaded = false;
    bool m_Playing = false;
    double m_PlayedBefore = 0.0; // timeline seconds before the current play
    double m_PlayStart = 0.0;
    size_t m_Next = 0;
};

} // namespace coop::recording
