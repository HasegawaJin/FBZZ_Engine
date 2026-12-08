/// @file    MaterialDemandTrace.hpp
/// @brief   描画抽出で省略できるマテリアルバインディングの判定と診断用カウンター。
/// @author  Hasegawa Jin
/// @date    2026-10-13
#pragma once
#include <Engine/Api.hpp>

#include <Graphics/Frame/RenderData/RenderInputs.hpp>
#include <Graphics/Frame/Visibility/RenderVisibility.hpp>
#include <Math/Geometry/Frustum.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <vector>

#if defined(_WIN32) && defined(FBZZEngine_EXPORTS)
#define FBZZ_MATERIAL_DEMAND_API __declspec(dllexport)
#elif defined(_WIN32)
#define FBZZ_MATERIAL_DEMAND_API __declspec(dllimport)
#else
#define FBZZ_MATERIAL_DEMAND_API
#endif

namespace fbzz::scene { struct RenderPassContext; }

namespace fbzz::scene::material_demand_detail {

struct PendingBindings;
/// @note 利用条件が変化した場合、資源を解決し直して省略分を一度だけ補完する。公開済みスナップショットは変更しない。
FBZZ_MATERIAL_DEMAND_API void CompleteBindings(RenderPassContext& context);

/// @note 組み込みの描画パイプラインでのみ利用先を限定できる。直接呼び出しと再入時は全件を同期する。
/// @note 同一スレッドでスタック順に破棄する。描画コンテキストはこのスコープより長く生存すること。
/// @note 利用境界間は公開済みスナップショットと省略したインデックスを保持し、補完時にスナップショットを複製する。
class BindingDemandScope {
public:
    FBZZ_MATERIAL_DEMAND_API explicit BindingDemandScope(const RenderPassContext& context);
    FBZZ_MATERIAL_DEMAND_API ~BindingDemandScope();
    BindingDemandScope(const BindingDemandScope&) = delete;
    BindingDemandScope& operator=(const BindingDemandScope&) = delete;
private:
    const RenderPassContext* m_previous;
    BindingDemandScope* m_previousScope = nullptr;
    std::unique_ptr<PendingBindings> m_pending;
    friend FBZZ_ENGINE_API bool BindingScopeCertified(const RenderPassContext&, bool);
    friend FBZZ_ENGINE_API void RetainPendingBindings(const RenderPassContext&, std::shared_ptr<const renderer::RenderInputs>, std::vector<uint32_t>);
    friend FBZZ_MATERIAL_DEMAND_API void CompleteBindings(RenderPassContext&);
    friend FBZZ_ENGINE_API void RetargetBindings(const std::shared_ptr<const renderer::RenderInputs>&,
        const std::shared_ptr<const renderer::RenderInputs>&);
};

enum Reason : uint32_t {
    COLOR = 1u << 0,
    GPU_FRUSTUM_POTENTIAL = 1u << 1,
    VELOCITY = 1u << 2,
    DIRECTIONAL_SHADOW_POTENTIAL = 1u << 3,
    PUNCTUAL_SHADOW_POTENTIAL = 1u << 4,
    REFLECTION_PROBE_POTENTIAL = 1u << 5,
    LIGHT_PROBE_POTENTIAL = 1u << 6,
    RAY_POTENTIAL = 1u << 7,
    NUMERIC_FALLBACK = 1u << 8,
    UNKNOWN_CONSUMER = 1u << 9,
};

struct View {
    renderer::RenderCullingView culling;
    std::array<float, 32> layerDistances{};
    float maxDistance = 0.0f;
    float boundsPadding = 0.0f;
    uint32_t mask = UINT32_MAX;
    bool hasLayerDistances = false;
    bool staticGpuFrustumPossible = false;
    bool directionalShadowPotential = false;
    bool punctualShadowPotential = false;
    bool reflectionProbePotential = false;
    bool lightProbePotential = false;
    bool rayPotential = false;
    bool consumerScopeCertified = false; ///< 抽出後に利用先を追加できるネイティブのスクリプトフックがある場合は false。
    bool materialCoverageKnown = false; ///< 同期に失敗したマテリアルは不透明な ErrorSurface へ切り替わり得るため、同期前の透明度だけで除外しない。
};

struct Result {
    uint32_t reasons = 0;
    renderer::VisibilityResult cameraResult = renderer::VisibilityResult::VISIBLE;
    bool matchesView = false;
    bool cameraEvaluated = false;
    bool numericUnproven = false;
    bool KnownConsumerPotential() const { return (reasons & ~UNKNOWN_CONSUMER) != 0; }
};

/// @note 可視判定の浮動小数点中間値が有限に収まる範囲だけを許可し、範囲外は描画候補に残す。
inline bool SafeScalar(float value)
{
    return std::isfinite(value) && std::abs(value) <= 1.0e10f;
}

inline bool SafeVector(const math::Vector3& value)
{
    return SafeScalar(value.x) && SafeScalar(value.y) && SafeScalar(value.z);
}

inline bool SafeCulling(const View& view, const renderer::RenderObject& object)
{
    if (!SafeVector(object.boundsCenter) || !SafeScalar(object.boundsRadius) || !SafeScalar(view.boundsPadding)) {
        return false;
    }

    // 投影サイズと距離の計算に使うカメラとカリング設定を確認する。
    if (!SafeVector(view.culling.position) || !SafeVector(view.culling.forward)) {
        return false;
    }
    if (!SafeScalar(view.culling.projectionScaleY) || !SafeScalar(view.culling.smallObjectScreenHeight)
        || !SafeScalar(view.maxDistance)) {
        return false;
    }

    const float layerDistance = view.layerDistances[object.layer & 31u];
    if (!SafeScalar(layerDistance)) {
        return false;
    }
    if (view.culling.frustum) {
        for (int index = 0; index < math::Frustum::PLANE_COUNT; ++index) {
            const auto plane = view.culling.frustum->GetPlane(index);
            if (!SafeVector(plane.normal) || !SafeScalar(plane.distance)) {
                return false;
            }
        }
    }
    const double x = static_cast<double>(object.boundsCenter.x) - view.culling.position.x;
    const double y = static_cast<double>(object.boundsCenter.y) - view.culling.position.y;
    const double z = static_cast<double>(object.boundsCenter.z) - view.culling.position.z;
    const double distance = view.culling.distanceSpherical ? std::sqrt(x*x + y*y + z*z)
        : x*view.culling.forward.x + y*view.culling.forward.y + z*view.culling.forward.z;
    // 入力がすべて有限でも、正の深度が極小なら小物判定の投影除算はオーバーフローし得る。
    return distance <= 0.0 || distance >= 1.0e-10;
}

/// @note 資源解決も描画の除外統計の更新も行わない。省略には描画の利用先を限定できることが必要。
inline Result Evaluate(const View& view, const renderer::RenderObject& object, const renderer::RenderMeshItem& item)
{
    Result result;
    if (!object.colorEligible || !item.visible || !item.slotVisible) {
        return result;
    }
    if (!view.consumerScopeCertified) {
        result.reasons |= UNKNOWN_CONSUMER;
    }
    result.matchesView = object.lodVisible && object.layer < 32
        && (view.mask & (uint32_t{1} << object.layer)) != 0;
    const bool hasVertices = item.Geometry().vertexBuffer.IsValid() || (object.skinned
        && (item.Geometry().skinningVertexBuffer.IsValid() || item.Geometry().deformedVertexBuffer.IsValid()));
    const bool hasGeometry = hasVertices && item.Geometry().indexBuffer.IsValid();
    if (view.rayPotential && (object.lodZeroVisible || object.lodSelectionCameraIndependent)) {
        result.reasons |= RAY_POTENTIAL;
    }
    if (!result.matchesView || !hasGeometry) {
        return result;
    }
    if (!SafeCulling(view, object)) {
        result.numericUnproven = true;
        result.reasons |= NUMERIC_FALLBACK;
        return result;
    }
    const float radius = object.boundsRadius > 0.0f
        ? object.boundsRadius + (std::max)(view.boundsPadding, 0.0f) : 0.0f;
    const float layerDistance = view.layerDistances[object.layer & 31u];
    const float distance = view.hasLayerDistances && layerDistance > 0.0f ? layerDistance : view.maxDistance;
    const renderer::RenderCullingItem bounds{object.boundsCenter, radius, distance};
    result.cameraResult = renderer::EvaluateVisibility(view.culling, bounds);
    result.cameraEvaluated = true;
    if (result.cameraResult == renderer::VisibilityResult::VISIBLE) {
        result.reasons |= COLOR;
    }
    else if (!object.skinned && object.lodDither == 0.0f && view.staticGpuFrustumPossible) {
        auto gpuView = view.culling;
        gpuView.frustum = nullptr;
        if (renderer::EvaluateVisibility(gpuView, bounds) == renderer::VisibilityResult::VISIBLE) {
            result.reasons |= GPU_FRUSTUM_POTENTIAL;
        }
    }
    const bool opaque = IsOpaqueBlend(item.material.capabilities.blend);
    const bool opaqueOrUnproven = opaque || !view.materialCoverageKnown;
    if ((result.reasons & (COLOR | GPU_FRUSTUM_POTENTIAL)) != 0 && opaqueOrUnproven
        && (!object.skinned || object.previousSkinningValid)) {
        result.reasons |= VELOCITY;
    }
    const bool withinShadowDistance = radius <= 0.0f || renderer::IsWithinDrawDistance(view.culling, bounds);
    if (object.castShadows && opaqueOrUnproven && withinShadowDistance) {
        if (view.directionalShadowPotential) {
            result.reasons |= DIRECTIONAL_SHADOW_POTENTIAL;
        }
        if (view.punctualShadowPotential) {
            result.reasons |= PUNCTUAL_SHADOW_POTENTIAL;
        }
    }
    if (!object.skinned) {
        if (view.reflectionProbePotential) {
            result.reasons |= REFLECTION_PROBE_POTENTIAL;
        }
        if (view.lightProbePotential && opaqueOrUnproven) {
            result.reasons |= LIGHT_PROBE_POTENTIAL;
        }
    }
    return result;
}

/// @note ビューと視錐台は借用する。依存する ObjectEvaluator がすべて破棄されるまで両方を保持し、変更しない。
struct PreparedView {
    explicit PreparedView(const View& source) : view(source)
    {
        safeCulling = SafeScalar(view.boundsPadding) && SafeVector(view.culling.position)
            && SafeVector(view.culling.forward) && SafeScalar(view.culling.projectionScaleY)
            && SafeScalar(view.culling.smallObjectScreenHeight) && SafeScalar(view.maxDistance);
        if (safeCulling && view.culling.frustum) {
            for (int index = 0; index < math::Frustum::PLANE_COUNT; ++index) {
                const auto plane = view.culling.frustum->GetPlane(index);
                if (!SafeVector(plane.normal) || !SafeScalar(plane.distance)) {
                    safeCulling = false;
                    break;
                }
            }
        }
        for (uint32_t layer = 0; layer < 32; ++layer)
            if (SafeScalar(view.layerDistances[layer])) {
                safeLayerDistances |= uint32_t{1} << layer;
            }
    }

