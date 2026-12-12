/// @file    SceneLightProbeBakePass.cpp
/// @brief   Light Probe Volume の各プローブ位置で 6 面を描き、L2 球面調和へ射影して SH ボリュームへ書く。
/// @author  Hasegawa Jin
/// @date    2026-09-19
/// @note 1 プローブ = 6 面ぶんのシーン描画なので、probesPerFrame 個ずつ複数フレームへ分けて焼く。
/// @note 面は深度付きの 2D RT。キューブ RT は深度を持たず、壁の向こうの物体が描画順しだいで手前に出て空の遮蔽が崩れるため使わない。
/// @note 射影 CS は生のボリュームへ書き、膨張 CS が壁に埋まったプローブを周りで埋めて描画用ボリュームを作る。
/// @see Docs/design/light-probe-gi.md
#include "SceneGeometryPasses.hpp"
#include <Graphics/Features/Geometry/Lighting/ProbeCaptureResources.hpp>
#include <Graphics/Frame/Constants/AdvancedGraphicsConstantsCB.hpp>
#include <Graphics/Frame/Passes/PassPartSource.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <Graphics/Frame/RenderData/RenderProbeInput.hpp>
#include <Graphics/Features/Geometry/Lighting/RenderProbeCapture.hpp>
#include <Graphics/RHI/Resources/Textures/ITexture.hpp>
#include <Engine/Scene/Components/Lighting/LightProbeVolumeComponent.hpp>
#include <Engine/Scene/Scene.hpp>
#include <algorithm>
#include <cmath>
#include <iterator>
#include <vector>

