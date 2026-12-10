/// @file    WaterfallRuntime.cpp
/// @brief   滝の接続形状、再利用できる演出、水面線の共有拘束条件を組み立てる。
/// @author  Hasegawa Jin
/// @date    2026-11-11
#include "WaterfallRuntime.hpp"
#include <Core/Util/Fnv1a.hpp>
#include "WaterfallFluidRuntime.hpp"
#include <Engine/Scene/Components/Geometry/MeshRenderer.hpp>
#include <Engine/Scene/Components/Particles/ParticleEmitter.hpp>
#include <Engine/Scene/Components/Geometry/ProceduralMeshComponent.hpp>
#include <Engine/Scene/Components/Terrain/TerrainComponent.hpp>
#include <Engine/Scene/Components/Water/WaterfallComponent.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Systems/Transform/TransformSystem.hpp>
#include <Engine/Scene/Systems/Water/WaterSystem.hpp>
#include <Engine/Scene/Terrain/TerrainSurfaceQuery.hpp>
#include <Engine/Scene/Water/Surface/WaterSurfaceQuery.hpp>
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <limits>
#include <numbers>

namespace fbzz::scene {

namespace {
using math::Vector3;

constexpr float FALL_GRAVITY = 9.81f;
constexpr char WATERFALL_SURFACE[] = "guid:4d940c1f438a4b968274ef36d2da9598|Assets/Materials/Water/WaterfallSurface.mat";
constexpr char WATERFALL_MIST[] = "guid:a981ccf072514ac0bcb4f728ef106d30|Assets/Materials/Water/WaterfallVolumeMist.mat";
constexpr char WATERFALL_SPRAY[] = "guid:49a93eeef615529c94bf8b1ce6cc766e|Assets/Materials/Water/WaterfallMist.mat";
constexpr std::array PART_NAMES{"Waterfall Surface", "Impact Spray", "Falling Spray", "Lip Spray", "Waterfall Mist"};

Vector3 Midpoint(const Vector3& left, const Vector3& right)
{
    return left + (right - left) * 0.5f;
}

Vector3 Horizontal(Vector3 value)
{
    value.y = 0.0f;
    return value;
}

bool IsFinite(const WaterfallSection& section)
{
    return IsFinite(section.left) && IsFinite(section.right) && IsFinite(section.insideLeft) && IsFinite(section.insideRight)
        && IsFinite(section.velocity) && std::isfinite(section.depth) && section.depth >= 0.0f;
}

float FiniteAmount(float value)
{
    return std::isfinite(value) ? std::clamp(value, 0.0f, 2.0f) : 1.0f;
}

Vector3 Center(const WaterfallSection& section)
{
    return Midpoint(section.left, section.right);
}
Vector3 InnerCenter(const WaterfallSection& section)
{
    return Midpoint(section.insideLeft, section.insideRight);
}
} // namespace

bool GetWaterfallRiverSection(const WaterSplineSnapshot& snapshot, bool atStart, bool incoming, WaterfallSection& out)
{
    const auto& outline = snapshot.outlineIndices;
    if (!IsRiverSurface(snapshot.shape) || outline.size() < 4 || outline.size() % 2 != 0) {
        return false;
    }
    const std::size_t count = outline.size() / 2;
    const std::size_t end = atStart ? 0 : count - 1;
    const std::size_t inside = atStart ? 1 : count - 2;
    const bool reverse = atStart == incoming;
    const auto vertex = [&](std::size_t index, bool left) -> const WaterSplineVertex& {
        return snapshot.vertices[outline[left != reverse ? index : outline.size() - 1 - index]];
    };
    const auto& left = vertex(end, true);
    const auto& right = vertex(end, false);
    const float width = (right.worldPosition - left.worldPosition).Length();
    const float reach = (vertex(inside, true).worldPosition - left.worldPosition).Length();
    if (!std::isfinite(width) || width < 0.02f || !std::isfinite(reach) || reach < 0.001f) {
        return false;
    }
    const float blend = (std::min)(0.85f, (std::max)(0.25f, width * (incoming ? 0.18f : 0.65f)) / reach);
    out = {left.worldPosition, right.worldPosition,
        Vector3::Lerp(left.worldPosition, vertex(inside, true).worldPosition, blend),
        Vector3::Lerp(right.worldPosition, vertex(inside, false).worldPosition, blend),
        Midpoint(left.worldVelocity, right.worldVelocity), std::lerp(left.depth, right.depth, 0.5f)};
    return true;
}

namespace {
/// @brief 滝の落下の寸法・軌道・メッシュの分割数。
struct FallProfile {
    Vector3 start; ///< 上流の断面の中心。
    Vector3 end; ///< 受け側の断面の中心。
    Vector3 delta; ///< 始点から終点への水平方向の変位。
    Vector3 forward; ///< 落下の水平な向き。
    Vector3 sourceTangent; ///< 始点の接線 (水平方向、長さは助走)。
    Vector3 receiverTangent; ///< 終点の接線 (水平方向)。
    Vector3 sourceAxis; ///< 上流の断面の幅方向。
    Vector3 receiverAxis; ///< 受け側の断面の幅方向。
    float height = 0.0f; ///< 落差 [m]。
    float run = 0.0f; ///< 水平距離 [m]。
    float width = 0.0f; ///< 上流の断面の幅 [m]。
    float endWidth = 0.0f; ///< 受け側の断面の幅 [m]。
    float entrySpeed = 0.0f; ///< 落ち口での流速 [m/s]。
    float travel = 0.0f; ///< 自由落下にかかる時間 [s]。
    float breakup = 0.0f; ///< 水の砕け具合。
    float thickness = 0.0f; ///< 水のカーテンの厚み [m]。
    float animationAmplitude = 0.0f; ///< 頂点アニメーションの振幅 [m]。
    int rings = 0; ///< 落下方向の分割数。
    int sides = 0; ///< 幅方向の分割数。
    int clearanceSamples = 0; ///< 地面との干渉を調べる幅方向の標本数。
};

/// @brief カーテンの輪 1 つの位置と断面の向き。
struct FallRing {
    float t = 0.0f; ///< 落下の進み具合 (0..1)。
    float envelope = 0.0f; ///< 厚みの包絡 (中央で最大)。
    float halfWidth = 0.0f; ///< 断面の幅の半分 [m]。
    float radius = 0.0f; ///< 断面の厚みの半径 [m]。
    Vector3 axis; ///< 断面の幅方向。
    Vector3 sectionNormal; ///< 断面の法線。
    Vector3 center; ///< 断面の中心。
};

/// @brief 上流・受け側の断面の位置と幅から落下の寸法を測り、落下として成り立つか確かめる。
/// @return 値が有限でない、または落差・水平距離・幅が許容範囲外なら false。
bool MeasureFall(const WaterfallGeometry& geometry, FallProfile& p)
{
    const auto& source = geometry.source;
    const auto& receiver = geometry.receiver;
    if (!IsFinite(source) || !IsFinite(receiver)) {
        return false;
    }
    p.start = Center(source);
    p.end = Center(receiver);
    p.delta = Horizontal(p.end - p.start);
    p.height = p.start.y - p.end.y;
    p.run = p.delta.Length();
    p.width = (source.right - source.left).Length();
    p.endWidth = (receiver.right - receiver.left).Length();

    // 落下の始点・終点と、取り付ける両断面の幅が有限か確認する。
    if (!IsFinite(p.start) || !IsFinite(p.end) || !std::isfinite(p.width) || !std::isfinite(p.endWidth)) {
        return false;
    }

    // 落差と水平距離を制限し、入口・着地点にはそれぞれ許容範囲内の幅を求める。
    constexpr float MIN_FALL_HEIGHT = 0.3f;
    constexpr float MIN_SECTION_WIDTH = 0.02f;
    constexpr float MAX_FALL_DIMENSION = 2000.0f;
    if (p.height < MIN_FALL_HEIGHT || p.height > MAX_FALL_DIMENSION || p.run > MAX_FALL_DIMENSION) {
        return false;
    }
    return !(p.width < MIN_SECTION_WIDTH || p.endWidth < MIN_SECTION_WIDTH
        || p.width > MAX_FALL_DIMENSION || p.endWidth > MAX_FALL_DIMENSION);
}

/// @brief 落下の軌道 (両端の接線・助走・断面の向き) と、メッシュの分割数・厚みを決める。
/// @return 両断面の幅方向が逆向きに近いときは false。
bool PlanFallTrajectory(const WaterfallGeometry& geometry, FallProfile& p)
{
    const auto& source = geometry.source;
    const auto& receiver = geometry.receiver;
    p.forward = p.delta.NormalizedOr(Horizontal(p.start - InnerCenter(source)).NormalizedOr(Vector3::FORWARD));
    const Vector3 forward = p.forward;
    const auto along = [&](const Vector3& tangent) {
        const auto heading = Horizontal(tangent).NormalizedOr(forward);
        return Vector3::Dot(heading, forward) > 0.05f ? heading : forward;
    };
    p.entrySpeed = std::clamp(source.velocity.Length(), 0.35f, 35.0f);
    p.travel = std::sqrt(2.0f * p.height / FALL_GRAVITY);
    const float launch = std::clamp(p.entrySpeed * p.travel, p.run * 0.55f, p.run * 1.45f);
    p.sourceTangent = along(p.start - InnerCenter(source)) * launch;
    p.receiverTangent = along(InnerCenter(receiver) - p.end) * (2.0f * p.run - launch);
    p.sourceAxis = (source.right - source.left).NormalizedOr(Vector3::RIGHT);
    p.receiverAxis = (receiver.right - receiver.left).NormalizedOr(p.sourceAxis);
    if (Vector3::Dot(p.sourceAxis, p.receiverAxis) < -0.25f) {
        return false;
    }
    p.rings = std::clamp(static_cast<int>(std::ceil(std::sqrt(p.height + p.run) * 2.2f)), 14, 56);
    p.sides = std::clamp(static_cast<int>(std::ceil(std::sqrt(p.width) * 2.0f)), 8, 20);
    p.clearanceSamples = std::clamp(static_cast<int>(std::ceil((std::max)(p.width, p.endWidth) * 2.0f)), 8, 48);
    p.breakup = FiniteAmount(geometry.breakup);
    p.thickness = std::clamp(source.depth * 0.55f, 0.025f, (std::max)(0.035f, p.width * 0.22f));
    p.animationAmplitude = geometry.rockAttached ? 0.025f
        : std::clamp(p.thickness * 0.24f, 0.035f, WATERFALL_VERTEX_MARGIN * 0.5f);
    return true;
}

/// @brief 輪 ring (-1 が上流側の取り付け、rings 超が受け側の取り付け) の中心・断面の向き・厚みを求める。
FallRing ComputeFallRing(const FallProfile& p, const WaterfallGeometry& geometry, int ring)
{
    FallRing f;
    f.t = std::clamp(static_cast<float>(ring) / static_cast<float>(p.rings), 0.0f, 1.0f);
    const float t = f.t;
    const float blend = t * t * (3.0f - 2.0f * t);
    f.axis = Vector3::Lerp(p.sourceAxis, p.receiverAxis, blend).NormalizedOr(p.sourceAxis);
    f.halfWidth = std::lerp(p.width, p.endWidth, blend) * 0.5f;
    const float remaining = 1.0f - t;
    f.center = p.start + p.delta * blend + p.sourceTangent * (t * remaining * remaining)
        - p.receiverTangent * (t * t * remaining);
    f.center.y = p.start.y - p.height * (geometry.rockAttached ? t : t * t);
    if (ring < 0) {
        f.center = InnerCenter(geometry.source);
    }
    if (ring == p.rings) {
        f.center = p.end;
    }
    if (ring > p.rings) {
        f.center = InnerCenter(geometry.receiver);
    }
    f.envelope = 4.0f * t * (1.0f - t);
    const auto horizontalTangent = p.delta * (6.0f * t * remaining)
        + p.sourceTangent * (remaining * (1.0f - 3.0f * t)) + p.receiverTangent * (t * (3.0f * t - 2.0f));
    f.sectionNormal = Vector3::Cross(f.axis, horizontalTangent
        - Vector3::UP * (p.height * (std::max)(2.0f * t, 0.05f))).NormalizedOr(-p.forward);
    f.radius = p.thickness * f.envelope * std::lerp(1.0f, 0.54f, t);
    return f;
}

/// @brief 輪が地面に埋まらないよう、地面の高さを幅方向に調べて中心を持ち上げる。
/// @return 岩に沿わない水が地形より上に出る、または輪が前の輪より上がるときは false。
bool ClearFallGround(const std::function<float(const Vector3&)>& ground, const FallProfile& p,
    bool rockAttached, FallRing& f, float& previousY)
{
    float lift = -std::numeric_limits<float>::infinity();
    for (int sample = 0; sample <= p.clearanceSamples; ++sample) {
        const float across = 2.0f * static_cast<float>(sample) / static_cast<float>(p.clearanceSamples) - 1.0f;
        const Vector3 lower = f.center + f.axis * (across * f.halfWidth)
            - f.sectionNormal * (f.radius * std::sqrt((std::max)(0.0f, 1.0f - across * across)));
        const Vector3 upper = lower + f.sectionNormal * (2.0f * f.radius
            * std::sqrt((std::max)(0.0f, 1.0f - across * across)));
        lift = (std::max)({lift, ground(lower) - lower.y, ground(upper) - upper.y});
    }
    // 落ち口での浅い交差は上流の水面帯に覆われる場合がある。
    // 岩に沿わない水が地形より上に出たら失敗とし、岩に沿う水は岩の上へ持ち上げる。
    const float clearance = std::lerp(0.28f, 0.10f, f.envelope);
    if (lift > clearance && !rockAttached) {
        return false;
    }
    if (rockAttached && std::isfinite(lift)) {
        f.center.y += (std::max)(lift + 0.025f, -(std::min)(p.height * 0.08f, 1.0f) * f.envelope);
    }
    if (f.center.y > previousY + clearance) {
        return false;
    }
    previousY = f.center.y;
    return true;
}

/// @brief 輪 1 つの断面の頂点 (位置・法線・UV) と、手前の輪との四角形を足す。上流と下流の端は、それぞれの縁へ合わせる。
void AddFallRingVertices(MeshBuilder& candidate, const FallProfile& p, const WaterfallGeometry& geometry,
    int ring, const FallRing& f)
{
    const auto& source = geometry.source;
    const auto& receiver = geometry.receiver;
    for (int side = 0; side <= p.sides; ++side) {
        const float angle = 2.0f * std::numbers::pi_v<float> * static_cast<float>(side) / static_cast<float>(p.sides);
        const float across = std::cos(angle), around = std::sin(angle);
        const float u = (across + 1.0f) * 0.5f;
        Vector3 position = f.center + f.axis * (across * f.halfWidth) + f.sectionNormal * (around * f.radius);
        if (ring < 0) {
            position = Vector3::Lerp(source.insideLeft, source.insideRight, u);
        } else if (ring == 0) {
            position = Vector3::Lerp(source.left, source.right, u);
        }
        if (ring > p.rings) {
            position = Vector3::Lerp(receiver.insideLeft, receiver.insideRight, u);
        } else if (ring == p.rings) {
            position = Vector3::Lerp(receiver.left, receiver.right, u);
        }
        const auto normal = (f.axis * across + f.sectionNormal * around).NormalizedOr(f.sectionNormal);
        const float band = ring < 0 || ring > p.rings ? 0.0f : 1.0f;
        const auto index = candidate.AddVertex(position - p.start, normal, {u, f.t}, {p.travel * f.t, p.breakup, band, 0.0f});
        candidate.Vertices()[index].tangent = {p.animationAmplitude, 0.0f, 0.0f};
        // 隣り合う頂点から四角形を張る。
        if (ring >= 0 && side > 0) {
            const auto stride = static_cast<std::uint32_t>(p.sides + 1);
            candidate.AddQuad(index - stride - 1u, index - 1u, index, index - stride);
        }
    }
}

/// @brief 着水点の泡 (落下の勢いで強さと長さが決まる) の四角形を足し、その先頭の頂点番号を返す。
std::uint32_t AddFoamQuad(MeshBuilder& candidate, const FallProfile& p, const WaterfallGeometry& geometry)
{
    const auto& receiver = geometry.receiver;
    const float flowSpeed = std::clamp(receiver.velocity.Length(), 0.25f, 25.0f);
    const float impact = std::sqrt(p.entrySpeed * p.entrySpeed + 2.0f * FALL_GRAVITY * p.height);
    const float foamLength = (InnerCenter(receiver) - p.end).Length();
    const math::Vector4 foam{flowSpeed, std::clamp(impact / 18.0f, 0.35f, 2.0f), (std::max)(0.25f, foamLength), 1.0f};
    const Vector3 foamLift{0.0f, 0.025f, 0.0f};
    const auto first = candidate.AddVertex(receiver.left - p.start + foamLift, Vector3::UP, {0.0f, 0.0f}, foam);
    candidate.AddVertex(receiver.right - p.start + foamLift, Vector3::UP, {1.0f, 0.0f}, foam);
    candidate.AddVertex(receiver.insideRight - p.start + foamLift, Vector3::UP, {1.0f, 1.0f}, foam);
    candidate.AddVertex(receiver.insideLeft - p.start + foamLift, Vector3::UP, {0.0f, 1.0f}, foam);
    candidate.AddQuad(first, first + 1, first + 2, first + 3);
    return first;
}

/// @brief 遠景用の粗いインデックス範囲を足す。両範囲で継ぎ目の頂点と泡を共有し、地形に沿う滝は軌道上の全リングを保持する。
void AddFarCurtainIndices(MeshBuilder& candidate, const FallProfile& p, bool rockAttached, std::uint32_t foamFirst)
{
    const int rings = p.rings;
    const int sides = p.sides;
    const auto vertex = [&](int ring, int side) { return static_cast<std::uint32_t>((ring + 1) * (sides + 1) + side); };
    const int ringStep = rockAttached ? 1 : 3;
    for (int row = -1; row < rings + 1;) {
        const int next = row < 0 || row == rings ? row + 1 : (std::min)(row + ringStep, rings);
        for (int side = 0; side < sides;) {
            const int edge = (std::min)(side + 2, sides);
            candidate.AddQuad(vertex(row, side), vertex(next, side), vertex(next, edge), vertex(row, edge));
            side = edge;
        }
        row = next;
    }
    candidate.AddQuad(foamFirst, foamFirst + 1, foamFirst + 2, foamFirst + 3);
}
}

bool BuildWaterfallGeometry(const WaterfallGeometry& geometry,
    const std::function<float(const Vector3&)>& ground, MeshBuilder& out, Vector3* midFall, std::uint32_t* farIndexStart)
{
    FallProfile profile;
    if (!MeasureFall(geometry, profile) || !PlanFallTrajectory(geometry, profile)) {
        return false;
    }
    const int rings = profile.rings;
    const int sides = profile.sides;
    MeshBuilder candidate;
    candidate.Reserve(static_cast<std::size_t>((rings + 3) * (sides + 1) + 4),
        static_cast<std::size_t>((rings + 2) * sides * 6 + 6));
    Vector3 middle = Midpoint(profile.start, profile.end);
    float previousY = profile.start.y;
    /// @see https://doi.org/10.1061/(ASCE)HY.1943-7900.0001188 Ma らによる落下水流の擾乱成長。
    for (int ring = -1; ring <= rings + 1; ++ring) {
        FallRing frame = ComputeFallRing(profile, geometry, ring);
        if (ground && ring > 0 && ring < rings
            && !ClearFallGround(ground, profile, geometry.rockAttached, frame, previousY)) {
            return false;
        }
        // 中央の輪の位置を覚え、輪ごとに断面の頂点を並べる。
        if (ring == rings / 2) {
            middle = frame.center;
        }
        AddFallRingVertices(candidate, profile, geometry, ring, frame);
    }

    // 落下の勢いから、着水点の泡の強さと長さを求めて、泡の四角形を足す。
    const std::uint32_t first = AddFoamQuad(candidate, profile, geometry);
    if (farIndexStart) {
        *farIndexStart = candidate.IndexCount();
        AddFarCurtainIndices(candidate, profile, geometry.rockAttached, first);
    }
    if (midFall) {
        *midFall = middle;
    }
    out = std::move(candidate);
    return true;
}

namespace {
/// @brief 滝の受け側の水面と、その姿勢。
struct ReceiverSurface {
    const WaterComponent& water; ///< 受け側の水面。
    const Transform& transform; ///< 受け側の水面の姿勢。

