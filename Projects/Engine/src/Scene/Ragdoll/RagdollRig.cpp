/// @file    RagdollRig.cpp
/// @brief   骨の並びから剛体と関節を組み、姿勢を往復させる
/// @author  Hasegawa Jin
/// @date    2026-09-02
#include <Engine/Scene/Ragdoll/RagdollRig.hpp>
#include <Engine/Scene/Ragdoll/RagdollControls.hpp>
#include <Engine/Scene/Ragdoll/StandingPose.hpp>
#include "RagdollBoxCollider.hpp"
#include "RagdollContacts.hpp"
#include "RagdollStandingControl.hpp"
#include <Core/Profiler/ProfileScope.hpp>

#include <Math/Scalar/MathUtils.hpp>
#include <Physics/Debug/ColliderDebugGeometry.hpp>
#include <Physics/Collision/Shapes/OBBCollider.hpp>
#include <Physics/Collision/NarrowPhase/PhysicsSolver.hpp>
#include <Physics/World/World.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <utility>

namespace fbzz::scene {

namespace {

constexpr float kMinBoneLength = 1.0e-4f;

/// @note 隣の関節の射影で変わった速度を木全体へ伝える。有限モーターは再実行しない。
class RagdollJointVelocityProjection final : public physics::XPBDConstraint {
public:
    explicit RagdollJointVelocityProjection(std::vector<physics::XPBDContact>& contacts)
        : m_contacts(contacts)
    {
    }

    void AddJoint(physics::XPBDJoint& joint) { m_joints.push_back({&joint}); }
    void ResetLambda() override {}
    void SolvePosition(float) override {}
    void SolveVelocity(float h) override
    {
        if (m_joints.empty() || h <= 0.0f) {
            return;
        }
        FBZZ_PROFILE_SCOPE("RagdollRig::ProjectJointVelocities");
        // このパスでは姿勢が固定され、Rig の剛体は休止しない。接触も速度だけを変える。
        for (auto& entry : m_joints) {
            entry.passive = !entry.joint->Drive().enabled;
            if (entry.passive) {
                entry.prepared = entry.joint->PrepareVelocityProjection();
            }
        }
        for (int pass = 0; pass < 4; ++pass) {
            for (auto& entry : m_joints)
                if (entry.passive) {
                    entry.joint->ProjectVelocity(entry.prepared);
                }
            for (auto iterator = m_joints.rbegin(); iterator != m_joints.rend(); ++iterator)
                if (iterator->passive) {
                    iterator->joint->ProjectVelocity(iterator->prepared);
                }
            // 接触の速度補正と関節を交互に解き、小慣性の首・手へ残る接続点の誤差を減らす。
            // 接触ごとに World の速度へ反映し、同じ物体に当たる次の部位へ更新済み速度を渡す。
            for (auto& contact : m_contacts) {
                contact.SolveVelocity(h);
                auto* other = contact.GetOther();
                if (!other || contact.IsOtherSolved()) {
                    continue;
                }
                const auto impulse = contact.TakeReactionImpulse();
                if (!other->IsStatic() && impulse.LengthSq() > 0.0f) {
                    other->ApplyImpulseAtPoint(impulse, contact.ContactPointWorld());
                }
            }
        }
    }

private:
    struct JointProjection {
        physics::XPBDJoint* joint;
        physics::XPBDJoint::VelocityProjection prepared;
        bool passive = false;
    };

    std::vector<JointProjection> m_joints;
    std::vector<physics::XPBDContact>& m_contacts;
};

/// @note 無効な抜け止めの平面を仮の有限高さに置くと、その下へ移動した剛体まで押し戻してしまう。
constexpr float kNoGround = -std::numeric_limits<float>::infinity();

/// @note 抜け止めの平面が無効なら、全支持点の拘束を一度にスキップする。
class RagdollGroundPlane final : public physics::XPBDConstraint {
public:
    explicit RagdollGroundPlane(const float& height) : m_height(height) {}

    void AddContact(std::unique_ptr<physics::XPBDPlaneContact> contact)
    {
        m_contacts.push_back(std::move(contact));
    }

    void ResetLambda() override
    {
        if (m_height == kNoGround) {
            return;
        }
        for (auto& contact : m_contacts) {
            contact->ResetLambda();
        }
    }

    void SolvePosition(float h) override
    {
        if (m_height == kNoGround) {
            return;
        }
        for (auto& contact : m_contacts) {
            contact->SolvePosition(h);
        }
    }

    void SolvePhysicalPosition(float) override {}
    void SolveCorrectionPosition(float h) override { SolvePosition(h); }

