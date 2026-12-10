/// @file    ControlPointAdapters.cpp
/// @brief   Water と Spline の制御点入力を不変な owner-local 数値列へ解決する。
/// @author  Hasegawa Jin
/// @date    2026-10-08
#include "ControlPointInternals.hpp"
#include <Engine/Scene/Components/Gameplay/TargetPointComponent.hpp>
#include <Engine/Scene/ControlPoints/ControlPointAdapters.hpp>
#include <Engine/Scene/ControlPoints/NavigationControlPoints.hpp>
#include <Engine/Scene/ControlPoints/PresentationControlPoints.hpp>
#include <Engine/Scene/Components/Gameplay/PresentationComponents.hpp>
#include <Engine/Asset/Physics/ClothAsset.hpp>
#include <Engine/Scene/Components/Geometry/SplineComponents.hpp>
#include <Engine/Scene/Components/Water/WaterComponent.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Scripting/Script.hpp>
#include <Core/Logger/Logger.hpp>
#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <string>
#include <unordered_set>

namespace fbzz::scene {
namespace {

using control_point_detail::FNV_OFFSET;
using control_point_detail::HashByte;
using control_point_detail::HashFloat;
using control_point_detail::HashValue;
using control_point_detail::HashVector;
using control_point_detail::IsKnownRuntimeMode;
using control_point_detail::IsKnownSourceMode;
using control_point_detail::ReflectRows;

constexpr float LAKE_PLANE_TOLERANCE = 1.0e-4f;

void HashMode(std::uint64_t& hash, ControlPointSourceMode sourceMode,
    ControlPointRuntimeMode runtimeMode)
{
    HashValue(hash, sourceMode);
    HashValue(hash, runtimeMode);
    HashValue(hash, CONTROL_POINT_ADAPTER_VERSION);
}

std::uint64_t WaterRawSignature(const WaterComponent& water,
    ControlPointRuntimeMode signatureRuntimeMode)
{
    std::uint64_t hash = FNV_OFFSET;
    HashMode(hash, water.pointSourceMode, signatureRuntimeMode);
    HashValue(hash, water.surfaceShape);
    HashFloat(hash, water.lakePlaneHeight);
    if (IsLakeSurface(water.surfaceShape) && !water.lakeIslandPoints.empty()) {
        HashValue(hash, static_cast<std::uint64_t>(water.lakeIslandPoints.size()));
        for (const auto& point : water.lakeIslandPoints) {
            HashValue(hash, static_cast<std::uint64_t>(point.ring));
            HashVector(hash, point.localPosition);
        }
    }
    if (water.pointSourceMode == ControlPointSourceMode::INLINE) {
        HashValue(hash, static_cast<std::uint64_t>(water.splinePoints.size()));
        for (const WaterSplinePoint& point : water.splinePoints) {
            HashValue(hash, point.id);
            HashVector(hash, point.localPosition);
            HashFloat(hash, point.width);
            HashFloat(hash, point.depth);
            HashFloat(hash, point.flowSpeed);
        }
    } else {
        HashValue(hash, static_cast<std::uint64_t>(water.pointBindings.size()));
        for (const WaterControlPointBinding& binding : water.pointBindings) {
            HashValue(hash, binding.id);
            HashFloat(hash, binding.width);
            HashFloat(hash, binding.depth);
            HashFloat(hash, binding.flowSpeed);
        }
    }
    return hash == 0 ? 1 : hash;
}

std::uint64_t SplineRawSignature(const SplineComponent& spline,
    ControlPointRuntimeMode signatureRuntimeMode)
{
    std::uint64_t hash = FNV_OFFSET;
    HashMode(hash, spline.pointSourceMode, signatureRuntimeMode);
    HashValue(hash, spline.closed);
    if (spline.pointSourceMode == ControlPointSourceMode::INLINE) {
        HashValue(hash, static_cast<std::uint64_t>(spline.points.size()));
        for (std::size_t index = 0; index < spline.points.size(); ++index) {
            HashValue(hash, static_cast<std::uint32_t>(index + 1));
            HashVector(hash, spline.points[index]);
        }
    } else {
        HashValue(hash, static_cast<std::uint64_t>(spline.pointBindings.size()));
        for (const SplineControlPointBinding& binding : spline.pointBindings) {
            HashValue(hash, binding.id);
        }
    }
    return hash == 0 ? 1 : hash;
}

void ReflectSignature(IReflector& reflector, const char* fieldName, std::uint64_t& signature)
{
    std::string text = std::to_string(signature);
    reflector.Field(fieldName, text);
    std::uint64_t parsed = 0;
    const auto result = std::from_chars(text.data(), text.data() + text.size(), parsed);
    if (result.ec == std::errc{} && result.ptr == text.data() + text.size()) {
        signature = parsed;
    }
}

void ReflectVersion(IReflector& reflector, const char* fieldName, std::uint32_t& version)
{
    int value = static_cast<int>((std::min)(version,
        static_cast<std::uint32_t>((std::numeric_limits<int>::max)())));
    reflector.Field(fieldName, value);
    if (value >= 0) {
        version = static_cast<std::uint32_t>(value);
    }
}

void ReflectPointSourceMode(IReflector& reflector, const char* fieldName,
    ControlPointSourceMode& mode)
{
    int value = static_cast<int>(mode);
    static constexpr const char* MODES[] = { "Inline", "Point Objects" };
    reflector.Enum(fieldName, value, MODES);
    mode = static_cast<ControlPointSourceMode>(value < 0 || value > 1 ? 0xff : value);
}

void ReflectPointRuntimeMode(IReflector& reflector, const char* fieldName,
    ControlPointRuntimeMode& mode)
{
    int value = static_cast<int>(mode);
    static constexpr const char* MODES[] = { "Live", "Baked Static" };
    reflector.Enum(fieldName, value, MODES);
    mode = static_cast<ControlPointRuntimeMode>(value < 0 || value > 1 ? 0xff : value);
}

void ReflectSplineValue(IReflector& reflector, SplineControlPointValue& point)
{
    int id = static_cast<int>((std::min)(point.id, 0x7fffffffu));
    reflector.Field("id", id);
    point.id = id < 0 ? 0u : static_cast<std::uint32_t>(id);
    reflector.Field("localPosition", point.localPosition);
}

bool ValidateWaterPoints(WaterSurfaceShape shape, float lakePlaneHeight, bool requireLakePlane,
    std::span<const WaterSplinePoint> points, ControlPointAdapterStatus& status)
{
    const bool lake = IsLakeSurface(shape);
    const bool river = IsRiverSurface(shape);
    if (!lake && !river) {
        status = ControlPointAdapterStatus::INVALID_NUMERIC_DATA;
        return false;
    }
    if (lake && requireLakePlane && !std::isfinite(lakePlaneHeight)) {
        status = ControlPointAdapterStatus::INVALID_LAKE_PLANE;
        return false;
    }
    if (points.size() < (lake ? 3u : 2u) || points.size() > WATER_SPLINE_MAX_CONTROL_POINTS) {
        status = ControlPointAdapterStatus::INVALID_NUMERIC_DATA;
        return false;
    }
    std::unordered_set<std::uint32_t> ids;
    ids.reserve(points.size());
    for (const WaterSplinePoint& point : points) {
        if (point.id == 0 || point.id > WATER_SPLINE_MAX_POINT_ID || !ids.insert(point.id).second
            || !math::IsFinite(point.localPosition) || !std::isfinite(point.width)
            || !std::isfinite(point.depth) || !std::isfinite(point.flowSpeed)) {
            status = ControlPointAdapterStatus::INVALID_NUMERIC_DATA;
            return false;
        }
        if (river && (point.width <= 0.0f || point.depth < 0.0f)) {
            status = ControlPointAdapterStatus::INVALID_NUMERIC_DATA;
            return false;
        }
        if (lake && requireLakePlane
            && std::abs(point.localPosition.y - lakePlaneHeight) > LAKE_PLANE_TOLERANCE) {
            status = ControlPointAdapterStatus::INVALID_LAKE_PLANE;
            return false;
        }
    }
    return true;
}

bool ValidateSplinePoints(std::span<const SplineControlPointValue> points,
    ControlPointAdapterStatus& status)
{
    if (points.size() < 2 || points.size() > MAX_CONTROL_POINT_BINDINGS) {
        status = ControlPointAdapterStatus::INVALID_NUMERIC_DATA;
        return false;
    }
    std::unordered_set<std::uint32_t> ids;
    ids.reserve(points.size());
    for (const SplineControlPointValue& point : points) {
        if (point.id == 0 || point.id > static_cast<std::uint32_t>((std::numeric_limits<std::int32_t>::max)())
            || !ids.insert(point.id).second || !math::IsFinite(point.localPosition)) {
            status = ControlPointAdapterStatus::INVALID_NUMERIC_DATA;
            return false;
        }
    }
    return true;
}

std::uint64_t ComputeClothTopologySignature(const asset::ClothAsset* source,
    std::uint32_t generatedSegments, std::uint32_t& particleCount)
{
    std::uint64_t hash = FNV_OFFSET;
    if (!source) {
        if (generatedSegments < 2 || generatedSegments > 64) {
            return 0;
        }
        const std::uint64_t side = static_cast<std::uint64_t>(generatedSegments) + 1;
        const std::uint64_t count = side * side;
        if (count > (std::numeric_limits<std::uint32_t>::max)()) {
            return 0;
        }
        particleCount = static_cast<std::uint32_t>(count);
        HashByte(hash, 0u);
        HashValue(hash, generatedSegments);
        HashValue(hash, particleCount);
        for (std::uint32_t z = 0; z < generatedSegments; ++z) {
            for (std::uint32_t x = 0; x < generatedSegments; ++x) {
                const std::uint32_t a = z * (generatedSegments + 1) + x;
                const std::uint32_t b = a + 1;
                const std::uint32_t c = a + generatedSegments + 1;
                const std::uint32_t d = c + 1;
                HashValue(hash, a);
                HashValue(hash, c);
                HashValue(hash, b);
                HashValue(hash, b);
                HashValue(hash, c);
                HashValue(hash, d);
            }
        }
        return hash == 0 ? 1 : hash;
    }

    if (source->particles.empty()
        || source->particles.size() > (std::numeric_limits<std::uint32_t>::max)()) {
        return 0;
    }
    particleCount = static_cast<std::uint32_t>(source->particles.size());
    const std::vector<std::uint32_t>& simulationIndices = source->simulationIndices.empty()
        ? source->indices : source->simulationIndices;
    if (simulationIndices.size() % 3 != 0) {
        return 0;
    }
    HashByte(hash, source->simulationIndices.empty() ? 1u : 2u);
    HashValue(hash, particleCount);
    HashValue(hash, static_cast<std::uint64_t>(simulationIndices.size()));
    for (const std::uint32_t index : simulationIndices) {
        if (index >= particleCount) {
            return 0;
        }
        HashValue(hash, index);
    }
    HashValue(hash, static_cast<std::uint64_t>(source->renderToParticle.size()));
    for (const std::uint32_t particle : source->renderToParticle) {
        if (particle >= particleCount) {
            return 0;
        }
        HashValue(hash, particle);
    }
    HashValue(hash, static_cast<std::uint64_t>(source->renderBindings.size()));
    for (const asset::ClothRenderBinding& binding : source->renderBindings) {
        for (const std::uint32_t particle : binding.particles) {
            if (particle >= particleCount) {
                return 0;
            }
            HashValue(hash, particle);
        }
    }
    return hash == 0 ? 1 : hash;
}

std::uint64_t HashWaterValues(std::uint64_t hash, std::span<const WaterSplinePoint> points)
{
    for (const WaterSplinePoint& point : points) {
        HashValue(hash, point.id);
        HashVector(hash, point.localPosition);
        HashFloat(hash, point.width);
        HashFloat(hash, point.depth);
        HashFloat(hash, point.flowSpeed);
    }
    return hash == 0 ? 1 : hash;
}

std::uint64_t HashSplineValues(std::uint64_t hash, std::span<const SplineControlPointValue> points)
{
    for (const SplineControlPointValue& point : points) {
        HashValue(hash, point.id);
        HashVector(hash, point.localPosition);
    }
    return hash == 0 ? 1 : hash;
}

/// @brief 参照モードの点の解決元。Water / Spline の解決で共通。
template <typename Binding>
struct BindingPointSource {
    Scene& scene; ///< 解決先のシーン。
    EntityID ownerId; ///< 点の持ち主。
    std::vector<Binding>& pointBindings; ///< 点の参照列 (id と target を持つ)。
    std::size_t maxBindings; ///< 参照数の上限。
};

/// @brief 参照モードの点を解決し、失敗時は snapshot に状態と署名を書く。Water / Spline の解決で共通。
/// @param[in,out] source 解決元 (シーン・持ち主・点の参照列・参照数の上限)。
/// @param[in] rawSignature 生の入力署名を計算する関数 () -> uint64_t。
/// @param[in,out] snapshot 状態と署名の書き込み先。
/// @param[out] resolved 解決した点。
/// @return 解決できたら true。false なら snapshot はそのまま返してよい。
template <typename Binding, typename Snapshot, typename RawSignature>
bool ResolveBindingPoints(const BindingPointSource<Binding>& source,
    RawSignature rawSignature, Snapshot& snapshot, std::vector<ResolvedControlPoint>& resolved)
{
    if (source.pointBindings.size() > source.maxBindings) {
        snapshot.status = ControlPointAdapterStatus::INVALID_NUMERIC_DATA;
        snapshot.resolveStatus = ControlPointResolveStatus::TOO_MANY_BINDINGS;
        return false;
    }
    std::vector<ControlPointBinding> bindings;
    bindings.reserve(source.pointBindings.size());
    for (Binding& binding : source.pointBindings) {
        bindings.push_back({binding.id, &binding.target});
    }
    std::uint64_t resolverSignature = 0;
    if (ResolveControlPointBindings({source.scene, source.ownerId}, bindings, true,
            resolved, snapshot.resolveStatus, resolverSignature)) {
        return true;
    }
    snapshot.status = ControlPointAdapterStatus::RESOLUTION_FAILED;
    snapshot.inputSignature = rawSignature();
    HashValue(snapshot.inputSignature, snapshot.resolveStatus);
    if (snapshot.inputSignature == 0) {
        snapshot.inputSignature = 1;
    }
    return false;
}

/// @brief 焼き込み済みの点を持つ部品 (Water / Spline) の読み取り。LIVE・焼き込み欠落・古さの判定を共通にする。
/// @param[in] component 対象の部品。
/// @param[in] context 編集中か実行中か。
/// @param[in] bakedPointsEmpty 焼き込んだ点が空か。
/// @param[in] resolveAuthoring 元データから解決する関数 (ControlPointRuntimeMode) -> Snapshot。
/// @param[in] isStale 編集中に現在の解決結果が焼き込みと食い違うか返す関数 (const Snapshot&) -> bool。
/// @param[in] restoreBaked 焼き込んだ点・形状を snapshot へ戻して検証する関数 (Snapshot&) -> bool。失敗時は status も書く。
/// @return 解決結果。
template <typename Snapshot, typename Component, typename ResolveAuthoring, typename IsStale, typename RestoreBaked>
Snapshot ResolveWithBake(Component& component, ControlPointReadContext context, bool bakedPointsEmpty,
    ResolveAuthoring resolveAuthoring, IsStale isStale, RestoreBaked restoreBaked)
{
    if (component.pointRuntimeMode == ControlPointRuntimeMode::LIVE) {
        return resolveAuthoring(ControlPointRuntimeMode::LIVE);
    }

    Snapshot current;
    if (!IsKnownRuntimeMode(component.pointRuntimeMode)) {
        current.status = ControlPointAdapterStatus::INVALID_RUNTIME_MODE;
        current.valid = false;
        return current;
    }
    if (context == ControlPointReadContext::AUTHORING) {
        current = resolveAuthoring(ControlPointRuntimeMode::BAKED_STATIC);
    }
    else {
        current.inputSignature = component.bakedInputSignature;
    }
    if (!component.bakeValid || bakedPointsEmpty) {
        current.points.clear();
        current.status = ControlPointAdapterStatus::MISSING_BAKE;
        current.valid = false;
        return current;
    }

    if (context == ControlPointReadContext::AUTHORING) {
        current.bakeStale = isStale(current);
    }
    if (component.bakedInputSignature == 0 || !IsKnownSourceMode(component.bakedSourceMode)
        || component.bakedAdapterVersion != CONTROL_POINT_ADAPTER_VERSION) {
        current.bakeStale = true;
        current.status = ControlPointAdapterStatus::STALE_BAKE;
        current.valid = false;
        return current;
    }
    if (!restoreBaked(current)) {
        current.valid = false;
        return current;
    }
    current.valid = true;
    current.status = current.bakeStale ? ControlPointAdapterStatus::STALE_BAKE
                                       : ControlPointAdapterStatus::SUCCESS;
    return current;
}

/// @brief 焼き込み済みの点を持つ部品 (Water / Spline) の静的焼き込みが、すべて最新で有効か確かめる。
/// @param[in] scene 検査するシーン。
/// @param[in] label ログに出す部品名。
/// @param[in] resolve 点を読む関数 (Scene&, EntityID, Component&) -> Snapshot。
/// @return すべて有効なら true。
template <typename Component, typename Resolve>
bool ValidateStaticPointBakes(Scene& scene, const char* label, Resolve resolve)
{
    bool valid = true;
    for (const EntityID id : scene.GetEntities<Component>()) {
        Component* component = scene.GetComponent<Component>(id);
        if (!component || component->pointRuntimeMode == ControlPointRuntimeMode::LIVE) {
            continue;
        }
        const auto snapshot = resolve(scene, id, *component);
        if (snapshot.valid && !snapshot.bakeStale
            && snapshot.status == ControlPointAdapterStatus::SUCCESS) {
            continue;
        }
        FBZZ_LOG_ERROR("ControlPointAdapters: %s static bake is not ready on entity %u:%u (status=%u, resolve=%u).",
            label, id.index, id.generation, static_cast<unsigned>(snapshot.status),
            static_cast<unsigned>(snapshot.resolveStatus));
        valid = false;
    }
    return valid;
}

} // namespace

void WaterControlPointBinding::Reflect(IReflector& reflector)
{
    int pointId = static_cast<int>((std::min)(id, WATER_SPLINE_MAX_POINT_ID));
    reflector.Field("id", pointId);
    id = pointId < 0 ? 0u : static_cast<std::uint32_t>(pointId);
    reflector.TypedObjectReferenceField("target", target, "TargetPointComponent");
    reflector.Field("width", width);
    reflector.Field("depth", depth);
    reflector.Field("flowSpeed", flowSpeed);
}

bool WaterControlPointBinding::operator==(const WaterControlPointBinding& other) const
{
    return id == other.id && target.guid == other.target.guid && target.id == other.target.id
        && target.sceneGeneration == other.target.sceneGeneration && width == other.width
        && depth == other.depth && flowSpeed == other.flowSpeed;
}

void SplineControlPointBinding::Reflect(IReflector& reflector)
{
    int pointId = static_cast<int>((std::min)(id, 0x7fffffffu));
    reflector.Field("id", pointId);
    id = pointId < 0 ? 0u : static_cast<std::uint32_t>(pointId);
    reflector.TypedObjectReferenceField("target", target, "TargetPointComponent");
}

bool SplineControlPointBinding::operator==(const SplineControlPointBinding& other) const
{
    return id == other.id && target.guid == other.target.guid && target.id == other.target.id
        && target.sceneGeneration == other.target.sceneGeneration;
}

void ReflectWaterControlPointBindings(IReflector& reflector,
    std::vector<WaterControlPointBinding>& bindings)
{
    ReflectRows(reflector, "pointBindings", bindings, WATER_SPLINE_MAX_CONTROL_POINTS,
        [&reflector](WaterControlPointBinding& binding) { binding.Reflect(reflector); });
}

void ReflectSplineControlPointBindings(IReflector& reflector,
    std::vector<SplineControlPointBinding>& bindings)
{
    ReflectRows(reflector, "pointBindings", bindings, MAX_CONTROL_POINT_BINDINGS,
        [&reflector](SplineControlPointBinding& binding) { binding.Reflect(reflector); });
}

void ReflectSplineControlPointValues(IReflector& reflector,
    const char* fieldName, std::vector<SplineControlPointValue>& points)
{
    ReflectRows(reflector, fieldName, points, MAX_CONTROL_POINT_BINDINGS,
        [&reflector](SplineControlPointValue& point) { ReflectSplineValue(reflector, point); });
}

void ReflectWaterControlPointValues(IReflector& reflector,
    const char* fieldName, std::vector<WaterSplinePoint>& points)
{
    ReflectRows(reflector, fieldName, points, WATER_SPLINE_MAX_CONTROL_POINTS,
        [&reflector](WaterSplinePoint& point) { point.Reflect(reflector); });
}

void ReflectControlPointSourceMode(IReflector& reflector,
    const char* fieldName, ControlPointSourceMode& mode)
{
    ReflectPointSourceMode(reflector, fieldName, mode);
}

void ReflectControlPointRuntimeMode(IReflector& reflector,
    const char* fieldName, ControlPointRuntimeMode& mode)
{
    ReflectPointRuntimeMode(reflector, fieldName, mode);
}

void ReflectWaterLakeIslandPoints(IReflector& reflector, std::vector<WaterLakeIslandPoint>& points)
{
    ReflectRows(reflector, "lakeIslandPoints", points, WATER_LAKE_MAX_ISLAND_POINTS,
        [&reflector](WaterLakeIslandPoint& point) {
            reflector.Field("ring", point.ring);
            reflector.Field("localPosition", point.localPosition);
        });
}

void ReflectControlPointSignature(IReflector& reflector,
    const char* fieldName, std::uint64_t& signature)
{
    ReflectSignature(reflector, fieldName, signature);
}

void ReflectControlPointVersion(IReflector& reflector,
    const char* fieldName, std::uint32_t& version)
{
    ReflectVersion(reflector, fieldName, version);
}

std::uint64_t ClothTopologySignature(const asset::ClothAsset* source,
    std::uint32_t generatedSegments)
{
    std::uint32_t particleCount = 0;
    return ComputeClothTopologySignature(source, generatedSegments, particleCount);
}

bool ResolveClothTopologyForParticle(const asset::ClothAsset* source,
    std::uint32_t generatedSegments, int particle, std::uint64_t& signature,
    std::uint32_t& particleCount)
{
    std::uint32_t currentCount = 0;
    const std::uint64_t currentSignature = ComputeClothTopologySignature(
        source, generatedSegments, currentCount);
    if (currentSignature == 0 || particle < 0
        || static_cast<std::uint32_t>(particle) >= currentCount) {
        return false;
    }
    signature = currentSignature;
    particleCount = currentCount;
    return true;
}

WaterControlPointSnapshot ResolveWaterControlPointAuthoring(
    Scene& scene, EntityID ownerId, WaterComponent& water,
    ControlPointRuntimeMode signatureRuntimeMode)
{
    WaterControlPointSnapshot snapshot;
    snapshot.inputSignature = WaterRawSignature(water, signatureRuntimeMode);
    snapshot.surfaceShape = water.surfaceShape;
    snapshot.lakePlaneHeight = water.lakePlaneHeight;
    if (!IsKnownRuntimeMode(signatureRuntimeMode)) {
        snapshot.status = ControlPointAdapterStatus::INVALID_RUNTIME_MODE;
        return snapshot;
    }
    if (!IsKnownSourceMode(water.pointSourceMode)) {
        snapshot.status = ControlPointAdapterStatus::INVALID_SOURCE_MODE;
        return snapshot;
    }

    if (water.pointSourceMode == ControlPointSourceMode::INLINE) {
        snapshot.points = water.splinePoints;
    } else {
        std::vector<ResolvedControlPoint> resolved;
        if (!ResolveBindingPoints(
                BindingPointSource<WaterControlPointBinding>{scene, ownerId, water.pointBindings, WATER_SPLINE_MAX_CONTROL_POINTS},
                [&] { return WaterRawSignature(water, signatureRuntimeMode); }, snapshot, resolved)) {
            return snapshot;
        }
        snapshot.points.reserve(resolved.size());
        for (std::size_t index = 0; index < resolved.size(); ++index) {
            const WaterControlPointBinding& binding = water.pointBindings[index];
            snapshot.points.push_back({binding.id, resolved[index].ownerLocalPosition,
                binding.width, binding.depth, binding.flowSpeed});
        }
        snapshot.inputSignature = WaterRawSignature(water, signatureRuntimeMode);
    }

    if (IsLakeSurface(snapshot.surfaceShape)
        && water.pointSourceMode == ControlPointSourceMode::INLINE && !snapshot.points.empty()) {
        snapshot.lakePlaneHeight = snapshot.points.front().localPosition.y;
    }
    if (!ValidateWaterPoints(snapshot.surfaceShape, snapshot.lakePlaneHeight, true,
            snapshot.points, snapshot.status)) {
        snapshot.inputSignature = HashWaterValues(snapshot.inputSignature, snapshot.points);
        return snapshot;
    }
    snapshot.inputSignature = HashWaterValues(snapshot.inputSignature, snapshot.points);
    snapshot.status = ControlPointAdapterStatus::SUCCESS;
    snapshot.resolveStatus = ControlPointResolveStatus::SUCCESS;
    snapshot.valid = true;
    return snapshot;
}

WaterControlPointSnapshot ResolveWaterControlPoints(
    Scene& scene, EntityID ownerId, WaterComponent& water, ControlPointReadContext context)
{
    return ResolveWithBake<WaterControlPointSnapshot>(
        water, context, water.bakedSplinePoints.empty(),
        [&](ControlPointRuntimeMode mode) { return ResolveWaterControlPointAuthoring(scene, ownerId, water, mode); },
        [&](const WaterControlPointSnapshot& current) {
            return !current.valid || current.inputSignature != water.bakedInputSignature
                || water.bakedSourceMode != water.pointSourceMode
                || current.points != water.bakedSplinePoints
                || current.surfaceShape != water.bakedSurfaceShape
                || current.lakePlaneHeight != water.bakedLakePlaneHeight;
        },
        [&](WaterControlPointSnapshot& current) {
            current.points = water.bakedSplinePoints;
            ControlPointAdapterStatus bakedStatus = ControlPointAdapterStatus::SUCCESS;
            current.surfaceShape = water.bakedSurfaceShape;
            current.lakePlaneHeight = water.bakedLakePlaneHeight;
            if (!ValidateWaterPoints(current.surfaceShape, current.lakePlaneHeight, true, current.points, bakedStatus)) {
                current.status = bakedStatus;
                return false;
            }
            return true;
        });
}

SplineControlPointSnapshot ResolveSplinePointAuthoring(
    Scene& scene, EntityID ownerId, SplineComponent& spline,
    ControlPointRuntimeMode signatureRuntimeMode)
{
    SplineControlPointSnapshot snapshot;
    snapshot.inputSignature = SplineRawSignature(spline, signatureRuntimeMode);
    snapshot.closed = spline.closed;
    if (!IsKnownRuntimeMode(signatureRuntimeMode)) {
        snapshot.status = ControlPointAdapterStatus::INVALID_RUNTIME_MODE;
        return snapshot;
    }
    if (!IsKnownSourceMode(spline.pointSourceMode)) {
        snapshot.status = ControlPointAdapterStatus::INVALID_SOURCE_MODE;
        return snapshot;
    }

    if (spline.pointSourceMode == ControlPointSourceMode::INLINE) {
        snapshot.points.reserve(spline.points.size());
        for (std::size_t index = 0; index < spline.points.size(); ++index) {
            snapshot.points.push_back({static_cast<std::uint32_t>(index + 1), spline.points[index]});
        }
    } else {
        std::vector<ResolvedControlPoint> resolved;
        if (!ResolveBindingPoints(
                BindingPointSource<SplineControlPointBinding>{scene, ownerId, spline.pointBindings, MAX_CONTROL_POINT_BINDINGS},
                [&] { return SplineRawSignature(spline, signatureRuntimeMode); }, snapshot, resolved)) {
            return snapshot;
        }
        snapshot.points.reserve(resolved.size());
        for (const ResolvedControlPoint& point : resolved) {
            snapshot.points.push_back({point.stableId, point.ownerLocalPosition});
        }
        snapshot.inputSignature = SplineRawSignature(spline, signatureRuntimeMode);
    }

    if (!ValidateSplinePoints(snapshot.points, snapshot.status)) {
        snapshot.inputSignature = HashSplineValues(snapshot.inputSignature, snapshot.points);
        return snapshot;
    }
    snapshot.inputSignature = HashSplineValues(snapshot.inputSignature, snapshot.points);
    snapshot.status = ControlPointAdapterStatus::SUCCESS;
    snapshot.resolveStatus = ControlPointResolveStatus::SUCCESS;
    snapshot.valid = true;
    return snapshot;
}

SplineControlPointSnapshot ResolveSplinePoints(
    Scene& scene, EntityID ownerId, SplineComponent& spline, ControlPointReadContext context)
{
    return ResolveWithBake<SplineControlPointSnapshot>(
        spline, context, spline.bakedPoints.empty(),
        [&](ControlPointRuntimeMode mode) { return ResolveSplinePointAuthoring(scene, ownerId, spline, mode); },
        [&](const SplineControlPointSnapshot& current) {
            return !current.valid || current.inputSignature != spline.bakedInputSignature
                || spline.bakedSourceMode != spline.pointSourceMode
                || current.points != spline.bakedPoints || current.closed != spline.bakedClosed;
        },
        [&](SplineControlPointSnapshot& current) {
            current.points = spline.bakedPoints;
            current.closed = spline.bakedClosed;
            return ValidateSplinePoints(current.points, current.status);
        });
}

bool ValidateStaticControlPointBakes(Scene& scene)
{
    bool valid = ValidateStaticNavMeshPatrolBakes(scene);
    valid &= ValidateStaticPointBakes<WaterComponent>(scene, "Water",
        [](Scene& target, EntityID id, WaterComponent& water) { return ResolveWaterControlPoints(target, id, water); });
    valid &= ValidateStaticPointBakes<SplineComponent>(scene, "Spline",
        [](Scene& target, EntityID id, SplineComponent& spline) { return ResolveSplinePoints(target, id, spline); });
    for (const EntityID id : scene.GetEntities<LineRendererComponent>()) {
        auto* line = scene.GetComponent<LineRendererComponent>(id);
        if (!line || line->pointRuntimeMode == ControlPointRuntimeMode::LIVE) {
            continue;
        }
        const auto snapshot = ResolveLineControlPoints(scene, id, *line);
        if (snapshot.valid && !snapshot.bakeStale) {
            continue;
        }
        FBZZ_LOG_ERROR("ControlPointAdapters: Line static bake is not ready on entity %u:%u.", id.index, id.generation);
        valid = false;
    }
    return valid;
}

} // namespace fbzz::scene