    /// @brief ワールドの点で水面を標本化し、水面上の位置・水深・流速を返す。水面の内側で水深が正のときだけ true。
    bool Sample(Vector3 point, Vector3& surface, float& depth, Vector3& velocity) const
    {
        WaterSurfaceHeightSample height;
        if (!TrySampleWaterSurfaceHeightWorld(water, transform, point, 0.0f, height)
            || !height.insideSurface || height.excluded) {
            return false;
        }
        surface = {point.x, height.position.y - height.displacement, point.z};
        depth = height.waterDepthLimit;
        WaterSplineSample base;
        if (water.splineSnapshot && TrySampleWaterSpline(*water.splineSnapshot, point.x, point.z, base)) {
            surface.y = base.baseHeight;
            depth = base.depth;
            velocity = base.worldVelocity;
        } else {
            velocity = {water.current.x, 0.0f, water.current.y};
        }
        return IsFinite(surface) && depth > 0.0f;
    }
};

/// @brief 落下位置 hint を中心とした幅 span の帯が、すべて水域の内側に収まるなら受け側の断面を作る。
bool TryBuildReceiverSection(const ReceiverSurface& receiver, const Vector3& hint, const Vector3& forward,
    const Vector3& right, float span, WaterfallSection& section)
{
    const Vector3 back = forward * (std::max)(span, 0.4f);
    Vector3 center, ignoredVelocity;
    float ignoredDepth;
    if (!receiver.Sample(hint, center, section.depth, section.velocity)
        || !receiver.Sample(hint - right * span, section.left, ignoredDepth, ignoredVelocity)
        || !receiver.Sample(hint + right * span, section.right, ignoredDepth, ignoredVelocity)
        || !receiver.Sample(hint + back - right * span, section.insideLeft, ignoredDepth, ignoredVelocity)
        || !receiver.Sample(hint + back + right * span, section.insideRight, ignoredDepth, ignoredVelocity)) {
        return false;
    }
    bool wet = true;
    for (float along : {0.0f, 0.5f, 1.0f}) for (float across : {0.25f, 0.5f, 0.75f}) {
        if (!receiver.Sample(hint + back * along + right * ((across * 2.0f - 1.0f) * span),
                center, ignoredDepth, ignoredVelocity)) {
            wet = false;
        }
    }
    return wet;
}

/// @brief 湖・長方形の受け側の断面を、落下位置の帯を狭めながら探して geometry.receiver へ入れる。
/// @note 湖・長方形には流入断面がないため、落下位置の帯全体を水域の内側に収める。
bool BuildLakeReceiverSection(const ReceiverSurface& receiver, const Vector3& hint, WaterfallGeometry& geometry)
{
    const Vector3 lip = Center(geometry.source);
    const Vector3 forward = Horizontal(hint - lip).NormalizedOr(Horizontal(lip - InnerCenter(geometry.source))
        .NormalizedOr(Vector3::FORWARD));
    const Vector3 right = Vector3::Cross(Vector3::UP, forward);
    const float halfWidth = (geometry.source.right - geometry.source.left).Length() * 0.5f;
    for (float fraction : {1.0f, 0.7f, 0.45f, 0.25f}) {
        WaterfallSection section;
        if (TryBuildReceiverSection(receiver, hint, forward, right, halfWidth * fraction, section)) {
            geometry.receiver = section;
            return true;
        }
    }
    return false;
}

bool ReadWaterfallConnections(Scene& scene, GameObject& owner, WaterfallComponent& waterfall, WaterfallGeometry& geometry)
{
    auto* upper = waterfall.upstream.Resolve(scene);
    auto* lower = waterfall.downstream.Resolve(scene);
    auto* source = upper ? upper->GetComponent<WaterComponent>() : nullptr;
    auto* receiver = lower ? lower->GetComponent<WaterComponent>() : nullptr;
    if (!source || !receiver || upper == lower || !source->enabled || !receiver->enabled
        || !upper->activeInHierarchy() || !lower->activeInHierarchy()
        || !PrepareWaterSplineSnapshot(scene, upper->GetID(), *source, upper->transform)
        || !PrepareWaterSplineSnapshot(scene, lower->GetID(), *receiver, lower->transform)
        || !source->splineSnapshot
        || !GetWaterfallRiverSection(*source->splineSnapshot, waterfall.upstreamAtStart, true, geometry.source)) {
        return false;
    }
    geometry.breakup = FiniteAmount(waterfall.breakupAmount);
    geometry.rockAttached = waterfall.rockAttached;
    if (receiver->splineSnapshot && IsRiverSurface(receiver->splineSnapshot->shape)) {
        return GetWaterfallRiverSection(*receiver->splineSnapshot, waterfall.downstreamAtStart, false, geometry.receiver);
    }
    return BuildLakeReceiverSection({*receiver, lower->transform}, owner.transform.worldPosition, geometry);
}

/// @brief 滝の演出の粒子 1 つの部品の入力 (部品の番号・滝の寸法・量・乱数の種)。
struct WaterfallEmitterParams {
    std::size_t part; ///< 部品の番号 (1: 着水の飛沫、2: 落下の飛沫、3: 落ち口の飛沫、4: 霧)。
    float width; ///< 粒子を出す幅 [m]。
    float height; ///< 滝の落差 [m]。
    float surfaceY; ///< 受け側の水面の高さ。粒子の衝突面になる。
    float impactSpeed; ///< 着水の速さ [m/s]。
    float amount; ///< 噴霧・霧の量の倍率。
    std::uint32_t seed; ///< 乱数の種。
};

/// @brief 粒子の部品の種類。
struct EmitterKind {
    bool mist; ///< 霧か。
    bool falling; ///< 落下中の飛沫か。
    bool lip; ///< 落ち口の飛沫か。
    bool impact; ///< 着水の飛沫か。
};

/// @brief 粒子の発生速度・広がり・重力を設定する。
void ConfigureEmitterMotion(ParticleEmitterSettings& settings, const EmitterKind& kind,
    const WaterfallEmitterParams& params)
{
    const float kick = std::clamp(params.impactSpeed * (kind.impact ? 0.39f : 0.23f), 1.1f, 12.0f);
    if (kind.mist) {
        settings.emitVelocity = Vector3{0.0f, kick * 0.13f, kick * 0.23f};
        settings.velocitySpread = kick * 0.14f;
    } else {
        const float lipFactor = kind.lip ? 0.2f : 0.9f;
        const float vertical = kind.falling ? -params.impactSpeed * 0.46f : kick * lipFactor;
        const float forward = kind.falling ? 0.2f : 0.74f;
        settings.emitVelocity = Vector3{0.0f, vertical, kick * forward};
        settings.velocitySpread = kick * (kind.falling ? 0.52f : 0.7f);
    }
    settings.gravity = {0.0f, kind.mist ? 0.23f : -FALL_GRAVITY, 0.0f};
}

/// @brief 粒子の大きさ・色・描画の優先度を設定する。
void ConfigureEmitterAppearance(ParticleEmitterSettings& settings, const EmitterKind& kind, float width, float spread)
{
    settings.sizeStart = kind.mist ? spread * 1.25f
        : std::clamp(width * (kind.impact ? 0.015f : 0.010f), kind.impact ? 0.078f : 0.055f, 0.24f);
    settings.sizeEnd = kind.mist ? spread * 5.0f : settings.sizeStart * 0.2f;
    settings.colorStart = {0.87f, 0.95f, 1.0f, kind.mist ? 0.29f : 0.83f};
    settings.colorEnd = {0.76f, 0.9f, 0.96f, 0.0f};
    settings.renderPriority = kind.mist ? 23 : 24;
    settings.sortMode = ParticleSortMode::BackToFront;
}

/// @brief 粒子の最大数と、幅に応じた発生率を設定する。
void ConfigureEmitterRate(ParticleEmitterSettings& settings, const EmitterKind& kind, const WaterfallEmitterParams& params)
{
    int maxParticles = 136;
    float widthRate = 11.0f;
    float minimumRate = 10.0f;
    float maximumRate = 150.0f;
    if (kind.mist) {
        maxParticles = 20;
        widthRate = 0.75f;
        minimumRate = 2.0f;
        maximumRate = 8.0f;
    } else if (kind.falling) {
        maxParticles = 176;
    }
    if (!kind.mist && kind.lip) {
        widthRate = 5.0f;
        maximumRate = 65.0f;
    }
    settings.maxParticles = maxParticles;
    settings.emitRate = params.amount * std::clamp(params.width * widthRate, minimumRate, maximumRate);
}

/// @brief 距離・画面占有率による粒子の間引き (カリング) を設定する。
void ConfigureEmitterCulling(ParticleEmitterSettings& settings, const EmitterKind& kind, float spread)
{
    settings.culling.lodNearDistance = kind.mist ? 25.0f : 55.0f;
    settings.culling.lodFarDistance = kind.mist ? 125.0f : 220.0f;
    settings.culling.lodFarRateScale = kind.mist ? 0.07f : 0.02f;
    settings.culling.screenCoverageThreshold = kind.mist ? 0.001f : 0.00035f;
    settings.culling.cullingBoundsPadding = spread;
    settings.culling.pauseWhenCulled = false;
}

void ConfigureWaterfallEmitter(ParticleEmitter& emitter, const WaterfallEmitterParams& params)
{
    auto& settings = emitter.settings;
    const EmitterKind kind{params.part == 4, params.part == 2, params.part == 3, params.part == 1};
    const float spread = std::clamp(params.width * 0.045f, 0.12f, 4.0f);
    settings.materialPath = kind.mist ? WATERFALL_MIST : WATERFALL_SPRAY;
    settings.enabled = params.amount > 0.0f;
    settings.playing = true;
    settings.loop = true;
    settings.shape = ParticleEmitterShape::Box;
    settings.randomSeed = params.seed;
    settings.boxExtents = {params.width * (kind.mist ? 0.37f : 0.46f), spread * (kind.falling ? 0.75f : 0.15f), spread};
    settings.receiveFlowFields = true;
    settings.flowCoupling = kind.mist ? 0.7f : 0.12f;
    ConfigureEmitterMotion(settings, kind, params);
    if (!kind.mist) {
        settings.collisionMode = ParticleCollisionMode::Plane;
        settings.collisionPlaneY = params.surfaceY;
        settings.collisionRadius = 0.018f;
        settings.collisionResponse = ParticleCollisionResponse::Kill;
    }
    settings.lifetime = kind.mist ? 2.15f
        : (kind.falling ? std::clamp(std::sqrt(params.height) * 0.14f, 0.35f, 1.65f) : 0.78f);
    settings.lifetimeRandom = 0.28f;
    settings.renderMode = kind.mist ? ParticleRenderMode::Billboard : ParticleRenderMode::StretchedBillboard;
    settings.stretchedVelocityScale = 0.10f;
    settings.stretchedLengthScale = 1.15f;
    ConfigureEmitterAppearance(settings, kind, params.width, spread);
    ConfigureEmitterRate(settings, kind, params);
    ConfigureEmitterCulling(settings, kind, spread);
}

bool EnsureWaterfallParts(Scene& scene, GameObject& owner, WaterfallComponent& waterfall)
{
    const auto missing = std::count_if(waterfall.parts.begin(), waterfall.parts.begin() + PART_NAMES.size(),
        [&](EntityID id) { return !scene.IsValid(id); });
    if (!scene.CanCreateGameObjects(static_cast<std::size_t>(missing))) {
        return false;
    }
    for (std::size_t part = 0; part < PART_NAMES.size(); ++part) {
        if (scene.IsValid(waterfall.parts[part])) {
            continue;
        }
        auto* child = scene.TryCreateGameObject(PART_NAMES[part]);
        if (!child) {
            return false;
        }
        child->SetRuntimeGenerated(true);
        child->SetParent(owner);
        child->AddComponent<WaterfallPart>({part});
        if (part == 0) {
            auto& mesh = child->AddComponent<MeshRenderer>();
            mesh.castShadows = false;
            auto& procedural = child->AddComponent<ProceduralMeshComponent>();
            procedural.materialPath = WATERFALL_SURFACE;
        } else {
            child->AddComponent<ParticleEmitter>();
        }
        waterfall.parts[part] = child->GetID();
    }
    return true;
}

} // namespace

bool ResolveWaterfallGeometry(Scene& scene, GameObject& owner, WaterfallGeometry& out)
{
    auto* waterfall = owner.GetComponent<WaterfallComponent>();
    return waterfall && waterfall->enabled && owner.activeInHierarchy()
        && ReadWaterfallConnections(scene, owner, *waterfall, out);
}

/// @note 無回転の場合は高さ場の鉛直照会と同じ減算・除算と倍精度の格子範囲を使う。
/// @note 回転した形状と独自三角形は直立時の格子をはみ出し得るため、完全な照会を使う。
struct WaterfallTerrainSource {
    const TerrainComponent* terrain;
    const Transform* pose;
    uint64_t revision;
    double width, depth;
    bool canReject;

