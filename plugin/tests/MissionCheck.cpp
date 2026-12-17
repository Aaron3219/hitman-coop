#include "MissionGraph.h"
#include "SceneKeys.h"
#include "StoryAuthority.h"

#include <algorithm>
#include <iostream>

// Reads numeric layout records produced by tools/check-mission.py. No SDK,
// pointers from the game, mission names or expected outcomes enter this process.
namespace {
struct Node {
    MissionGraph::Effects effects;
    MissionGraph::Relay relay = MissionGraph::Relay::None;
    uint64_t key = 0;
};

// Keep the recorded inputs and terminal decisions fixed. For host presses
// drop H entirely, then deliver the full result twice. Guest presses must
// receive and acknowledge G before the host may finish.
int Replay(bool guest) {
    struct Pair {
        StoryAuthority::Actor host, client;
        bool confirmed = false;
    };
    std::unordered_map<uint64_t, Pair> actors;
    int grants = 0, blocked = 0, results = 0;
    char kind;
    uint64_t id, key;
    uint32_t serial;
    while (std::cin >> kind) {
        if (!(std::cin >> id >> key >> serial) || !id)
            return 2;
        auto& [host, client, confirmed] = actors[id];
        if (kind == 'B') {
            if (!key)
                return 2;
            if (!host.Begin(key, guest, guest ? client.serial : host.serial)) {
                if (!host.prompt)
                    return 4;
                ++blocked;
            }
        }
        else if (kind == 'H') {
            if (confirmed || host.prompt != key || host.serial != serial)
                return 4;
            if (guest && (!client.Accept(key, true, serial) || !host.Acknowledge(key, serial)))
                return 4;
            confirmed = true;
            ++grants;
        }
        else if (kind == 'D' || kind == 'C') {
            if (!confirmed || serial != host.serial)
                return 4;
            key = host.prompt;
            const bool done = kind == 'D';
            host.Commit(key, serial, [done] { return done; });
            const auto snapshot = host.Result(key).Encode(id);
            int applied = 0;
            for (int copy = 0; copy < 2; ++copy) {
                std::istringstream batch(snapshot);
                std::string line;
                while (std::getline(batch, line)) {
                    const auto event = StoryAuthority::Message::Parse(line, false);
                    if (!event || event->actor != id)
                        return 4;
                    if (event->command == 'H')
                        client.Accept(event->request, false, event->serial);
                    else if (event->command != 'C' || !client.ObserveIdleCancellation(event->serial))
                        client.Commit(event->request, event->serial, [&] {
                            ++applied;
                            return event->command == 'D';
                        });
                }
            }
            if (client.prompt || client.serial != host.serial || applied != (guest || done ? 1 : 0) || (done && !client.completed))
                return 4;
            confirmed = false;
            ++results;
        }
        else
            return 2;
    }
    for (const auto& [actor, pair] : actors)
        if (pair.host.prompt || pair.client.prompt || pair.confirmed)
            return 4;
    if (!grants || grants != results)
        return 4;
    std::cout << grants << " grants, " << blocked << " blocked repeats, " << results << " results\n";
    return 0;
}
}

int main(int argc, char** argv) {
    if (argc == 2 && std::string_view(argv[1]) == "host")
        return Replay(false);
    if (argc == 2 && std::string_view(argv[1]) == "guest")
        return Replay(true);
    using namespace MissionGraph;
    uint64_t brick;
    int count, layout;
    if (!(std::cin >> brick >> count >> layout) || count < 1 || count > 500000 || layout < 0 || layout > 2)
        return 2;
    Wiring wiring;
    std::vector<uint64_t> live;
    for (int i = 0; i < count; ++i) {
        uint64_t id;
        if (!(std::cin >> id))
            return 2;
        wiring.subEntities.push_back({ id, false });
        live.push_back(id);
    }
    if (layout)
        std::reverse(live.begin(), live.end());
    if (layout == 2)
        live.push_back(0);
    const auto idAt = [&](int i) { return live[i]; };
    auto slots = wiring.FactoryIndices(live.size(), idAt);
    if (slots.empty())
        slots = wiring.MatchedSlots(live.size(), idAt);
    if (slots.empty() || std::ranges::find(slots, -1) != slots.end())
        return 3;
    std::vector<Node> nodes(live.size());
    OutcomeGraph graph;
    char kind;
    int a, b;
    while (std::cin >> kind) {
        if (!(std::cin >> a >> b) || a < 0 || a >= count || b < 0 || b >= count)
            return 2;
        auto& from = nodes[slots[a]];
        auto& to = nodes[slots[b]];
        if (kind == 'P' || kind == 'L') {
            const auto root = SceneKeys::Hop(SceneKeys::BrickKey(brick), live[slots[a]]);
            from.key = SceneKeys::WatchKey(SceneKeys::Hop(root, kind == 'P' ? c_TalkToActivated : c_TalkToLambicActivated));
        }
        else if (kind == 'S' || kind == 'B')
            from.effects.Add(&to, kind == 'S');
        else if (kind == 'F' || kind == 'R')
            from.relay = kind == 'F' ? Relay::Fork : Relay::Poll;
        else if (kind == 'C' || kind == 'I' || kind == 'O') {
            uint32_t src, dst;
            bool forkOutput;
            if (!(std::cin >> src >> dst >> forkOutput))
                return 2;
            graph.Wire({ &from, src, kind == 'I' ? Side::Input : Side::Output },
                { &to, dst, kind == 'O' ? Side::Output : Side::Input }, to.effects,
                from.relay, forkOutput, WorldScript::SceneCompleted(src));
        }
        else
            return 2;
    }
    if (!std::cin.eof())
        return 2;
    const auto scan = graph.CompletionOutputs();
    for (int i = 0; i < count; ++i) {
        const auto& prompt = nodes[slots[i]];
        if (!prompt.key)
            continue;
        std::cout << i << ' ' << prompt.key;
        for (auto* ptr : graph.PromptValues(&prompt, scan))
            std::cout << ' ' << live[static_cast<const Node*>(ptr) - nodes.data()];
        std::cout << '\n';
    }
}
