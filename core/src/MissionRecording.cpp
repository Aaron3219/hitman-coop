#include "coop/MissionRecording.h"

#include <cstdio>
#include <sstream>
#include <unordered_map>

namespace coop::recording {
namespace {
char KindChar(state::Value::Kind p_Kind) {
    return p_Kind == state::Value::Kind::Int ? 'i' : 'b';
}

std::string ValueLine(double p_T, uint64_t p_Key, const state::Value& p_Value) {
    char s_Line[96];
    std::snprintf(s_Line, sizeof(s_Line), "v %.3f %016llx %lld\n", p_T, static_cast<unsigned long long>(p_Key), static_cast<long long>(p_Value.i));
    return s_Line;
}
}

std::string Recorder::Begin(const std::vector<catalogue::BrickDigest>& p_Bricks, const std::vector<MissionCatalogueEntry>& p_Entries) {
    m_Entries = p_Entries;
    m_Last.clear();
    m_First = true;
    m_Changes = 0;
    std::string s_Out;
    char s_Line[96];
    for (const auto& b : p_Bricks) {
        std::snprintf(s_Line, sizeof(s_Line), "brick %016llx %016llx\n", static_cast<unsigned long long>(b.brick),
            static_cast<unsigned long long>(b.digest));
        s_Out += s_Line;
    }
    for (const auto& e : p_Entries) {
        std::snprintf(s_Line, sizeof(s_Line), "entry %016llx %u %c\n", static_cast<unsigned long long>(e.key), e.brick, KindChar(e.kind));
        s_Out += s_Line;
    }
    return s_Out;
}

std::string Recorder::Read(double p_Now, const std::vector<state::Value>& p_Values) {
    std::string s_Out;
    if (p_Values.size() != m_Entries.size())
        return s_Out;
    if (m_First) {
        m_Start = p_Now;
        m_Last.assign(p_Values.size(), state::Value {});
    }
    const double s_T = p_Now - m_Start;
    for (size_t i = 0; i < p_Values.size(); ++i) {
        if (!m_First && p_Values[i] == m_Last[i])
            continue;
        m_Last[i] = p_Values[i];
        s_Out += ValueLine(s_T, m_Entries[i].key, p_Values[i]);
        ++m_Changes;
    }
    m_First = false;
    return s_Out;
}

bool Parse(std::istream& p_In, Recording& p_Out, std::string& p_Error) {
    p_Out = {};
    std::unordered_map<uint64_t, state::Value::Kind> s_Kinds;
    std::string s_Line;
    size_t s_Number = 0;
    double s_LastT = 0.0;
    const auto Fail = [&](const char* p_Why) {
        p_Error = "line " + std::to_string(s_Number) + ": " + p_Why;
        return false;
    };
    while (std::getline(p_In, s_Line)) {
        ++s_Number;
        if (!s_Line.empty() && s_Line.back() == '\r')
            s_Line.pop_back();
        if (s_Line.empty())
            continue;
        std::istringstream s_In(s_Line);
        std::string s_Tag;
        s_In >> s_Tag;
        if (s_Tag == "brick") {
            catalogue::BrickDigest b;
            if (!(s_In >> std::hex >> b.brick >> b.digest))
                return Fail("a brick needs its key and digest");
            p_Out.bricks.push_back(b);
        }
        else if (s_Tag == "entry") {
            MissionCatalogueEntry e;
            char s_Kind = 0;
            if (!(s_In >> std::hex >> e.key >> std::dec >> e.brick >> s_Kind) || e.brick >= p_Out.bricks.size())
                return Fail("an entry needs its key, a known brick and its kind");
            if (s_Kind != 'b' && s_Kind != 'i')
                return Fail("an entry's kind is b or i");
            e.kind = s_Kind == 'i' ? state::Value::Kind::Int : state::Value::Kind::Bool;
            if (!s_Kinds.emplace(e.key, e.kind).second)
                return Fail("an entry's key twice");
            p_Out.entries.push_back(e);
        }
        else if (s_Tag == "v") {
            Change c;
            std::string s_Value;
            if (!(s_In >> c.t >> std::hex >> c.key >> s_Value))
                return Fail("a value needs its time, key and value");
            const auto s_Kind = s_Kinds.find(c.key);
            if (s_Kind == s_Kinds.end())
                return Fail("a value for a key not in the catalogue");
            if (c.t < s_LastT)
                return Fail("values out of time order");
            s_LastT = c.t;
            try {
                const long long s_Read = std::stoll(s_Value);
                c.value = s_Kind->second == state::Value::Kind::Int ? state::Value::Int(s_Read) : state::Value::Bool(s_Read != 0);
            }
            catch (...) {
                return Fail("a value that is not a number");
            }
            p_Out.changes.push_back(c);
        }
        else {
            return Fail("unknown record");
        }
    }
    return true;
}

void ReplayWorld::Load(Recording p_Recording) {
    m_Recording = std::move(p_Recording);
    std::unordered_map<uint64_t, size_t> s_Index;
    for (size_t i = 0; i < m_Recording.entries.size(); ++i)
        s_Index.emplace(m_Recording.entries[i].key, i);
    m_Values.assign(m_Recording.entries.size(), state::Value {});
    for (size_t i = 0; i < m_Recording.entries.size(); ++i)
        m_Values[i].kind = m_Recording.entries[i].kind;
    m_Index.clear();
    for (const auto& c : m_Recording.changes)
        m_Index.push_back(s_Index.at(c.key));
    m_Loaded = true;
    m_Playing = false;
    m_PlayedBefore = 0.0;
    m_Next = 0;
    PlayUpTo(0.0); // the first read
}

void ReplayWorld::Play(double p_Now) {
    if (m_Playing)
        return;
    m_Playing = true;
    m_PlayStart = p_Now;
}

void ReplayWorld::Pause(double p_Now) {
    if (!m_Playing)
        return;
    m_PlayedBefore = Position(p_Now);
    m_Playing = false;
}

double ReplayWorld::Position(double p_Now) const {
    return m_PlayedBefore + (m_Playing ? p_Now - m_PlayStart : 0.0);
}

void ReplayWorld::Advance(double p_Now) {
    if (m_Loaded)
        PlayUpTo(Position(p_Now));
}

void ReplayWorld::PlayUpTo(double p_Position) {
    while (m_Next < m_Recording.changes.size() && m_Recording.changes[m_Next].t <= p_Position) {
        m_Values[m_Index[m_Next]] = m_Recording.changes[m_Next].value;
        ++m_Next;
    }
}

bool ReplayWorld::MissionCatalogue(std::vector<catalogue::BrickDigest>& p_Bricks, std::vector<MissionCatalogueEntry>& p_Entries) {
    if (!m_Loaded)
        return false;
    p_Bricks = m_Recording.bricks;
    p_Entries = m_Recording.entries;
    return true;
}

bool ReplayWorld::ReadMissionValues(std::vector<state::Value>& p_Values) {
    if (!m_Loaded)
        return false;
    p_Values = m_Values;
    return true;
}

ApplyOutcome ReplayWorld::ApplyMissionValue(size_t p_Entry, const state::Value& p_Value, state::Value& p_ReadBack) {
    if (p_Entry >= m_Values.size())
        return ApplyOutcome::Gone;
    const bool s_Already = m_Values[p_Entry] == p_Value;
    if (accept)
        m_Values[p_Entry] = p_Value;
    p_ReadBack = m_Values[p_Entry];
    return s_Already ? ApplyOutcome::Already : accept ? ApplyOutcome::Applied : ApplyOutcome::Refused;
}

bool ReplayWorld::Set(uint64_t p_Key, int64_t p_Value) {
    for (size_t i = 0; i < m_Values.size(); ++i)
        if (m_Recording.entries[i].key == p_Key) {
            m_Values[i].i = p_Value;
            return true;
        }
    return false;
}

} // namespace coop::recording
