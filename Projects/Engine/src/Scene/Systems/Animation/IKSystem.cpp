/// @file    IKSystem.cpp
/// @brief   AnimatorSystem の FK 結果に複数種の IK Solver を順序付きで適用する。
/// @author  Hasegawa Jin
/// @date    2026-05-30

/// @note IK はアニメーション後段で骨行列だけを補正し、足接地から全身 IK までを
/// @note 同一の依存順で処理して AnimatorSystem の責務を崩さない。
#include <Engine/Scene/Systems/Animation/IKSystem.hpp>
#include "BonePoseHelpers.hpp"
#include "Engine/Core/Scheduler/SystemContext.hpp"
#include "Engine/Scene/Systems/Animation/AnimatorSystem.hpp"
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Components/Animation/IKSolverComponent.hpp>
#include <Engine/Scene/Components/Physics/RagdollComponent.hpp>
#include <Engine/Scene/Animation/IKTargetReferences.hpp>
#include <Engine/Scene/Components/Animation/AnimatorComponent.hpp>
#include <Engine/Scene/Components/Animation/BoneComponent.hpp>
#include <Engine/Scene/Components/Geometry/SkinnedMeshRenderer.hpp>
#include <Engine/Asset/Animation/Rig/Skeleton.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Physics/World/World.hpp>
#include <Math/LinearAlgebra/Matrix4.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <Math/LinearAlgebra/Quaternion.hpp>
#include <Math/Scalar/MathUtils.hpp>
#include <algorithm>
#include <cmath>
#include <limits>
#include <string>
#include <vector>

namespace fbzz::scene {

namespace {

struct SkinningCB {
    math::Matrix4 boneMatrices[asset::MAX_SKINNING_BONES];
};

math::Vector3 ArbitraryPerpendicular(const math::Vector3& axis)
{
    // 反平行時の回転軸を RIGHT 固定にすると、骨軸が RIGHT 近傍を通過する瞬間に
    // RIGHT -> UP へ切り替わり、腕を振り切る箇所で姿勢が跳ねたり一時停止したように見える。
    // 軸と最も直交する基底を選ぶことで、不要な特異点と符号反転を減らす。
    const math::Vector3 absoluteAxis{
        std::abs(axis.x), std::abs(axis.y), std::abs(axis.z)
    };
    math::Vector3 basis = math::Vector3::RIGHT;
    if (absoluteAxis.y <= absoluteAxis.x && absoluteAxis.y <= absoluteAxis.z) {
        basis = math::Vector3::UP;
    }
    else if (absoluteAxis.z <= absoluteAxis.x && absoluteAxis.z <= absoluteAxis.y)
        basis = math::Vector3::FORWARD;
    return math::Vector3::Cross(basis, axis).Normalized();
}

math::Quaternion FromToRotation(const math::Vector3& from, const math::Vector3& to)
{
    const math::Vector3 f = from.Normalized();
    const math::Vector3 t = to.Normalized();
    const float d = math::Vector3::Dot(f, t);

    if (d <= -1.0f + math::EPSILON) {
        return math::Quaternion::FromAxisAngle(ArbitraryPerpendicular(f), math::PI);
    }

    // 小さな回転を Identity へ丸めると、減衰末尾で位置と骨姿勢がずれて段差になる。
    const math::Vector3 axis = math::Vector3::Cross(f, t);
    const float w = 1.0f + d;
    return math::Quaternion{ axis.x, axis.y, axis.z, w }.Normalized();
}

/// @note Blender 風の Soft IK 距離変換。
/// @note ゴール距離が上限へ近づくほど指数関数で減速し、膝が伸び切る直前の跳ねを抑える。
/// @note 線形クランプだけだと最大伸長付近で急に止まり、膝が「ピン」と伸びて見える。
float ApplySoftIK(float dist, float dMax, float softness)
{
    if (softness <= 0.0f || dist <= 0.0f) {
        return dist;
    }
    const float softLimit = dMax * softness;
    if (softLimit < math::EPSILON) {
        return dist;
    }
    const float softZone = dMax - softLimit;
    if (dist <= softZone) {
        return dist;
    }
    const float excess = dist - softZone;
    return softZone + softLimit * (1.0f - std::exp(-excess / softLimit));
}

/// @note BlendTwoBonePositions の入力。source は FK、solved は IK 解で、weight が IK の寄与率。
struct TwoBoneBlendInput {
    math::Vector3 root;       ///< 付け根の位置。IK でも動かさない。
    math::Vector3 sourceMid;  ///< FK の中間関節位置。
    math::Vector3 sourceTip;  ///< FK の末端位置。
    math::Vector3 solvedMid;  ///< IK 解の中間関節位置。
    math::Vector3 solvedTip;  ///< IK 解の末端位置 (到達可能域へ制限済み)。
    float upperLength;        ///< 付け根から中間関節までの骨長 [m]。
    float lowerLength;        ///< 中間関節から末端までの骨長 [m]。
    float weight;             ///< IK の重み。
};

/// @note 骨長を保って再計算した中間関節と末端の位置。
struct TwoBonePositions {
    math::Vector3 mid;  ///< 中間関節のワールド位置。
    math::Vector3 tip;  ///< 末端のワールド位置。
};

/// @note 末端の重み付け後に固定骨長で中間関節を再計算し、位置と回転の独立補間による節の収縮を防ぐ。
/// @see https://www.ryanjuckett.com/analytic-two-bone-ik-in-2d/ 解析的 2 ボーン IK の可解範囲と余弦定理。
TwoBonePositions BlendTwoBonePositions(const TwoBoneBlendInput& in)
{
    const math::Vector3 rootToTip = math::Vector3::Lerp(in.sourceTip, in.solvedTip, in.weight) - in.root;
    const float distance = math::Clamp(rootToTip.Length(),
        std::abs(in.upperLength - in.lowerLength) + math::EPSILON,
        in.upperLength + in.lowerLength - math::EPSILON);
    const math::Vector3 fallbackAxis = (in.sourceTip - in.root).NormalizedOr(
        (in.sourceMid - in.root).NormalizedOr(math::Vector3::FORWARD));
    const math::Vector3 axis = rootToTip.NormalizedOr(fallbackAxis);
    const math::Vector3 sourceReference = in.sourceMid - in.root;
    const math::Vector3 solvedReference = in.solvedMid - in.root;
    const math::Vector3 sourceProjection = sourceReference - axis * math::Vector3::Dot(sourceReference, axis);
    const math::Vector3 solvedProjection = solvedReference - axis * math::Vector3::Dot(solvedReference, axis);
    const math::Vector3 sourceBend = sourceProjection.NormalizedOr(
        solvedProjection.NormalizedOr(ArbitraryPerpendicular(axis)));
    const math::Vector3 solvedBend = solvedProjection.NormalizedOr(sourceBend);
    const float bendCosine = math::Clamp(math::Vector3::Dot(sourceBend, solvedBend), -1.0f, 1.0f);
    const float bendSine = math::Vector3::Dot(axis, math::Vector3::Cross(sourceBend, solvedBend));
    // 反対向きの Pole も円周上で補間し、中間 weight で曲げ方向が消えて膝が反転するのを防ぐ。
    const float bendAngle = std::abs(bendSine) <= math::EPSILON && bendCosine < 0.0f
        ? math::PI : std::atan2(bendSine, bendCosine);
    const math::Vector3 bend = math::Quaternion::FromAxisAngle(axis, bendAngle * in.weight) * sourceBend;
    const float cosine = math::Clamp(
        (in.upperLength * in.upperLength + distance * distance - in.lowerLength * in.lowerLength) /
        (2.0f * in.upperLength * distance), -1.0f, 1.0f);
    const float sine = std::sqrt(math::Max(0.0f, 1.0f - cosine * cosine));
    TwoBonePositions result;
    result.mid = in.root + axis * (in.upperLength * cosine) + bend * (in.upperLength * sine);
    result.tip = in.root + axis * distance;
    return result;
}

void UploadBoneMatrices(AnimatorComponent& animator, renderer::ResourceManager& resources)
{
    SkinningCB cb{};
    for (int i = 0; i < asset::MAX_SKINNING_BONES; ++i) {
        cb.boneMatrices[i] = math::Matrix4::Identity();
    }

    for (size_t i = 0; i < animator.boneMatrices.size(); ++i) {
        cb.boneMatrices[i] = animator.boneMatrices[i];
    }

    resources.Update(animator.skinningBuffer.Get(), &cb, sizeof(SkinningCB));
}

using bone_pose_detail::BonePoseTarget;

/// @note TipBone 以下の子孫を、TipBone の移動量だけ平行移動して FK ワールド回転を維持する。
/// @note IK 補正を子孫の回転へ直接伝播させると末端の子ボーンまで Pole 方向へ引っ張られて
/// @note 見えるため、位置移動には追従させても回転は FK のワールド姿勢を保つ。
void TranslateDescendantsKeepFkRotation(const BonePoseTarget& pose,
                                        int nodeIndex,
                                        const math::Vector3& worldDelta)
{
    const asset::Skeleton& skeleton = pose.skeleton;
    if (nodeIndex < 0 || nodeIndex >= static_cast<int>(skeleton.nodes.size())) {
        return;
    }

    for (int childIdx : skeleton.nodes[static_cast<size_t>(nodeIndex)].children) {
        if (childIdx < 0 || childIdx >= static_cast<int>(skeleton.nodes.size())) {
            continue;
        }
        if (childIdx >= static_cast<int>(pose.renderer.nodeEntities.size())) {
            continue;
        }
        if (childIdx >= static_cast<int>(pose.animator.nodeGlobalTransforms.size())) {
            continue;
        }

        GameObject* childGo = pose.scene.GetGameObject(pose.renderer.nodeEntities[static_cast<size_t>(childIdx)]);
        if (!childGo) {
            continue;
        }

        // ワールド姿勢として組む (local position だと ToeBase 等の子ボーンで
        // 親基準座標がワールド座標として扱われる)。親は再帰の 1 段上で確定済みだが
        // 子の world は先行する腰補正を含むため、足首に今回追加した差分だけを足す。
        // 値をコピーしてから CommitBoneWorldPose へ渡す。参照のまま渡すと
        // Commit が同じ Transform を書き換え、引数が書き込み途中の値を指す。
        const math::Vector3    fkPosition = childGo->transform.worldPosition;
        const math::Quaternion fkRotation = childGo->transform.worldRotation;
        const math::Vector3    fkScale    = childGo->transform.worldScale;
        bone_pose_detail::CommitBoneWorldPose(pose, childIdx, fkPosition + worldDelta, fkRotation, fkScale);

        TranslateDescendantsKeepFkRotation(pose, childIdx, worldDelta);
    }
}

/// @note FootPlace がフレーム内で後続 Solver へ渡す全身補正状態。
/// @note 足→腰→脊椎の依存を Component の永続状態ではなく 1 フレーム限定で明示する。
struct IKBodyState {
    float appliedHipOffset = 0.0f;
    /// @note 両足のうち大きいほうの地形補正量 (m)。Spine auto-weight の駆動値として使う。
    /// @note 平地では ≈0、坂道では足高さ差に比例して増加するため weight の自動変調に適する。
    float terrainSlopeMetric = 0.0f;
    bool leftFootGrounded = false;
    bool rightFootGrounded = false;
    std::vector<math::Vector3> solvedPositions;
    std::vector<math::Quaternion> solvedRotations;
    std::vector<bool> hasSolvedPose;

    /// @note 先行 Solver が index の骨を確定済みならその位置を、なければ fk を返す。
    math::Vector3 PositionOr(size_t index, const math::Vector3& fk) const
    {
        return index < hasSolvedPose.size() && hasSolvedPose[index] ? solvedPositions[index] : fk;
    }

