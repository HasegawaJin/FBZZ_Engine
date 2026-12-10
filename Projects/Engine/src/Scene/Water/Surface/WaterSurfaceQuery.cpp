/// @file    WaterSurfaceQuery.cpp
/// @brief   水域の有限境界と解析波をワールド座標で共通評価する。
/// @author  Hasegawa Jin
/// @date    2026-10-07
#include <Engine/Scene/Water/Surface/WaterSurfaceQuery.hpp>
#include <Engine/Scene/Water/Surface/WaterExclusion.hpp>
#include <Engine/Scene/Components/Water/WaterComponent.hpp>
#include <Fluid/Fields/VectorFieldAsset.hpp>
#include <Engine/Scene/Systems/Water/WaterSystem.hpp>
#include <Engine/Scene/Hierarchy/Transform.hpp>
#include <Engine/Scene/Water/Surface/WaterSpline.hpp>
#include <algorithm>
#include <cmath>
#include <limits>

namespace fbzz::scene {
namespace {

bool ValidBakedShape(const math::Vector3& extents, const math::Quaternion& inverseRotation,
    const fluid::VectorFieldAsset& asset)
{
    const double rotationLength = inverseRotation.Length();
    return math::IsFinite(extents) && extents.x > 0.0f && extents.y > 0.0f && extents.z > 0.0f
        && std::isfinite(rotationLength) && std::abs(rotationLength - 1.0) <= 0.001
        && math::IsFinite(asset.boundsMin) && math::IsFinite(asset.boundsMax) && math::IsFinite(asset.boundsMax - asset.boundsMin)
        && std::isfinite(asset.maxMagnitude);
}

bool ValidSurfaceFlow(const WaterSurfaceFlow& flow)
{
    if (!std::isfinite(flow.height)) {
        return false;
    }
    if (flow.kind == FlowFieldType::Baked) {
        if (!flow.vectorField || flow.vectorField->Empty()) {
            return true;
        }
        return math::IsFinite(flow.center) && std::isfinite(flow.planeOffsetY) && std::isfinite(flow.speed)
            && ValidBakedShape(flow.extents, flow.inverseRotation, *flow.vectorField);
    }
    if (!std::isfinite(flow.radius)) {
        return false;
    }
    if (flow.radius <= 0.0001f) {
        return true;
    }
    return math::IsFinite(flow.center) && std::isfinite(flow.speed) && std::isfinite(flow.falloffPower)
        && std::isfinite(flow.chop) && (flow.kind != FlowFieldType::Uniform || math::IsFinite(flow.direction));
}

bool ValidFlowField(const ActiveFlowField& field)
{
    if (field.channels == 0 || field.strength == 0.0f) {
        return true;
    }
    if (field.type == FlowFieldType::Baked && (!field.vectorField || field.vectorField->Empty())) {
        return true;
    }
    if (!math::IsFinite(field.position) || !std::isfinite(field.strength) || !std::isfinite(field.radius)
        || (field.radius > 0.0f && !std::isfinite(field.falloffPower))) {
        return false;
    }
    switch (field.type) {
    case FlowFieldType::Uniform:
    case FlowFieldType::Vortex:
        return math::IsFinite(field.direction);
    case FlowFieldType::Curl:
        return std::isfinite(field.noiseFrequency) && std::isfinite(field.noiseSpeed);
    case FlowFieldType::Baked:
        return ValidBakedShape(field.extents, field.inverseRotation, *field.vectorField);
    default:
        return true;
    }
}

/// @brief 位置とスケールが有限で、回転が正規化されており、水面への逆変換に使えるか。
bool IsSurfacePoseInvertible(const Transform& pose)
{
    const auto scale = pose.worldScale;
    const double rotationLength = pose.worldRotation.Length();
    const bool validPositionAndScale = math::IsFinite(pose.worldPosition) && math::IsFinite(scale)
        && std::abs(scale.x) >= 0.0001f && std::abs(scale.y) >= 0.0001f && std::abs(scale.z) >= 0.0001f;
    if (!validPositionAndScale) {
        return false;
    }
    return std::isfinite(rotationLength) && std::abs(rotationLength - 1.0) <= 0.001;
}

/// @brief スプライン水面の幾何 (頂点・BVH・境界・高さ範囲) が有効か。
bool IsSplineGeometryValid(const WaterSplineSnapshot* geometry, const Transform& pose)
{
    if (!geometry || geometry->vertices.empty() || geometry->triangles.empty() || geometry->bvhNodes.empty()) {
        return false;
    }
    if (!math::IsFinite(geometry->worldBoundsMin) || !math::IsFinite(geometry->worldBoundsMax)) {
        return false;
    }
    const bool validHeightRange = std::isfinite(geometry->maximumDepth) && geometry->maximumDepth >= 0.0f
        && std::isfinite(geometry->minimumBaseHeightOffset) && std::isfinite(geometry->maximumBaseHeightOffset);
    return validHeightRange && HasValidWaterSplineExtents(*geometry, pose);
}

/// @brief 水面の広がりが有効か。矩形は寸法、スプラインは幾何で確かめる。
bool IsSurfaceExtentValid(const WaterComponent& water, const Transform& pose, WaterSurfaceReadView view)
{
    const auto scale = pose.worldScale;
    const bool usesGeometry = UsesWaterSurfaceGeometry(water, view);
    if (!usesGeometry && !IsSplineSurface(WaterSurfaceEffectiveShape(water, view))) {
        return std::isfinite(water.extentX) && water.extentX > 0.0f
            && std::isfinite(water.extentZ) && water.extentZ > 0.0f
            && std::isfinite(water.extentX * scale.x) && std::isfinite(water.extentZ * scale.z);
    }
    if (usesGeometry) {
        return IsSplineGeometryValid(WaterSurfaceGeometry(water, view), pose);
    }
    return false;
}

/// @brief 水面の上方向がワールドの Y 軸に揃っているか。pitch/roll は対象外。
bool IsSurfaceUpright(const Transform& pose)
{
    const math::Vector3 up = pose.worldRotation * math::Vector3::UP;
    return math::IsFinite(up) && std::abs(up.x) <= 0.00001f && std::abs(up.z) <= 0.00001f
        && std::abs(std::abs(up.y) - 1.0f) <= 0.00001f;
}

/// @brief 全体の波の設定と、有効な個々の波が有限で向きを持つか。
bool AreWavesValid(const WaterComponent& water)
{
    const auto isUnitValue = [](float value) { return std::isfinite(value) && value >= 0.0f && value <= 1.0f; };
    if (!isUnitValue(water.waveGrouping) || !isUnitValue(water.waveSpread) || water.waveCount > water.waves.size()) {
        return false;
    }
    for (size_t i = 0; i < water.waveCount; ++i) {
        const auto& wave = water.waves[i];
        if (!std::isfinite(wave.direction.x) || !std::isfinite(wave.direction.y)
            || !std::isfinite(wave.amplitude) || !std::isfinite(wave.wavelength)
            || !std::isfinite(wave.steepness) || !std::isfinite(wave.phaseOffsetRadians)) {
            return false;
        }
        if (water.enableGerstnerWaves && wave.amplitude > 0.0001f && wave.wavelength > 0.0001f) {
            const float directionLength = wave.direction.Length();
            if (!std::isfinite(directionLength) || directionLength <= 0.0001f) {
                return false;
            }
        }
    }
    return true;
}

/// @brief 有効な水面の流れが全て有限か。
bool AreSurfaceFlowsValid(const WaterComponent& water)
{
    const int flowCount = (std::clamp)(water.surfaceFlowCount, 0, kWaterSurfaceFlowCount);
    for (int i = 0; i < flowCount; ++i) {
        if (!ValidSurfaceFlow(water.surfaceFlows[static_cast<size_t>(i)])) {
            return false;
        }
    }
    return true;
}

/// @brief 振幅が正の波紋が全て有限か。
bool AreRipplesValid(const WaterComponent& water)
{
    for (const auto& ripple : water.ripples) {
        if (!std::isfinite(ripple.amplitude)) {
            return false;
        }
        if (ripple.amplitude <= 0.0f) {
            continue;
        }
        if (!math::IsFinite(ripple.center) || !std::isfinite(ripple.radius) || !std::isfinite(ripple.width)) {
            return false;
        }
        if (!std::isfinite(ripple.meshFade) || !std::isfinite(ripple.speed) || !std::isfinite(ripple.decayRate)
            || !std::isfinite(ripple.maxRadius)) {
            return false;
        }
    }
    return true;
}

/// @brief 水面のポーズと、その逆回転。ワールド XZ をローカル XZ へ写すために使う。
struct FootprintFrame {
    const Transform& pose; ///< 水面のポーズ。
    math::Quaternion inverse; ///< ポーズの逆回転。

