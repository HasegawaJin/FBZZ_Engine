/// @file    SceneReflectionProbeCapturePass.cpp
/// @brief   ReflectionProbe の空のみ／周辺メッシュ込み動的キャプチャと IBL 畳み込み。
/// @author  Hasegawa Jin
/// @date    2026-08-12
/// @note プローブごとに 6 面を毎フレーム描くとゲーム本体の描画より高価になり得るため、更新間隔と
/// @note 明示リクエストで間引く。昼夜変化だけを追う用途には DynamicSky、室内・配置物の反射には
/// @note DynamicScene を使う。
#include "SceneGeometryPasses.hpp"
#include <Graphics/Pipeline/Resources/RenderConstants.hpp>
#include <Graphics/Scene/RenderProbeInput.hpp>
#include <Graphics/Pipeline/Resources/EnvironmentResources.hpp>
#include <Engine/Core/Timing/Time.hpp>
#include <Graphics/Scene/RenderScene.hpp>
#include <Engine/Scene/Components/Lighting/ReflectionProbeComponent.hpp>
#include <Engine/Scene/Components/Environment/SkyRenderer.hpp>
#include <Engine/Scene/Scene.hpp>
#include <algorithm>
#include <cmath>
#include <vector>

namespace fbzz::scene {
namespace {

constexpr uint32_t MIN_PROBE_RESOLUTION = 32;
constexpr uint32_t MAX_PROBE_RESOLUTION = 1024;

bool IsInsideProbe(const ReflectionProbeComponent& probe, const math::Vector3& probePos,
                   const math::Vector3& cameraPos)
{
    const math::Vector3 d = cameraPos - probePos;
    if (probe.boxInfluence) {
        return std::abs(d.x) <= probe.boxExtents.x && std::abs(d.y) <= probe.boxExtents.y
            && std::abs(d.z) <= probe.boxExtents.z;
    }
    return d.LengthSq() <= probe.influenceRadius * probe.influenceRadius;
}

struct CaptureCandidate {
    GameObject* owner; ///< 捕捉位置と世代付き ID を持つシーン内の所有者。
    ReflectionProbeComponent* probe; ///< このビューの処理中だけ参照するプローブ。
};

ReflectionProbeComponent* ActiveDynamicProbe(GameObject& owner)
{
    auto* probe = owner.GetComponent<ReflectionProbeComponent>();
    if (!probe || !probe->enabled || !owner.activeInHierarchy()) {
        return nullptr;
    }
    return probe->captureMode == ReflectionProbeCaptureMode::Static ? nullptr : probe;
}

bool CaptureAndBake(RenderPassContext& ctx, GameObject& owner, ReflectionProbeComponent& probe)
{
    auto& h = ctx.handles;
    if (!h.skyShader.IsValid() || !h.skyVB.IsValid() || !h.skyIB.IsValid() || !h.skyCaptureFrameCB.IsValid()) {
        return false;
    }
    SkyRenderer* sky = nullptr;
    for (auto& go : ctx.scene.GameObjects()) {
        if (!go.activeInHierarchy()) {
            continue;
        }
        if (auto* candidate = go.GetComponent<SkyRenderer>(); candidate && candidate->enabled) {
            sky = candidate;
            break;
        }
    }
    if (!sky) {
        return false;
    }

    renderer::AtmosphereCB atmosphere{};
    atmosphere.rayleighScattering[0] = sky->rayleighScattering.x;
    atmosphere.rayleighScattering[1] = sky->rayleighScattering.y;
    atmosphere.rayleighScattering[2] = sky->rayleighScattering.z;
    atmosphere.mieScattering = sky->mieScattering;
    atmosphere.planetRadius = sky->planetRadius;
    atmosphere.atmosphereRadius = sky->atmosphereRadius;
    atmosphere.sunIntensity = sky->skyScatterIntensity;
    atmosphere.mieG = sky->mieG;
    renderer::RenderReflectionProbeInput input;
    input.position = owner.transform.worldPosition;
    input.sourceIndex = owner.GetID().index;
    input.sourceGeneration = owner.GetID().generation;
    input.captureScene = probe.captureMode == ReflectionProbeCaptureMode::DynamicScene;
    input.resolution = std::clamp(probe.captureResolution, MIN_PROBE_RESOLUTION, MAX_PROBE_RESOLUTION);
    input.atmosphere = atmosphere;
    if (!probe.Update(ctx, input)) {
        return false;
    }
    probe.lastCaptureTime = Time::time;
    probe.refreshRequested = false;
    return true;
}

void CaptureWithinBudget(RenderPassContext& context, std::vector<CaptureCandidate>& candidates)
{
    if (candidates.empty() || !context.environmentResources || !context.renderScene) {
        return;
    }
    const auto& settings = context.settings.hybridQuality;
    const auto quality = renderer::IsHybridQualityValid(settings) ? settings : renderer::HybridQualitySettings{};
    auto& budget = context.environmentResources->probeCaptureBudget;
    const uint64_t frame = context.resources.FrameStamp();
    const uint64_t epoch = context.resources.GetResetVersion();
    if (!budget.CanAttempt(frame, epoch, quality.maxProbeCapturesPerFrame)) {
        return;
    }

    // 前回の次の ID から始め、末尾から先頭へ一度だけ折り返す。
    const uint64_t generation = context.renderScene->sceneGeneration;
    std::sort(candidates.begin(), candidates.end(), [](const auto& first, const auto& second) {
        const auto a = first.owner->GetID();
        const auto b = second.owner->GetID();
        return a.index < b.index || (a.index == b.index && a.generation < b.generation);
    });
    auto next = std::find_if(candidates.begin(), candidates.end(), [&budget, generation](const auto& candidate) {
        const auto id = candidate.owner->GetID();
        return budget.IsAfterCursor(generation, id.index, id.generation);
    });
    for (size_t count = 0; count < candidates.size(); ++count) {
        if (!budget.CanAttempt(frame, epoch, quality.maxProbeCapturesPerFrame)) {
            break;
        }
        if (next == candidates.end()) {
            next = candidates.begin();
        }
        const auto id = next->owner->GetID();
        budget.MarkAttempt(generation, id.index, id.generation);
        CaptureAndBake(context, *next->owner, *next->probe);
        ++next;
    }
}

ReflectionProbeComponent* SelectPublishedProbe(RenderPassContext& context)
{
    // 更新成功・失敗の両方で、最後の公開結果から選ぶ。同距離なら Scene の登録順を保つ。
    ReflectionProbeComponent* selected = nullptr;
    float nearestDistanceSq = 0.0f;
    for (auto& owner : context.scene.GameObjects()) {
        auto* probe = ActiveDynamicProbe(owner);
        if (!probe || !context.resources.Get(probe->runtimeIrradiance.Get())
            || !context.resources.Get(probe->runtimePrefilter.Get())) {
            continue;
        }
        const auto position = owner.transform.worldPosition;
        if (!IsInsideProbe(*probe, position, context.camera.m_position)) {
            continue;
        }
        const auto distanceSq = (context.camera.m_position - position).LengthSq();
        if (!selected || distanceSq < nearestDistanceSq) {
            selected = probe;
            nearestDistanceSq = distanceSq;
        }
    }
    return selected;
}

} // namespace

ReflectionProbeComponent* ExecuteReflectionProbeCapturePass(RenderPassContext& context)
{
    const auto& owners = context.scene.GetEntities<ReflectionProbeComponent>();
    if (owners.empty()) {
        return nullptr;
    }
    const bool bounded = context.experimentalRayTracingEnabled
        && context.settings.modeRequest.mode == renderer::RenderMode::HYBRID;

    // 無制限時はその場で捕捉し、予算がある場合だけ候補を一時保持する。
    std::vector<CaptureCandidate> candidates;
    for (const EntityID id : owners) {
        auto* owner = context.scene.GetGameObject(id);
        auto* probe = owner ? ActiveDynamicProbe(*owner) : nullptr;
        if (!probe) {
            continue;
        }
        const bool due = probe->refreshRequested || probe->lastCaptureTime < -1.0e20f
            || probe->updateInterval <= 0.0f || Time::time - probe->lastCaptureTime >= probe->updateInterval;
        if (!due) {
            continue;
        }
        if (bounded) {
            candidates.push_back({owner, probe});
        } else {
            CaptureAndBake(context, *owner, *probe);
        }
    }
    CaptureWithinBudget(context, candidates);

    return SelectPublishedProbe(context);
}
}