    /// @note 先行 Solver が index の骨を確定済みならその回転を、なければ fk を返す。
    math::Quaternion RotationOr(size_t index, const math::Quaternion& fk) const
    {
        return index < hasSolvedPose.size() && hasSolvedPose[index] ? solvedRotations[index] : fk;
    }
};

/// @note 1 つの Solver を解くときに共通して使う入力。
struct IKSolveContext {
    BonePoseTarget pose;                   ///< 骨姿勢の書き戻し先。
    physics::World& world;                 ///< 足の接地判定に使う物理ワールド。
    const math::Quaternion& ownerRotation; ///< IK を持つ GameObject のワールド回転。
    float deltaTime;                       ///< このフレームの時間 [s]。
    IKBodyState& bodyState;                ///< 先行 Solver が確定した姿勢と全身補正状態。
};
/// @note 同じフレームの反復は同じ FK 基準と前フレーム履歴から再評価し、weight と応答時間を累積しない。
struct LookAtFrameState {
    math::Quaternion sourceRotation = math::Quaternion::Identity();
    math::Quaternion historyRotation = math::Quaternion::Identity();
    bool initialized = false;
};

struct HumanoidLegNames {
    const char* root;
    const char* mid;
    const char* foot;
    const char* toe;
};

struct LegNodes {
    int root = -1;
    int mid  = -1;
    int foot = -1;
    int toe  = -1;
    float upperLength = 0.0f;
    float lowerLength = 0.0f;
    GameObject* rootGo = nullptr;
    GameObject* midGo  = nullptr;
    GameObject* footGo = nullptr;
    float surfaceOffset = 0.05f;
    bool physicsShape = false;
    bool physicsSupported = false;
    float physicsSupportWeight = 0.0f;
    math::Vector3 physicsFootPosition = math::Vector3::ZERO;
    math::Vector3 physicsSupportPoint = math::Vector3::ZERO;
    math::Vector3 physicsSupportNormal = math::Vector3::UP;
    const physics::Collider* physicsSupportCollider = nullptr;
    math::Quaternion surfaceRotation = math::Quaternion::Identity();

