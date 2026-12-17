#pragma once

#include <fstream>
#include <sstream>
#include "../tests/FakeWorld.h"

// Local test build only. real30.bin is the fixed x64 Dartmoor capture, not a network format.
class DragReplay {
    struct Frame {
        double time;
        coop::Transform player;
        coop::Pose pose;
        FakeWorld::BodyFrame body;
    };
    std::vector<Frame> frames;
    std::vector<int16_t> parents;
    coop::Vec3 origin;
    coop::Quat yaw;
    uint64_t id = 0;
    double start = 0;
    bool playing = false;
    uint64_t recording = 0;
    double captureStart = 0;

    // Keep the avatar and the hand-local body from the same playback tick.
    // The test file uses the same bounded codecs as the actual session.
    bool Save(std::ostream& out) const {
        using namespace coop;
        if (frames.empty() || frames.back().time < 2.)
            return false;
        auto write = [&](const auto& msg) {
            const auto bytes = Encode(msg);
            const auto n = static_cast<uint16_t>(bytes.size());
            out.write(reinterpret_cast<const char*>(&n), sizeof(n));
            out.write(reinterpret_cast<const char*>(bytes.data()), n);
        };
        out.write("DR45", 4);
        const auto count = static_cast<uint32_t>(frames.size());
        out.write(reinterpret_cast<const char*>(&count), sizeof(count));
        write(MsgSkeleton { parents });
        for (const auto& f : frames) {
            const auto ms = static_cast<uint32_t>(std::lround(1000 * f.time));
            write(MsgAvatarState { 1, ms, f.player });
            write(MsgPose { 1, ms, f.pose });
            write(MsgBody { 1, 1, f.body.change, ms, MsgBody::Motion, f.body.pose });
        }
        return bool(out.flush());
    }

    bool Read(std::istream& in) {
        using namespace coop;
        auto read = [&](auto& msg) {
            uint16_t n = 0;
            if (!in.read(reinterpret_cast<char*>(&n), sizeof(n)) || !n || n > kMaxMessageSize)
                return false;
            std::vector<uint8_t> bytes(n);
            return in.read(reinterpret_cast<char*>(bytes.data()), n) && Decode(bytes, msg);
        };
        char magic[4];
        uint32_t count = 0;
        MsgSkeleton rig;
        // DR44's boolean contact is exactly mode 1 of the DR45 codec.
        if (!in.read(magic, 4))
            return false;
        const bool legacy = std::string(magic, 4) == "DR44";
        if ((!legacy && std::string(magic, 4) != "DR45") ||
            !in.read(reinterpret_cast<char*>(&count), sizeof(count)) || count < 2 || count > 3200 ||
            !read(rig) || rig.parents.empty())
            return false;
        std::vector<Frame> clip;
        for (uint32_t i = 0; i < count; ++i) {
            MsgAvatarState a;
            MsgPose p;
            MsgBody b;
            if (!read(a) || !read(p) || !read(b) || a.timeMs != p.timeMs || a.timeMs != b.timeMs ||
                a.timeMs > 31000 || p.pose.rotations.size() != rig.parents.size() ||
                !b.change.dead || b.change.phase != BodyPhase::Dragging || !b.pose.dragContact || (legacy && b.pose.dragAnchor))
                return false;
            const double t = a.timeMs * .001;
            if (i == 0 ? t != 0 : (t <= clip.back().time || t - clip.back().time > .3 ||
                b.change.id != clip.front().body.change.id || b.change.grip.limb != clip.front().body.change.grip.limb ||
                b.pose.rotations.size() != clip.front().body.pose.rotations.size()))
                return false;
            clip.push_back({ t, a.xf, std::move(p.pose), { b.change, std::move(b.pose), {} } });
        }
        if (clip.back().time < 2. || in.peek() != EOF)
            return false;
        frames = std::move(clip);
        parents = std::move(rig.parents);
        return true;
    }