    /// @brief ワールド XZ を、ポーズのスケールで割ったローカル XZ へ写す。
    math::Vector2 LocalAt(float x, float z) const
    {
        const auto rotated = inverse * (math::Vector3{x, pose.worldPosition.y, z} - pose.worldPosition);
        return math::Vector2{rotated.x / pose.worldScale.x, rotated.z / pose.worldScale.z};
    }
};

/// @brief 足跡を判定するワールド XZ 座標と評価時刻。
struct FootprintPoint {
    float x; ///< ワールド X。
    float z; ///< ワールド Z。
    float time; ///< 評価時刻 [s]。
};

/// @brief スプライン形状の足跡に点が含まれるかを求める。境界の外なら BVH を引かずに外側と判定する。
/// @return 逆写像が非有限などで判定できなければ false。
bool TrySplineFootprint(const WaterComponent& water, const FootprintPoint& point, WaterSurfaceReadView view,
    bool& inside, WaterSplineSample* footprintSample)
{
    const WaterSplineSnapshot* geometry = WaterSurfaceGeometry(water, view);
    if (!geometry) {
        return false;
    }
    const WaterSplineSnapshot& snapshot = *geometry;
    const float boundsScale = (std::max)({std::abs(snapshot.worldBoundsMin.x),
        std::abs(snapshot.worldBoundsMax.x), std::abs(snapshot.worldBoundsMin.z),
        std::abs(snapshot.worldBoundsMax.z), 1.0f});
    const float tolerance = (std::max)(1.0e-5f,
        boundsScale * 8.0f * std::numeric_limits<float>::epsilon());
    const float margin = water.SurfaceHeightBound(view);
    if (point.x < snapshot.worldBoundsMin.x - margin - tolerance
        || point.x > snapshot.worldBoundsMax.x + margin + tolerance
        || point.z < snapshot.worldBoundsMin.z - margin - tolerance
        || point.z > snapshot.worldBoundsMax.z + margin + tolerance) {
        inside = false;
        return true;
    }
    const math::Vector2 origin = water.SolveUndisplacedXZ(point.x, point.z, point.time, view);
    if (!std::isfinite(origin.x) || !std::isfinite(origin.y)) {
        return false;
    }
    WaterSplineSample splineSample;
    inside = TrySampleWaterSpline(snapshot, origin.x, origin.y, footprintSample ? *footprintSample : splineSample);
    return true;
}

/// @brief 矩形の足跡に点が含まれるかを求める。波高上限で内外が確定する点は逆写像を省く。
/// @return 逆写像が非有限なら false。
bool TryRectangleFootprint(const WaterComponent& water, const FootprintFrame& frame,
    const math::Vector2& displayedLocal, const FootprintPoint& point, WaterSurfaceReadView view, bool& inside)
{
    const float halfX = water.extentX * 0.5f, halfZ = water.extentZ * 0.5f;
    const float toleranceX = 8.0f * std::numeric_limits<float>::epsilon() * (std::max)(halfX, 1.0f);
    const float toleranceZ = 8.0f * std::numeric_limits<float>::epsilon() * (std::max)(halfZ, 1.0f);
    // Q<=1 の水平変位は波高上限以内。境界からその距離以上離れた点は逆写像の三角関数を省ける。
    const float bound = water.SurfaceHeightBound(view);
    const float marginX = bound / std::abs(frame.pose.worldScale.x);
    const float marginZ = bound / std::abs(frame.pose.worldScale.z);
    if (std::abs(displayedLocal.x) <= halfX - marginX && std::abs(displayedLocal.y) <= halfZ - marginZ) {
        inside = true;
        return true;
    }
    if (std::abs(displayedLocal.x) > halfX + marginX + toleranceX
        || std::abs(displayedLocal.y) > halfZ + marginZ + toleranceZ) {
        inside = false;
        return true;
    }
    const math::Vector2 origin = water.SolveUndisplacedXZ(point.x, point.z, point.time, view);
    if (!std::isfinite(origin.x) || !std::isfinite(origin.y)) {
        return false;
    }
    const auto local = frame.LocalAt(origin.x, origin.y);
    if (!std::isfinite(local.x) || !std::isfinite(local.y)) {
        return false;
    }
    inside = std::abs(local.x) <= halfX + toleranceX && std::abs(local.y) <= halfZ + toleranceZ;
    return true;
}

bool TryFootprint(const WaterComponent& water, const Transform& transform, const FootprintPoint& point,
    bool& inside, WaterSurfaceReadView view, WaterSplineSample* footprintSample = nullptr)
{
    const Transform& pose = WaterSurfaceTransform(water, transform, view);
    if (!std::isfinite(point.x) || !std::isfinite(point.z) || !std::isfinite(point.time)
        || !IsWaterSurfaceSupported(water, pose, view)) {
        return false;
    }
    const FootprintFrame frame{pose, pose.worldRotation.Inverse()};
    const auto displayedLocal = frame.LocalAt(point.x, point.z);
    if (!std::isfinite(displayedLocal.x) || !std::isfinite(displayedLocal.y)) {
        return false;
    }
    if (WaterSurfaceUsesHorizon(water, view)) {
        inside = true;
        return true;
    }
    if (UsesWaterSurfaceGeometry(water, view)) {
        return TrySplineFootprint(water, point, view, inside, footprintSample);
    }
    return TryRectangleFootprint(water, frame, displayedLocal, point, view, inside);
}
}

bool WaterSurfaceUsesHorizon(const WaterComponent& water, WaterSurfaceReadView view)
{
    return water.farOceanEnabled && !IsSplineSurface(WaterSurfaceEffectiveShape(water, view))
        && !UsesWaterSurfaceGeometry(water, view);
}

bool IsWaterSurfaceSupported(const WaterComponent& water, const Transform& transform,
    WaterSurfaceReadView view)
{
    const Transform& pose = WaterSurfaceTransform(water, transform, view);
    if (!IsSurfacePoseInvertible(pose)) {
        return false;
    }
    if (!std::isfinite(water.buoyancyDepth) || water.buoyancyDepth < 0.0f) {
        return false;
    }
    // 矩形は寸法で、スプラインは水面の検索に使う幾何と境界で有効性を確かめる。
    if (!IsSurfaceExtentValid(water, pose, view)) {
        return false;
    }
    if (!math::IsFinite(water.current) || (water.buoyancyEnabled && (!std::isfinite(water.buoyancy) || !std::isfinite(water.waterDrag)))) {
        return false;
    }
    if (!IsSurfaceUpright(pose)) {
        return false;
    }
    // 全体の波の設定を確かめてから、有効な要素だけを調べる。
    if (!AreWavesValid(water) || !AreSurfaceFlowsValid(water) || !AreRipplesValid(water)) {
        return false;
    }
    return std::isfinite(water.SurfaceHeightBound(view));
}

bool WaterSurfaceContainsXZ(const WaterComponent& water, const Transform& transform,
    float worldX, float worldZ, float time, WaterSurfaceReadView view)
{
    bool inside = false;
    return TryFootprint(water, transform, {worldX, worldZ, time}, inside, view) && inside;
}

namespace {

/// @brief スプライン三角形の基準高さ・勾配・水深を sample へ反映する。lookup なら変位前の XZ で三角形を引き直す。
/// @return スナップショットが無い、または逆写像が非有限なら false。
bool ApplySplineBase(const WaterComponent& water, WaterSurfaceReadView view, const WaterSurfaceQueryPoint& point,
    bool lookup, WaterSplineSample& splineSample, WaterSurfaceHeightSample& sample)
{
    bool hasSplineSample = true;
    if (lookup) {
        const WaterSplineSnapshot* geometry = WaterSurfaceGeometry(water, view);
        if (!geometry) {
            return false;
        }
        const math::Vector2 origin = water.SolveUndisplacedXZ(point.position.x, point.position.z, point.time, view);
        if (!std::isfinite(origin.x) || !std::isfinite(origin.y)) {
            return false;
        }
        hasSplineSample = TrySampleWaterSpline(*geometry, origin.x, origin.y, splineSample);
    }
    if (hasSplineSample) {
        sample.baseHeightOffset = splineSample.baseHeightOffset;
        sample.baseHeightGradient = splineSample.baseHeightGradient;
        sample.waterDepthLimit = splineSample.depth;
    }
    return true;
}

/// @brief Horizon の水面では、地形の深さに変位を足した値で水深の上限を狭める。
void LimitHorizonDepth(const WaterComponent& water, WaterSurfaceReadView view, const math::Vector3& worldPosition,
    WaterSurfaceHeightSample& sample)
{
    if (!WaterSurfaceUsesHorizon(water, view)) {
        return;
    }
    const WaterDepthField* field = water.EffectiveDepthField(view);
    float terrainDepth = 0.0f;
    if (field && TrySampleWaterTerrainColumn(*field, {worldPosition.x, worldPosition.z}, terrainDepth)) {
        sample.waterDepthLimit = (std::clamp)(terrainDepth + sample.displacement, 0.0f, sample.waterDepthLimit);
    }
}

/// @brief 水面の位置・深度・基準高さの導出値が全て有効か。
bool IsHeightSampleValid(const WaterSurfaceHeightSample& sample)
{
    const bool validSurfaceSample = math::IsFinite(sample.position) && std::isfinite(sample.depth)
        && std::isfinite(sample.displacement);
    if (!validSurfaceSample) {
        return false;
    }
    return std::isfinite(sample.waterDepthLimit) && sample.waterDepthLimit >= 0.0f
        && std::isfinite(sample.baseHeightOffset) && math::IsFinite(sample.baseHeightGradient);
}

template<bool INSIDE_ONLY>
bool TrySampleHeight(const WaterComponent& water, const Transform& transform,
    const math::Vector3& worldPosition, float time, WaterSurfaceHeightSample& out,
    WaterSurfaceReadView view)
{
    if (!math::IsFinite(worldPosition)) {
        return false;
    }
    const Transform& pose = WaterSurfaceTransform(water, transform, view);
    WaterSurfaceHeightSample sample;
    WaterSplineSample splineSample;
    if (!TryFootprint(water, pose, {worldPosition.x, worldPosition.z, time},
            sample.insideSurface, view, INSIDE_ONLY ? &splineSample : nullptr)) {
        return false;
    }
    if constexpr (INSIDE_ONLY) {
        if (!sample.insideSurface || IsWaterPointExcluded(WaterSurfaceExclusions(water, view), worldPosition)) {
            return false;
        }
    }
    sample.waterDepthLimit = water.buoyancyDepth;
    // 外挿を許す呼び出し元には、平面領域外の点についても水面高と水深を返す。
    if (UsesWaterSurfaceGeometry(water, view)
        && !ApplySplineBase(water, view, {worldPosition, time}, !INSIDE_ONLY, splineSample, sample)) {
        return false;
    }
    sample.displacement = water.GetSurfaceHeightAt(worldPosition.x, worldPosition.z, time, view);
    LimitHorizonDepth(water, view, worldPosition, sample);
    const double surfaceY = static_cast<double>(pose.worldPosition.y) + sample.displacement;
    sample.position = {worldPosition.x, static_cast<float>(surfaceY), worldPosition.z};
    sample.depth = static_cast<float>(surfaceY - static_cast<double>(worldPosition.y));
    // サンプルを公開する前に、水面の位置・深度と形状の導出値を確かめる。
    if (!IsHeightSampleValid(sample)) {
        return false;
    }

    if constexpr (!INSIDE_ONLY) {
        sample.excluded = IsWaterPointExcluded(WaterSurfaceExclusions(water, view), worldPosition);
    }
    sample.underwater = sample.insideSurface && !sample.excluded && sample.depth > 0.0f
        && sample.depth <= sample.waterDepthLimit;
    out = sample;
    return true;
}

}

bool TrySampleWaterSurfaceHeightWorld(const WaterComponent& water, const Transform& transform,
    const math::Vector3& worldPosition, float time, WaterSurfaceHeightSample& out,
    WaterSurfaceReadView view)
{
    return TrySampleHeight<false>(water, transform, worldPosition, time, out, view);
}

bool TrySampleInsideWaterSurfaceHeightWorld(const WaterComponent& water, const Transform& transform,
    const math::Vector3& worldPosition, float time, WaterSurfaceHeightSample& out,
    WaterSurfaceReadView view)
{
    return TrySampleHeight<true>(water, transform, worldPosition, time, out, view);
}

namespace {
/// @brief 数値微分の刻み幅を、最も短い有効な波長の 1/100 以下に決める。
float ResolveSlopeStep(const WaterComponent& water)
{
    float step = 0.05f;
    for (size_t i = 0; i < water.waveCount; ++i) {
        const auto& wave = water.waves[i];
        if (wave.amplitude > 0.0f && wave.wavelength > 0.0f && std::isfinite(wave.wavelength)) {
            step = (std::min)(step, wave.wavelength * 0.01f);
        }
    }
    return (std::max)(step, 0.0001f);
}

/// @brief 水面の高さの偏微分を前後の点の差から求めるための入力。
struct SlopeProbe {
    const WaterComponent& water; ///< 水面。
    WaterSurfaceReadView view; ///< 読み取りビュー。
    const WaterSurfaceQueryPoint& point; ///< 中心の点と時刻。
    const WaterSurfaceHeightSample& center; ///< 中心の高さのサンプル。
    float step; ///< 数値微分の刻み幅。
    math::Vector2 centerOrigin; ///< 中心の変位前 XZ。
    bool usesGeometry; ///< スプライン幾何を参照する水面か。