    /// @note ResolveLeg 時点 (= このフレームの IK がまだ何も書いていない時点) の FK ワールド姿勢。
    /// @note 脚 Solver は Transform が素の FK である前提で hipDelta を自前で足し込む。
    /// @note 同フレームの ApplyNodeAndDescendantsOffset がヒップ subtree の Transform を
    /// @note 書き換えた後に読み直すと hipDelta が二重に乗るため、ここで FK を凍結する。
    math::Vector3    rootFkPosition = math::Vector3::ZERO;
    math::Vector3    midFkPosition  = math::Vector3::ZERO;
    math::Vector3    footFkPosition = math::Vector3::ZERO;
    math::Quaternion rootFkRotation = math::Quaternion::Identity();
    math::Quaternion midFkRotation  = math::Quaternion::Identity();
    math::Quaternion footFkRotation = math::Quaternion::Identity();
    math::Vector3    rootFkScale    = math::Vector3::ONE;
    math::Vector3    midFkScale     = math::Vector3::ONE;
    math::Vector3    footFkScale    = math::Vector3::ONE;
};

using GroundHit = physics::RaycastHit;

const physics::ColliderFilter kGroundFilter = [](const physics::ColliderInstance& instance) {
    return !instance.isTrigger && (!instance.body || instance.body->IsStatic());
};

std::string CanonicalBoneName(std::string name)
{
    std::replace(name.begin(), name.end(), '\\', '/');
    const std::string helper = "_$AssimpFbx$_";
    if (const size_t helperPos = name.find(helper); helperPos != std::string::npos) {
        name = name.substr(0, helperPos);
    }
    if (const size_t pathPos = name.find_last_of("/|"); pathPos != std::string::npos) {
        name = name.substr(pathPos + 1);
    }
    if (const size_t namespacePos = name.find_last_of(':'); namespacePos != std::string::npos) {
        name = name.substr(namespacePos + 1);
    }
    return name;
}

int FindHumanoidNode(const asset::Skeleton& skeleton, const std::string& humanoidName)
{
    if (humanoidName.empty()) {
        return -1;
    }
    if (const auto exact = skeleton.nodeMap.find(humanoidName); exact != skeleton.nodeMap.end()) {
        return exact->second;
    }
    for (size_t i = 0; i < skeleton.nodes.size(); ++i) {
        if (CanonicalBoneName(skeleton.nodes[i].name) == humanoidName) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

bool ResolveLeg(const BonePoseTarget& pose,
                const HumanoidLegNames& names,
                LegNodes& out)
{
    const asset::Skeleton& skeleton = pose.skeleton;
    const SkinnedMeshRenderer& renderer = pose.renderer;
    const AnimatorComponent& animator = pose.animator;
    out.root = FindHumanoidNode(skeleton, names.root);
    out.mid  = FindHumanoidNode(skeleton, names.mid);
    out.foot = FindHumanoidNode(skeleton, names.foot);
    out.toe  = FindHumanoidNode(skeleton, names.toe);
    if (out.root < 0 || out.mid < 0 || out.foot < 0) {
        return false;
    }

    const size_t root = static_cast<size_t>(out.root);
    const size_t mid  = static_cast<size_t>(out.mid);
    const size_t foot = static_cast<size_t>(out.foot);
    if (root >= renderer.nodeEntities.size() || mid >= renderer.nodeEntities.size() ||
        foot >= renderer.nodeEntities.size() || root >= animator.nodeGlobalTransforms.size() ||
        mid >= animator.nodeGlobalTransforms.size() || foot >= animator.nodeGlobalTransforms.size()) {
        return false;
    }

    out.rootGo = pose.scene.GetGameObject(renderer.nodeEntities[root]);
    out.midGo  = pose.scene.GetGameObject(renderer.nodeEntities[mid]);
    out.footGo = pose.scene.GetGameObject(renderer.nodeEntities[foot]);
    if (!out.rootGo || !out.midGo || !out.footGo) {
        return false;
    }

    // ここが「このフレームの FK」を凍結する唯一の地点。以降 Solver は Transform を
    // 読み直さず、このスナップショットだけを入力にする。
    out.rootFkPosition = out.rootGo->transform.worldPosition;
    out.midFkPosition  = out.midGo->transform.worldPosition;
    out.footFkPosition = out.footGo->transform.worldPosition;
    out.rootFkRotation = out.rootGo->transform.worldRotation;
    out.midFkRotation  = out.midGo->transform.worldRotation;
    out.footFkRotation = out.footGo->transform.worldRotation;
    out.rootFkScale    = out.rootGo->transform.worldScale;
    out.midFkScale     = out.midGo->transform.worldScale;
    out.footFkScale    = out.footGo->transform.worldScale;

    out.upperLength = (out.midFkPosition - out.rootFkPosition).Length();
    out.lowerLength = (out.footFkPosition - out.midFkPosition).Length();
    return out.upperLength > math::EPSILON && out.lowerLength > math::EPSILON;
}

/// @note 骨とその子孫すべてを、FK の姿勢から worldDelta だけ平行移動して確定する。
void ApplyNodeAndDescendantsOffset(const BonePoseTarget& pose,
                                   int nodeIndex,
                                   const math::Vector3& worldDelta)
{
    const asset::Skeleton& skeleton = pose.skeleton;
    if (nodeIndex < 0 || nodeIndex >= static_cast<int>(skeleton.nodes.size()) ||
        nodeIndex >= static_cast<int>(pose.renderer.nodeEntities.size()) ||
        nodeIndex >= static_cast<int>(pose.animator.nodeGlobalTransforms.size())) {
        return;
    }
    const GameObject* bone = pose.scene.GetGameObject(pose.renderer.nodeEntities[static_cast<size_t>(nodeIndex)]);
    if (!bone) {
        return;
    }
    // Commit が同じ Transform を書き換えるため、FK 値はコピーしてから渡す。
    const math::Vector3    fkPosition = bone->transform.worldPosition;
    const math::Quaternion fkRotation = bone->transform.worldRotation;
    const math::Vector3    fkScale    = bone->transform.worldScale;
    bone_pose_detail::CommitBoneWorldPose(pose, nodeIndex, fkPosition + worldDelta, fkRotation, fkScale);
    for (int child : skeleton.nodes[static_cast<size_t>(nodeIndex)].children) {
        ApplyNodeAndDescendantsOffset(pose, child, worldDelta);
    }
}

/// @note 片足分の接地調査の入力と結果。左右で同じ処理を使い回すためにまとめる。
struct FootSide {
    LegNodes  leg;                  ///< 脚の骨と、ResolveLeg が凍結した FK 姿勢。
    GroundHit hit{};                ///< 足首直下の地面。hasGround が false のときは法線だけが有効。
    float     correction = 0.0f;    ///< 地面へ合わせる上下補正量 [m]。
    bool      exists = false;       ///< 脚の骨が解決できたか。
    bool      hasGround = false;    ///< 足首直下に地面があるか。
    float     targetWeight = 0.0f;  ///< 接地の目標重み。
    bool      grounded = false;     ///< targetWeight が有効で、接地とみなすか。
};

/// @note 片足の平滑化済みの支持オフセットと足裏法線への参照と、その平滑化係数。
struct FootSmoothing {
    math::Vector3& supportOffset;  ///< 物理リグの支持点へ寄せる水平オフセット。
    math::Vector3& soleNormal;     ///< 平滑化した足裏法線。
    float alpha;                   ///< 1 フレームあたりの平滑化係数。
};

/// @note 物理リグの支持情報から、足首を水平へ寄せる平滑化済みの支持オフセットを更新する。
void UpdateFootSupportOffset(const IKChain& chain,
                             LegNodes& leg,
                             const RagdollRig* rig,
                             FootSmoothing& smoothing)
{
    leg.physicsSupported=rig && leg.physicsSupportWeight>0.0f
        && rig->TryGetBoneSupport(leg.footGo->name,leg.physicsFootPosition,leg.physicsSupportPoint,
            leg.physicsSupportNormal,leg.physicsSupportCollider);
    auto supportOffset=leg.physicsSupported ? leg.physicsFootPosition-leg.footFkPosition : math::Vector3::ZERO;
    supportOffset.y=0.0f;
    const float offsetLength=supportOffset.Length();
    if (offsetLength>chain.maxCorrection && offsetLength>math::EPSILON) {
        supportOffset=supportOffset*(chain.maxCorrection/offsetLength);
    }
    // 接触が瞬断しても目標速度を不連続にしない。大きく転倒した足を無制限に追従しない。
    smoothing.supportOffset=leg.physicsSupportWeight>0.0f
        ? math::Vector3::Lerp(smoothing.supportOffset,supportOffset,smoothing.alpha) : math::Vector3::ZERO;
    const float smoothedLength = smoothing.supportOffset.Length();
    if (smoothedLength > chain.maxCorrection && smoothedLength > math::EPSILON) {
        smoothing.supportOffset = smoothing.supportOffset * (chain.maxCorrection / smoothedLength);
    }
    leg.physicsFootPosition=leg.footFkPosition+smoothing.supportOffset;
}

/// @note 足首直下の地面を取得し、上下両方向の接地補正量を side.correction へ返す。
/// @return 地面を見つけたら true。
bool QueryFootCorrection(physics::World& world,
                         const IKChain& chain,
                         FootSide& side,
                         const RagdollRig* rig,
                         FootSmoothing smoothing)
{
    LegNodes& leg = side.leg;
    GroundHit& outHit = side.hit;
    side.correction = 0.0f;
    const float legLength = leg.upperLength + leg.lowerLength;
    UpdateFootSupportOffset(chain, leg, rig, smoothing);
    const auto rayPosition=leg.footFkPosition+smoothing.supportOffset*leg.physicsSupportWeight;
    const math::Vector3 origin = rayPosition +
                                 math::Vector3::UP * (legLength * chain.rayUpRatio);
    bool hasGround = true;
    if (leg.physicsSupported) {
        // SAT の代表法線を地形の面法線と混同しない。支持中の同じ collider へ照会し、動的支持も含める。
        const auto supportFilter=[&](const physics::ColliderInstance& instance) {
            return !instance.isTrigger && instance.collider==leg.physicsSupportCollider;
        };
        if (!world.Query().Raycast(origin,-math::Vector3::UP,legLength*chain.rayDownRatio,outHit,supportFilter)) {
            // つま先だけが縁に掛かり足首直下が面外のときは、支持面を足首の XZ へ延長する。
            outHit.normal=leg.physicsSupportNormal;
            outHit.point={rayPosition.x,leg.physicsSupportPoint.y
                -(outHit.normal.x*(rayPosition.x-leg.physicsSupportPoint.x)
                    +outHit.normal.z*(rayPosition.z-leg.physicsSupportPoint.z))/outHit.normal.y,rayPosition.z};
        }
    } else {
        hasGround = world.Query().Raycast(origin, -math::Vector3::UP,
            legLength * chain.rayDownRatio, outHit, kGroundFilter);
    }

    if (hasGround) {
        smoothing.soleNormal=rig && leg.physicsSupportWeight>0.0f
            ? math::Vector3::Lerp(smoothing.soleNormal,outHit.normal,smoothing.alpha).NormalizedOr(outHit.normal)
            : outHit.normal;
    }
    leg.surfaceOffset = chain.footSurfaceOffset;
    leg.surfaceRotation = leg.footFkRotation;
    // 地面を見失っても形状と直前の法線を保ち、離地時の水平・姿勢補正を重みとともに戻す。
    const auto surfaceNormal = hasGround ? outHit.normal : smoothing.soleNormal;
    leg.physicsShape = rig && rig->TryGetFootPlacement(
        leg.footGo->name, leg.footFkRotation, surfaceNormal, leg.surfaceRotation, leg.surfaceOffset,&smoothing.soleNormal);
    if (!hasGround) {
        outHit.normal = surfaceNormal;
        return false;
    }
    const float raw = outHit.point.y + leg.surfaceOffset - leg.footFkPosition.y;
    const float magnitude = std::abs(raw);
    const float deadZone = leg.physicsShape ? 0.0f : chain.correctionDeadZone;
    if (magnitude <= deadZone) {
        return true;
    }

    const float signedCorrection = raw > 0.0f
        ? magnitude - deadZone
        : -(magnitude - deadZone);
    side.correction = math::Clamp(
        signedCorrection, -chain.maxCorrection, chain.maxCorrection);
    return true;
}

/// @note 脚 1 本ぶんの IK 入力。
struct FootLegRequest {
    const LegNodes& leg;         ///< ResolveLeg が凍結した脚の骨と FK 姿勢。
    float correction;            ///< 足首の上下補正量 [m]。
    float effectiveWeight;       ///< IK の重みに接地の重みを掛けた値。
    math::Vector3 hipDelta;      ///< 腰を動かしたワールド差分。
    const GroundHit* groundHit;  ///< 足首直下の地面。足裏を地面へ揃えるときに使う。
};

/// @note 解いた脚 3 関節のワールド姿勢。
struct SolvedLegPose {
    math::Vector3    root;          ///< 付け根の位置。
    math::Vector3    mid;           ///< 膝の位置。
    math::Vector3    foot;          ///< 足首の位置。
    math::Quaternion rootRotation;  ///< 付け根の回転。
    math::Quaternion midRotation;   ///< 膝の回転。
    math::Quaternion footRotation;  ///< 足首の回転。
};

/// @note 膝の曲げ方向を決める。FK の曲げ方向を優先し、autoPole が有効なら指定方向と信頼度で混ぜる。
/// @param[in] axis 付け根から足先目標への単位ベクトル。
/// @param[in] fkBendRaw 付け根から FK の膝への、軸成分を除く前のベクトル。
math::Vector3 ComputeLegBendDirection(const IKChain& chain,
                                      const math::Quaternion& ownerRotation,
                                      const math::Vector3& axis,
                                      const math::Vector3& fkBendRaw)
{
    // FK 曲げ方向を常に計算する。autoPole で完全上書きすると膝が常に同じ方向を向き
    // 固定化して見えるため、FK 方向を優先し逆半球になる場合のみ preferred で補正する。
    const math::Vector3 fkBend    = fkBendRaw - axis * math::Vector3::Dot(fkBendRaw, axis);

    math::Vector3 bendRaw = math::Vector3::ZERO;
    if (chain.autoPole &&
        chain.autoPoleLocalDirection.LengthSq() > math::EPSILON * math::EPSILON) {
        const math::Vector3 preferredDirection =
            (ownerRotation * chain.autoPoleLocalDirection.Normalized()).Normalized();
        const math::Vector3 preferredBend =
            preferredDirection - axis * math::Vector3::Dot(preferredDirection, axis);
        if (fkBend.LengthSq() > math::EPSILON * math::EPSILON &&
            preferredBend.LengthSq() > math::EPSILON * math::EPSILON) {
            // fkBend の信頼度は sin²θ = |fkBend|²/|fkBendRaw|²。膝が axis とほぼ平行になる
            // スイング相では fkBend がほぼゼロで正規化後の方向が任意になるため、
            // ハードな閾値ではなく信頼度ウェイトで FK と preferred をブレンドする。
            const float fkBendRawSq = fkBendRaw.LengthSq();
            const float sinSq   = fkBendRawSq > math::EPSILON * math::EPSILON
                                  ? fkBend.LengthSq() / fkBendRawSq : 0.0f;
            // sin²θ > 0.04 (≒ θ > 11.5°) で FK を完全に信頼し、それ未満は preferred へ漸近。
            const float fkWeight = math::Clamp01(sinSq / 0.04f);
            const float agreement = math::Vector3::Dot(
                fkBend.Normalized(), preferredBend.Normalized());
            // 半球境界では重みとその傾きを 0 にし、小さな FK 変化で膝の解を切り替えない。
            const float agreementWeight = math::Clamp01(agreement);
            const float blendWeight = fkWeight * agreementWeight * agreementWeight * (3.0f - 2.0f * agreementWeight);
            bendRaw = fkBend * blendWeight + preferredBend * (1.0f - blendWeight);
        } else {
            bendRaw = preferredBend.LengthSq() > math::EPSILON * math::EPSILON
                ? preferredBend : fkBend;
        }
    }
    // 曲げ方向が決まらなければ、FK の曲げ方向へ戻す。
    if (bendRaw.LengthSq() <= math::EPSILON * math::EPSILON) {
        bendRaw = fkBend;
    }
    return bendRaw.LengthSq() > math::EPSILON * math::EPSILON
        ? bendRaw.Normalized() : ArbitraryPerpendicular(axis);
}

/// @note 足首の回転を決める。物理の足形状があればその面へ、なければ地面の法線へ足裏を重みで揃える。
math::Quaternion ComputeFootRotation(const IKChain& chain,
                                     const LegNodes& leg,
                                     const GroundHit* groundHit,
                                     float effectiveWeight)
{
    math::Quaternion footRotation = leg.footFkRotation;
    if (leg.physicsShape) {
        footRotation = math::Quaternion::Slerp(footRotation, leg.surfaceRotation, effectiveWeight);
    } else if (groundHit && chain.footNormalAxis.LengthSq() > math::EPSILON * math::EPSILON) {
        const math::Vector3 sole =
            (footRotation * chain.footNormalAxis.Normalized()).Normalized();
        const math::Quaternion aligned =
            (FromToRotation(sole, groundHit->normal) * footRotation).Normalized();
        footRotation = math::Quaternion::Slerp(footRotation, aligned, effectiveWeight);
    }
    return footRotation;
}

/// @note 解いた脚の姿勢を骨とエンティティが揃っていることを確かめてワールドポーズとして確定する。
/// @param[in] footDelta 足首に加えた移動量。足首以下の子孫を同じ量だけ平行移動する。
/// @return 骨番号が範囲外で確定できなければ false。
bool CommitLegPose(const BonePoseTarget& pose,
                   const LegNodes& leg,
                   const SolvedLegPose& solved,
                   const math::Vector3& footDelta)
{
    if (leg.root < 0 || leg.mid < 0 || leg.foot < 0 ||
        leg.root >= static_cast<int>(pose.skeleton.nodes.size()) ||
        leg.mid >= static_cast<int>(pose.skeleton.nodes.size()) ||
        leg.foot >= static_cast<int>(pose.skeleton.nodes.size()) ||
        leg.root >= static_cast<int>(pose.animator.nodeGlobalTransforms.size()) ||
        leg.mid >= static_cast<int>(pose.animator.nodeGlobalTransforms.size()) ||
        leg.foot >= static_cast<int>(pose.animator.nodeGlobalTransforms.size())) {
        return false;
    }

    // 腿 → 脛 → 足首の順に確定させる。Commit は local を親のワールド姿勢から逆算するため、
    // 親を先に書かないと子の local が古い親基準で求まる。
    const math::Vector3 rootScale = leg.rootGo->transform.worldScale;
    const math::Vector3 midScale  = leg.midGo->transform.worldScale;
    const math::Vector3 footScale = leg.footGo->transform.worldScale;
    bone_pose_detail::CommitBoneWorldPose(pose, leg.root, solved.root, solved.rootRotation, rootScale);
    bone_pose_detail::CommitBoneWorldPose(pose, leg.mid, solved.mid, solved.midRotation, midScale);
    bone_pose_detail::CommitBoneWorldPose(pose, leg.foot, solved.foot, solved.footRotation, footScale);
    TranslateDescendantsKeepFkRotation(pose, leg.foot, footDelta);
    return true;
}

/// @note 許容距離の手前から接地重みを下げ、補正の出入りで姿勢が跳ねないようにする。
float FootPlantProximity(float height, float plantDistance)
{
    if (plantDistance <= math::EPSILON) {
        return height <= math::EPSILON ? 1.0f : 0.0f;
    }
    const float fullWeightDistance = plantDistance / 3.0f;
    const float fade = math::Clamp01((height - fullWeightDistance) / (plantDistance - fullWeightDistance));
    return 1.0f - fade * fade * (3.0f - 2.0f * fade);
}

/// @note 地面高さをゴールに解析的 2-Bone IK を解き、膝位置と足首位置を同時に更新する。
bool SolveFootLeg(const IKChain& chain,
                  const IKSolveContext& solve,
                  const FootLegRequest& request)
{
    const LegNodes& leg = request.leg;
    const math::Vector3& hipDelta = request.hipDelta;
    const float effectiveWeight = request.effectiveWeight;
    // 離地後も接地重みが残る間は水平位置と足裏姿勢を連続的に FK へ戻す。
    if (effectiveWeight <= math::EPSILON) {
        return false;
    }

    // ヒップ補正は直前に Transform へ書き戻されているため、ここでライブ値を読むと
    // hipDelta が root / foot の両方へ二重に加算される。ResolveLeg の FK スナップショットを使う。
    const math::Vector3 rootFk = leg.rootFkPosition;
    const math::Vector3 midFk  = leg.midFkPosition;
    const math::Vector3 footFk = leg.footFkPosition;
    const math::Vector3 root   = rootFk + hipDelta;
    math::Vector3 target = footFk + math::Vector3{ 0.0f, request.correction, 0.0f };
    // 接地中の水平位置を物理から戻し、腰・膝も同じ足目標へ解く。FK の末端だけで接触面を引っ張らない。
    if (leg.physicsShape && leg.physicsSupportWeight>0.0f) {
        target.x=math::Lerp(target.x,leg.physicsFootPosition.x,leg.physicsSupportWeight);
        target.z=math::Lerp(target.z,leg.physicsFootPosition.z,leg.physicsSupportWeight);
    }
    const math::Vector3 rootToTarget = target - root;
    const float rawDistance = rootToTarget.Length();
    if (rawDistance <= math::EPSILON) {
        return false;
    }

    const float maxDistance = leg.upperLength + leg.lowerLength;
    const float minDistance = math::Abs(leg.upperLength - leg.lowerLength) + math::EPSILON;
    // FK の脚長を維持し、足の目標だけを到達可能域へ制限する。腰の上下限を超えて追従しない。
    const float distance = math::Clamp(rawDistance, minDistance, maxDistance - math::EPSILON);
    const math::Vector3 axis = rootToTarget * (1.0f / rawDistance);
    const math::Vector3 effectiveTarget = root + axis * distance;

    const math::Vector3 bend = ComputeLegBendDirection(
        chain, solve.ownerRotation, axis, (midFk + hipDelta) - root);
    // 余弦定理で、付け根から中間関節までの位置を求める。
    const float cosine = math::Clamp(
        (leg.upperLength * leg.upperLength + distance * distance - leg.lowerLength * leg.lowerLength) /
        (2.0f * leg.upperLength * distance), -1.0f, 1.0f);
    const float sine = std::sqrt(math::Max(0.0f, 1.0f - cosine * cosine));
    const math::Vector3 solvedMid = root + axis * (leg.upperLength * cosine) +
                                    bend * (leg.upperLength * sine);

    // 解いた位置と FK の位置を重みで混ぜ、各骨の回転を求める。
    const TwoBonePositions blended = BlendTwoBonePositions({
        root, midFk + hipDelta, footFk + hipDelta, solvedMid, effectiveTarget,
        leg.upperLength, leg.lowerLength, effectiveWeight });
    SolvedLegPose solved;
    solved.root = root;
    solved.mid = blended.mid;
    solved.foot = blended.tip;
    solved.rootRotation =
        (FromToRotation((midFk - rootFk).Normalized(), (solved.mid - root).Normalized()) *
         leg.rootFkRotation).Normalized();
    solved.midRotation =
        (FromToRotation((footFk - midFk).Normalized(), (solved.foot - solved.mid).Normalized()) *
         leg.midFkRotation).Normalized();
    solved.footRotation = ComputeFootRotation(chain, leg, request.groundHit, effectiveWeight);

    return CommitLegPose(solve.pose, leg, solved, solved.foot - (footFk + hipDelta));
}

/// @note Inspector の直接入力と旧保存データも SDK と同じ有限範囲に収める。
void SanitizeFootPlaceChain(IKChain& chain)
{
    auto bounded = [](float value, float fallback, float maximum) {
        return std::isfinite(value) ? std::clamp(value, 0.0f, maximum) : fallback;
    };
    chain.rayUpRatio = bounded(chain.rayUpRatio, 0.5f, 2.0f);
    chain.rayDownRatio = bounded(chain.rayDownRatio, 1.2f, 4.0f);
    chain.footSurfaceOffset = bounded(chain.footSurfaceOffset, 0.05f, 0.5f);
    chain.correctionDeadZone = bounded(chain.correctionDeadZone, 0.025f, 0.25f);
    chain.maxCorrection = bounded(chain.maxCorrection, 0.12f, 1.0f);
    chain.footPlantDistance = bounded(chain.footPlantDistance, 0.06f, 1.0f);
    chain.smoothTime = bounded(chain.smoothTime, 0.10f, 1.0f);
    chain.hipWeight = bounded(chain.hipWeight, 1.0f, 1.0f);
    chain.maxHipLowering = bounded(chain.maxHipLowering, 0.10f, 1.0f);
    chain.maxHipRaising = bounded(chain.maxHipRaising, 0.0f, 1.0f);
    chain.hipBendReserve = bounded(chain.hipBendReserve, 0.0f, 0.25f);
}

/// @note IK の重みが 0 になったフレームで、平滑化の残量と接地の状態を捨てる。
void ResetFootPlaceSmoothing(IKChain& chain, IKBodyState& bodyState)
{
    // ジャンプへ遷移したフレームで平滑化残量を適用すると、片脚だけ旧Pole方向へねじれる。
    chain.smoothedLeft = 0.0f;
    chain.smoothedRight = 0.0f;
    chain.smoothedHip = 0.0f;
    chain.smoothedTerrainOnlyHip = 0.0f;
    chain.smoothedLeftSupportOffset=chain.smoothedRightSupportOffset=math::Vector3::ZERO;
    chain.smoothedLeftSoleNormal=chain.smoothedRightSoleNormal=math::Vector3::UP;
    chain.leftPlantWeight = 0.0f;
    chain.rightPlantWeight = 0.0f;
    bodyState.leftFootGrounded = false;
    bodyState.rightFootGrounded = false;
    bodyState.terrainSlopeMetric = 0.0f;
}

/// @note owner から親をたどって有効な RagdollComponent を探し、左右の脚へ物理支持の重みを渡す。
/// @return 見つかったリグ。useRagdollFootShape が無効、または見つからなければ nullptr。
const RagdollRig* FindLegRagdollRig(const IKChain& chain,
                                    GameObject* owner,
                                    LegNodes& left,
                                    LegNodes& right)
{
    const RagdollRig* physicsRig = nullptr;
    if (!chain.useRagdollFootShape) {
        return physicsRig;
    }
    while (owner) {
        if (const auto* component = owner->GetComponent<RagdollComponent>(); component && component->enabled) {
            physicsRig = component->runtime.rig.get();
            left.physicsSupportWeight=right.physicsSupportWeight=component->mode==RagdollMode::Active
                ? math::Clamp01(component->weight) : 0.0f;
            break;
        }
        owner = owner->GetParent();
    }
    return physicsRig;
}

/// @note 足裏と地面との距離から、左右の足の目標重みと接地の有無を決める。
void ComputeFootTargetWeights(const IKChain& chain, FootSide& left, FootSide& right)
{
    const float leftSoleY = left.leg.footFkPosition.y - left.leg.surfaceOffset;
    const float rightSoleY = right.leg.footFkPosition.y - right.leg.surfaceOffset;
    // 足裏と地面との距離から、足を付ける重みと接地の有無を決める。
    const float plantDistance = chain.footPlantDistance;
    const float leftPoseWeight = right.hasGround ? FootPlantProximity(leftSoleY - rightSoleY, plantDistance) : 1.0f;
    const float rightPoseWeight = left.hasGround ? FootPlantProximity(rightSoleY - leftSoleY, plantDistance) : 1.0f;
    const float leftGroundWeight = left.hasGround ? FootPlantProximity(leftSoleY - left.hit.point.y, plantDistance) : 0.0f;
    const float rightGroundWeight = right.hasGround ? FootPlantProximity(rightSoleY - right.hit.point.y, plantDistance) : 0.0f;
    // 坂や下り段差では支持側を基準に低い地面へ届かせる。両足が浮く間は支持を作らない。
    left.targetWeight = left.hasGround
        ? leftPoseWeight * std::max(leftGroundWeight, rightPoseWeight * rightGroundWeight) : 0.0f;
    right.targetWeight = right.hasGround
        ? rightPoseWeight * std::max(rightGroundWeight, leftPoseWeight * leftGroundWeight) : 0.0f;
    left.grounded = left.targetWeight > math::EPSILON;
    right.grounded = right.targetWeight > math::EPSILON;
}

/// @note 接地重みと足の持ち上げ量を、平滑化係数 alpha で前フレームの値へ近づける。
void SmoothFootPlantState(IKChain& chain, const FootSide& left, const FootSide& right, float alpha)
{
    chain.leftPlantWeight = math::Lerp(chain.leftPlantWeight, left.targetWeight, alpha);
    chain.rightPlantWeight = math::Lerp(chain.rightPlantWeight, right.targetWeight, alpha);
    if (!left.grounded && chain.leftPlantWeight <= math::EPSILON) {
        chain.smoothedLeftSupportOffset = math::Vector3::ZERO;
    }
    if (!right.grounded && chain.rightPlantWeight <= math::EPSILON) {
        chain.smoothedRightSupportOffset = math::Vector3::ZERO;
    }
    // 足の持ち上げ量を平滑化する。
    chain.smoothedLeft = std::clamp(math::Lerp(
        chain.smoothedLeft, left.grounded ? left.correction : 0.0f, alpha), -chain.maxCorrection, chain.maxCorrection);
    chain.smoothedRight = std::clamp(math::Lerp(
        chain.smoothedRight, right.grounded ? right.correction : 0.0f, alpha), -chain.maxCorrection, chain.maxCorrection);
}

/// @note 腰の補正結果。
struct HipCorrection {
    math::Vector3 delta = math::Vector3::ZERO;  ///< 腰を動かしたワールド差分。
    bool modified = false;                      ///< 腰の骨とその子孫を実際に動かしたか。
};

/// @note 最も低い接地補正から腰を下げる量を決め、腰の骨とその子孫へ適用する。
HipCorrection ApplyHipCorrection(IKChain& chain,
                                 const IKSolveContext& solve,
                                 const FootSide& left,
                                 const FootSide& right,
                                 float effectiveWeight,
                                 float alpha)
{
    HipCorrection hip;
    chain.runtimeHipTarget = 0.0f;
    chain.runtimeHipLimited = false;
    if (!(chain.adjustHip && chain.hipWeight > 0.0f)) {
        chain.smoothedHip = 0.0f;
        chain.smoothedTerrainOnlyHip = 0.0f;
        return hip;
    }
    float lowestCorrection = std::numeric_limits<float>::max();
    if (left.grounded) {
        lowestCorrection = std::min(lowestCorrection, chain.smoothedLeft * left.targetWeight);
    }
    if (right.grounded) {
        lowestCorrection = std::min(lowestCorrection, chain.smoothedRight * right.targetWeight);
    }
    if (!left.grounded && !right.grounded) {
        lowestCorrection = 0.0f;
    }
    const float reserve = chain.hipBendReserve * effectiveWeight * std::max(left.targetWeight, right.targetWeight);
    const float requested = (lowestCorrection * effectiveWeight - reserve) * chain.hipWeight;
    const float lower = -chain.maxHipLowering * effectiveWeight;
    const float upper = chain.maxHipRaising * effectiveWeight;
    const float hipTarget = std::clamp(requested, lower, upper);
    chain.runtimeHipTarget = hipTarget;
    chain.runtimeHipLimited = std::abs(requested - hipTarget) > math::EPSILON;
    // 上限を縮めたフレームから制限を守る。平滑化の履歴で旧上限を超過させない。
    chain.smoothedHip = std::clamp(math::Lerp(chain.smoothedHip, hipTarget, alpha), lower, upper);
    chain.smoothedTerrainOnlyHip = std::clamp(
        math::Lerp(chain.smoothedTerrainOnlyHip, lowestCorrection * effectiveWeight * chain.hipWeight, alpha), lower, upper);
    const int hipNode = FindHumanoidNode(solve.pose.skeleton, chain.hipBoneName);
    if (hipNode >= 0) {
        hip.delta.y = chain.smoothedHip;
        if (std::abs(hip.delta.y) > math::EPSILON) {
            ApplyNodeAndDescendantsOffset(solve.pose, hipNode, hip.delta);
            hip.modified = true;
        }
    }
    return hip;
}

/// @note 1 フレームの FootPlace で左右の脚に共通する値。
struct FootPlaceFrame {
    float effectiveWeight;   ///< IK の重み。
    math::Vector3 hipDelta;  ///< 腰を動かしたワールド差分。
};

/// @note 片足が接地中か接地重みが残っていれば、その脚を 2-Bone IK で解く。
/// @return 脚の姿勢を確定したら true。
bool SolveFootSide(const IKChain& chain,
                   const IKSolveContext& solve,
                   const FootSide& side,
                   float smoothedLift,
                   float plantWeight,
                   const FootPlaceFrame& frame)
{
    if (!side.exists || !(side.grounded || plantWeight > math::EPSILON)) {
        return false;
    }
    return SolveFootLeg(chain, solve, FootLegRequest{
        side.leg, smoothedLift, frame.effectiveWeight * plantWeight, frame.hipDelta, &side.hit });
}

/// @note 両足の接地、ヒップ補正、脚の 2-Bone IK を 1 チェーンとして処理する。
bool SolveFootPlace(IKChain& chain, const IKSolveContext& solve, float stateWeight)
{
    SanitizeFootPlaceChain(chain);
    const HumanoidLegNames leftNames{ "LeftUpLeg", "LeftLeg", "LeftFoot", "LeftToeBase" };
    const HumanoidLegNames rightNames{ "RightUpLeg", "RightLeg", "RightFoot", "RightToeBase" };
    FootSide left;
    FootSide right;
    left.exists  = ResolveLeg(solve.pose, leftNames, left.leg);
    right.exists = ResolveLeg(solve.pose, rightNames, right.leg);
    if (!left.exists && !right.exists) {
        return false;
    }

    IKBodyState& bodyState = solve.bodyState;
    const float effectiveWeight = math::Clamp01(
        chain.weight * (chain.useAnimatorIKWeight ? stateWeight : 1.0f));
    if (effectiveWeight <= math::EPSILON) {
        ResetFootPlaceSmoothing(chain, bodyState);
        return false;
    }
    // 左右の足の接地点を調べる。
    const RagdollRig* physicsRig = FindLegRagdollRig(
        chain, left.exists ? left.leg.rootGo : right.leg.rootGo, left.leg, right.leg);
    // 平滑化の係数を求める。
    const float alpha = chain.smoothTime > 0.0f
        ? 1.0f - std::exp(-std::max(solve.deltaTime, 0.0f) / chain.smoothTime) : 1.0f;
    left.hasGround = left.exists &&
        QueryFootCorrection(solve.world, chain, left, physicsRig,
            { chain.smoothedLeftSupportOffset, chain.smoothedLeftSoleNormal, alpha });
    right.hasGround = right.exists &&
        QueryFootCorrection(solve.world, chain, right, physicsRig,
            { chain.smoothedRightSupportOffset, chain.smoothedRightSoleNormal, alpha });
    chain.runtimePhysicsFootShape = left.leg.physicsShape || right.leg.physicsShape;
    ComputeFootTargetWeights(chain, left, right);
    bodyState.leftFootGrounded = chain.runtimeLeftGrounded = left.grounded;
    bodyState.rightFootGrounded = chain.runtimeRightGrounded = right.grounded;
    SmoothFootPlantState(chain, left, right, alpha);

    // 腰を下げる量を決めてから、左右の脚を解く。
    const HipCorrection hip = ApplyHipCorrection(chain, solve, left, right, effectiveWeight, alpha);
    bodyState.appliedHipOffset = chain.runtimeAppliedHip = hip.delta.y;

    // 地形傾斜メトリクス: 両足のうち大きいほうの補正量を Spine auto-weight の駆動値にする。
    // 平地ではほぼ 0 だが坂道では足高さ差に応じて増加するため weight 変調に適している。
    bodyState.terrainSlopeMetric = std::max(
        std::abs(chain.smoothedLeft) * chain.leftPlantWeight,
        std::abs(chain.smoothedRight) * chain.rightPlantWeight);

    // 左右の脚を、IK の重みと接地の重みで解く。
    const FootPlaceFrame frame{ effectiveWeight, hip.delta };
    bool modified = hip.modified;
    modified |= SolveFootSide(chain, solve, left, chain.smoothedLeft, chain.leftPlantWeight, frame);
    modified |= SolveFootSide(chain, solve, right, chain.smoothedRight, chain.rightPlantWeight, frame);
    return modified;
}

/// @note Solver が確定したワールド姿勢を骨行列と後続チェーン共有状態へ反映する。
void WriteSolvedPose(const IKSolveContext& solve,
                     int nodeIndex,
                     const math::Vector3& position,
                     const math::Quaternion& rotation)
{
    const BonePoseTarget& pose = solve.pose;
    if (nodeIndex < 0 || nodeIndex >= static_cast<int>(pose.skeleton.nodes.size()) ||
        nodeIndex >= static_cast<int>(pose.renderer.nodeEntities.size()) ||
        nodeIndex >= static_cast<int>(pose.animator.nodeGlobalTransforms.size())) {
        return;
    }
    const GameObject* bone = pose.scene.GetGameObject(pose.renderer.nodeEntities[static_cast<size_t>(nodeIndex)]);
    if (!bone) {
        return;
    }

    // Commit がこの Transform を書き換えるため、スケールはコピーしてから渡す。
    const math::Vector3 boneScale = bone->transform.worldScale;
    bone_pose_detail::CommitBoneWorldPose(pose, nodeIndex, position, rotation, boneScale);

    IKBodyState& bodyState = solve.bodyState;
    const size_t index = static_cast<size_t>(nodeIndex);
    if (index < bodyState.hasSolvedPose.size()) {
        bodyState.solvedPositions[index] = position;
        bodyState.solvedRotations[index] = rotation;
        bodyState.hasSolvedPose[index] = true;
    }
}

/// @note 親ボーンの剛体変換。originalPivot を solvedPivot へ動かし、rotationDelta だけ回す。
struct RigidSubtreeDelta {
    math::Vector3    originalPivot;          ///< 変換前の支点。
    math::Vector3    solvedPivot;            ///< 変換後の支点。
    math::Quaternion rotationDelta;          ///< 支点まわりの回転差分。
    math::Vector3    inheritedDisplacement;  ///< 親の確定で子の FK がすでにずれている量。
};

/// @note 親ボーンの剛体差分を枝全体へ適用し、Spine/LookAt 配下の肩・腕・目などを追従させる。
void ApplyRigidSubtree(const IKSolveContext& solve,
                       int nodeIndex,
                       const RigidSubtreeDelta& delta)
{
    const BonePoseTarget& pose = solve.pose;
    if (nodeIndex < 0 || nodeIndex >= static_cast<int>(pose.skeleton.nodes.size()) ||
        nodeIndex >= static_cast<int>(pose.renderer.nodeEntities.size())) {
        return;
    }
    const GameObject* bone = pose.scene.GetGameObject(pose.renderer.nodeEntities[static_cast<size_t>(nodeIndex)]);
    if (!bone) {
        return;
    }

    const size_t index = static_cast<size_t>(nodeIndex);
    const math::Vector3 originalPosition = solve.bodyState.PositionOr(
        index, bone->transform.worldPosition + delta.inheritedDisplacement);
    const math::Quaternion originalRotation = solve.bodyState.RotationOr(
        index, bone->transform.worldRotation);
    const math::Vector3 solvedPosition = delta.solvedPivot +
        delta.rotationDelta * (originalPosition - delta.originalPivot);
    const math::Quaternion solvedRotation =
        (delta.rotationDelta * originalRotation).Normalized();
    WriteSolvedPose(solve, nodeIndex, solvedPosition, solvedRotation);

    for (int child : pose.skeleton.nodes[index].children) {
        ApplyRigidSubtree(solve, child, delta);
    }
}

/// @note boneNames の順序を維持したまま Skeleton ノード番号へ解決する。
bool ResolveChainNodes(const asset::Skeleton& skeleton,
                       const std::vector<std::string>& boneNames,
                       std::vector<int>& outNodes)
{
    outNodes.clear();
    outNodes.reserve(boneNames.size());
    for (const auto& boneName : boneNames) {
        const int nodeIndex = FindHumanoidNode(skeleton, boneName);
        if (nodeIndex < 0) {
            return false;
        }
        outNodes.push_back(nodeIndex);
    }
    return !outNodes.empty();
}

/// @note from から to への最短回転を指定角度以内に制限して返す。
math::Quaternion ClampedFromToRotation(const math::Vector3& from,
                                       const math::Vector3& to,
                                       float maxAngleRadians)
{
    const math::Vector3 source = from.Normalized();
    const math::Vector3 target = to.Normalized();
    const float cosine = math::Clamp(math::Vector3::Dot(source, target), -1.0f, 1.0f);
    const float angle = std::acos(cosine);
    if (angle <= maxAngleRadians) {
        return FromToRotation(source, target);
    }

    math::Vector3 axis = math::Vector3::Cross(source, target);
    if (axis.LengthSq() <= math::EPSILON * math::EPSILON) {
        axis = ArbitraryPerpendicular(source);
    }
    return math::Quaternion::FromAxisAngle(axis.Normalized(), maxAngleRadians);
}

/// @note ロールを抑える Up 軸補正。lookAtUpAxis を注視方向まわりでワールド Up へ寄せた回転を返す。
math::Quaternion AlignLookAtUpRoll(const IKChain& chain,
                                   const math::Vector3& desiredDirection,
                                   const math::Quaternion& desiredRotation)
{
    // Up 軸のロールをワールド Up へ寄せ、注視中の首・頭の横倒しを抑える。
    if (chain.lookAtUpAxis.LengthSq() <= math::EPSILON * math::EPSILON) {
        return desiredRotation;
    }
    const math::Vector3 lookDirection = desiredDirection.Normalized();
    const math::Vector3 currentUp =
        (desiredRotation * chain.lookAtUpAxis.Normalized()).Normalized();
    const math::Vector3 projectedCurrent =
        currentUp - lookDirection * math::Vector3::Dot(currentUp, lookDirection);
    const math::Vector3 projectedTarget =
        math::Vector3::UP - lookDirection * math::Vector3::Dot(math::Vector3::UP, lookDirection);
    if (projectedCurrent.LengthSq() > math::EPSILON * math::EPSILON &&
        projectedTarget.LengthSq() > math::EPSILON * math::EPSILON) {
        return (FromToRotation(projectedCurrent.Normalized(), projectedTarget.Normalized()) *
                desiredRotation).Normalized();
    }
    return desiredRotation;
}

/// @note 指定ボーンのローカル注視軸をターゲットへ向け、子孫を剛体追従させる。
bool SolveLookAt(IKChain& chain,
                 const IKSolveContext& solve,
                 float stateWeight,
                 LookAtFrameState& frameState)
{
    // 骨が 1 本のチェーンで、目標と骨が解決できることを確かめる。
    Scene& scene = solve.pose.scene;
    if (chain.boneNames.size() != 1 ||
        chain.lookAtAxis.LengthSq() <= math::EPSILON * math::EPSILON) {
        return false;
    }
    GameObject* target = scene.GetGameObject(chain.targetEntity);
    if (!target) {
        return false;
    }

    const int nodeIndex = FindHumanoidNode(solve.pose.skeleton, chain.boneNames[0]);
    if (nodeIndex < 0 || nodeIndex >= static_cast<int>(solve.pose.renderer.nodeEntities.size())) {
        return false;
    }
    GameObject* bone = scene.GetGameObject(solve.pose.renderer.nodeEntities[static_cast<size_t>(nodeIndex)]);
    if (!bone) {
        return false;
    }

    // 前フレームの解決済みの姿勢があれば、それを起点にする。
    const size_t index = static_cast<size_t>(nodeIndex);
    const math::Vector3 sourcePosition = solve.bodyState.PositionOr(index, bone->transform.worldPosition);
    const math::Quaternion sourceRotation = solve.bodyState.RotationOr(index, bone->transform.worldRotation);
    if (!frameState.initialized) {
        frameState.sourceRotation = sourceRotation;
        frameState.historyRotation = chain.lookAtHasState ? chain.lookAtSmoothedRotation : sourceRotation;
        frameState.initialized = true;
    }
    // 目標へ向く方向から、骨の軸をそちらへ向ける回転を求め、角度の上限で制限する。
    const math::Vector3 desiredDirection =
        target->transform.worldPosition + chain.targetOffset - sourcePosition;
    if (desiredDirection.LengthSq() <= math::EPSILON * math::EPSILON) {
        return false;
    }

    const math::Vector3 currentAxis =
        (frameState.sourceRotation * chain.lookAtAxis.Normalized()).Normalized();
    const float maxAngle = math::Clamp(chain.lookAtClampAngle, 0.0f, 180.0f) *
                           (math::PI / 180.0f);
    const math::Quaternion clampedRotation =
        (ClampedFromToRotation(currentAxis, desiredDirection.Normalized(), maxAngle) *
         frameState.sourceRotation).Normalized();
    const math::Quaternion desiredRotation =
        AlignLookAtUpRoll(chain, desiredDirection, clampedRotation);

    // 重みとスムージングを掛けて、骨の姿勢へ書き込む。
    const float weight = math::Clamp01(chain.weight * stateWeight);
    const math::Quaternion weightedRotation =
        math::Quaternion::Slerp(frameState.sourceRotation, desiredRotation, weight);
    chain.lookAtHasState = true;
    const float response = 1.0f - std::exp(
        -std::max(solve.deltaTime, 0.0001f) * std::max(chain.lookAtSpeed, 0.0f));
    chain.lookAtSmoothedRotation = math::Quaternion::Slerp(
        frameState.historyRotation, weightedRotation, response);

    const math::Quaternion rotationDelta =
        (chain.lookAtSmoothedRotation * sourceRotation.Inverse()).Normalized();
    WriteSolvedPose(solve, nodeIndex, sourcePosition, chain.lookAtSmoothedRotation);
    for (int child : solve.pose.skeleton.nodes[index].children) {
        ApplyRigidSubtree(solve, child,
                          { sourcePosition, sourcePosition, rotationDelta, math::Vector3::ZERO });
    }
    return true;
}

/// @note FABRIK の入力となる Spine チェーンの、解く前の骨の位置・回転・節長。
struct SpineSource {
    std::vector<int>              nodes;         ///< 親から子の順に並べた Skeleton ノード番号。
    std::vector<math::Vector3>    positions;     ///< 各骨のワールド位置。
    std::vector<math::Quaternion> rotations;     ///< 各骨のワールド回転。
    std::vector<float>            lengths;       ///< 節長。要素数は骨の数 - 1。
    float                         totalLength = 0.0f;  ///< 節長の合計。
};

/// @note 骨が親子の順に並んでいることを確かめ、各骨の元の位置・回転・長さを source へ集める。
/// @return 骨が解決できない、順序が違う、節長が 0 のいずれかなら false。
bool GatherSpineSource(const IKChain& chain, const IKSolveContext& solve, SpineSource& source)
{
    const asset::Skeleton& skeleton = solve.pose.skeleton;
    if (!ResolveChainNodes(skeleton, chain.boneNames, source.nodes)) {
        return false;
    }
    const std::vector<int>& nodes = source.nodes;
    const size_t count = nodes.size();
    for (size_t i = 1; i < count; ++i) {
        if (skeleton.nodes[static_cast<size_t>(nodes[i])].parentIndex != nodes[i - 1]) {
            return false;
        }
    }
    source.positions.assign(count, math::Vector3{});
    source.rotations.assign(count, math::Quaternion{});
    source.lengths.assign(count - 1, 0.0f);
    source.totalLength = 0.0f;

    for (size_t i = 0; i < count; ++i) {
        const int nodeIndex = nodes[i];
        if (nodeIndex < 0 || nodeIndex >= static_cast<int>(solve.pose.renderer.nodeEntities.size())) {
            return false;
        }
        const GameObject* bone = solve.pose.scene.GetGameObject(
            solve.pose.renderer.nodeEntities[static_cast<size_t>(nodeIndex)]);
        if (!bone) {
            return false;
        }
        const size_t index = static_cast<size_t>(nodeIndex);
        source.positions[i] = solve.bodyState.PositionOr(index, bone->transform.worldPosition);
        source.rotations[i] = solve.bodyState.RotationOr(index, bone->transform.worldRotation);
        if (i > 0) {
            source.lengths[i - 1] = (source.positions[i] - source.positions[i - 1]).Length();
            if (source.lengths[i - 1] <= math::EPSILON) {
                return false;
            }
            source.totalLength += source.lengths[i - 1];
        }
    }
    return true;
}

/// @note 目標に届くなら一直線に伸ばし、届かなければ反復して骨の長さを保ちながら目標へ近づける。
/// @return 各骨の解の位置。根は動かさない。
std::vector<math::Vector3> SolveSpineFabrik(const SpineSource& source,
                                            const math::Vector3& targetPosition)
{
    const size_t count = source.nodes.size();
    const std::vector<float>& lengths = source.lengths;
    std::vector<math::Vector3> solved = source.positions;
    const math::Vector3 rootPosition = source.positions.front();
    const float rootToTarget = (targetPosition - rootPosition).Length();

    if (rootToTarget >= source.totalLength) {
        const math::Vector3 direction = (targetPosition - rootPosition).Normalized();
        for (size_t i = 1; i < count; ++i) {
            solved[i] = solved[i - 1] + direction * lengths[i - 1];
        }
        return solved;
    }
    constexpr int MAX_ITERATIONS = 12;
    constexpr float TOLERANCE_SQ = 0.000001f;
    for (int iteration = 0; iteration < MAX_ITERATIONS; ++iteration) {
        solved.back() = targetPosition;
        for (size_t i = count - 1; i > 0; --i) {
            const math::Vector3 direction = (solved[i - 1] - solved[i]).Normalized();
            solved[i - 1] = solved[i] + direction * lengths[i - 1];
        }
        solved.front() = rootPosition;
        for (size_t i = 1; i < count; ++i) {
            const math::Vector3 direction = (solved[i] - solved[i - 1]).Normalized();
            solved[i] = solved[i - 1] + direction * lengths[i - 1];
        }
        if ((solved.back() - targetPosition).LengthSq() <= TOLERANCE_SQ) {
            break;
        }
    }
    return solved;
}

/// @note 解いた Spine 各骨の最終姿勢。
struct SpinePose {
    std::vector<math::Vector3>    positions;  ///< 重みを掛けて節長を保った位置。
    std::vector<math::Quaternion> rotations;  ///< 位置の変化に合わせた回転。
};

/// @note 解の位置と元の位置を重みで補間し、骨の回転を求める。
SpinePose BuildSpinePose(const SpineSource& source,
                         const std::vector<math::Vector3>& solved,
                         float weight)
{
    const size_t count = source.nodes.size();
    const std::vector<math::Vector3>& sourcePositions = source.positions;
    const std::vector<math::Quaternion>& sourceRotations = source.rotations;
    SpinePose result;
    std::vector<math::Vector3>& finalPositions = result.positions;
    std::vector<math::Quaternion>& finalRotations = result.rotations;
    finalPositions.resize(count);
    finalRotations.resize(count);
    for (size_t i = 0; i < count; ++i) {
        finalPositions[i] = math::Vector3::Lerp(sourcePositions[i], solved[i], weight);
    }
    // FK/IK 位置の単純補間は中間 Weight で節長を縮めるため、Root から再投影する。
    for (size_t i = 1; i < count; ++i) {
        math::Vector3 direction = finalPositions[i] - finalPositions[i - 1];
        if (direction.LengthSq() <= math::EPSILON * math::EPSILON) {
            direction = sourcePositions[i] - sourcePositions[i - 1];
        }
        finalPositions[i] = finalPositions[i - 1] + direction.Normalized() * source.lengths[i - 1];
    }
    for (size_t i = 0; i + 1 < count; ++i) {
        const math::Quaternion delta = FromToRotation(
            (sourcePositions[i + 1] - sourcePositions[i]).Normalized(),
            (finalPositions[i + 1] - finalPositions[i]).Normalized());
        finalRotations[i] = (delta * sourceRotations[i]).Normalized();
    }
    const math::Quaternion tipDelta = count > 1
        ? (finalRotations[count - 2] * sourceRotations[count - 2].Inverse()).Normalized()
        : math::Quaternion::Identity();
    finalRotations.back() = (tipDelta * sourceRotations.back()).Normalized();
    return result;
}

/// @note チェーン外の枝は、最寄りの Spine ボーンの剛体差分で追従させる。
void FollowSpineBranches(const IKSolveContext& solve,
                         const SpineSource& source,
                         const SpinePose& pose)
{
    const size_t count = source.nodes.size();
    for (size_t i = 0; i < count; ++i) {
        const int nextNode = i + 1 < count ? source.nodes[i + 1] : -1;
        const math::Quaternion delta =
            (pose.rotations[i] * source.rotations[i].Inverse()).Normalized();
        for (int child : solve.pose.skeleton.nodes[static_cast<size_t>(source.nodes[i])].children) {
            if (child == nextNode) {
                continue;
            }
            ApplyRigidSubtree(solve, child,
                              { source.positions[i], pose.positions[i], delta, math::Vector3::ZERO });
        }
    }
}

/// @note 可変長ボーン列を FABRIK でターゲットへ収束させ、各節の長さを維持する。
bool SolveSpine(IKChain& chain, const IKSolveContext& solve, float stateWeight)
{
    // 2 本以上の骨が親子の順に並んだチェーンで、目標と骨が解決できることを確かめる。
    if (chain.boneNames.size() < 2) {
        return false;
    }
    GameObject* target = solve.pose.scene.GetGameObject(chain.targetEntity);
    if (!target) {
        return false;
    }
    SpineSource source;
    if (!GatherSpineSource(chain, solve, source)) {
        return false;
    }

    const math::Vector3 targetPosition = target->transform.worldPosition + chain.targetOffset;
    const std::vector<math::Vector3> solved = SolveSpineFabrik(source, targetPosition);

    // spineAutoWeight が有効なとき、地形傾斜に応じて spineFlatWeight ↔ chain.weight を補間する。
    // 平地では低 weight で FK をほぼ維持し、坂道で自動的に補正量を増やすため。
    float effectiveChainWeight = chain.weight;
    if (chain.spineAutoWeight && chain.spineSlopeRampMeters > math::EPSILON) {
        const float slopeFactor =
            math::Clamp01(solve.bodyState.terrainSlopeMetric / chain.spineSlopeRampMeters);
        effectiveChainWeight =
            math::Lerp(chain.spineFlatWeight, chain.weight, slopeFactor);
    }
    const float weight = math::Clamp01(effectiveChainWeight * stateWeight);
    const SpinePose pose = BuildSpinePose(source, solved, weight);
    for (size_t i = 0; i < source.nodes.size(); ++i) {
        WriteSolvedPose(solve, source.nodes[i], pose.positions[i], pose.rotations[i]);
    }
    FollowSpineBranches(solve, source, pose);
    return true;
}

/// @note TwoBone / HandPlace が解く 3 本の骨とターゲットの GameObject。
struct TwoBoneRig {
    int nodeA = -1;                ///< 付け根の Skeleton ノード番号。
    int nodeB = -1;                ///< 中間関節の Skeleton ノード番号。
    int nodeC = -1;                ///< 末端の Skeleton ノード番号。
    GameObject* boneA = nullptr;   ///< 付け根の骨。
    GameObject* boneB = nullptr;   ///< 中間関節の骨。
    GameObject* boneC = nullptr;   ///< 末端の骨。
    GameObject* target = nullptr;  ///< 末端を届かせる目標。
};

/// @note TwoBone / HandPlace を 1 回解くための、解く前の姿勢と IK 解。
struct TwoBoneJob {
    TwoBoneRig    rig;                    ///< 3 本の骨とターゲット。
    math::Vector3 pA = math::Vector3::ZERO;          ///< 付け根の位置 (先行 Solver の確定値を優先)。
    math::Vector3 pBSource = math::Vector3::ZERO;    ///< 中間関節の解く前の位置。
    math::Vector3 pCSource = math::Vector3::ZERO;    ///< 末端の解く前の位置。
    math::Vector3 pCFk = math::Vector3::ZERO;        ///< 末端の FK 位置。
    float         lengthA = 0.0f;                    ///< 付け根から中間関節までの骨長 [m]。
    float         lengthB = 0.0f;                    ///< 中間関節から末端までの骨長 [m]。
    math::Vector3 pBIk = math::Vector3::ZERO;        ///< IK 解の中間関節位置。
    math::Vector3 pTEffective = math::Vector3::ZERO; ///< 到達可能域へ制限した末端目標。
    float         weight = 0.0f;                     ///< IK の重み。
};

/// @note 3 本の骨を Skeleton から探し、ノード番号・GameObject・ターゲットを rig へ解決する。
/// @return 回復可能なリグ設定ミスや範囲外があれば false。
bool ResolveTwoBoneRig(const IKChain& chain, const IKSolveContext& solve, TwoBoneRig& rig)
{
    const asset::Skeleton& skeleton = solve.pose.skeleton;
    const SkinnedMeshRenderer& smr = solve.pose.renderer;
    // 3 本の骨をスケルトンから探し、ノード番号を求める。
    const auto itA = skeleton.nodeMap.find(chain.boneNames[0]);
    const auto itB = skeleton.nodeMap.find(chain.boneNames[1]);
    const auto itC = skeleton.nodeMap.find(chain.boneNames[2]);
    // 回復可能なリグ設定ミスでEditor全体を停止させず、診断値を未収束として残す。
    if (itA == skeleton.nodeMap.end() ||
        itB == skeleton.nodeMap.end() ||
        itC == skeleton.nodeMap.end()) {
        return false;
    }

    rig.nodeA = itA->second;
    rig.nodeB = itB->second;
    rig.nodeC = itC->second;
    const size_t nA = static_cast<size_t>(rig.nodeA);
    const size_t nB = static_cast<size_t>(rig.nodeB);
    const size_t nC = static_cast<size_t>(rig.nodeC);

    // ノード番号が、エンティティとアニメーターの配列の範囲内か確かめる。
    const size_t transformCount = solve.pose.animator.nodeGlobalTransforms.size();
    if (nA >= smr.nodeEntities.size() ||
        nB >= smr.nodeEntities.size() ||
        nC >= smr.nodeEntities.size() ||
        nA >= transformCount ||
        nB >= transformCount ||
        nC >= transformCount) {
        return false;
    }

    rig.target = solve.pose.scene.GetGameObject(chain.targetEntity);
    if (!rig.target) {
        return false;
    }
    rig.boneA = solve.pose.scene.GetGameObject(smr.nodeEntities[nA]);
    rig.boneB = solve.pose.scene.GetGameObject(smr.nodeEntities[nB]);
    rig.boneC = solve.pose.scene.GetGameObject(smr.nodeEntities[nC]);
    return rig.boneA && rig.boneB && rig.boneC;
}

/// @note ゴール距離を決める。Soft IK で最大伸長への漸近を滑らかにし、屈曲角の範囲へ制限する。
/// @param[in] reach 付け根からターゲットまでの距離。
float ComputeTwoBoneReach(const IKChain& chain, float lengthA, float lengthB, float reach)
{
    // ゴール距離の決定。
    // 1) Soft IK で D_max への漸近を滑らかにする。
    // 2) D_max で固くクランプ
    // 3) 三角形成立に必要な最小距離でクランプ
    const float LA = lengthA;
    const float LB = lengthB;
    const float D_max = (LA + LB) * math::Clamp(chain.maxExtension, 0.5f, 1.0f);

    // C: Soft IK を適用し、D_max に近づくほど段階的に減速する。
    float D = ApplySoftIK(reach, D_max, chain.softness);

    const float dMin = math::Abs(LA - LB) + math::EPSILON;
    D = math::Clamp(D, dMin, D_max - math::EPSILON);

    // 関節の屈曲角から到達距離を逆算し、肘・膝の過伸展と逆折れを防ぐ。0 度を
    // 完全伸展として余弦定理 D^2=LA^2+LB^2+2*LA*LB*cos(theta) を使う。
    const float minBend = math::Clamp(
        std::min(chain.minBendAngleDegrees, chain.maxBendAngleDegrees),
        0.0f, 179.0f) * (math::PI / 180.0f);
    const float maxBend = math::Clamp(
        std::max(chain.minBendAngleDegrees, chain.maxBendAngleDegrees),
        0.0f, 179.0f) * (math::PI / 180.0f);
    const float bendCosine = math::Clamp(
        (D * D - LA * LA - LB * LB) / (2.0f * LA * LB), -1.0f, 1.0f);
    const float bendAngle = math::Clamp(std::acos(bendCosine), minBend, maxBend);
    const float constrainedDistance = std::sqrt(math::Max(
        0.0f, LA * LA + LB * LB + 2.0f * LA * LB * std::cos(bendAngle)));
    return math::Clamp(constrainedDistance, dMin, D_max - math::EPSILON);
}

/// @note 膝・肘の曲げ方向を決める。Pole 指定があれば Pole 側、なければ Auto Pole、それも無ければ FK を維持する。
/// @param[in] axisAT 付け根からゴールへの単位ベクトル。
/// @param[in] rootToMid 付け根から中間関節 (解く前) へのベクトル。
/// @param[in] rootToPole 付け根から Pole へのベクトル。Pole が無ければ nullptr。
math::Vector3 ComputeTwoBoneBendDirection(const IKChain& chain,
                                          const math::Quaternion& ownerRotation,
                                          const math::Vector3& axisAT,
                                          const math::Vector3& rootToMid,
                                          const math::Vector3* rootToPole)
{
    // Auto Pole: axisAT 確定後、Owner 回転込みの指定方向または FK の曲げ方向から
    // 膝の曲げ方向を毎フレーム算出する。Player のように見た目を 180 度回転して
    // 使う場合、FK 曲げ方向だけではキャラクターの前後と一致せず膝が背面へ折れる
    // ことがある (poleEntity が有効なら Pole が優先され Auto には入らない)。
    if (!rootToPole && chain.autoPole) {
        math::Vector3 bendRaw = math::Vector3::ZERO;
        if (chain.autoPoleLocalDirection.LengthSq() > math::EPSILON * math::EPSILON) {
            const math::Vector3 ownerDir =
                (ownerRotation * chain.autoPoleLocalDirection.Normalized()).Normalized();
            bendRaw = ownerDir - axisAT * math::Vector3::Dot(ownerDir, axisAT);
        }
        if (bendRaw.LengthSq() <= math::EPSILON * math::EPSILON) {
            bendRaw = rootToMid - axisAT * math::Vector3::Dot(rootToMid, axisAT);
        }
        return bendRaw.LengthSq() > math::EPSILON * math::EPSILON
            ? bendRaw.Normalized()
            : ArbitraryPerpendicular(axisAT);
    }
    // Pole 指定があれば Pole 側、なければ FK の曲げ方向を維持する。
    const math::Vector3& reference = rootToPole ? *rootToPole : rootToMid;
    const math::Vector3 bendRaw =
        reference - axisAT * math::Vector3::Dot(reference, axisAT);
    return bendRaw.LengthSq() > math::EPSILON * math::EPSILON
        ? bendRaw.Normalized()
        : ArbitraryPerpendicular(axisAT);
}

/// @note 解いた 3 つの骨の姿勢を確定し、末端の動きを子孫の骨へ伝える。
void CommitTwoBoneJob(const IKChain& chain,
                      const IKSolveContext& solve,
                      const TwoBoneJob& job,
                      float maxJointCorrection)
{
    const TwoBoneRig& rig = job.rig;
    const IKBodyState& bodyState = solve.bodyState;
    const size_t nA = static_cast<size_t>(rig.nodeA);
    const size_t nB = static_cast<size_t>(rig.nodeB);
    const size_t nC = static_cast<size_t>(rig.nodeC);
    const math::Vector3 pA = job.pA;
    const math::Vector3 pBSource = job.pBSource;
    const math::Vector3 pCSource = job.pCSource;

    const math::Quaternion rotA_fk = bodyState.RotationOr(nA, rig.boneA->transform.worldRotation);
    const math::Quaternion rotB_fk = bodyState.RotationOr(nB, rig.boneB->transform.worldRotation);
    const TwoBonePositions blended = BlendTwoBonePositions({
        pA, pBSource, pCSource, job.pBIk, job.pTEffective, job.lengthA, job.lengthB, job.weight });
    const math::Quaternion deltaA = ClampedFromToRotation(
        (pBSource - pA).Normalized(), (blended.mid - pA).Normalized(), maxJointCorrection);
    const math::Quaternion deltaB = ClampedFromToRotation(
        (pCSource - pBSource).Normalized(), (blended.tip - blended.mid).Normalized(), maxJointCorrection);
    // 反復ごとの角度上限で目標から外れる場合も、位置を同じ回転から組み直して骨長を維持する。
    const math::Vector3 pB_final = pA + deltaA * (pBSource - pA);
    const math::Vector3 pC_final = pB_final + deltaB * (pCSource - pBSource);
    // 付け根と中間関節の最終回転を求める。
    const math::Quaternion rotA_final =
        (deltaA * rotA_fk).Normalized();
    const math::Quaternion rotB_final =
        (deltaB * rotB_fk).Normalized();
    // 先端の回転を決める。HandPlace なら、目標の回転へ重みで寄せる。
    const math::Quaternion rotC_fk = bodyState.RotationOr(nC, rig.boneC->transform.worldRotation);
    math::Quaternion rotC_final = rotC_fk;
    if (chain.type == IKSolverType::HandPlace) {
        const math::Quaternion targetRotation =
            (rig.target->transform.worldRotation * chain.handRotationOffset).Normalized();
        const float rotationWeight =
            math::Clamp01(job.weight * chain.handRotationWeight);
        rotC_final = math::Quaternion::Slerp(
            rotC_fk, targetRotation, rotationWeight);
    }
    // 3 つの骨の解いたポーズを書き込む。
    WriteSolvedPose(solve, rig.nodeA, pA, rotA_final);
    WriteSolvedPose(solve, rig.nodeB, pB_final, rotB_final);
    WriteSolvedPose(solve, rig.nodeC, pC_final, rotC_final);

    // 先端の動きを、子孫の骨へそのまま伝える。
    const math::Quaternion tipRotationDelta = chain.type == IKSolverType::HandPlace
        ? (rotC_final * rotC_fk.Inverse()).Normalized()
        : math::Quaternion::Identity();
    const math::Vector3 inheritedDisplacement = pCSource - job.pCFk;
    for (int child : solve.pose.skeleton.nodes[nC].children) {
        ApplyRigidSubtree(solve, child,
                          { pCSource, pC_final, tipRotationDelta, inheritedDisplacement });
    }
}

/// @note 3 本の骨を持つ TwoBone / HandPlace のチェーンを解析的 2-Bone IK で解く。
/// @param[in] chainStateWeight 全身 IK の反復で 1 回あたりへ配り直した状態の重み。
/// @return 姿勢を確定したら true。
bool SolveTwoBoneChain(const IKChain& chain,
                       const IKSolveContext& solve,
                       float chainStateWeight,
                       float maxJointCorrection)
{
    if (chain.boneNames.size() != 3) {
        return false;
    }
    TwoBoneJob job;
    if (!ResolveTwoBoneRig(chain, solve, job.rig)) {
        return false;
    }

    // FK ポーズの位置。骨長は必ず FK 基準から計算し、IK 解の前後で骨長が
    // 揺れないよう入力ポーズの骨間距離を基準にする。
    const TwoBoneRig& rig = job.rig;
    const IKBodyState& bodyState = solve.bodyState;
    const math::Vector3 pA_fk = rig.boneA->transform.worldPosition;
    const math::Vector3 pB_fk = rig.boneB->transform.worldPosition;
    const math::Vector3 pC_fk = rig.boneC->transform.worldPosition;
    job.pCFk = pC_fk;
    job.pA = bodyState.PositionOr(static_cast<size_t>(rig.nodeA), pA_fk);
    job.pBSource = bodyState.PositionOr(static_cast<size_t>(rig.nodeB), pB_fk);
    job.pCSource = bodyState.PositionOr(static_cast<size_t>(rig.nodeC), pC_fk);

    // 骨長は FK 位置から計算する。
    job.lengthA = (job.pBSource - job.pA).Length();
    job.lengthB = (job.pCSource - job.pBSource).Length();
    if (job.lengthA < math::EPSILON || job.lengthB < math::EPSILON) {
        return false;
    }

    // TwoBone はターゲット GameObject と任意オフセットをゴールにする。FootPlace
    // 固有の地形判定は混ぜず、汎用チェーンの入力を部位非依存に保つ。
    const math::Vector3 pT = rig.target->transform.worldPosition + chain.targetOffset;
    math::Vector3 rootToPole = math::Vector3::ZERO;
    bool hasPole = false;
    if (chain.poleEntity.IsValid()) {
        if (const GameObject* poleGO = solve.pose.scene.GetGameObject(chain.poleEntity)) {
            rootToPole = poleGO->transform.worldPosition - job.pA;
            hasPole = true;
        }
    }

    const math::Vector3 vecAT    = pT - job.pA;
    const float         vecATLen = vecAT.Length();
    const float D = ComputeTwoBoneReach(chain, job.lengthA, job.lengthB, vecATLen);
    math::Vector3 axisAT = math::Vector3::FORWARD;
    if (vecATLen > math::EPSILON) {
        axisAT = vecAT * (1.0f / vecATLen);
    }
    const math::Vector3 bendDir = ComputeTwoBoneBendDirection(
        chain, solve.ownerRotation, axisAT, job.pBSource - job.pA, hasPole ? &rootToPole : nullptr);
    job.pTEffective = job.pA + (axisAT * D);

    // コサイン定理で Root ボーンの曲げ角を求める。
    const float LA = job.lengthA;
    const float LB = job.lengthB;
    const float cosA =
        math::Clamp((LA * LA + D * D - LB * LB) / (2.0f * LA * D), -1.0f, 1.0f);
    const float sinA = std::sqrt(math::Max(0.0f, 1.0f - cosA * cosA));
    job.pBIk = job.pA + axisAT * (LA * cosA) + bendDir * (LA * sinA);
    job.weight = math::Clamp01(chain.weight * chainStateWeight);
    CommitTwoBoneJob(chain, solve, job, maxJointCorrection);
    return true;
}

/// @note 全身 IK がある場合に使う、Solver の種類ごとの解く順。小さいほど先に解く。
int SolverPriority(IKSolverType type)
{
    switch (type) {
    case IKSolverType::FootPlace:
        return 0;
    case IKSolverType::TwoBone:
        return 10;
    case IKSolverType::FABRIK:
        return 20;
    case IKSolverType::AimAt:
        return 30;
    case IKSolverType::HandPlace:
        return 40;
    default:
        return 50;
    }
}

/// @note 1 エンティティぶんの Solver 反復の計画と、その実行中に更新する状態。
struct IKPassPlan {
    std::vector<IKChain*>         sortedChains;                     ///< 解く順に並べたチェーン。
    IKChain*                      fullBodyBiped = nullptr;          ///< 有効な全身 IK のチェーン。無ければ nullptr。
    int                           passCount = 1;                    ///< 全チェーンを解く反復回数。
    float                         stateWeight = 1.0f;               ///< ステートの IK Weight に全身 IK の重みを掛けた値。
    float                         maxJointCorrection = math::PI;    ///< 1 回の反復で関節を回す上限 [rad]。
    std::vector<IKChain*>         solvedChains;                     ///< 姿勢を確定したチェーン (重複なし)。
    std::vector<LookAtFrameState> lookAtFrameStates;                ///< チェーンの並び順ごとの注視状態。
    bool                          anyChainModified = false;         ///< 1 つでも姿勢を確定したか。
};

/// @note チェーンを order の昇順 (同じなら登録順) に並べ、全身 IK があれば Solver 種別の優先順で並べ直す。
void SortChainsForSolve(IKSolverComponent& ik, IKPassPlan& plan)
{
    // order が同じ場合は登録順を維持し、編集時に予測可能な Solver 順序にする。
    std::vector<IKChain*>& sortedChains = plan.sortedChains;
    sortedChains.reserve(ik.chains.size());
    for (auto& chain : ik.chains) {
        sortedChains.push_back(&chain);
    }
    std::stable_sort(sortedChains.begin(), sortedChains.end(),
        [](const IKChain* lhs, const IKChain* rhs) { return lhs->order < rhs->order; });
    for (IKChain* chain : sortedChains) {
        if (chain->enabled && chain->type == IKSolverType::FullBodyBiped) {
            plan.fullBodyBiped = chain;
            break;
        }
    }
    if (plan.fullBodyBiped) {
        std::stable_sort(sortedChains.begin(), sortedChains.end(),
            [&](const IKChain* lhs, const IKChain* rhs) {
                return SolverPriority(lhs->type) < SolverPriority(rhs->type);
            });
    }
}

/// @note チェーンの並びと全身 IK の反復回数・重み・関節回転の上限を決める。
IKPassPlan BuildPassPlan(IKSolverComponent& ik, float stateIKWeight)
{
    IKPassPlan plan;
    SortChainsForSolve(ik, plan);
    // 膝ロックが起きる。骨盤を先に下げることで両脚の可動域を確保する。
    // Main IK solve: チェーンごとに解析的 2-Bone IK を解く。
    const IKChain* fullBodyBiped = plan.fullBodyBiped;
    plan.passCount = fullBodyBiped
        ? std::clamp(fullBodyBiped->fullBodyIterations, 1, 16)
        : 1;
    plan.stateWeight = stateIKWeight *
        (fullBodyBiped ? math::Clamp01(fullBodyBiped->weight) : 1.0f);
    plan.maxJointCorrection = fullBodyBiped
        ? math::Clamp(fullBodyBiped->fullBodyMaxRotationDegrees, 1.0f, 180.0f) *
            (math::PI / 180.0f)
        : math::PI;
    plan.lookAtFrameStates.resize(plan.sortedChains.size());
    return plan;
}

/// @note 位置エフェクターを持つチェーンの先端ボーン名の添字を返す。対象外なら -1。
int EffectorTipNameIndex(const IKChain& chain)
{
    if (chain.type == IKSolverType::TwoBone || chain.type == IKSolverType::HandPlace) {
        return chain.boneNames.size() == 3 ? 2 : -1;
    }
    if (chain.type == IKSolverType::FABRIK) {
        return chain.boneNames.size() >= 2 ? static_cast<int>(chain.boneNames.size() - 1) : -1;
    }
    return -1;
}

/// @note 位置エフェクターの最大残差を測定し、十分収束した時点で反復を終了する。固定回数
/// @note だけでは軽いポーズにも無駄な反復を行い、難しいポーズの失敗も検出できない。
float CalculateEffectorError(const std::vector<IKChain*>& sortedChains, const IKSolveContext& solve)
{
    float maximumError = 0.0f;
    for (const IKChain* chain : sortedChains) {
        if (!chain->enabled || chain->weight <= 0.0f ||
            !chain->targetEntity.IsValid()) {
            continue;
        }
        const int tipNameIndex = EffectorTipNameIndex(*chain);
        if (tipNameIndex < 0) {
            continue;
        }

        const int tipNode = FindHumanoidNode(
            solve.pose.skeleton, chain->boneNames[static_cast<size_t>(tipNameIndex)]);
        if (tipNode < 0 ||
            tipNode >= static_cast<int>(solve.pose.renderer.nodeEntities.size())) {
            continue;
        }
        const size_t tipIndex = static_cast<size_t>(tipNode);
        const GameObject* target = solve.pose.scene.GetGameObject(chain->targetEntity);
        const GameObject* tip = solve.pose.scene.GetGameObject(solve.pose.renderer.nodeEntities[tipIndex]);
        if (!target || !tip) {
            continue;
        }
        const math::Vector3 tipPosition = solve.bodyState.PositionOr(tipIndex, tip->transform.worldPosition);
        const math::Vector3 targetPosition =
            target->transform.worldPosition + chain->targetOffset;
        maximumError = std::max(
            maximumError, (targetPosition - tipPosition).Length());
    }
    return maximumError;
}

/// @note 同じ Weight を反復回数分そのまま適用すると、0.6 を4回で実効0.974まで増幅する。
/// @note 1-(1-w)^(1/N) を1パス分の合成率に使い、全反復後の実効Weightを w に保つ。
/// @return このチェーンに渡す状態の重み。
float DistributeChainStateWeight(const IKChain& chain, const IKPassPlan& plan)
{
    // 全身 IK で複数回に分けて解くとき、全体の重みが合うよう 1 回あたりの重みへ配り直す。
    const bool distributesWeight =
        chain.type == IKSolverType::FABRIK ||
        chain.type == IKSolverType::TwoBone ||
        chain.type == IKSolverType::HandPlace;
    if (!plan.fullBodyBiped || !distributesWeight || plan.passCount <= 1) {
        return plan.stateWeight;
    }
    const float effectiveWeight = math::Clamp01(chain.weight * plan.stateWeight);
    const float passWeight = 1.0f - std::pow(
        1.0f - effectiveWeight,
        1.0f / static_cast<float>(plan.passCount));
    return chain.weight > math::EPSILON
        ? passWeight / chain.weight
        : 0.0f;
}

/// @note 反復 1 回ぶんで 1 つのチェーンを Solver の種類に応じて解く。
/// @param[in] solverPass 何回目の反復か (0 始まり)。FootPlace は最初の反復だけ解く。
/// @param[in] chainSlot チェーンの並び順での位置。注視状態の添字に使う。
/// @return 姿勢を確定したら true。
bool SolveChainInvocation(IKChain& chain,
                          const IKSolveContext& solve,
                          IKPassPlan& plan,
                          int solverPass,
                          size_t chainSlot)
{
    if (!chain.enabled || chain.weight <= 0.0f) {
        return false;
    }
    const float chainStateWeight = DistributeChainStateWeight(chain, plan);
    // ソルバーの種類ごとに、足の接地・背骨・視線・2 ボーンを専用の関数で解く。
    switch (chain.type) {
    case IKSolverType::FootPlace:
        return solverPass == 0 && SolveFootPlace(chain, solve, plan.stateWeight);
    case IKSolverType::FABRIK:
        return SolveSpine(chain, solve, chainStateWeight);
    case IKSolverType::AimAt:
        return SolveLookAt(chain, solve, chainStateWeight, plan.lookAtFrameStates[chainSlot]);
    case IKSolverType::TwoBone:
    case IKSolverType::HandPlace:
        return SolveTwoBoneChain(chain, solve, chainStateWeight, plan.maxJointCorrection);
    default:
        return false;
    }
}

/// @note 全身 IK の収束状況。
struct FullBodyProgress {
    int   completedPasses = 0;     ///< 完了した反復回数。
    float error = 0.0f;            ///< エフェクターの最大残差 [m]。
    bool  converged = false;       ///< 許容残差以内に収まったか。
};

/// @note 全チェーンを反復回数ぶん順に解く。全身 IK があれば各反復の終わりに収束を判定する。
void RunSolverPasses(IKSolverComponent& ik, const IKSolveContext& solve, IKPassPlan& plan)
{
    const size_t chainCount = plan.sortedChains.size();
    const size_t solverInvocationCount = static_cast<size_t>(plan.passCount) * chainCount;
    FullBodyProgress progress;
    for (size_t invocation = 0; invocation < solverInvocationCount; ++invocation) {
        if (plan.fullBodyBiped && invocation > 0 && invocation % chainCount == 0) {
            progress.completedPasses = static_cast<int>(invocation / chainCount);
            progress.error = CalculateEffectorError(plan.sortedChains, solve);
            if (progress.error <= std::max(plan.fullBodyBiped->fullBodyTolerance, 0.0001f)) {
                progress.converged = true;
                break;
            }
        }
        const int solverPass = static_cast<int>(invocation / chainCount);
        IKChain* chain = plan.sortedChains[invocation % chainCount];
        if (!SolveChainInvocation(*chain, solve, plan, solverPass, invocation % chainCount)) {
            continue;
        }
        plan.anyChainModified = true;
        if (std::find(plan.solvedChains.begin(), plan.solvedChains.end(), chain) ==
            plan.solvedChains.end()) {
            plan.solvedChains.push_back(chain);
            ik.runtimeSolvedChainCount = static_cast<int>(plan.solvedChains.size());
        }
    }

    if (!plan.fullBodyBiped) {
        return;
    }
    if (!progress.converged) {
        progress.completedPasses = plan.passCount;
        progress.error = CalculateEffectorError(plan.sortedChains, solve);
        progress.converged =
            progress.error <= std::max(plan.fullBodyBiped->fullBodyTolerance, 0.0001f);
    }
    ik.runtimeFullBodyIterations = progress.completedPasses;
    ik.runtimeFullBodyError = progress.error;
    ik.runtimeFullBodyConverged = progress.converged;
}

/// @note 1 エンティティの IK を解く。骨の姿勢を確定したら、スキニング行列を GPU へ送る。
void SolveEntityIK(SystemContext& ctx,
                   GameObject& go,
                   IKSolverComponent& ik,
                   AnimatorComponent& animator,
                   const SkinnedMeshRenderer& smr)
{
    // スケルトンと持ち主の逆行列を用意する。
    const asset::Skeleton& skeleton = *smr.model->skeleton;
    const math::Matrix4 ownerInv =
        math::Matrix4::Inverse(go.transform.GetWorldMatrix());
    // ステートごとの IK Weight をクロスフェードを考慮して取得する。
    // IKChain::weight に乗算することで、ステート設定を chain ごとの細かい調整と独立させる。
    const float stateIKWeight = animator.GetCurrentIKWeight();

    IKBodyState bodyState{};
    bodyState.solvedPositions.resize(skeleton.nodes.size(), math::Vector3::ZERO);
    bodyState.solvedRotations.resize(skeleton.nodes.size(), math::Quaternion::Identity());
    bodyState.hasSolvedPose.resize(skeleton.nodes.size(), false);
    const IKSolveContext solve{
        { ctx.scene, skeleton, smr, animator, ownerInv },
        ctx.world, go.transform.worldRotation, std::max(ctx.dt, 0.0001f), bodyState };

    IKPassPlan plan = BuildPassPlan(ik, stateIKWeight);
    RunSolverPasses(ik, solve, plan);

    ik.runtimeLeftFootGrounded = bodyState.leftFootGrounded;
    ik.runtimeRightFootGrounded = bodyState.rightFootGrounded;
    ik.runtimeHipOffset = bodyState.appliedHipOffset;
    ik.runtimeSkinningUploaded = plan.anyChainModified && animator.skinningBuffer.IsValid();
    if (ik.runtimeSkinningUploaded) {
        UploadBoneMatrices(animator, *ctx.resources);
    }
}

/// @note 目標の参照を解決し、ランタイムの診断値を初期化する。無効なチェーンは平滑化の状態を戻す。
void ResetIKRuntimeState(Scene& scene, IKSolverComponent& ik, AnimatorComponent* animator)
{
    ResolveIKTargetReferences(scene, ik);
    ++ik.runtimeUpdateCount;
    ik.runtimeSolvedChainCount = 0;
    ik.runtimeAnimatorWeight = animator ? animator->GetCurrentIKWeight() : 0.0f;
    ik.runtimeLeftFootGrounded = false;
    ik.runtimeRightFootGrounded = false;
    ik.runtimeHipOffset = 0.0f;
    ik.runtimeSkinningUploaded = false;
    ik.runtimeFullBodyIterations = 0;
    ik.runtimeFullBodyError = 0.0f;
    ik.runtimeFullBodyConverged = false;
    // チェーンごとの診断値を初期化し、無効なチェーンは平滑化の状態を戻す。
    for (auto& chain : ik.chains) {
        chain.runtimeHipTarget = chain.runtimeAppliedHip = 0.0f;
        chain.runtimePhysicsFootShape = false;
        chain.runtimeHipLimited = chain.runtimeLeftGrounded = chain.runtimeRightGrounded = false;
        if (!ik.enabled || !chain.enabled || chain.weight <= math::EPSILON) {
            chain.smoothedLeft = chain.smoothedRight = chain.smoothedHip = chain.smoothedTerrainOnlyHip = 0.0f;
            chain.leftPlantWeight = chain.rightPlantWeight = 0.0f;
            chain.smoothedLeftSupportOffset=chain.smoothedRightSupportOffset=math::Vector3::ZERO;
            chain.smoothedLeftSoleNormal=chain.smoothedRightSoleNormal=math::Vector3::UP;
        }
    }
}

}

/// @note 骨 GameObject の Transform を書き、smr を読む。宣言から漏らすと、それらを触る他の
/// @note System と同じバッチに入って並列に走る (理由は AnimatorSystem::GetAccess を参照)。
ComponentAccess IKSystem::GetAccess() const
{
    return ComponentAccess{}
        .Reads<SkinnedMeshRenderer, RagdollComponent>()
        .Writes<IKSolverComponent, AnimatorComponent, BoneComponent, Transform>();
}

OrderingHints IKSystem::GetOrder() const
{
    return OrderingHints{}.After<AnimatorSystem>();
}

void IKSystem::Update(SystemContext& ctx)
{
    // Pause 中に最終姿勢を再び入力へ使うと、腰補正と平滑化が累積する。
    if (ctx.playing && !ctx.simulating) {
        return;
    }
    if (!ctx.resources) {
        return;
    }
    // シーンから IK ソルバーを持つエンティティの一覧を複製する。
    Scene& scene = ctx.scene;
    const auto span     = scene.GetEntities<IKSolverComponent>();
    const auto entities = std::vector<EntityID>(span.begin(), span.end());

    // IK ソルバーごとに、有効かを確かめて対象のコンポーネントを集める。
    for (EntityID id : entities) {
        GameObject* go = scene.GetGameObject(id);
        if (!go || !go->activeInHierarchy()) {
            continue;
        }

        auto* ik       = go->GetComponent<IKSolverComponent>();
        auto* animator = go->GetComponent<AnimatorComponent>();
        auto* smr      = bone_pose_detail::FindSkinnedMeshRenderer(*go);
        if (!ik) {
            continue;
        }
        ResetIKRuntimeState(scene, *ik, animator);
        // 有効なアニメーターとスケルトンが揃っていなければ、この対象は解かない。
        if (!ik->enabled || !animator || !smr) {
            continue;
        }
        if (!smr->model || !smr->model->skeleton) {
            continue;
        }
        SolveEntityIK(ctx, *go, *ik, *animator, *smr);
    }
}

}
