#pragma once

#include "Protocol.h"

namespace coop {

// Reject missing rigs and bodies left on another floor. Don't create a
// long physics spring across a teleport or a stale avatar sample.
inline bool ValidDragTarget(DragLimb limb, Transform contact, Vec3 body, Vec3 remoteBody) {
    return limb > DragLimb::None && limb < DragLimb::Count &&
        Distance(contact.pos, body) < 3.f && Distance(contact.pos, remoteBody) < 3.f &&
        std::abs(Dot(contact.rot, contact.rot) - 1.f) < 0.01f;
}

// Both samples come from the evaluated linked meshes. The origin is between
// the two hands; the right hand gives a continuous orientation even when
// the hands touch. Do not solve a new pose or force the ankle to the origin.
inline Transform InDragFrame(Transform frame, Transform world) {
    const auto inv = Conjugate(frame.rot);
    return { Rotate(inv, world.pos - frame.pos), Normalize(Multiply(inv, world.rot)) };
}

inline Transform FromDragFrame(Transform frame, Transform local) {
    return { frame.pos + Rotate(frame.rot, local.pos), Normalize(Multiply(frame.rot, local.rot)) };
}

inline bool CaptureDragPose(Pose& world, Transform hands, Transform limb,
    std::optional<Transform> native = {}) {
    if (world.rotations.size() < 2)
        return false;
    const auto contact = InDragFrame(hands, limb);
    const auto root = InDragFrame(hands, { world.rootPos, world.rotations.front() });
    if (!(Length(contact.pos) <= 1.5f && Length(root.pos) <= 4.f))
        return false;
    world.dragContact = contact;
    world.dragAnchor.reset();
    if (native && Distance(native->pos, limb.pos) < .5f && Distance(native->pos, hands.pos) < 1.5f) {
        // A position-only solver update still gives us a pivot. Never send
        // an invalid quaternion or replace the evaluated limb with identity.
        if (!(std::abs(Dot(native->rot, native->rot) - 1.f) < .02f))
            native->rot = limb.rot;
        world.dragAnchor = InDragFrame(hands, *native);
    }
    world.rootPos = root.pos;
    world.rotations.front() = root.rot;
    return true;
}

// The root is active, Morpheme child rotations are parent-to-bone.
inline Quat DragJointRotation(Quat parent, Quat stored) {
    return Normalize(Multiply(parent, Conjugate(stored)));
}

// A verified path from a model joint to the pelvis. No game pointers.
struct BodyJointPath {
    std::array<uint16_t, 24> path {};
    size_t count = 0;
    bool Bind(const std::vector<int32_t>& parents, int32_t joint) {
        count = 0;
        while (joint > 0) {
            if (static_cast<size_t>(joint) >= parents.size() || joint >= kMaxPoseBones ||
                count == path.size() || parents[joint] < 0 || parents[joint] >= joint) {
                count = 0;
                return false;
            }
            path[count++] = static_cast<uint16_t>(joint);
            joint = parents[joint];
        }
        if (count < 2 || path[count - 1] != 1)
            count = 0;
        return count != 0;
    }

    // Current bone lengths and inverse child rotations, in model space.
    template<class Joint>
    std::optional<Vec3> Position(size_t bones, Transform root, Joint joint) const {
        if (!count || count > path.size())
            return {};
        Vec3 offset {};
        for (size_t i = 0; i < count; ++i) {
            if (path[i] >= bones)
                return {};
            const auto part = joint(path[i]);
            offset = part.pos + Rotate(Conjugate(part.rot), offset);
        }
        return root.pos + Rotate(root.rot, offset);
    }
};

struct DragPin : BodyJointPath {
    Vec3 target;
    template<class Joint>
    std::optional<Vec3> Root(size_t bones, Transform root, Joint joint) const {
        const auto offset = Position(bones, { {}, root.rot }, joint);
        if (!offset)
            return {};
        const auto corrected = target - *offset;
        if (!(Distance(corrected, root.pos) < .5f))
            return {};
        return corrected;
    }
};

// Fallback when no native movement sample is available.
// All inputs are from one *uncorrected* avatar sample in world space.
// Move the two hands as a pair so their spacing, wrist orientation and
// finger curl survive retargeting. The dragged skeleton is read-only.
struct DragArm {
    Transform clavicle;
    Transform shoulder, elbow, wrist;
    Vec3 thumb, middle, index, little;