    /// @brief ワールド (x, z) の高さを返す。スプライン水面では、基準高さの差を中心からの外挿で補う。
    /// @return 逆写像や高さが非有限なら false。
    bool HeightAt(float x, float z, float& height) const
    {
        height = water.GetSurfaceHeightAt(x, z, point.time, view);
        if (usesGeometry) {
            const math::Vector2 origin = water.SolveUndisplacedXZ(x, z, point.time, view);
            if (!std::isfinite(origin.x) || !std::isfinite(origin.y)) {
                return false;
            }
            WaterSplineSample spline;
            const bool hasSpline = TrySampleWaterSpline(*WaterSurfaceGeometry(water, view),
                origin.x, origin.y, spline);
            const float expectedBase = hasSpline ? spline.baseHeightOffset
                : center.baseHeightOffset
                    + center.baseHeightGradient.x * (origin.x - centerOrigin.x)
                    + center.baseHeightGradient.y * (origin.y - centerOrigin.y);
            height += expectedBase - (hasSpline ? spline.baseHeightOffset : 0.0f);
        }
        return std::isfinite(height);
    }

    /// @brief 高さの偏微分を、前後の点の差から求める。alongX なら X 方向、そうでなければ Z 方向。
    bool Derivative(float coordinate, bool alongX, float& result) const
    {
        float lower = coordinate - step, upper = coordinate + step;
        if (lower == coordinate) {
            lower = std::nextafter(coordinate, -std::numeric_limits<float>::infinity());
        }
        if (upper == coordinate) {
            upper = std::nextafter(coordinate, std::numeric_limits<float>::infinity());
        }
        if (!std::isfinite(lower) || !std::isfinite(upper) || lower >= upper) {
            return false;
        }
        const float lowX = alongX ? lower : point.position.x;
        const float lowZ = alongX ? point.position.z : lower;
        const float highX = alongX ? upper : point.position.x;
        const float highZ = alongX ? point.position.z : upper;
        float lowHeight = 0.0f;
        float highHeight = 0.0f;
        if (!HeightAt(lowX, lowZ, lowHeight) || !HeightAt(highX, highZ, highHeight)) {
            return false;
        }
        // world 座標の ULP が指定幅を超えても標本を分け、加算前変位を実際の world 距離で割る。
        result = static_cast<float>((static_cast<double>(highHeight) - lowHeight)
            / (static_cast<double>(upper) - lower));
        return std::isfinite(result);
    }
};
}

bool TrySampleWaterSurfaceWorld(const WaterComponent& water, const Transform& transform,
    const std::vector<ActiveFlowField>& fields, const WaterSurfaceQueryPoint& point,
    WaterSurfaceSample& out, WaterSurfaceReadView view)
{
    // 水面の高さを取り、フィールドの寄与を足す。
    WaterSurfaceSample sample;
    const Transform& pose = WaterSurfaceTransform(water, transform, view);
    if (!TrySampleWaterSurfaceHeightWorld(water, pose, point.position, point.time, sample.height, view)) {
        return false;
    }
    for (const auto& field : fields) {
        if (!ValidFlowField(field)) {
            return false;
        }
    }
    // 変位前の位置を逆算し、座標軸ごとに高さの偏微分を数値で求める。
    SlopeProbe probe{water, view, point, sample.height, ResolveSlopeStep(water), {}, false};
    probe.centerOrigin = water.SolveUndisplacedXZ(point.position.x, point.position.z, point.time, view);
    if (!std::isfinite(probe.centerOrigin.x) || !std::isfinite(probe.centerOrigin.y)) {
        return false;
    }
    probe.usesGeometry = UsesWaterSurfaceGeometry(water, view);
    if (probe.usesGeometry && !WaterSurfaceGeometry(water, view)) {
        return false;
    }
    // X と Z 方向の傾きから、法線を求める。
    float dx = 0.0f, dz = 0.0f;
    if (!probe.Derivative(point.position.x, true, dx) || !probe.Derivative(point.position.z, false, dz)) {
        return false;
    }
    // 高さ場 H(worldX,worldZ) の上向き法線は normalize(-dH/dX,1,-dH/dZ)。逆写像後の高さを差分し水平変位も含める。
    /// @see https://developer.nvidia.com/gpugems/gpugems/part-i-natural-effects/chapter-1-effective-water-simulation-physical-models GPU Gems 1.2.2, Differentials of Height Functions。
    if (!std::isfinite(dx) || !std::isfinite(dz)) {
        return false;
    }
    const double scale = (std::max)({std::abs(static_cast<double>(dx)), 1.0, std::abs(static_cast<double>(dz))});
    const double nx = -dx / scale, ny = 1.0 / scale, nz = -dz / scale;
    const double length = std::sqrt(nx * nx + ny * ny + nz * nz);
    sample.normal = {static_cast<float>(nx / length), static_cast<float>(ny / length), static_cast<float>(nz / length)};
    // 流速を求め、値が有限なら結果を確定する。
    sample.flowVelocity = WaterFlowVelocityAt(water, fields, pose.worldPosition.y, point.position, point.time, view);
    if (!math::IsFinite(sample.normal) || !math::IsFinite(sample.flowVelocity)) {
        return false;
    }
    out = sample;
    return true;
}
}