    void Capture(const FakeWorld& world, double now) {
        if (!frames.empty() && now - captureStart - frames.back().time < .01)
            return;
        for (const auto& b : world.peerBodyFrames) {
            if (b.change.id != recording || !b.change.dead || b.change.phase != coop::BodyPhase::Dragging ||
                !world.remoteShown || world.remoteSkeleton.empty() ||
                world.remotePose.rotations.size() != world.remoteSkeleton.size())
                continue;
            if (!b.pose.dragContact) {
                if (frames.empty() && !b.pose.rotations.empty())
                    std::puts("WAITING FOR CONTACT");
                continue;
            }
            if (frames.empty()) {
                captureStart = now;
                parents = world.remoteSkeleton;
                std::puts(b.pose.dragAnchor ? "CAPTURE START NATIVE" : "CAPTURE START PAIRED");
            }
            if (world.remoteSkeleton == parents && now - captureStart < 30.)
                frames.push_back({ now - captureStart, world.remoteXf, world.remotePose, b });
            break;
        }
        if (frames.empty() || (now - captureStart - frames.back().time < .85 && now - captureStart < 30.))
            return;
        recording = 0;
        std::ofstream out("paired45.tmp", std::ios::binary);
        const bool ok = Save(out);
        out.close();
        if (ok && out)
            std::printf("CAPTURED %zu %.2f\n", frames.size(), frames.back().time);
        else
            std::puts("CAPTURE ERROR");
    }

    coop::Vec3 Place(coop::Vec3 v) const {
        return origin + coop::Rotate(yaw, v - frames.front().body.change.xf.pos);
    }

public:
    bool LoadPaired(const char* path) {
        std::ifstream in(path, std::ios::binary);
        return Read(in);
    }

    bool CheckCodec() {
        // Feed the old fixture through the recorder with one known offset.
        // Keep this test in memory so it cannot overwrite a user's recording.
        FakeWorld world("probe");
        world.remoteShown = true;
        world.remoteSkeleton = parents;
        DragReplay recorder;
        recorder.recording = frames.front().body.change.id;
        for (const auto& f : frames) {
            world.remoteXf = f.player;
            world.remotePose = f.pose;
            world.peerBodyFrames = { f.body };
            world.peerBodyFrames.front().pose.dragContact = coop::Transform { { .07f, -.03f, .04f }, {} };
            world.peerBodyFrames.front().pose.dragAnchor = coop::Transform { { .06f, -.02f, .05f }, {} };
            recorder.Capture(world, f.time);
        }
        std::stringstream stream;
        DragReplay decoded;
        if (!recorder.Save(stream) || !decoded.Read(stream) || decoded.frames.size() != recorder.frames.size())
            return false;
        decoded.Command("stage ab1ad92291ea5877", world, 0, std::printf);
        decoded.Command("play 52 -108 -0.2", world, 1, std::printf);
        decoded.Tick(world, 2.);
        const auto& grip = world.localBodyPose.dragContact;
        if (!grip || coop::Distance(grip->pos, { .07f, -.03f, .04f }) >= .002f)
            return false;
        const auto& anchor = world.localBodyPose.dragAnchor;
        if (!anchor || coop::Distance(anchor->pos, { .06f, -.02f, .05f }) >= .002f)
            return false;
        // The game can provide a paired contact without a native target.
        // Recording and replay must exercise that same fallback.
        for (auto& f : recorder.frames)
            f.body.pose.dragAnchor.reset();
        std::stringstream paired;
        DragReplay fallback;
        if (!recorder.Save(paired) || !fallback.Read(paired) ||
            !fallback.frames.front().body.pose.dragContact || fallback.frames.front().body.pose.dragAnchor)
            return false;
        auto bytes = stream.str();
        bytes.pop_back();
        std::istringstream truncated(bytes);
        return !decoded.Read(truncated);
    }

    bool Load(const char* path) {
        static_assert(sizeof(coop::BodyChange) == 120);
        std::ifstream file(path, std::ios::binary);
        auto read = [&](auto& value) { file.read(reinterpret_cast<char*>(&value), sizeof(value)); };
        auto array = [&](auto& list) {
            size_t n = 0;
            read(n);
            if (n != 233)
                return false;
            list.resize(n);
            return bool(file.read(reinterpret_cast<char*>(list.data()), n * sizeof(list[0])));
        };
        frames.resize(919);
        for (auto& f : frames) {
            coop::Vec3 unused;
            read(f.time);
            read(f.player);
            read(unused);
            read(f.body.change);
            read(f.body.avatar);
            if (!array(parents) || !f.body.change.grip.joints ||
                f.body.change.grip.limb != coop::DragLimb::LeftFoot)
                return false;
            for (auto* p : { &f.pose, &f.body.pose }) {
                read(p->rootPos);
                read(p->pelvisPos);
                if (!array(p->rotations))
                    return false;
            }
        }
        return frames.back().time > 12 && frames.back().time < 13;
    }