namespace fbzz::scene {
namespace {

constexpr int SH_SLICES = 7;
constexpr int MIN_FACE_SIZE = 8;
constexpr int MAX_FACE_SIZE = 128;
constexpr int MAX_BOUNCES = 8;
constexpr int MAX_PROBES_PER_FRAME = 256;
constexpr float MIN_BOX_EXTENT = 0.01f;
constexpr float BOX_CHANGE_DISTANCE_SQ = 1.0e-6f;

struct ProbeBounds {
    math::Vector3 min; ///< ワールド空間で各軸の座標が最小になる角 [m]。
    math::Vector3 size; ///< ワールド空間で各軸に沿った箱の幅 [m]。
};

void RestartBake(LightProbeVolumeComponent& volume)
{
    volume.runtimeCursor = 0;
    volume.runtimePass   = 0;
    volume.runtimeBaking = true;
}

/// @brief 焼き結果を左右する設定の要約。箱と格子は別に見ている。
uint64_t SettingsKey(const LightProbeVolumeComponent& volume)
{
    const auto quantize = [](float v) {
        return static_cast<uint64_t>(std::lround(std::clamp(v, 0.0f, 1.0f) * 1000.0f));
    };
    uint64_t key = static_cast<uint64_t>(std::clamp(volume.captureResolution, MIN_FACE_SIZE, MAX_FACE_SIZE));
    key = key * 16u + static_cast<uint64_t>(std::clamp(volume.bounces, 1, MAX_BOUNCES));
    key = key * 1024u + quantize(volume.deringing);
    key = key * 2u + (volume.rejectInsideGeometry ? 1u : 0u);
    return key + 1u;
}

/// @brief 格子と面の解像度に合わせて GPU 資源を用意する。
/// @return 焼けない (資源を作れない) なら false。
bool EnsureRuntime(renderer::ResourceManager& resources, LightProbeVolumeComponent& volume)
{
    const auto grid = volume.ClampedGrid();
    if (!volume.runtimeVolume.IsValid() || !volume.runtimeRawVolume.IsValid()
        || !volume.runtimeVisibility.IsValid() || volume.runtimeGrid != grid) {
        for (auto* texture : { &volume.runtimeVolume, &volume.runtimeRawVolume }) {
            if (texture->IsValid()) {
                resources.Release(texture->Get());
            }
            *texture = resources.RenderTargets().CreateComputeTexture3D(
                static_cast<uint32_t>(grid[0]), static_cast<uint32_t>(grid[1]),
                static_cast<uint32_t>(grid[2] * SH_SLICES));
        }
        if (volume.runtimeVisibility.IsValid()) {
            resources.Release(volume.runtimeVisibility.Get());
        }
        volume.runtimeVisibility = resources.RenderTargets().CreateComputeTexture3D(
            static_cast<uint32_t>(grid[0] * 8), static_cast<uint32_t>(grid[1] * 8),
            static_cast<uint32_t>(grid[2]));
        volume.runtimeGrid  = grid;
        // 作り直した直後の中身は未定義。1 回目を焼き終えるまで描画には使わない。
        volume.runtimeReady = false;
        RestartBake(volume);
    }
    const int faceSize = std::clamp(volume.captureResolution, MIN_FACE_SIZE, MAX_FACE_SIZE);
    const auto missing = [](const auto& faces) {
        return std::any_of(faces.begin(), faces.end(), [](const auto& face) { return !face.IsValid(); });
    };
    if (missing(volume.runtimeFaces) || missing(volume.runtimeFacing) || volume.runtimeFaceSize != faceSize) {
        for (auto* faces : { &volume.runtimeFaces, &volume.runtimeFacing }) {
            for (auto& face : *faces) {
                if (face.IsValid()) {
                    resources.Release(face.Get());
                }
                face = resources.RenderTargets().Create(static_cast<uint32_t>(faceSize), static_cast<uint32_t>(faceSize), 1);
            }
        }
        volume.runtimeFaceSize = faceSize;
    }
    return volume.runtimeVolume.IsValid() && volume.runtimeRawVolume.IsValid() && volume.runtimeVisibility.IsValid()
        && !missing(volume.runtimeFaces) && !missing(volume.runtimeFacing);
}

ProbeBounds GetProbeBounds(const GameObject& owner, const LightProbeVolumeComponent& volume)
{
    const math::Vector3 extents{
        std::max(volume.boxExtents.x, MIN_BOX_EXTENT),
        std::max(volume.boxExtents.y, MIN_BOX_EXTENT),
        std::max(volume.boxExtents.z, MIN_BOX_EXTENT),
    };
    return {owner.transform.worldPosition - extents, extents * 2.0f};
}

/// @brief 箱までの距離の二乗。中なら 0。
float DistanceSqToBox(const math::Vector3& point, const math::Vector3& boxMin, const math::Vector3& boxSize)
{
    const float dx = std::max({ boxMin.x - point.x, 0.0f, point.x - (boxMin.x + boxSize.x) });
    const float dy = std::max({ boxMin.y - point.y, 0.0f, point.y - (boxMin.y + boxSize.y) });
    const float dz = std::max({ boxMin.z - point.z, 0.0f, point.z - (boxMin.z + boxSize.z) });
    return dx * dx + dy * dy + dz * dz;
}

/// @note 箱や設定が変わっても、公開済みのボリュームは資源を再作成するまで保持する。
void RestartBakeIfNeeded(LightProbeVolumeComponent& volume, const ProbeBounds& bounds, bool boxChanged)
{
    const bool manualRequest = volume.bakeRequested;
    if (manualRequest) {
        volume.bakeRequested = false;
        volume.runtimeForceBake = true;
    }
    if (boxChanged) {
        volume.runtimeBoxMin = bounds.min;
        volume.runtimeBoxSize = bounds.size;
    }
    const uint64_t key = SettingsKey(volume);
    if (manualRequest || boxChanged || key != volume.runtimeSettingsKey) {
        volume.runtimeSettingsKey = key;
        RestartBake(volume);
    }
}

renderer::RenderLightProbeInput MakeProbeInput(EntityID owner, const LightProbeVolumeComponent& volume,
    const ProbeBounds& bounds)
{
    renderer::RenderLightProbeInput input;
    input.sourceIndex = owner.index;
    input.sourceGeneration = owner.generation;
    input.boxMin = bounds.min;
    input.boxSize = bounds.size;
    input.runtimeGrid = volume.runtimeGrid;
    for (size_t face = 0; face < input.runtimeFaces.size(); ++face) {
        input.runtimeFaces[face] = volume.runtimeFaces[face].Get();
        input.runtimeFacing[face] = volume.runtimeFacing[face].Get();
    }
    input.runtimeRawVolume = volume.runtimeRawVolume;
    input.runtimeVolume = volume.runtimeVolume;
    input.runtimeVisibility = volume.runtimeVisibility;
    input.runtimeFaceSize = volume.runtimeFaceSize;
    input.rejectInsideGeometry = volume.rejectInsideGeometry;
    input.deringing = volume.deringing;
    return input;
}

void BakeVolumeProbes(const RenderViewInputs& context, const GameObject& owner, LightProbeVolumeComponent& volume,
    const ProbeBounds& bounds, const renderer::AdvancedGraphicsCB& mainData)
{
    auto& resources = context.resources;

    // IBL と天候は主ビューから引き継ぎ、主カメラの画素に依存する AO と接触影を切る。
    renderer::AdvancedGraphicsCB capture = mainData;
    capture.screenAoStrength = 0.0f;
    capture.screenContactShadowStrength = 0.0f;
    std::fill(std::begin(capture.probeVolumes), std::end(capture.probeVolumes), renderer::ProbeVolumeParamsCB{});
    std::fill(std::begin(capture.probeVisibilityIndices), std::end(capture.probeVisibilityIndices),
        renderer::INVALID_BINDLESS_INDEX);
    capture.probeSpecularOcclusion = std::clamp(volume.specularOcclusion, 0.0f, 1.0f);

    // 2 周目以降は前の周の間接光を読み、反射を 1 回ずつ増やす。
    renderer::ResourceHandle<renderer::TextureTag> previousVolume;
    if (volume.bounces > 1 && volume.runtimeReady && volume.runtimePass > 0) {
        FillLightProbeVolumeConstants(owner, volume, capture.probeVolumes[0]);
        capture.probeVisibilityIndices[0] = resources.Get(volume.runtimeVisibility.Get())->GetBindlessIndex();
        previousVolume = volume.runtimeVolume.Get();
    }
    resources.Update(renderer::ReadPart<renderer::ProbeCaptureResources>(context).lightProbeCaptureAdvancedCB, &capture, sizeof(capture));
    resources.Update(renderer::ReadPart<renderer::CommonRenderResources>(context).lightCB, &context.Lighting().lightData, sizeof(context.Lighting().lightData));

    // 今フレームの予算まで焼き、無効なプローブを近傍から補う。
    const auto input = MakeProbeInput(owner.GetID(), volume, bounds);
    const int probeCount = volume.ProbeCount();
    const int budget = std::clamp(volume.probesPerFrame, 1, MAX_PROBES_PER_FRAME);
    // ベイクは描画の束と影の設定だけを読む。束はここで 1 回だけ作る。
    const renderer::GeometryDrawParts parts{renderer::PartReader{context}};
    const auto& shadow = renderer::ReadPart<renderer::ShadowSettings>(context);
    for (int baked = 0; baked < budget && volume.runtimeCursor < probeCount; ++baked) {
        renderer::BakeLightProbe(parts, shadow, input, volume.runtimeCursor++, previousVolume);
    }
    renderer::DilateLightProbeVolume(parts.visibility.core, input);

    // 格子全体が揃ったら公開し、常時更新では反射回数を上限に保って次の周へ進む。
    if (volume.runtimeCursor < probeCount) {
        return;
    }
    volume.runtimeCursor = 0;
    volume.runtimeReady = true;
    ++volume.runtimePass;
    const int bounceLimit = std::clamp(volume.bounces, 1, MAX_BOUNCES);
    if (volume.runtimePass >= bounceLimit) {
        volume.runtimeBaking = volume.realtimeUpdate;
        volume.runtimeForceBake = false;
        volume.runtimePass = bounceLimit;
    }
}

/// @return ライティングがこのフレームで使えるボリュームがあれば true。
bool PrepareVolumeForLighting(const RenderViewInputs& context, const GameObject& owner, LightProbeVolumeComponent& volume,
    const ProbeBounds& bounds, float distanceSq, const renderer::AdvancedGraphicsCB& mainData)
{
    const bool boxChanged = (bounds.min - volume.runtimeBoxMin).LengthSq() > BOX_CHANGE_DISTANCE_SQ
        || (bounds.size - volume.runtimeBoxSize).LengthSq() > BOX_CHANGE_DISTANCE_SQ;
    const float maxBakeDistance = volume.maxBakeDistance;
    const bool canCapture = volume.bakeRequested || volume.runtimeForceBake || !(maxBakeDistance > 0.0f)
        || distanceSq <= maxBakeDistance * maxBakeDistance;

    // 範囲外ではキャプチャを休止し、箱と格子が一致する既存の結果だけを照明に使う。
    auto& resources = context.resources;
    if (!canCapture) {
        return volume.runtimeReady && !boxChanged && volume.runtimeGrid == volume.ClampedGrid()
            && resources.Get(volume.runtimeVolume.Get()) && resources.Get(volume.runtimeVisibility.Get());
    }
    if (!EnsureRuntime(resources, volume)) {
        return false;
    }
    RestartBakeIfNeeded(volume, bounds, boxChanged);
    if (volume.runtimeBaking) {
        BakeVolumeProbes(context, owner, volume, bounds, mainData);
    }
    return volume.runtimeReady;
}

}

void FillLightProbeVolumeConstants(const GameObject& owner, const LightProbeVolumeComponent& volume,
                                   renderer::ProbeVolumeParamsCB& data)
{
    const auto bounds = GetProbeBounds(owner, volume);
    data.boxMin     = bounds.min;
    data.intensity  = std::max(volume.intensity, 0.0f);
    data.invSize    = { 1.0f / bounds.size.x, 1.0f / bounds.size.y, 1.0f / bounds.size.z };
    data.fade       = std::max(volume.edgeFade, 0.0f);
    for (int axis = 0; axis < 3; ++axis) {
        data.grid[axis] = static_cast<uint32_t>(volume.runtimeGrid[axis]);
    }
    data.normalBias = std::max(volume.normalBias, 0.0f);
}

LightProbeVolumeSelection ExecuteLightProbeBakePass(const RenderViewInputs& ctx, const renderer::AdvancedGraphicsCB& mainData)
{
    // 有効なプローブがなければ、ベイク・公開を省き、キャプチャ資源を変更しない。
    if (ctx.scene.GetEntities<LightProbeVolumeComponent>().empty()) {
        return {};
    }
    const auto& capture = renderer::ReadPart<renderer::ProbeCaptureResources>(ctx);
    const bool canBake = capture.lightProbeProjectCS.IsValid() && capture.lightProbeProjectCB.IsValid()
        && capture.lightProbeCaptureFrameCB.IsValid() && capture.lightProbeCaptureAdvancedCB.IsValid();
    if (!canBake) {
        return {};
    }

    struct Candidate {
        LightProbeVolumeSelection::Entry entry; ///< 照明に渡す所有オブジェクトとボリュームの非所有参照。
        float distanceSq; ///< カメラから箱の最近接点までの距離の二乗 [m²]。
        float volumeSize; ///< 箱の体積 [m³]。距離が同じ候補の比較と内外の決定に使う。
    };
    std::vector<Candidate> ready;

    for (auto& go : ctx.scene.GameObjects()) {
        auto* volume = go.GetComponent<LightProbeVolumeComponent>();
        if (!volume || !volume->enabled || !go.activeInHierarchy()) {
            continue;
        }
        const auto bounds = GetProbeBounds(go, *volume);
        const float distanceSq = DistanceSqToBox(ctx.camera.m_position, bounds.min, bounds.size);
        if (PrepareVolumeForLighting(ctx, go, *volume, bounds, distanceSq, mainData)) {
            ready.push_back({{&go, volume}, distanceSq, bounds.size.x * bounds.size.y * bounds.size.z});
        }
    }

    // 画素ごとに引けるのは 2 つまで。カメラに近い 2 つを選び、小さい箱を内側 (上に重ねる側) にする。
    std::sort(ready.begin(), ready.end(), [](const Candidate& a, const Candidate& b) {
        return a.distanceSq != b.distanceSq ? a.distanceSq < b.distanceSq : a.volumeSize < b.volumeSize;
    });
    LightProbeVolumeSelection selected;
    if (ready.empty()) {
        return selected;
    }
    if (ready.size() == 1) {
        selected.inner = ready[0].entry;
        return selected;
    }
    const bool firstIsInner = ready[0].volumeSize <= ready[1].volumeSize;
    selected.inner = (firstIsInner ? ready[0] : ready[1]).entry;
    selected.outer = (firstIsInner ? ready[1] : ready[0]).entry;
    return selected;
}

}