    void SolveVelocity(float h) override
    {
        if (m_height == kNoGround) {
            return;
        }
        for (auto& contact : m_contacts) {
            contact->SolveVelocity(h);
        }
    }

private:
    const float& m_height;
    std::vector<std::unique_ptr<physics::XPBDPlaneContact>> m_contacts;
};

math::Quaternion FromToRotation(const math::Vector3& from, const math::Vector3& to)
{
    const math::Vector3 f = from.NormalizedOr(math::Vector3::UP);
    const math::Vector3 t = to.NormalizedOr(math::Vector3::UP);
    const float d = math::Vector3::Dot(f, t);

    if (d >= 1.0f - math::EPSILON) {
        return math::Quaternion::Identity();
    }
    if (d <= -1.0f + math::EPSILON) {
        // 正反対。回転軸は f に直交していればどれでもよい。
        const math::Vector3 seed =
            std::abs(f.x) < 0.9f ? math::Vector3::RIGHT : math::Vector3::UP;
        return math::Quaternion::FromAxisAngle(
            math::Vector3::Cross(seed, f).NormalizedOr(math::Vector3::UP), math::PI);
    }

    const math::Vector3 axis = math::Vector3::Cross(f, t);
    return math::Quaternion{ axis.x, axis.y, axis.z, 1.0f + d }.Normalized();
}

/// @note base の指定軸が target を向くよう最小限だけ回す。骨の «ねじれ» を保ったまま
/// @note カプセルの向きだけを合わせるために使う。
math::Quaternion AlignAxis(const math::Quaternion& base,
                           const math::Vector3&    localAxis,
                           const math::Vector3&    targetWorld)
{
    return (FromToRotation(base * localAxis, targetWorld) * base).Normalized();
}

} // namespace

float RagdollRig::BodyLink::Bottom(const math::Vector3& p, const math::Quaternion& q) const
{
    if (shape == RagdollBodyShape::BOX) {
        return p.y - std::abs((q * math::Vector3::RIGHT).y)*halfExtents.x
            - std::abs((q * math::Vector3::UP).y)*halfExtents.y
            - std::abs((q * math::Vector3{0,0,1}).y)*halfExtents.z;
    }
    return p.y - std::abs((q * math::Vector3::UP).y)*halfHeight - radius;
}

RagdollRig::RagdollRig()
    : m_controls(std::make_unique<RagdollControls>(*this)),
      m_contact(std::make_unique<RagdollContacts>(*this)),
      m_standing(std::make_unique<RagdollStandingControl>(*this)),
      m_groundHeight(kNoGround)
{
}

RagdollRig::~RagdollRig()
{
    Clear();
}

void RagdollRig::Clear()
{
    // 剛体より先にソルバから外す。ソルバは非所有ポインタで持っているので、
    // 順番を逆にすると «壊れた剛体の sleep フラグを書き戻す» ことになる。
    m_solver.ClearTransient();
    m_controls->Reset();
    m_solver.ClearConstraints();
    m_solver.ClearBodies();
    m_joints.clear();
    m_ground.clear();
    m_anchors.clear();
    m_anchorBody.clear();
    m_anchorMass.clear();
    m_anchorMoment.clear();
    m_totalMass  = 0.0f;
    m_contact->Clear();
    ResetRest();
    m_unmatchedBones.clear();
    m_bodies.clear();
    m_driveProfileTransitions.clear();
    m_driveProfileElapsed = m_driveProfileDuration = 0.0;
    m_boneToBody.clear();
    m_driveTargetHistory.Clear();
    m_simulationTime = m_substepTargetTime = 0.0;
    m_standing->Clear();
}

int RagdollRig::OwnBodyIndex(const physics::RigidBody* body) const
{
    if (!body) {
        return -1;
    }
    for (std::size_t i = 0; i < m_bodies.size(); ++i)
        if (m_bodies[i].body.get() == body) {
            return static_cast<int>(i);
        }
    return -1;
}

void RagdollRig::SetIgnoredColliders(std::vector<const physics::Collider*> colliders)
{
    m_contact->SetIgnoredColliders(std::move(colliders));
}

void RagdollRig::SetIgnoredBody(physics::RigidBody* body)
{
    m_contact->SetIgnoredBody(body);
}

void RagdollRig::SetContactSettings(const RagdollContactSettings& settings)
{
    m_contact->SetSettings(settings);
}

int RagdollRig::GetContactCount() const
{
    return m_contact->CountTouching();
}

void RagdollRig::RefreshContacts(physics::World* world)
{
    m_contact->Refresh(world);
}

void RagdollRig::ApplyContactReactions()
{
    m_contact->ApplyReactions();
}

int RagdollRig::BodyIndexOfBone(int boneIndex) const
{
    if (boneIndex < 0 || boneIndex >= static_cast<int>(m_boneToBody.size())) {
        return -1;
    }
    return m_boneToBody[static_cast<std::size_t>(boneIndex)];
}

physics::RigidBody* RagdollRig::GetBody(int bodyIndex) const
{
    if (bodyIndex < 0 || bodyIndex >= static_cast<int>(m_bodies.size())) {
        return nullptr;
    }
    return m_bodies[static_cast<std::size_t>(bodyIndex)].body.get();
}

namespace {
/// @brief 骨に剛体を作るべきかを、定義と «入れ物» の骨かどうかで決める。
bool ShouldCreateBody(const RagdollProfile& profile, const std::string& boneName, int child,
                      const RagdollBodyDefinition* definition)
{
    if (profile.definitionsOnly && !definition) {
        return false;
    }
    if (child < 0 && !definition) {
        return false;
    }
    // Root / Armature のような «入れ物» は枝だけ辿る。剛体を作ると、子の骨まで
    // 数 m 離れているぶんの棒が 1 本できてしまう。
    return definition || !profile.IsBodyless(boneName);
}

/// @brief 骨ごとの最初の子の添字を求める。剛体はここまでを 1 本のカプセルとして張る。
std::vector<int> FindFirstChildren(const std::vector<RagdollBonePose>& bones)
{
    const std::size_t count = bones.size();
    std::vector<int> firstChild(count, -1);
    for (std::size_t i = 0; i < count; ++i) {
        const int parent = bones[i].parent;
        if (parent < 0 || parent >= static_cast<int>(count)) {
            continue;
        }
        if (firstChild[static_cast<std::size_t>(parent)] < 0) {
            firstChild[static_cast<std::size_t>(parent)] = static_cast<int>(i);
        }
    }
    return firstChild;
}
}

void RagdollRig::RecordUnmatchedDefinitions(const std::vector<RagdollBonePose>& bones, const RagdollProfile& profile)
{
    for (const auto& definition:profile.bodies) {
        if (std::none_of(bones.begin(),bones.end(),[&](const auto& bone){return bone.name==definition.bone;})) {
            m_unmatchedBones.push_back(definition.bone);
        }
    }
}

RagdollRig::BodyLink RagdollRig::MakeBodyLink(const RagdollBonePose& bone, int boneIndex,
                                              const RagdollBodyDefinition* definition, float length,
                                              const RagdollBoneSettings& settings)
{
    // 骨の長さから、カプセルの半径と半分の高さを決める。
    const float radius = std::max({ length * settings.radiusRatio,
                                    settings.radiusMin, kMinBoneLength });
    const float halfHeight = std::max(length * 0.5f - radius, kMinBoneLength);

    // ボディのリンクを作り、定義があればその形状と大きさ (骨のスケール込み) で上書きする。
    BodyLink link;
    link.boneIndex = boneIndex;
    link.name = bone.name;
    link.authoredDrive = definition != nullptr;
    if (definition) {
        link.baseDrive = link.activeDrive = definition->drive;
    }
    link.shape = definition ? definition->shape : RagdollBodyShape::CAPSULE;
    link.radius = radius;
    link.halfHeight = halfHeight;
    if (definition) {
        const auto s = bone.scale;
        const float scale = std::max({std::abs(s.x),std::abs(s.y),std::abs(s.z)});
        link.radius = definition->radius * scale;
        link.halfHeight = definition->halfHeight * scale;
        link.halfExtents = definition->halfExtents * scale;
    }
    // 形状に合うコライダーを作る。
    if (link.shape == RagdollBodyShape::BOX) {
        link.collider = std::make_unique<RagdollBoxCollider>(link.halfExtents);
    }
    else if (link.shape == RagdollBodyShape::SPHERE) {
        link.halfHeight = 0.0f;
        link.collider = std::make_unique<physics::SphereCollider>(link.radius);
    } else {
        link.collider = std::make_unique<physics::CapsuleCollider>(link.radius,link.halfHeight);
        link.caps[0] = std::make_unique<physics::SphereCollider>(link.radius);
        link.caps[1] = std::make_unique<physics::SphereCollider>(link.radius);
    }
    // 剛体を作る。
    link.body      = std::make_unique<physics::RigidBody>();
    return link;
}

void RagdollRig::PlaceBody(BodyLink& link, const RagdollBonePose& bone, const RagdollBodyDefinition* definition,
                           const math::Vector3& segment, const RagdollBoneSettings& settings)
{
    // CapsuleCollider の中心線はローカル Y。剛体の Y を骨の向きへ合わせる。
    // 関節フレーム (X = 骨) はこれとは別に XPBDJoint 側が持つので衝突しない。
    const math::Quaternion bodyRotation = definition
        ? (bone.rotation * definition->rotation).Normalized()
        : AlignAxis(bone.rotation, math::Vector3::UP, segment);
    const auto center = definition ? definition->center : math::Vector3::ZERO;
    const auto scale = bone.scale;
    const math::Vector3 bodyPosition = definition
        ? bone.position + bone.rotation * math::Vector3{center.x*scale.x,center.y*scale.y,center.z*scale.z}
        : bone.position + segment * 0.5f;

    const float mass = definition && definition->mass > 0.0f ? definition->mass : std::max(link.collider->ComputeVolume() * settings.density, 1.0e-3f);
    link.mass = mass;
    link.body->SetPosition(bodyPosition);
    link.body->SetRotation(bodyRotation);
    link.body->SetInertiaFromCollider(link.collider.get());
    link.body->SetMass(mass);
    if (definition && definition->inertia.LengthSq() > 0.0f) {
        (void)link.body->SetInertiaDiagonal(definition->inertia);
    }

    // 骨 = 剛体 × これ。以後の捕獲も書き戻しもこの 2 つだけで往復する。
    const math::Quaternion inverseBody = bodyRotation.Inverse();
    link.boneOffset   = inverseBody * (bone.position - bodyPosition);
    link.boneRotation = (inverseBody * bone.rotation).Normalized();
}

void RagdollRig::CreateBodies(const std::vector<RagdollBonePose>& bones, const RagdollProfile& profile,
                              const std::vector<int>& firstChild)
{
    for (std::size_t i = 0; i < bones.size(); ++i) {
        const int child = firstChild[i];
        const auto* definition = profile.FindBody(bones[i].name);
        if (!ShouldCreateBody(profile, bones[i].name, child, definition)) {
            continue;
        }

        // 骨の長さを、子ボーンまでの距離から求める。短すぎる骨は、定義が無ければ飛ばす。
        const math::Vector3 segment = child >= 0 ? bones[static_cast<std::size_t>(child)].position - bones[i].position : bones[i].rotation * math::Vector3::UP * 0.1f;
        const float length = segment.Length();
        if (length <= kMinBoneLength && !definition) {
            continue;
        }

        // 骨の名前から、プロファイルの設定を引く。合わなければ、未対応の骨として記録する。
        bool matched = false;
        const RagdollBoneSettings& settings = profile.Resolve(bones[i].name, &matched);
        if (!matched) {
            m_unmatchedBones.push_back(bones[i].name);
        }
        BodyLink link = MakeBodyLink(bones[i], static_cast<int>(i), definition, length, settings);
        PlaceBody(link, bones[i], definition, segment, settings);

        m_boneToBody[i] = static_cast<int>(m_bodies.size());
        m_bodies.push_back(std::move(link));
    }
}

void RagdollRig::LinkParentBodies(const std::vector<RagdollBonePose>& bones)
{
    // 親側の剛体は、骨の親を遡って最初に見つかったもの。
    for (std::size_t bodyIndex = 0; bodyIndex < m_bodies.size(); ++bodyIndex) {
        const std::size_t boneIndex = static_cast<std::size_t>(m_bodies[bodyIndex].boneIndex);
        for (int ancestor = bones[boneIndex].parent; ancestor >= 0;
             ancestor = bones[static_cast<std::size_t>(ancestor)].parent) {
            const int parentBodyIndex = BodyIndexOfBone(ancestor);
            if (parentBodyIndex < 0) {
                continue;
            }
            m_bodies[bodyIndex].parentBody = parentBodyIndex;
            break;
        }
    }
}

void RagdollRig::AddDriveConstraints()
{
    // 駆動を構造関節より先に解く。可動域と接触が最終的な形を制限する。
    for (auto& link : m_bodies) {
        auto drive=std::make_unique<physics::XPBDBodyDrive>(link.body.get());
        link.drive=drive.get();
        m_solver.AddConstraint(std::move(drive));
    }
}

void RagdollRig::AddRootAnchors()
{
    // 親の関節を持たない剛体をアニメーションへ繋ぎ止める。一番柔らかいものを先に置く
    // 規約 (後に解いた方が勝つ) のため関節より «先に» 解く。繋ぎ止めが関節や接触に
    // 勝つと、骨が伸びてでも根が目標へ寄ることになる。
    for (std::size_t bodyIndex = 0; bodyIndex < m_bodies.size(); ++bodyIndex) {
        if (m_bodies[bodyIndex].parentBody >= 0) {
            continue;
        }
        auto anchor = std::make_unique<physics::XPBDPoseAnchor>(m_bodies[bodyIndex].body.get());
        m_anchors.push_back(anchor.get());
        m_anchorBody.push_back(static_cast<int>(bodyIndex));
        m_solver.AddConstraint(std::move(anchor));
    }
}

void RagdollRig::CreateJoints(const std::vector<RagdollBonePose>& bones, const RagdollProfile& profile,
                              const std::vector<int>& firstChild)
{
    // 関節は «骨の位置» に立てる。
    std::vector<int> bodyDepth(m_bodies.size(), 0);
    for (std::size_t bodyIndex = 0; bodyIndex < m_bodies.size(); ++bodyIndex) {
        const BodyLink&   link      = m_bodies[bodyIndex];
        const std::size_t boneIndex = static_cast<std::size_t>(link.boneIndex);

        const int parentBodyIndex = link.parentBody;
        // 根は関節ではなく繋ぎ止めで支える
        if (parentBodyIndex < 0) {
            continue;
        }
        physics::RigidBody* parentBody = m_bodies[static_cast<std::size_t>(parentBodyIndex)].body.get();

        // 骨は親が先に並んでいるので、親側の剛体の段数は既に確定している。
        const int parentDepth = bodyDepth[static_cast<std::size_t>(parentBodyIndex)];
        bodyDepth[bodyIndex]  = parentDepth + 1;

        const int child = firstChild[boneIndex];
        const math::Vector3 segment = child >= 0
            ? bones[static_cast<std::size_t>(child)].position - bones[boneIndex].position
            : bones[boneIndex].rotation * math::Vector3::UP;
        const auto* definition = profile.FindBody(bones[boneIndex].name);

        auto joint = std::make_unique<physics::XPBDJoint>(parentBody, link.body.get());
        const RagdollBoneSettings& settings = profile.Resolve(bones[boneIndex].name);
        joint->Limits() = settings.limits;
        // 関節フレームの X が骨の向き。可動域も目標姿勢もこのフレームで測る。
        const auto s = bones[boneIndex].scale;
        const auto p = definition ? definition->jointAnchor : math::Vector3::ZERO;
        joint->Build(bones[boneIndex].position + bones[boneIndex].rotation * math::Vector3{p.x*s.x,p.y*s.y,p.z*s.z},
                     definition ? (bones[boneIndex].rotation * definition->jointRotation).Normalized()
                                : AlignAxis(bones[boneIndex].rotation, math::Vector3::RIGHT, segment));

        JointLink jointLink;
        jointLink.joint      = joint.get();
        jointLink.parentBody = parentBodyIndex;
        jointLink.childBody  = static_cast<int>(bodyIndex);
        jointLink.depth      = parentDepth;
        jointLink.baseServo  = settings.servo;
        m_joints.push_back(jointLink);
        m_solver.AddConstraint(std::move(joint));
    }
}

bool RagdollRig::IsInSubtree(std::size_t body, int root) const
{
    int ancestor = static_cast<int>(body);
    while (ancestor >= 0 && ancestor != root) {
        ancestor = m_bodies[static_cast<std::size_t>(ancestor)].parentBody;
    }
    return ancestor == root;
}

void RagdollRig::MeasureHoldMoments()
{
    // 各関節が «その先を支える» のに要るトルクの素。実トルクは これ × |g|。バインドポーズ
    // では脚がまっすぐ下を向いていて重力に垂直な腕の長さがほぼ 0 になり、真横の姿勢を
    // 基準にすると «必要トルク 0» と出てしまうため、姿勢に依らず決まる «関節からの
    // 距離» を腕として採る。
    for (JointLink& link : m_joints) {
        const math::Vector3 anchor = link.joint->GetAnchorParentWorld();
        float moment = 0.0f;
        for (std::size_t b = 0; b < m_bodies.size(); ++b) {
            // この関節に載っているのは childBody から先の部分木だけ。
            if (!IsInSubtree(b, link.childBody)) {
                continue;
            }
            moment += m_bodies[b].mass * (m_bodies[b].body->GetPosition() - anchor).Length();
        }
        link.holdMoment = moment;
    }
}

void RagdollRig::MeasureAnchorMasses()
{
    // 繋ぎ止めの強さの素。**根 1 本ごとに、その根がぶら下げている部分木だけ**を数える。
    // 骨の並びは 1 本の木とは限らず、壊れた脚だけを落とす構成 (BossPolarityRigComponent)
    // では繋がっていない脚が 4 本同じソルバに乗るため、全身の合計を全部の根へ配ると
    // 脚 1 本の繋ぎ止めが «4 本ぶんを支える力» になり、脱力させたはずの脚がクリップへ
    // 吸い付く。部分木ごとに数えれば、根が 1 本の従来の構成では合計と一致する。
    m_anchorMass.assign(m_anchors.size(), 0.0f);
    m_anchorMoment.assign(m_anchors.size(), 0.0f);
    for (std::size_t a = 0; a < m_anchorBody.size(); ++a) {
        const int anchorBody = m_anchorBody[a];
        const math::Vector3 root =
            m_bodies[static_cast<std::size_t>(anchorBody)].body->GetPosition();
        for (std::size_t b = 0; b < m_bodies.size(); ++b) {
            if (!IsInSubtree(b, anchorBody)) {
                continue;
            }
            m_anchorMass[a]   += m_bodies[b].mass;
            m_anchorMoment[a] += m_bodies[b].mass *
                                 (m_bodies[b].body->GetPosition() - root).Length();
        }
    }
}

void RagdollRig::AddVelocityProjection()
{
    auto velocityProjection = std::make_unique<RagdollJointVelocityProjection>(m_contact->MutableContacts());
    for (const auto& link : m_joints) {
        velocityProjection->AddJoint(*link.joint);
    }
    m_solver.AddConstraint(std::move(velocityProjection));
}

void RagdollRig::AddGroundContacts()
{
    // 接地はカプセルの両端で取る。中心 1 点だと寝かせた胴が床へ半分めり込む。ソルバは
    // 登録順に解き Gauss-Seidel は後に解いた方が勝つため、床は関節より後に足す:
    // «骨がわずかに伸びてでも床から出る» になり、逆だと骨の長さを守るために
    // 足が床へ沈んで接地が毎フレーム負ける。
    auto ground = std::make_unique<RagdollGroundPlane>(m_groundHeight);
    for (const BodyLink& link : m_bodies) {
        std::vector<math::Vector3> points;
        if (link.shape == RagdollBodyShape::BOX) {
            for (float x : {-1.0f,1.0f}) for (float y : {-1.0f,1.0f}) for (float z : {-1.0f,1.0f})
                points.push_back({x*link.halfExtents.x,y*link.halfExtents.y,z*link.halfExtents.z});
        } else {
            points.push_back({0,link.halfHeight,0});
            if (link.halfHeight > 0) {
                points.push_back({0,-link.halfHeight,0});
            }
        }
        for (const auto& point : points) {
            auto contact = std::make_unique<physics::XPBDPlaneContact>(
                link.body.get(), point, link.shape == RagdollBodyShape::BOX ? 0.0f : link.radius,
                math::Vector3::UP, m_groundHeight);
            contact->SetFriction(m_groundFriction);
            m_ground.push_back(contact.get());
            ground->AddContact(std::move(contact));
        }
    }
    m_solver.AddConstraint(std::move(ground));
}

void RagdollRig::Build(const std::vector<RagdollBonePose>& bones, const RagdollProfile& profile)
{
    Clear();
    if (bones.empty()) {
        return;
    }

    RecordUnmatchedDefinitions(bones, profile);
    m_boneToBody.assign(bones.size(), -1);
    const std::vector<int> firstChild = FindFirstChildren(bones);
    CreateBodies(bones, profile, firstChild);

    for (BodyLink& link : m_bodies) {
        m_solver.AddBody(link.body.get());
    }

    LinkParentBodies(bones);
    AddDriveConstraints();
    AddRootAnchors();
    CreateJoints(bones, profile, firstChild);
    MeasureHoldMoments();
    MeasureAnchorMasses();
    for (const BodyLink& link : m_bodies) {
        m_totalMass += link.mass;
    }

    AddVelocityProjection();
    AddGroundContacts();

    m_contact->Build(bones, profile);
    ApplyDrive();
}

void RagdollRig::SetGround(float height, float friction)
{
    if (m_groundHeight == height && m_groundFriction == friction) {
        return;
    }
    const bool enabling = m_groundHeight == kNoGround;
    if (m_groundHeight != height) {
        ResetRest();
    }
    m_groundHeight   = height;
    m_groundFriction = friction;
    for (physics::XPBDPlaneContact* contact : m_ground) {
        if (enabling) {
            contact->ResetHistory();
        }
        contact->SetPlane(math::Vector3::UP, height);
        contact->SetFriction(friction);
    }
}

void RagdollRig::DisableGround()
{
    if (m_groundHeight == kNoGround) {
        return;
    }
    m_groundHeight = kNoGround;
    ResetRest();
}

float RagdollRig::LowestContactHeight(const std::vector<RagdollBonePose>& bones) const
{
    float lowest = 0.0f;
    bool  found  = false;

    for (std::size_t i = 0; i < m_bodies.size(); ++i) {
        const BodyLink& link = m_bodies[i];
        if (link.boneIndex < 0 || link.boneIndex >= static_cast<int>(bones.size())) {
            continue;
        }

        math::Vector3    position;
        math::Quaternion rotation;
        BodyPoseFromBone(static_cast<int>(i), bones[static_cast<std::size_t>(link.boneIndex)],
                         position, rotation);

        const float y = link.Bottom(position,rotation);
        if (!found || y < lowest) {
            lowest = y;
            found = true;
        }
    }
    return lowest;
}

void RagdollRig::ApplyImpulse(const math::Vector3& origin,
                              const math::Vector3& velocity,
                              float                radius)
{
    if (velocity.LengthSq() > 0.0f) {
        ResetRest();
    }
    for (BodyLink& link : m_bodies) {
        float scale = 1.0f;
        if (radius > 0.0f) {
            const float distance = (link.body->GetPosition() - origin).Length();
            scale = 1.0f - math::Clamp01(distance / radius);
            if (scale <= 0.0f) {
                continue;
            }
        }
        link.body->SetVelocity(link.body->GetVelocity() + velocity * scale);
    }
}

void RagdollRig::ApplyAngularVelocity(const math::Vector3& origin,
                                      const math::Vector3& angularVelocity, float radius)
{
    if (angularVelocity.LengthSq() > 0.0f) {
        ResetRest();
    }
    for (const auto& link : m_bodies) {
        const float scale = radius > 0.0f
            ? 1.0f - math::Clamp01((link.body->GetPosition() - origin).Length() / radius) : 1.0f;
        link.body->SetAngularVelocity(link.body->GetAngularVelocity() + angularVelocity * scale);
    }
}

void RagdollRig::SetDrag(float linear, float angular)
{
    for (BodyLink& link : m_bodies) {
        link.body->m_linearDrag  = std::max(linear, 0.0f);
        link.body->m_angularDrag = std::max(angular, 0.0f);
    }
}

void RagdollRig::BodyPoseFromBone(int bodyIndex, const RagdollBonePose& bone,
                                  math::Vector3& outPosition, math::Quaternion& outRotation) const
{
    const BodyLink& link = m_bodies[static_cast<std::size_t>(bodyIndex)];
    outRotation = (bone.rotation * link.boneRotation.Inverse()).Normalized();
    outPosition = bone.position - outRotation * link.boneOffset;
}

void RagdollRig::Capture(const std::vector<RagdollBonePose>& bones)
{
    ResetRest();
    m_solver.ClearTransient();
    m_contact->DiscardContacts();
    for (auto& link:m_bodies) {
        link.targetHistory=false;
    }
    m_standing->ForgetOwnerPose();
    m_standing->ResetTargets(bones);
    for (std::size_t i = 0; i < m_bodies.size(); ++i) {
        const BodyLink& link = m_bodies[i];
        if (link.boneIndex < 0 || link.boneIndex >= static_cast<int>(bones.size())) {
            continue;
        }

        math::Vector3    position;
        math::Quaternion rotation;
        BodyPoseFromBone(static_cast<int>(i), bones[static_cast<std::size_t>(link.boneIndex)],
                         position, rotation);

        link.body->SetPosition(position);
        link.body->SetRotation(rotation);
        // 初速は 0 から始める。どちらへ倒したいかは呼び出し側が押して決める。
        link.body->SetVelocity(math::Vector3::ZERO);
        link.body->SetAngularVelocity(math::Vector3::ZERO);
    }

    // 剛体を «瞬間移動» させたので、接触が覚えている前フレームの位置は無効。
    for (physics::XPBDPlaneContact* contact : m_ground) {
        contact->ResetHistory();
    }
    m_simulationTime = 0.0;
    ResetDriveTargetHistory(bones);
    // 捕獲だけでは駆動目標を更新しない。最初のUpdateDriveTargetsで現在の物理時刻から補間を開始する。
    m_driveTargetHistory.RecycleSamples();
}

bool RagdollRig::TryGetBoneSupport(std::string_view bone, math::Vector3& outPosition,
    math::Vector3& outPoint, math::Vector3& outNormal, const physics::Collider*& outCollider) const
{
    if (!m_driveEnabled) {
        return false;
    }
    for (const auto& link:m_bodies) {
        if (link.name!=bone) {
            continue;
        }
        const auto& contacts=m_contact->Contacts();
        const auto& contactCache=m_contact->Cache();
        for (std::size_t i=0;i<contacts.size() && i<contactCache.size();++i) {
            const auto& contact=contacts[i];
            const auto& cached=contactCache[i];
            if (cached.lifetimeB.expired()) {
                continue;
            }
            if (contact.GetBody()!=link.body.get() || !contact.IsTouching()
                || OwnBodyIndex(contact.GetOther())>=0 || contact.GetNormal().y<0.5f) {
                continue;
            }
            outPosition=link.body->GetPosition()+link.body->GetRotation()*link.boneOffset;
            outPoint=contact.ContactPointWorld();
            outNormal=contact.GetNormal();
            outCollider=cached.b;
            return true;
        }
        return false;
    }
    return false;
}

bool RagdollRig::TryGetFootPlacement(std::string_view bone, const math::Quaternion& boneRotation,
    const math::Vector3& normal, math::Quaternion& outRotation, float& outHeight,
    const math::Vector3* soleNormal) const
{
    if (!std::isfinite(normal.x) || !std::isfinite(normal.y) || !std::isfinite(normal.z)
        || normal.LengthSq() < 0.5f || normal.y <= 0.25f) {
        return false;
    }
    if (!std::isfinite(boneRotation.Length()) || boneRotation.Length()<0.5f) {
        return false;
    }
    const auto n=normal.Normalized();
    const auto up=soleNormal ? soleNormal->NormalizedOr(n) : n;
    if (!std::isfinite(up.x) || !std::isfinite(up.y) || !std::isfinite(up.z)) {
        return false;
    }
    for (const auto& link:m_bodies) {
        if (link.name!=bone) {
            continue;
        }
        auto bodyRotation=(boneRotation*link.boneRotation.Inverse()).Normalized();
        bodyRotation=(FromToRotation(bodyRotation*math::Vector3::UP,up)*bodyRotation).Normalized();
        const auto offset=bodyRotation*link.boneOffset;
        float reach=link.radius;
        if (link.shape==RagdollBodyShape::BOX) {
            reach=std::abs(math::Vector3::Dot(bodyRotation*math::Vector3::RIGHT,n))*link.halfExtents.x
                +std::abs(math::Vector3::Dot(bodyRotation*math::Vector3::UP,n))*link.halfExtents.y
                +std::abs(math::Vector3::Dot(bodyRotation*math::Vector3::FORWARD,n))*link.halfExtents.z;
        } else {
            reach+=std::abs(math::Vector3::Dot(bodyRotation*math::Vector3::UP,n))*link.halfHeight;
        }
        outHeight=(reach+math::Vector3::Dot(offset,n))/n.y;
        outRotation=(bodyRotation*link.boneRotation).Normalized();
        return true;
    }
    return false;
}

void RagdollRig::SetStandingGuard(bool enabled, float maxDistance, float maxRadians)
{
    m_standing->SetGuard(enabled, maxDistance, maxRadians);
}

void RagdollRig::CaptureContactPoses()
{
    for (auto& link : m_bodies) {
        link.previousPosition = link.body->GetPosition();
        link.previousRotation = link.body->GetRotation();
    }
}

RagdollRig::RestSupport RagdollRig::ScanRestSupport() const
{
    RestSupport result;
    const auto up = -m_solver.GetGravity().NormalizedOr(-math::Vector3::UP);
    for (const auto& contact : m_contact->Contacts()) {
        if (!contact.IsTouching()) {
            continue;
        }
        const int ownA = OwnBodyIndex(contact.GetBody());
        const int ownB = OwnBodyIndex(contact.GetOther());
        if ((ownA >= 0) == (ownB >= 0)) {
            continue;
        }
        const auto* other = ownA >= 0 ? contact.GetOther() : contact.GetBody();
        if (other && !other->IsStatic()) {
            result.dynamicContact = true;
            continue;
        }
        const auto normal = ownA >= 0 ? contact.GetNormal() : -contact.GetNormal();
        result.supported = result.supported || math::Vector3::Dot(normal, up) > 0.25f;
    }
    if (m_groundHeight != kNoGround) {
        for (const auto& link : m_bodies) {
            const float bottom = link.Bottom(link.body->GetPosition(),link.body->GetRotation());
            result.supported = result.supported || bottom <= m_groundHeight + 0.002f;
        }
    }
    return result;
}

RagdollRig::RestMotion RagdollRig::MeasureRestMotion(float dt) const
{
    RestMotion result;
    for (const auto& link : m_bodies) {
        const auto delta = link.body->GetPosition() - link.previousPosition;
        const auto angular = physics::AngularVelocityFromDelta(
            link.previousRotation, link.body->GetRotation(), dt);
        const float reach = link.Reach();
        const float surfaceMotion=delta.LengthSq()/(dt*dt)+angular.LengthSq()*reach*reach;
        result.motion += link.mass * surfaceMotion;
        result.peakMotion=std::max(result.peakMotion,surfaceMotion);
        result.mass += link.mass;
        result.moved = result.moved || delta.LengthSq() > 0.005f * 0.005f || angular.LengthSq() * dt * dt > 0.02f * 0.02f;
    }
    return result;
}

void RagdollRig::FreezeBodies()
{
    for (const auto& link : m_bodies) {
        link.body->SetPosition(link.previousPosition);
        link.body->SetRotation(link.previousRotation);
        link.body->SetVelocity(math::Vector3::ZERO);
        link.body->SetAngularVelocity(math::Vector3::ZERO);
    }
}

void RagdollRig::UpdateRest(float dt)
{
    if (m_controls->HasGrabs() || !m_contact->Settings().allowRest || m_driveEnabled || m_standing->IsEnabled() || dt <= 0.0f || m_bodies.empty()) {
        ResetRest();
        return;
    }

    const RestSupport support = ScanRestSupport();
    const RestMotion motion = MeasureRestMotion(dt);
    // 個々の骨は sleep させず、支持された Passive の関節体全体を質量加重の表面速度で判定する。
    // 接触解決は休止中も続け、支持の消失・動的接触・姿勢の変化で再開する。
    if (!support.supported || support.dynamicContact || motion.mass <= 0.0f || motion.motion / motion.mass > 0.05f * 0.05f
        || motion.peakMotion > 0.15f * 0.15f || (m_resting && motion.moved)) {
        ResetRest();
        return;
    }
    if (!m_resting) {
        m_restTime += dt;
        if (m_restTime < 0.75f) {
            return;
        }
        CaptureContactPoses();
        m_resting = true;
    }
    FreezeBodies();
}

void RagdollRig::Step(float dt)
{
    FBZZ_PROFILE_SCOPE("RagdollRig::Step");
    if (!std::isfinite(dt) || dt <= 0.0f) {
        return;
    }
    AdvanceDriveProfile(dt);
    m_controlSubstep=dt/static_cast<float>(m_solver.GetSubsteps());
    m_substepTargetTime = m_simulationTime;
    if (!m_resting) {
        CaptureContactPoses();
    }
    // フレーム間の移動で薄い地形を通過する前に、積分後の形状から接触を作り直す。
    /// @see https://matthias-research.github.io/pages/publications/smallsteps.pdf Small Steps in Physics Simulation, §3 の substep 積分と拘束解決。
    // 接触から複数関節先まで硬い拘束の補正を伝え、脱力した手足の残留振動を抑える。
    const auto up = -m_solver.GetGravity().NormalizedOr(-math::Vector3::UP);
    const bool coarsePassiveSupport = !m_driveEnabled && !m_standing->IsEnabled() && !m_controls->HasGrabs()
        && m_solver.GetSubsteps() <= kCoarseSupportSubsteps
        && std::any_of(m_contact->Cache().begin(), m_contact->Cache().end(), [&](const RagdollContacts::CachedContact& cached) {
            return IsFlatSupportContact(cached.contact, cached.b, up);
        });
    const int correctionIterations = coarsePassiveSupport ? 12 : 8;
    // 立位制限なしでは、ソルバの投影前後の姿勢保存と速度制限が不要。
    const auto projectStanding = m_standing->IsEnabled() ? +[](void* context) {
        static_cast<RagdollRig*>(context)->m_standing->Project();
    } : nullptr;
    m_solver.Step(dt, [](void* context) {
        auto& rig = *static_cast<RagdollRig*>(context);
        FBZZ_PROFILE_SCOPE("RagdollRig::PrepareSubstep");
        rig.m_substepTargetTime += static_cast<double>(rig.m_controlSubstep);
        rig.SampleDriveTargets(rig.m_substepTargetTime);
        rig.m_controls->IntegrateForces(rig.m_controlSubstep);
        // 次の substep は相手の反応済み速度を読む。フレーム末まで溜めると軽い物体へ同じ衝撃を重ねる。
        rig.m_contact->ApplyReactions();
        rig.m_contact->Rebuild(rig.m_contact->ContactWorld());
    }, projectStanding, this, physics::XPBDProjectionMode::LIMIT, correctionIterations);
    m_simulationTime += static_cast<double>(dt);
    UpdateRest(dt);
    m_contact->ForgetWorld();
}

void RagdollRig::WritePose(const std::vector<RagdollBonePose>& fallback,
                           std::vector<math::Vector3>&         outPositions,
                           std::vector<math::Quaternion>&      outRotations) const
{
    const std::size_t count = fallback.size();
    outPositions.assign(count, math::Vector3::ZERO);
    outRotations.assign(count, math::Quaternion::Identity());

    // 親が先に並んでいる前提。剛体を持たない骨は «親からの相対» を保って埋めるので、
    // 親の結果が先に確定していなければならない。
    for (std::size_t i = 0; i < count; ++i) {
        const int bodyIndex = BodyIndexOfBone(static_cast<int>(i));
        if (bodyIndex >= 0) {
            const BodyLink& link = m_bodies[static_cast<std::size_t>(bodyIndex)];
            const math::Quaternion bodyRotation = link.body->GetRotation();
            outRotations[i] = (bodyRotation * link.boneRotation).Normalized();
            outPositions[i] = link.body->GetPosition() + bodyRotation * link.boneOffset;
            continue;
        }

        const int parent = fallback[i].parent;
        if (parent < 0 || parent >= static_cast<int>(count)) {
            outPositions[i] = fallback[i].position;
            outRotations[i] = fallback[i].rotation;
            continue;
        }

        const std::size_t p = static_cast<std::size_t>(parent);
        const math::Quaternion inverseParent = fallback[p].rotation.Inverse();
        const math::Quaternion localRotation = (inverseParent * fallback[i].rotation).Normalized();
        const math::Vector3    localPosition = inverseParent * (fallback[i].position - fallback[p].position);

        outRotations[i] = (outRotations[p] * localRotation).Normalized();
        outPositions[i] = outPositions[p] + outRotations[p] * localPosition;
    }
}

float RagdollRig::MeasureDeviation(const std::vector<RagdollBonePose>& bones) const
{
    float worst = 0.0f;
    for (std::size_t i = 0; i < m_bodies.size(); ++i) {
        const BodyLink& link = m_bodies[i];
        if (link.boneIndex < 0 || link.boneIndex >= static_cast<int>(bones.size())) {
            continue;
        }

        math::Vector3    position;
        math::Quaternion rotation;
        BodyPoseFromBone(static_cast<int>(i), bones[static_cast<std::size_t>(link.boneIndex)],
                         position, rotation);
        worst = std::max(worst, (link.body->GetPosition() - position).Length());
    }
    return worst;
}

namespace {
using DebugKind = RagdollDebugLine::Kind;

/// @brief 描画線を 1 本足す。
void PushDebugLine(std::vector<RagdollDebugLine>& out, const math::Vector3& from, const math::Vector3& to, DebugKind kind)
{
    out.push_back(RagdollDebugLine{ from, to, kind });
}

/// @brief 関節の可動域のスイング境界を、折れ線で描画線へ足す。
/// @param[in] limits 関節の可動域。
/// @param[in] anchor 親側の支点 (ワールド空間 [m])。
/// @param[in] frame 親側の関節フレームの回転。
/// @param[in] length 軸の描画長 [m]。
/// @param[in] kind 描画線の種別。
/// @param[in,out] out 描画線の追加先。
void AppendSwingLimitLines(const physics::XPBDJointLimits& limits, const math::Vector3& anchor,
                           const math::Quaternion& frame, float length, DebugKind kind,
                           std::vector<RagdollDebugLine>& out)
{
    // XPBDJoint::SolveLimits はスイングを単一の回転ベクトルで測る。
    const auto swingTip = [&](const math::Vector3& rotationVector) {
        const auto swing = math::Quaternion::FromAxisAngle(
            rotationVector.NormalizedOr(math::Vector3::UP), rotationVector.Length());
        return anchor + (frame * swing) * math::Vector3::RIGHT * length;
    };
    const auto drawSwingEdge = [&](const math::Vector3& fixed, const math::Vector3& axis, float from, float to) {
        // 最短回転は π まで。境界円上はすべて関節の −X に写る。
        const float remaining = math::PI * math::PI - fixed.LengthSq();
        if (remaining < 0.0f) {
            return;
        }
        const float reach = std::sqrt(remaining);
        if (std::min(from, to) > reach || std::max(from, to) < -reach) {
            return;
        }
        const float start = std::clamp(from, -reach, reach);
        const float end = std::clamp(to, -reach, reach);
        auto previous = swingTip(fixed + axis * start);
        PushDebugLine(out, anchor, previous, kind);

        // 広い屈曲域でも端同士を直線でつないで可動域を横切らないようにする。
        constexpr float MAX_SEGMENT_ANGLE = 15.0f * math::DEG2RAD;
        const int segments = static_cast<int>(std::ceil(std::abs(end - start) / MAX_SEGMENT_ANGLE));
        for (int i = 1; i <= segments; ++i) {
            const float fraction = static_cast<float>(i) / static_cast<float>(segments);
            const auto tip = swingTip(fixed + axis * std::lerp(start, end, fraction));
            PushDebugLine(out, previous, tip, kind);
            previous = tip;
        }
    };
    drawSwingEdge(math::Vector3::FORWARD * limits.swingMinZ, math::Vector3::UP, limits.swingMinY, limits.swingMaxY);
    drawSwingEdge(math::Vector3::UP * limits.swingMaxY, math::Vector3::FORWARD, limits.swingMinZ, limits.swingMaxZ);
    drawSwingEdge(math::Vector3::FORWARD * limits.swingMaxZ, math::Vector3::UP, limits.swingMaxY, limits.swingMinY);
    drawSwingEdge(math::Vector3::UP * limits.swingMinY, math::Vector3::FORWARD, limits.swingMaxZ, limits.swingMinZ);
}
}

void RagdollRig::AppendBodyDebugLines(std::vector<RagdollDebugLine>& out) const
{
    for (const BodyLink& link : m_bodies) {
        // 接触探索時の姿勢は拘束を解く前のため、形状のコピーを解決後の剛体姿勢で描く。
        const auto drawBody = [&](auto collider) {
            collider.Update(link.body->GetPosition(), link.body->GetRotation());
            const auto geometry = physics::BuildColliderDebugGeometry(collider);
            for (const auto& line : geometry.lines) {
                PushDebugLine(out, line.from, line.to, DebugKind::Body);
            }
        };
        switch (link.shape) {
        case RagdollBodyShape::BOX:
            drawBody(static_cast<const physics::OBBCollider&>(*link.collider));
            break;
        case RagdollBodyShape::SPHERE:
            drawBody(static_cast<const physics::SphereCollider&>(*link.collider));
            break;
        case RagdollBodyShape::CAPSULE:
            drawBody(static_cast<const physics::CapsuleCollider&>(*link.collider));
            break;
        }
    }
}

void RagdollRig::AppendJointDebugLines(std::vector<RagdollDebugLine>& out) const
{
    for (const JointLink& link : m_joints) {
        const physics::XPBDJoint& joint = *link.joint;
        const BodyLink& child = m_bodies[static_cast<std::size_t>(link.childBody)];
        const math::Vector3 anchor = joint.GetAnchorParentWorld();
        const math::Quaternion frame = joint.GetParentFrameWorld();
        const physics::XPBDJointLimits& limits = joint.Limits();
        const DebugKind kind = joint.IsDriveSaturated() || (child.drive && child.drive->IsSaturated())
            ? DebugKind::JointSaturated : DebugKind::Joint;

        const float length = std::max(child.Reach(), 0.05f);
        const auto childAnchor = child.body->GetPosition() + child.body->GetRotation() * joint.GetAnchorChild();

        // 拘束で両支点が離れても、中立の X 軸と子の X 軸はそれぞれの支点から描く。
        PushDebugLine(out, anchor, anchor + frame * math::Vector3::RIGHT * length, kind);
        PushDebugLine(out, childAnchor, childAnchor + joint.GetChildFrameWorld() * math::Vector3::RIGHT * (length * 1.2f), kind);
        if (!limits.enabled) {
            continue;
        }
        AppendSwingLimitLines(limits, anchor, frame, length, kind, out);
    }
}

void RagdollRig::BuildDebugLines(std::vector<RagdollDebugLine>& out) const
{
    AppendBodyDebugLines(out);
    AppendJointDebugLines(out);

    for (const physics::XPBDContact& contact : m_contact->Contacts()) {
        if (contact.GetPenetration() <= 0.0f) {
            continue;
        }
        const math::Vector3 point = contact.ContactPointWorld();
        PushDebugLine(out, point, point + contact.GetNormal() * 0.25f, DebugKind::Contact);
    }
}

} // namespace fbzz::scene