    Vec3 Grip() const { return (thumb + middle) * .5f; }
};

struct DragArmPose {
    Quat shoulder, elbow, wrist; // Morpheme parent-to-child rotations
    Vec3 reached;
    Quat clavicleWorld;
};

inline std::optional<DragArmPose> ReachDragGrip(const DragArm& arm, Vec3 shift) {
    const auto upper = arm.elbow.pos - arm.shoulder.pos;
    const auto lower = arm.wrist.pos - arm.elbow.pos;
    const auto target = arm.wrist.pos + shift;
    const float a = Length(upper), b = Length(lower);
    if (!(a > .1f && b > .1f && a < .6f && b < .6f && Length(shift) < .3f))
        return {};
    const auto turn = [](Vec3 from, Vec3 to) {
        return Normalize({ from.y * to.z - from.z * to.y, from.z * to.x - from.x * to.z,
            from.x * to.y - from.y * to.x, Length(from) * Length(to) + Dot(from, to) });
    };
    auto origin = arm.shoulder.pos;
    auto parent = arm.clavicle.rot;
    // At full reach let the shoulder follow, using the smallest possible
    // clavicle swing. Never lengthen an arm or move the NPC to make it fit.
    if (Distance(target, origin) > a + b) {
        const auto collar = origin - arm.clavicle.pos;
        const auto line = target - arm.clavicle.pos;
        const float r = Length(collar), s = Length(line);
        if (r > .02f && r < .35f && s > .01f) {
            const auto dir = line * (1.f / s);
            const auto off = collar - dir * Dot(collar, dir);
            const float along = std::clamp((s*s + r*r - (a+b)*(a+b)) / (2.f*s), -r, r);
            if (Length(off) > .0001f) {
                const auto next = dir * along + off * (std::sqrt(std::max(0.f, r*r - along*along)) / Length(off));
                const auto swing = turn(collar, next);
                // Bound the shoulder excursion during pickup and release.
                const auto limited = Nlerp({}, swing, std::min(1.f, .55f / std::max(.001f, AngleBetween({}, swing))));
                parent = Normalize(Multiply(limited, parent));
                origin = arm.clavicle.pos + Rotate(limited, collar);
            }
        }
    }
    const auto reach = target - origin;
    const auto original = upper + lower;
    const float d = Length(reach);
    if (!(d > .01f && Length(original) > .01f && Dot(original, reach) > 0.f))
        return {};
    const auto axis = reach * (1.f / d);
    // Rotate the original elbow plane along with the reach vector.
    auto bend = Rotate(turn(original, reach), upper);
    bend = bend - axis * Dot(bend, axis);
    const float radius = std::clamp(d, std::abs(a - b) + .00001f, a + b);
    const float x = (a * a - b * b + radius * radius) / (2.f * radius);
    const float y = std::sqrt(std::max(0.f, a * a - x * x));
    if (Length(bend) < .0001f)
        bend = upper - axis * Dot(upper, axis);
    if (Length(bend) < .0001f) {
        const auto across = arm.little - arm.index;
        bend = across - axis * Dot(across, axis);
    }
    if (Length(bend) < .0001f && y > .0002f)
        return {};
    bend = axis * x + bend * (y / std::max(.0001f, Length(bend)));
    const auto fore = axis * radius - bend;
    if (!(Dot(upper, bend) > 0.f && Dot(lower, fore) > 0.f))
        return {};
    const auto shoulder = Normalize(Multiply(turn(upper, bend), arm.shoulder.rot));
    const auto elbow = Normalize(Multiply(turn(lower, fore), arm.elbow.rot));
    return DragArmPose {
        Normalize(Multiply(Conjugate(shoulder), parent)),
        Normalize(Multiply(Conjugate(elbow), shoulder)),
        Normalize(Multiply(Conjugate(arm.wrist.rot), elbow)),
        origin + bend + fore * (b / Length(fore)), parent
    };
}

// Seat both palms around the distal part of the shin or forearm. Keep
// enough room for both hands on the joint side, using their actual breadth.
inline std::optional<Vec3> DragGripPoint(const DragArm& left, const DragArm& right, Vec3 end, Vec3 toParent) {
    const float length = Length(toParent);
    const float a = Distance(left.index, left.little), b = Distance(right.index, right.little);
    if (!(length > .1f && length < .8f && a > .015f && a < .14f && b > .015f && b < .14f &&
          Distance(left.Grip(), right.Grip()) < .3f))
        return {};
    const float width = .5f * (a + b);
    const auto axis = toParent * (1.f / length);
    const float inset = .5f * (width + std::abs(Dot(right.Grip() - left.Grip(), axis)));
    if (2.f * inset > length)
        return {};
    return end + axis * inset;
}

// A midpoint can be perfectly centred while both palms miss the limb.
// Keep the signed spacing along the shin/forearm, removing only the
// perpendicular separation. The two corrections cancel at the midpoint.
inline Vec3 DragPalmCorrection(Vec3 left, Vec3 right, Vec3 limb) {
    const auto half = (right - left) * .5f;
    const auto length2 = Dot(limb, limb);
    if (!(length2 > .01f && length2 < .64f && Length(half) < .15f))
        return {};
    return half - limb * (Dot(half, limb) / length2);
}

inline Vec3 DragPalmContact(Vec3 palm, Vec3 end, Vec3 parent) {
    const auto segment = parent - end;
    const float t = Dot(palm - end, segment) / std::max(.000001f, Dot(segment, segment));
    return end + segment * std::clamp(t, 0.f, 1.f);
}

inline float DragPalmDistance(Vec3 palm, Vec3 end, Vec3 parent) {
    return Distance(palm, DragPalmContact(palm, end, parent));
}

// Each palm has its own contact. Limit the shared displacement together
// so reaching the end of one arm cannot split the grip.
inline std::optional<std::array<DragArmPose, 2>> ReachDragPair(const DragArm& left, const DragArm& right, Vec3 shift,
    Vec3 palmCorrection = {}) {
    const auto length = Length(shift);
    if (!(length < .3f))
        return {};
    // When one wrist is already fully extended, moving the palms
    // sideways may require bringing the limb closer to both shoulders.
    // Translate both targets by the larger reach deficit, keeping their
    // separation fixed. The residual below moves the NPC by that amount.
    if (Length(palmCorrection) > .0005f) {
        auto step = shift;
        for (int i = 0; i < 4; ++i) {
            const auto dl = step + palmCorrection, dr = step - palmCorrection;
            auto l = ReachDragGrip(left, dl);
            auto r = ReachDragGrip(right, dr);
            if (!l || !r)
                break;
            const auto el = l->reached - (left.wrist.pos + dl);
            const auto er = r->reached - (right.wrist.pos + dr);
            const auto error = Length(el) > Length(er) ? el : er;
            if (Length(error) <= .0005f)
                return std::array { *l, *r };
            step = step + error;
            if (!(Distance(step, shift) < .3f))
                break;
        }
    }
    std::optional<std::array<DragArmPose, 2>> best;
    float low = 0.f, high = 1.f;
    for (float scale = 1.f; ; scale = .5f * (low + high)) {
        const auto step = shift * scale;
        const auto dl = step + palmCorrection, dr = step - palmCorrection;
        auto l = ReachDragGrip(left, dl);
        auto r = ReachDragGrip(right, dr);
        if (l && r && Distance(l->reached, left.wrist.pos + dl) <= .0005f &&
            Distance(r->reached, right.wrist.pos + dr) <= .0005f) {
            best = std::array { *l, *r };
            low = scale;
        }
        else
            high = scale;
        if ((high - low) * length <= .001f)
            return best;
    }
}

// Both palms move with their wrists because the arm solve preserves wrist
// orientation. Only shift the body by the part of the reach the arms missed.
// Keep the body-side point on the shin/forearm, not on the ankle/wrist pivot.
inline Vec3 DragGripResidual(Vec3 requested, Vec3 wristMidpoint, Vec3 leftReached, Vec3 rightReached) {
    return (leftReached + rightReached) * .5f - wristMidpoint - requested;
}

// Two independent corrections can turn a trailing torso as well as translate
// it. The head guides the upper torso, never a direct impulse on the neck.
struct DragImpulses {
    Vec3 hip, chest;
};

class DragCorrection {
public:
    DragImpulses Step(const DragGrip& grip, const BodyJoints& local, Vec3 localOrigin, Vec3 remoteOrigin, float dt) {
        if (!grip.joints || grip.limb == DragLimb::None || grip.limb >= DragLimb::Count ||
            !local.Valid(localOrigin) || !grip.joints->Valid(remoteOrigin) ||
            !(Distance(local.hip, grip.joints->hip) < 2.5f && Distance(local.head, grip.joints->head) < 2.5f)) {
            *this = {};
            return {};
        }

        const auto hip = grip.joints->hip - local.hip;
        const auto chest = Lerp(grip.joints->chest - local.chest, grip.joints->head - local.head, 0.25f);
        // Never differentiate across a pickup, missing sample or frame stall.
        if (m_Limb != grip.limb || !(dt > 0.f && dt <= 0.1f)) {
            m_Limb = grip.limb;
            m_Hip = { hip };
            m_Chest = { chest };
            return {};
        }
        return { m_Hip.Step(hip, dt, 55.f), m_Chest.Step(chest, dt, 40.f) };
    }

private:
    struct Point {
        Vec3 previous, rate;