    const View& view;
    bool safeCulling = false;
    uint32_t safeLayerDistances = 0;
};

inline bool SafeObjectCulling(const PreparedView& prepared, const renderer::RenderObject& object)
{
    if (!prepared.safeCulling || !SafeVector(object.boundsCenter) || !SafeScalar(object.boundsRadius)
        || (prepared.safeLayerDistances & (uint32_t{1} << (object.layer & 31u))) == 0) {
        return false;
    }
    const auto& view = prepared.view;
    const double x = static_cast<double>(object.boundsCenter.x) - view.culling.position.x;
    const double y = static_cast<double>(object.boundsCenter.y) - view.culling.position.y;
    const double z = static_cast<double>(object.boundsCenter.z) - view.culling.position.z;
    const double distance = view.culling.distanceSpherical ? std::sqrt(x*x + y*y + z*z)
        : x*view.culling.forward.x + y*view.culling.forward.y + z*view.culling.forward.z;
    return distance <= 0.0 || distance >= 1.0e-10;
}

/// @note 借用したオブジェクトは判定器が生存する間変更しない。スロットの可視性、形状、材質の被覆は項目ごとに判定する。
/// @note 非表示または形状のないスロットはカメラ判定を行わず、未判定の結果を維持する。
class ObjectEvaluator {
public:
    ObjectEvaluator(const PreparedView& prepared, const renderer::RenderObject& object)
        : m_prepared(prepared), m_object(object)
    {
        const auto& view = prepared.view;
        if (!view.consumerScopeCertified) {
            m_base.reasons |= UNKNOWN_CONSUMER;
        }
        m_base.matchesView = object.lodVisible && object.layer < 32
            && (view.mask & (uint32_t{1} << object.layer)) != 0;
        if (view.rayPotential && (object.lodZeroVisible || object.lodSelectionCameraIndependent)) {
            m_base.reasons |= RAY_POTENTIAL;
        }
    }