    bool Overlaps(const math::Vector4& bounds) const
    {
        if (!canReject) {
            return true;
        }
        const auto axisOverlaps = [](float low, float high, float origin, float scale, double extent) {
            const float first = (low - origin) / scale;
            const float last = (high - origin) / scale;
            return (std::max)(first, last) >= 0 && (std::min)(first, last) <= extent;
        };
        return axisOverlaps(bounds.x, bounds.z, pose->worldPosition.x, pose->worldScale.x, width)
            && axisOverlaps(bounds.y, bounds.w, pose->worldPosition.z, pose->worldScale.z, depth);
    }
};

namespace {
/// @brief 地形の変化の検出結果。全体の版と、滝の依存判定に使う地形ごとの情報。
struct WaterfallTerrain {
    std::uint64_t revision = 0; ///< 全地形の識別・面の版・有効状態・姿勢を合成した版。
    std::vector<WaterfallTerrainSource> sources; ///< 有効な地形ごとの情報。
};

/// @brief 滝の部品に作り直しが要るかの判定と、飛沫・霧の量。
struct WaterfallPartRefresh {
    bool changed; ///< 形状・地形の版が変わったか。
    bool missing; ///< 部品の GameObject が足りないか。
    float spray; ///< 飛沫の量の倍率。
    float mist; ///< 霧の量の倍率。
};

/// @brief ハッシュ value へ 64 ビットの語 word を混ぜる。
void HashWord(std::uint64_t& value, std::uint64_t word)
{
    value = (value ^ word) * ::fbzz::util::FNV1A_64_PRIME;
}

/// @brief 持ち主の滝から参照されなくなった部品 (WaterfallPart) の GameObject を片付ける。
void RemoveOrphanedWaterfallParts(Scene& scene)
{
    std::vector<EntityID> orphans;
    for (const EntityID id : scene.GetEntities<WaterfallPart>()) {
        const auto* child = scene.GetGameObject(id);
        auto* parent = child ? child->GetParent() : nullptr;
        const auto* owner = parent ? parent->GetComponent<WaterfallComponent>() : nullptr;
        const auto* part = scene.GetComponent<WaterfallPart>(id);
        if (!owner || part->index >= owner->parts.size() || owner->parts[part->index] != id) {
            orphans.push_back(id);
        }
    }
    if (!orphans.empty()) {
        scene.DestroyGameObjects(orphans);
    }
}

/// @brief 地形の変化を検出するため、各地形の識別・面の版・有効状態・姿勢をハッシュする。
/// @note 全体のハッシュ (revision) と、地形ごとの stamp (滝の依存判定用) の両方を作る。
WaterfallTerrain CollectWaterfallTerrain(Scene& scene)
{
    constexpr std::uint64_t HASH_BASIS = ::fbzz::util::FBZZ_STABLE_HASH_BASIS;
    WaterfallTerrain result;
    result.revision = HASH_BASIS;
    const auto terrains = scene.GetEntities<TerrainComponent>();
    result.sources.reserve(terrains.size());
    for (const auto id : terrains) {
        const auto* object = scene.GetGameObject(id);
        const auto* terrain = scene.GetComponent<TerrainComponent>(id);
        const bool enabled = object->activeInHierarchy() && terrain->enabled;
        std::uint64_t stamp = HASH_BASIS;
        const auto add = [&](std::uint64_t word) {
            HashWord(result.revision, word);
            HashWord(stamp, word);
        };
        add(id.index);
        add(id.generation);
        add(terrain->surfaceRevision);
        add(enabled);
        const auto& pose = object->transform;
        for (const auto value : std::array{pose.worldPosition.x, pose.worldPosition.y, pose.worldPosition.z,
            pose.worldRotation.x, pose.worldRotation.y, pose.worldRotation.z, pose.worldRotation.w,
            pose.worldScale.x, pose.worldScale.y, pose.worldScale.z}) {
            add(std::bit_cast<std::uint32_t>(value));
        }
        if (!enabled) {
            continue;
        }
        HashWord(stamp, scene.GetComponentLifetime<TerrainComponent>(id));
        const auto& rotation = pose.worldRotation;
        const bool canReject = terrain->surfacePositions.empty() && terrain->surfaceIndices.empty()
            && terrain->columns >= 2 && terrain->rows >= 2 && std::isfinite(terrain->cellSize) && terrain->cellSize > 0
            && rotation.x == 0 && rotation.y == 0 && rotation.z == 0 && rotation.w == 1 && IsFinite(pose.worldPosition)
            && IsFinite(pose.worldScale) && pose.worldScale.x != 0 && pose.worldScale.z != 0;
        result.sources.push_back({terrain, &pose, stamp,
            (static_cast<double>(terrain->columns) - 1) * terrain->cellSize,
            (static_cast<double>(terrain->rows) - 1) * terrain->cellSize, canReject});
    }
    return result;
}

/// @brief 滝が地面の探査に使った範囲と重なる地形だけの版を合成する。関係の無い地形の変化では作り直さない。
std::uint64_t CurtainRevision(const WaterfallComponent& waterfall, const std::vector<WaterfallTerrainSource>& sources)
{
    std::uint64_t revision = ::fbzz::util::FBZZ_STABLE_HASH_BASIS;
    if (waterfall.hasGroundProbes || !waterfall.groundProbesFinite)
        for (const auto& source : sources)
            if (!waterfall.groundProbesFinite || source.Overlaps(waterfall.groundProbeBounds)) {
                HashWord(revision, source.revision);
            }
    return revision;
}

/// @brief 滝の部品の GameObject をすべて非表示にする。
void HideWaterfallParts(Scene& scene, const WaterfallComponent& waterfall)
{
    for (const auto part : waterfall.parts) if (auto* child = scene.GetGameObject(part)) child->SetActive(false);
}

/// @brief 点の地面の高さを地形から引き、探査した XZ 範囲を滝の依存範囲として記録する。
float ProbeWaterfallGround(WaterfallComponent& waterfall, const std::vector<WaterfallTerrainSource>& sources,
    const Vector3& point)
{
    const math::Vector4 bounds{point.x, point.z, point.x, point.z};
    auto& footprint = waterfall.groundProbeBounds;
    if (!std::isfinite(point.x) || !std::isfinite(point.z)) {
        waterfall.groundProbesFinite = false;
    }
    else if (waterfall.hasGroundProbes) {
        footprint = {(std::min)(footprint.x, point.x), (std::min)(footprint.y, point.z),
            (std::max)(footprint.z, point.x), (std::max)(footprint.w, point.z)};
    } else {
        footprint = bounds;
        waterfall.hasGroundProbes = true;
    }
    float result = -std::numeric_limits<float>::infinity();
    for (const auto& source : sources) {
        TerrainSurfaceSample sample;
        if (source.Overlaps(bounds)
            && TrySampleTerrainWorld(*source.terrain, *source.pose, point.x, point.z, sample)) {
            result = (std::max)(result, sample.position.y);
        }
    }
    return result;
}

/// @brief 滝のカーテンのメッシュを作り直し、表面の手続きメッシュへ渡す。失敗したら部品を隠して理由を状態へ書く。
/// @return 作り直せたら true。
bool RebuildWaterfallCurtain(Scene& scene, GameObject& owner, WaterfallComponent& waterfall,
    const WaterfallGeometry& geometry, const WaterfallTerrain& terrain)
{
    MeshBuilder builder;
    waterfall.hasGroundProbes = false;
    waterfall.groundProbesFinite = true;
    const auto ground = [&](const Vector3& point) { return ProbeWaterfallGround(waterfall, terrain.sources, point); };
    std::uint32_t farIndexStart = 0;
    waterfall.valid = BuildWaterfallGeometry(geometry, ground, builder, &waterfall.midFall, &farIndexStart);
    // 地面は高さを変え、生成を中断する場合もある。最初の失敗までに調べた XZ 座標は依存関係に残す。
    waterfall.terrainRevision = CurtainRevision(waterfall, terrain.sources);
    if (!waterfall.valid) {
        HideWaterfallParts(scene, waterfall);
        waterfall.status = "The waterfall intersects terrain or its water connections do not form a downhill path.";
        return false;
    }
    if (!EnsureWaterfallParts(scene, owner, waterfall)) {
        HideWaterfallParts(scene, waterfall);
        waterfall.status = "Insufficient scene capacity for waterfall effects.";
        return false;
    }
    auto* surface = scene.GetComponent<ProceduralMeshComponent>(waterfall.parts[0]);
    scene.GetComponent<WaterfallPart>(waterfall.parts[0])->pendingFarIndexStart = farIndexStart;
    surface->builder = std::move(builder);
    surface->dirty = MeshDirty::All;
    waterfall.status = "Connected";
    return true;
}

/// @brief 滝の部品 (水面・飛沫・霧) の姿勢を必要なときだけ更新し、量や形状が変わったときに粒子の設定を作り直す。
void PlaceWaterfallParts(Scene& scene, GameObject& owner, EntityID id, WaterfallComponent& waterfall,
    const WaterfallGeometry& geometry, const WaterfallPartRefresh& refresh)
{
    // 滝の高さ・幅・落下の着水速度と向きを求め、部品の基準位置を決める。
    const Vector3 lip = Center(geometry.source), foot = Center(geometry.receiver);
    const float height = lip.y - foot.y;
    const float width = (geometry.source.right - geometry.source.left).Length();
    const float impact = std::sqrt(geometry.source.velocity.LengthSq() + 2.0f * FALL_GRAVITY * height);
    const Vector3 direction = Horizontal(InnerCenter(geometry.receiver) - foot)
        .NormalizedOr(Horizontal(foot - lip).NormalizedOr(Vector3::FORWARD));
    const auto yaw = math::Quaternion::FromAxisAngle(Vector3::UP, std::atan2(direction.x, direction.z));
    const std::array anchors{lip, foot + Vector3::UP * 0.08f, waterfall.midFall,
        lip + Vector3::UP * 0.04f, foot + Vector3::UP * 0.35f};
    for (std::size_t part = 0; part < PART_NAMES.size(); ++part) {
        auto& child = *scene.GetGameObject(waterfall.parts[part]);
        child.layer = owner.layer;
        child.SetActive(true);
        const auto rotation = part == 0 ? math::Quaternion::Identity() : yaw;
        if (refresh.changed || refresh.missing || (child.transform.worldPosition - anchors[part]).LengthSq() > 0.000001f
            || child.transform.worldScale != Vector3::ONE || child.transform.worldRotation != rotation) {
            SetWorldPose(child, anchors[part], rotation, Vector3::ONE);
        }
        if (part == 0 || (!refresh.changed && !refresh.missing && waterfall.spray == refresh.spray
                && waterfall.mist == refresh.mist)) {
            continue;
        }
        auto& emitter = *child.GetComponent<ParticleEmitter>();
        const float span = part == 1 || part == 4 ? (geometry.receiver.right - geometry.receiver.left).Length() : width;
        ConfigureWaterfallEmitter(emitter, {part, span, height, foot.y, impact,
            part == 4 ? refresh.mist : refresh.spray,
            id.index * 1973u + static_cast<std::uint32_t>(part) * 7919u + 1u});
        if (refresh.missing) {
            emitter.ResetPlayback();
        }
    }
}

/// @brief 滝 1 つの、接続の解決・形状の再生成・部品の配置・粒子の設定・流体表現の更新を行う。
void UpdateWaterfall(Scene& scene, EntityID id, const WaterfallTerrain& terrain, float dt)
{
    auto& owner = *scene.GetGameObject(id);
    auto& waterfall = *scene.GetComponent<WaterfallComponent>(id);
    WaterfallGeometry geometry;
    const bool active = waterfall.enabled && owner.activeInHierarchy();
    const bool resolved = active && ReadWaterfallConnections(scene, owner, waterfall, geometry);
    // 上流の川と受け側の水面が解決できなければ、部品を隠して状態を書き、次の滝へ進む。
    if (!resolved) {
        HideWaterfallParts(scene, waterfall);
        waterfall.prepared = false;
        waterfall.status = active ? "Connect an upstream Spline River and a receiving water surface." : "Disabled";
        return;
    }
    const float spray = FiniteAmount(waterfall.sprayAmount), mist = FiniteAmount(waterfall.mistAmount);
    // 形状・地形の版が変わったときだけ作り直す。変化が無く不正な状態のままなら何もしない。
    const bool changed = !waterfall.prepared || waterfall.geometry != geometry
        || waterfall.terrainRevision != CurtainRevision(waterfall, terrain.sources);
    if (changed) {
        waterfall.geometry = geometry;
        waterfall.prepared = true;
    }
    if (!changed && !waterfall.valid) {
        return;
    }
    const bool missing = std::any_of(waterfall.parts.begin(), waterfall.parts.begin() + PART_NAMES.size(),
        [&](EntityID part) { return !scene.IsValid(part); });
    if ((changed || missing) && !RebuildWaterfallCurtain(scene, owner, waterfall, geometry, terrain)) {
        return;
    }
    PlaceWaterfallParts(scene, owner, id, waterfall, geometry, {changed, missing, spray, mist});
    waterfall.spray = spray;
    waterfall.mist = mist;
    // 水の流体表現を更新する。
    UpdateWaterfallFluid(scene, owner, waterfall, terrain.revision, changed, dt);
}
}

void UpdateWaterfallRuntime(Scene& scene, float dt)
{
    RemoveOrphanedWaterfallParts(scene);
    const auto owners = scene.GetEntities<WaterfallComponent>();
    if (owners.empty()) {
        return;
    }
    const WaterfallTerrain terrain = CollectWaterfallTerrain(scene);
    // 滝ごとに、接続の解決・形状の再生成・部品の配置・粒子の設定を行う。
    for (const auto id : owners) {
        UpdateWaterfall(scene, id, terrain, dt);
    }
}

void PrepareWaterfallSeams(Scene& scene)
{
    for (const EntityID id : scene.GetEntities<WaterComponent>()) {
        auto* water = scene.GetComponent<WaterComponent>(id);
        if (water->waterfallSeams.front().w != 0.0f) {
            water->waterfallSeams = {};
        }
    }
    const auto add = [&](EntityRef& reference, const WaterfallSection& section) {
        auto* object = reference.Resolve(scene);
        auto* water = object ? ResolveWaterZoneOwner(scene, object->GetID()) : nullptr;
        if (!water || water->waterfallSeams.front().w < 0.0f) {
            return;
        }
        const Vector3 center = Center(section);
        const float radius = (std::max)({Horizontal(section.left - center).Length(),
            Horizontal(section.right - center).Length(), Horizontal(section.insideLeft - center).Length(),
            Horizontal(section.insideRight - center).Length()}) + 0.10f;
        const float fade = (std::max)({1.5f, radius * 0.32f, water->SurfaceHeightBound() * 3.0f});
        auto& seams = water->waterfallSeams;
        const auto slot = std::find_if(seams.begin(), seams.end(), [&](const auto& entry) {
            return entry.w == 0.0f || (entry.x == center.x && entry.y == center.z);
        });
        if (slot != seams.end()) {
            *slot = {center.x, center.z, (std::max)(slot->z, radius), (std::max)(slot->w, radius + fade)};
        }
        else {
            seams.front().w = -1.0f;
        }
    };
    for (const EntityID id : scene.GetEntities<WaterfallComponent>()) {
        const auto* object = scene.GetGameObject(id);
        auto* waterfall = scene.GetComponent<WaterfallComponent>(id);
        if (!waterfall->enabled || !waterfall->prepared || !waterfall->valid || !object->activeInHierarchy()
            || !scene.IsValid(waterfall->parts[0])) {
            continue;
        }
        add(waterfall->upstream, waterfall->geometry.source);
        add(waterfall->downstream, waterfall->geometry.receiver);
    }
}

} // namespace fbzz::scene