    template<class Log>
    void Command(const std::string& command, FakeWorld& world, double now, Log log) {
        using namespace coop;
        unsigned long long actor = 0;
        Vec3 at;
        if ((command == "paired" || command == "paired44") && !playing && !recording && !id) {
            log(LoadPaired(command == "paired" ? "paired45.bin" : "paired44.bin") ? "PAIRED READY" : "PAIRED ERROR");
        }
        else if (!playing && !id && sscanf_s(command.c_str(), "record %llx", &actor) == 1 && actor) {
            recording = actor;
            frames.clear();
            log("RECORD READY");
        }
        else if (!playing && !recording && !frames.empty() && world.remoteShown &&
                 sscanf_s(command.c_str(), "stage %llx", &actor) == 1 && actor) {
            id = actor;
            const auto host = world.remoteXf;
            // Rotate the walk across the player's view. Only world-space
            // data changes; the two skeletons stay in their captured frames.
            const float angle = std::atan2(host.rot.z, host.rot.w);
            const Quat facing { 0, 0, std::sin(angle), std::cos(angle) };
            yaw = Normalize(Multiply(facing, Quat { 0, 0, .70710678f, .70710678f }));
            origin = host.pos + Rotate(facing, { -1.35f, -4.8f, frames.front().body.change.xf.pos.z - frames.front().player.pos.z });
            log("STAGE %.3f %.3f %.3f", origin.x, origin.y, origin.z);
        }
        else if (!playing && id && sscanf_s(command.c_str(), "play %f %f %f", &at.x, &at.y, &at.z) == 3) {
            origin = at;
            start = now;
            playing = true;
            log("PLAY %016llx %.2f", id, frames.back().time);
        }
        else if (command == "release" && playing) {
            if (!world.heldBodies.empty()) {
                auto c = world.heldBodies.front();
                c.phase = BodyPhase::Released;
                c.grip = {};
                world.bodyChanges.push_back({ c });
            }
            playing = false;
            id = 0;
            world.heldBodies.clear();
            world.heldBody = 0;
            world.localBodyPose = {};
            world.pose = {};
            log("RELEASE");
        }
    }

    void Tick(FakeWorld& world, double now) {
        using namespace coop;
        if (recording)
            Capture(world, now);
        world.peerBodyFrames.clear();
        world.peerLooseBodies.clear();
        world.peerBodyKeyframes.clear();
        if (!world.remoteShown)
            return;
        if (!id) {
            world.player = world.remoteXf;
            world.player.pos = world.player.pos + Rotate(world.player.rot, {0, 5, 0});
            return;
        }
        const double duration = frames.back().time;
        const double t = playing ? duration - std::abs(std::fmod(std::max(0., now - start), 2*duration) - duration) : 0.;
        auto it = std::upper_bound(frames.begin(), frames.end(), t, [](double v, const Frame& f) { return v < f.time; });
        const auto& f = it == frames.begin() ? frames.front() : *std::prev(it);
        world.player = { Place(f.player.pos), Normalize(Multiply(yaw, f.player.rot)) };
        world.pose = f.pose;
        world.skeleton = parents;
        if (!playing)
            return;
        auto c = f.body.change;
        c.id = id;
        c.xf = { Place(c.xf.pos), Normalize(Multiply(yaw, c.xf.rot)) };
        c.grip.rotation = Normalize(Multiply(yaw, c.grip.rotation));
        if (c.grip.joints) {
            auto& j = *c.grip.joints;
            j = { Place(j.hip), Place(j.chest), Place(j.head) };
        }
        world.localBodyPose = f.body.pose;
        if (!world.heldBody)
            world.bodyChanges.push_back({ c });
        world.heldBody = id;
        world.heldBodies = { c };
    }
};