    Result Evaluate(const renderer::RenderMeshItem& item)
    {
        if (!m_object.colorEligible || !item.visible || !item.slotVisible) {
            return {};
        }
        Result result = m_base;
        const bool hasVertices = item.Geometry().vertexBuffer.IsValid() || (m_object.skinned
            && (item.Geometry().skinningVertexBuffer.IsValid() || item.Geometry().deformedVertexBuffer.IsValid()));
        if (!result.matchesView || !hasVertices || !item.Geometry().indexBuffer.IsValid()) {
            return result;
        }
        if (!m_cameraPrepared) {
            PrepareCamera();
        }
        result.cameraResult = m_camera.cameraResult;
        result.cameraEvaluated = m_camera.cameraEvaluated;
        result.numericUnproven = m_camera.numericUnproven;
        result.reasons |= m_camera.reasons;
        if (result.numericUnproven) {
            return result;
        }
        const auto& view = m_prepared.view;
        const bool opaqueOrUnproven = IsOpaqueBlend(item.material.capabilities.blend)
            || !view.materialCoverageKnown;
        if ((result.reasons & (COLOR | GPU_FRUSTUM_POTENTIAL)) != 0 && opaqueOrUnproven
            && (!m_object.skinned || m_object.previousSkinningValid)) {
            result.reasons |= VELOCITY;
        }
        if (m_object.castShadows && opaqueOrUnproven && m_withinShadowDistance) {
            if (view.directionalShadowPotential) {
                result.reasons |= DIRECTIONAL_SHADOW_POTENTIAL;
            }
            if (view.punctualShadowPotential) {
                result.reasons |= PUNCTUAL_SHADOW_POTENTIAL;
            }
        }
        if (!m_object.skinned) {
            if (view.reflectionProbePotential) {
                result.reasons |= REFLECTION_PROBE_POTENTIAL;
            }
            if (view.lightProbePotential && opaqueOrUnproven) {
                result.reasons |= LIGHT_PROBE_POTENTIAL;
            }
        }
        return result;
    }

private:
    void PrepareCamera()
    {
        m_cameraPrepared = true;
        if (!SafeObjectCulling(m_prepared, m_object)) {
            m_camera.numericUnproven = true;
            m_camera.reasons = NUMERIC_FALLBACK;
            return;
        }
        const auto& view = m_prepared.view;
        const float radius = m_object.boundsRadius > 0.0f
            ? m_object.boundsRadius + (std::max)(view.boundsPadding, 0.0f) : 0.0f;
        const float layerDistance = view.layerDistances[m_object.layer & 31u];
        const float distance = view.hasLayerDistances && layerDistance > 0.0f ? layerDistance : view.maxDistance;
        const renderer::RenderCullingItem bounds{m_object.boundsCenter, radius, distance};
        m_camera.cameraResult = renderer::EvaluateVisibility(view.culling, bounds);
        m_camera.cameraEvaluated = true;
        if (m_camera.cameraResult == renderer::VisibilityResult::VISIBLE) {
            m_camera.reasons |= COLOR;
        }
        else if (!m_object.skinned && m_object.lodDither == 0.0f && view.staticGpuFrustumPossible) {
            auto gpuView = view.culling;
            gpuView.frustum = nullptr;
            if (renderer::EvaluateVisibility(gpuView, bounds) == renderer::VisibilityResult::VISIBLE) {
                m_camera.reasons |= GPU_FRUSTUM_POTENTIAL;
            }
        }
        m_withinShadowDistance = radius <= 0.0f || renderer::IsWithinDrawDistance(view.culling, bounds);
    }