        Vec3 Step(Vec3 error, float dt, float limit) {
            // Dampen relative movement, so two bodies travelling together
            // don't get braked. Ignore small differences in the physics solvers.
            const auto delta = error - previous;
            previous = error;
            const float distance = Length(error);
            constexpr float tolerance = 0.035f;
            if (distance <= tolerance || Length(delta) > 0.5f) {
                rate = {};
                return {};
            }
            rate = Lerp(rate, delta * (1.f / dt), 1.f - std::exp(-dt / 0.08f));
            const auto force = error * (240.f * (1.f - tolerance / distance)) + rate * 90.f;
            const float magnitude = Length(force);
            if (!(magnitude > 0.f && std::isfinite(magnitude)))
                return {};
            return force * (std::min(dt, 1.f / 30.f) * std::min(1.f, limit / magnitude));
        }
    };
    Point m_Hip {}, m_Chest {};
    DragLimb m_Limb = DragLimb::None;
};

// If the animator is asleep at a reliable endpoint, move the last world
// sample with the physics origin. Its relative rotations stay unchanged.
inline void ShiftWorldPose(Pose& pose, Vec3 delta) {
    pose.rootPos = pose.rootPos + delta;
    if (pose.joints) {
        pose.joints->hip = pose.joints->hip + delta;
        pose.joints->chest = pose.joints->chest + delta;
        pose.joints->head = pose.joints->head + delta;
    }
}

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
        p_Body.closing = false;
        if (p_Body.container)
            p_Body.overEdge = false;
        m_Latest = p_Body;
        return true;
    }

    bool Observe(const BodyChange& p_Body, double p_Now) {
        if (m_ConfirmedHidden)
            return false;

        if (p_Body.Held()) {
            const bool s_Started = m_Latest.phase != p_Body.phase || m_Latest.overEdge != p_Body.overEdge ||
                m_Latest.container != p_Body.container;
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
        // A disappearing actor alone cannot confirm which inventory accepted it.
        s_Change.container = 0;
        s_Change.closing = false;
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

// Bone 0 is absolute on the wire. Express it in the linked mesh's space once.
// Bone 1 stays relative to bone 0, even when the mesh is still at the drag position.
inline Transform ContainerModelRoot(const Pose& p_Pose, const Transform& p_Model) {
    const auto s_Inverse = Conjugate(p_Model.rot);
    return { Rotate(s_Inverse, p_Pose.rootPos - p_Model.pos), Normalize(Multiply(s_Inverse, p_Pose.rotations.front())) };
}

// If the game replaced the root after the pose job, put the hip in that root's
// frame. Work from the original sample on every tick so corrections never add up.
inline Transform ContainerPelvis(const Pose& p_Pose, const Transform& p_WorldRoot) {
    const auto s_Inverse = Conjugate(p_WorldRoot.rot);
    const auto s_Hip = p_Pose.joints ? p_Pose.joints->hip : p_Pose.rootPos + Rotate(p_Pose.rotations.front(), p_Pose.pelvisPos);
    return { Rotate(s_Inverse, s_Hip - p_WorldRoot.pos),
        Normalize(Multiply(Conjugate(DragJointRotation(p_Pose.rotations.front(), p_Pose.rotations[1])), p_WorldRoot.rot)) };
}

// The trajectory (bone 0) may differ between the local ragdoll and a
// received pose. Bone 1 is the common origin of the rendered skeleton
// and the game's own bone queries. Keep this transform in world space.
inline Transform BodyWorldHip(const Pose& pose) {
    const auto pos = pose.joints ? pose.joints->hip : pose.rootPos + Rotate(pose.rotations[0], pose.pelvisPos);
    return { pos, DragJointRotation(pose.rotations[0], pose.rotations[1]) };
}

// Start once from the observer's last local pose. Subsequent falling
// samples replace the destination without resetting the blend clock.
struct DragRelease {
    Transform hip;
    std::vector<Quat> rotations;
    uint64_t started = 0;

    static constexpr uint64_t DurationMs = 240;

    float Weight(uint64_t now) const {
        if (now <= started)
            return 0.f;
        const auto t = std::min(1.f, static_cast<float>(now - started) / DurationMs);
        return t * t * (3.f - 2.f * t);
    }
};

// Correct a shared displacement, never stretch a limb or chase a different
// animation frame. Keep the correction paired with the pose that was evaluated.
struct BodyPlacement {
    BodyJoints target;
    Vec3 correction;

    Vec3 Adjust(const BodyJoints& actual) const {
        const auto hip = target.hip - actual.hip;
        const auto chest = target.chest - actual.chest;
        const auto head = target.head - actual.head;
        if (Distance(hip, chest) > 0.12f || Distance(hip, head) > 0.12f)
            return correction;
        const auto error = (hip + chest + head) * (1.f / 3.f);
        const auto next = correction + error;
        return Length(error) > 0.01f && Length(next) <= 4.f ? next : correction;
    }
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

// Inventory insertion may precede the last animation job. A later sample
// can refine that slot but never erase a measured pose or move another NPC.
inline bool StoredPoseChanged(const BodyFrame& last, const BodyFrame& next) {
    if (!last.change.Stored() || !next.change.Stored() || last.change.id != next.change.id ||
        last.change.container != next.change.container || next.pose.rotations.size() < 2)
        return false;
    const auto& a = last.pose.joints;
    const auto& b = next.pose.joints;
    if (a && !b)
        return false;
    if (b && (!a || Distance(a->hip, b->hip) > .01f || Distance(a->chest, b->chest) > .01f ||
              Distance(a->head, b->head) > .01f))
        return true;
    return Distance(last.change.xf.pos, next.change.xf.pos) > .01f ||
        AngleBetween(last.change.xf.rot, next.change.xf.rot) > .01f || LooseBodyMoved(last, next);
}

// During a ledge action the model can already be on the next floor while the
// gameplay origin is still upstairs. Prefer the normal actor origin again once they agree.
inline Vec3 EdgeBodyPosition(const BodyChange& p_Change, const Pose& p_Pose) {
    if (!p_Pose.rotations.empty() && Distance(p_Pose.rootPos, p_Change.xf.pos) > 1.25f)
        return p_Pose.rootPos;
    return p_Change.xf.pos;
}

}