    const PreparedView& m_prepared;
    const renderer::RenderObject& m_object;
    Result m_base;
    Result m_camera;
    bool m_cameraPrepared = false;
    bool m_withinShadowDistance = false;
};

/// @note バイト数は観測した入力・出力データの論理サイズ。実際の GPU 転送量やメモリ確保量とは別に集計する。
#define FBZZ_MATERIAL_DEMAND_COLUMNS(X) \
    X(resourceInstanceId) X(resourceEpoch) X(resourceFrame) X(sceneGeneration) X(snapshotSerial) \
    X(passOrdinalWithinResourceFrame) X(ordinalKnown) X(reentryDepth) X(sceneObjects) X(sceneMeshRenderers) \
    X(sceneSkinnedRenderers) X(sceneMaterialComponents) X(renderObjects) X(renderItems) X(consideredItems) \
    X(syncEligibleItems) X(synchronizedReuseItems) X(syncAttempts) X(syncNonNullItems) X(errorFallbackItems) \
    X(eligibleDeclaredVertices) X(eligibleDeclaredIndices) X(knownPotentialDeclaredVertices) \
    X(projectedTextureRequestItems) X(positiveScreenPixelRequests) \
    X(syncReturnedParameterBytes) X(canonicalCopiedLogicalBytes) X(knownConsumerPotentialItems) \
    X(knownConsumerNoDemandItems) X(conservativeUnionItems) X(provenNoDemandItems) X(unknownConsumerItems) \
    X(colorPotentialItems) X(gpuFrustumPotentialItems) X(velocityPotentialItems) X(directionalShadowPotentialItems) \
    X(punctualShadowPotentialItems) X(reflectionProbePotentialItems) X(lightProbePotentialItems) X(rayPotentialItems) \
    X(numericFallbackItems) X(cameraVisibleItems) X(cameraMaskOrLodRejectedItems) X(cameraDistanceRejectedItems) \
    X(cameraSmallRejectedItems) X(cameraFrustumRejectedItems) X(probeCensusObjects) X(activeReflectionProbes) \
    X(activeLightProbeVolumes) X(consumerScopeCertified) X(identityChangedDuringInvocation) \
    X(omittedBindingItems) X(restoredBindingItems) X(bindingFallbacks) X(complete)

struct Row {
#define FBZZ_MATERIAL_DEMAND_FIELD(name) uint64_t name = 0;
    FBZZ_MATERIAL_DEMAND_COLUMNS(FBZZ_MATERIAL_DEMAND_FIELD)
#undef FBZZ_MATERIAL_DEMAND_FIELD
};

inline void CountPotential(Row& row, const Result& result)
{
    if (result.reasons == 0) {
        ++row.provenNoDemandItems;
    }
    if (result.KnownConsumerPotential()) {
        ++row.knownConsumerPotentialItems;
    }
    else {
        ++row.knownConsumerNoDemandItems;
    }
    if (result.reasons != 0) {
        ++row.conservativeUnionItems;
    }
    if ((result.reasons & UNKNOWN_CONSUMER) != 0) {
        ++row.unknownConsumerItems;
    }
    if ((result.reasons & COLOR) != 0) {
        ++row.colorPotentialItems;
    }
    if ((result.reasons & GPU_FRUSTUM_POTENTIAL) != 0) {
        ++row.gpuFrustumPotentialItems;
    }
    if ((result.reasons & VELOCITY) != 0) {
        ++row.velocityPotentialItems;
    }
    if ((result.reasons & DIRECTIONAL_SHADOW_POTENTIAL) != 0) {
        ++row.directionalShadowPotentialItems;
    }
    if ((result.reasons & PUNCTUAL_SHADOW_POTENTIAL) != 0) {
        ++row.punctualShadowPotentialItems;
    }
    if ((result.reasons & REFLECTION_PROBE_POTENTIAL) != 0) {
        ++row.reflectionProbePotentialItems;
    }
    if ((result.reasons & LIGHT_PROBE_POTENTIAL) != 0) {
        ++row.lightProbePotentialItems;
    }
    if ((result.reasons & RAY_POTENTIAL) != 0) {
        ++row.rayPotentialItems;
    }
    if ((result.reasons & NUMERIC_FALLBACK) != 0) {
        ++row.numericFallbackItems;
    }
    if (!result.matchesView) {
        ++row.cameraMaskOrLodRejectedItems;
    }
    else if (result.cameraEvaluated) {
        switch (result.cameraResult) {
        case renderer::VisibilityResult::VISIBLE:
            ++row.cameraVisibleItems;
            break;
        case renderer::VisibilityResult::DISTANCE_CULLED:
            ++row.cameraDistanceRejectedItems;
            break;
        case renderer::VisibilityResult::SMALL_OBJECT_CULLED:
            ++row.cameraSmallRejectedItems;
            break;
        case renderer::VisibilityResult::FRUSTUM_CULLED:
            ++row.cameraFrustumRejectedItems;
            break;
        }
    }
}

}
#undef FBZZ_MATERIAL_DEMAND_API
