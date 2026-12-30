/// @file    SceneReflectionProbeCapturePass.cpp
/// @brief   ReflectionProbe の空のみ／周辺メッシュ込み動的キャプチャと IBL 畳み込み。
/// @author  Hasegawa Jin
/// @date    2026-08-12
/// @note プローブごとに 6 面を毎フレーム描くとゲーム本体の描画より高価になり得るため、更新間隔と
/// @note 明示リクエストで間引く。昼夜変化だけを追う用途には DynamicSky、室内・配置物の反射には
/// @note DynamicScene を使う。
#include "SceneGeometryPasses.hpp"
#include "../../Extraction/ActiveRenderComponents.hpp"
#include <Graphics/Frame/Constants/AtmosphereConstantsCB.hpp>
#include <Graphics/Frame/View/Camera.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <Math/LinearAlgebra/Vector4.hpp>
#include <Graphics/Frame/RenderData/RenderProbeInput.hpp>
#include <Graphics/Features/Geometry/Lighting/RenderProbeCapture.hpp>
#include <Graphics/Frame/Resources/EnvironmentResources.hpp>
#include <Graphics/Features/Geometry/Lighting/SkyResources.hpp>
#include <Graphics/Frame/Passes/PassPartSource.hpp>
#include <Graphics/Features/Pipeline/RenderPipeline.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include <Graphics/Features/Pipeline/View/AuxiliaryViews.hpp>
#include <Graphics/RHI/Geometry/Mesh.hpp>
#include <Graphics/Frame/RenderData/RenderInputs.hpp>
#include <Engine/Scene/Components/Lighting/ReflectionProbeComponent.hpp>
#include <Engine/Scene/Components/Geometry/MaterialComponent.hpp>
#include <Engine/Scene/Components/Geometry/MeshRenderer.hpp>
#include <Engine/Rendering/RenderSystem.hpp>
#include <Graphics/RHI/Resources/Textures/IRenderTarget.hpp>
#include <Engine/Scene/Components/Environment/SkyRenderer.hpp>
#include <Engine/Scene/Scene.hpp>
#include <algorithm>
#include <cmath>
#include <optional>
#include <vector>

namespace fbzz::scene {
namespace {

/// @brief まとめて撮る面撮影の描画先。番号は反射プローブの実体の番号 (EntityID::index)。
constexpr renderer::GraphResourceSeries<renderer::RenderTargetTag> SURFACE_CAPTURE_TARGETS{"SurfaceCapture"};

constexpr uint32_t MIN_PROBE_RESOLUTION = 32;
constexpr uint32_t MAX_PROBE_RESOLUTION = 1024;
constexpr uint32_t SURFACE_RESOLUTION_STEP = 8;
constexpr float SURFACE_NEAR = 0.02f;
constexpr float SURFACE_FAR = 800.0f;

struct SurfaceDimensions {
    uint32_t width; ///< 補助カメラの描画幅 [px]。
    uint32_t height; ///< 補助カメラの描画高さ [px]。
};

std::optional<SurfaceDimensions> GetProjectedSurfaceDimensions(const RenderViewInputs& context,
    const GameObject& owner, float aspect)
{
    const auto* component = context.scene.GetComponent<MeshRenderer>(owner.GetID());
    if (!component || !component->enabled || !component->mesh || context.outputWidth == 0 || context.outputHeight == 0) {
        return std::nullopt;
    }
    if (context.uiOptions && context.uiOptions->targetView != UIRenderTargetView::GameViewport) {
        return std::nullopt;
    }
    if (!std::isfinite(aspect) || aspect <= 0.0f) {
        return std::nullopt;
    }

    // 所有メッシュのローカル AABB をゲームカメラへ投影して必要な出力画素数を見積もる。
    const auto& mesh = *component->mesh;
    const auto toClip = context.camera.GetViewProjection() * owner.transform.GetWorldMatrix();
    float minX = 1.0f, minY = 1.0f;
    float maxX = -1.0f, maxY = -1.0f;
    uint32_t frontCorners = 0;
    for (uint32_t corner = 0; corner < 8; ++corner) {
        const math::Vector3 local = mesh.boundsCenter + math::Vector3{
            (corner & 1u) ? mesh.boundsExtents.x : -mesh.boundsExtents.x,
            (corner & 2u) ? mesh.boundsExtents.y : -mesh.boundsExtents.y,
            (corner & 4u) ? mesh.boundsExtents.z : -mesh.boundsExtents.z};
        const auto clip = toClip * math::Vector4{local.x, local.y, local.z, 1.0f};
        if (!std::isfinite(clip.x) || !std::isfinite(clip.y) || !std::isfinite(clip.z) || !std::isfinite(clip.w)) {
            return std::nullopt;
        }
        if (clip.w <= 0.0f || clip.z < 0.0f) {
            continue;
        }
        ++frontCorners;
        const float x = std::clamp(clip.x / clip.w, -1.0f, 1.0f);
        const float y = std::clamp(clip.y / clip.w, -1.0f, 1.0f);
        minX = (std::min)(minX, x);
        maxX = (std::max)(maxX, x);
        minY = (std::min)(minY, y);
        maxY = (std::max)(maxY, y);
    }
    if (frontCorners == 0) {
        return std::nullopt;
    }
    // 手前クリップをまたぐ場合は端点だけでは投影範囲を証明できないため、描画を省かない。
    if (frontCorners < 8) {
        minX = minY = -1.0f;
        maxX = maxY = 1.0f;
    }
    if (maxX <= minX || maxY <= minY) {
        return std::nullopt;
    }

    // 光学 UV の縦横比を維持し、表示画素を満たす寸法を 8 px 単位に丸める。
    const float screenWidth = (maxX - minX) * 0.5f * static_cast<float>(context.outputWidth);
    const float screenHeight = (maxY - minY) * 0.5f * static_cast<float>(context.outputHeight);
    const float requiredWidth = (std::max)(screenWidth, screenHeight * aspect);
    const float rounded = std::ceil(requiredWidth / SURFACE_RESOLUTION_STEP) * SURFACE_RESOLUTION_STEP;
    const auto width = static_cast<uint32_t>(std::clamp(rounded, static_cast<float>(MIN_PROBE_RESOLUTION),
        static_cast<float>(MAX_PROBE_RESOLUTION)));
    const auto height = static_cast<uint32_t>(std::clamp(std::ceil(static_cast<float>(width) / aspect),
        1.0f, static_cast<float>(MAX_PROBE_RESOLUTION)));
    return SurfaceDimensions{width, height};
}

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
    const bool cubemap = probe->captureMode == ReflectionProbeCaptureMode::DynamicSky
        || probe->captureMode == ReflectionProbeCaptureMode::DynamicScene;
    return cubemap ? probe : nullptr;
}

// 撮影中の他の鏡も除き、ターゲット自身の参照と鏡同士の再帰を防ぐ。
std::vector<uint32_t> CaptureExclusions(Scene& scene, GameObject& owner, bool excludeFamily)
{
    std::vector<uint32_t> excluded;
    for (const auto id : scene.GetEntities<ReflectionProbeComponent>()) {
        const auto* probe = scene.GetComponent<ReflectionProbeComponent>(id);
        if (probe && probe->IsSurfaceCamera()) {
            excluded.push_back(id.index);
        }
    }
    if (excludeFamily && owner.GetParent()) {
        std::vector<GameObject*> pending{owner.GetParent()};
        while (!pending.empty()) {
            auto* member = pending.back();
            pending.pop_back();
            excluded.push_back(member->GetID().index);
            for (int index = 0; index < member->GetChildCount(); ++index) {
                if (auto* child = member->GetChild(index)) {
                    pending.push_back(child);
                }
            }
        }
    }
    std::sort(excluded.begin(), excluded.end());
    excluded.erase(std::unique(excluded.begin(), excluded.end()), excluded.end());
    return excluded;
}

/// @brief 面撮影の間だけ、材質用の b8 を文脈へ載せる。途中で戻っても後続のキューブ撮影へ持ち越さない。
class SurfaceCaptureShadingScope final {
public:
    /// @param[in,out] context 撮影するビューの文脈。破棄時に surfaceCaptureAdvancedCB を空へ戻す。
    /// @param[in] viewShading 主ビューがこのフレームに確定した b8。null なら何も載せない。
    SurfaceCaptureShadingScope(RenderViewInputs& context, const renderer::AdvancedGraphicsCB* viewShading)
        : m_context(context)
    {
        (void)renderer::PrepareSurfaceCaptureShading(renderer::ViewCore{context}, context, viewShading);
    }
    ~SurfaceCaptureShadingScope()
    {
        m_context.surfaceCaptureAdvancedCB = {};
    }
    SurfaceCaptureShadingScope(const SurfaceCaptureShadingScope&) = delete;
    SurfaceCaptureShadingScope& operator=(const SurfaceCaptureShadingScope&) = delete;

private:
    RenderViewInputs& m_context; ///< 撮影するビューの文脈。撮影用の b8 を載せ、破棄時に外す。
};

/// @brief 空の大気パラメーター (SkyRenderer / 環境の空に共通) を撮影用の定数へ写す。
template <typename Sky>
void FillCaptureAtmosphere(renderer::AtmosphereCB& atmosphere, const Sky& sky)
{
    atmosphere.rayleighScattering[0] = sky.rayleighScattering.x;
    atmosphere.rayleighScattering[1] = sky.rayleighScattering.y;
    atmosphere.rayleighScattering[2] = sky.rayleighScattering.z;
    atmosphere.mieScattering = sky.mieScattering;
    atmosphere.planetRadius = sky.planetRadius;
    atmosphere.atmosphereRadius = sky.atmosphereRadius;
    atmosphere.sunIntensity = sky.skyScatterIntensity;
    atmosphere.mieG = sky.mieG;
}

renderer::AtmosphereCB ExtractCaptureAtmosphere(const renderer::RenderInputs& scene)
{
    renderer::AtmosphereCB atmosphere;
    if (const auto& sky = scene.View().environment.sky) {
        FillCaptureAtmosphere(atmosphere, *sky);
    }
    return atmosphere;
}

void MarkSurfaceCaptured(ReflectionProbeComponent& probe, uint64_t frame, float time)
{
    probe.lastSurfaceFrame = frame;
    probe.lastCaptureTime = time;
    probe.refreshRequested = false;
}

bool CaptureAndBake(const RenderViewInputs& ctx, GameObject& owner, ReflectionProbeComponent& probe)
{
    const auto& skyResources = renderer::ReadPart<renderer::SkyResources>(ctx);
    if (!skyResources.HasSkydome() || !skyResources.skyCaptureFrameCB.IsValid()) {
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
    FillCaptureAtmosphere(atmosphere, *sky);
    renderer::RenderReflectionProbeInput input;
    input.position = owner.transform.worldPosition;
    input.sourceIndex = owner.GetID().index;
    input.sourceGeneration = owner.GetID().generation;
    input.captureScene = probe.captureMode == ReflectionProbeCaptureMode::DynamicScene;
    input.resolution = std::clamp(probe.captureResolution, MIN_PROBE_RESOLUTION, MAX_PROBE_RESOLUTION);
    input.atmosphere = atmosphere;
    // 撮影は描画の束と影の設定だけを読む。
    if (!probe.Update(renderer::GeometryDrawParts{renderer::PartReader{ctx}}, renderer::ReadPart<renderer::ShadowSettings>(ctx), input)) {
        return false;
    }
    probe.lastCaptureTime = ctx.time;
    probe.refreshRequested = false;
    return true;
}

void CaptureWithinBudget(const RenderViewInputs& context, std::vector<CaptureCandidate>& candidates)
{
    if (candidates.empty() || !context.environmentResources || !context.renderInputs) {
        return;
    }
    const auto& settings = renderer::ReadPart<renderer::HybridQualitySettings>(context);
    const auto quality = renderer::IsHybridQualityValid(settings) ? settings : renderer::HybridQualitySettings{};
    auto& budget = context.environmentResources->probeCaptureBudget;
    const uint64_t frame = context.resources.Lifetime().FrameStamp();
    const renderer::ResourceEpoch epoch = context.resources.Lifetime().CurrentEpoch();
    budget.BeginFrame(frame, epoch);
    if (!budget.CanAttempt(quality.maxProbeCapturesPerFrame)) {
        return;
    }

    // 前回の次の ID から始め、末尾から先頭へ一度だけ折り返す。
    const uint64_t generation = context.renderInputs->sceneGeneration;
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
        if (!budget.CanAttempt(quality.maxProbeCapturesPerFrame)) {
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

ReflectionProbeComponent* SelectPublishedProbe(const RenderViewInputs& context)
{
    // 更新成功・失敗の両方で、最後の公開結果から選ぶ。同距離なら Scene の登録順を保つ。
    ReflectionProbeComponent* selected = nullptr;
    float nearestDistanceSq = 0.0f;
    for (const auto entry : detail::ActiveRenderComponents<ReflectionProbeComponent>(context.scene)) {
        auto& owner = entry.owner;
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

void PrepareSurfaceCaptureMaterials(const RenderViewInputs& context)
{
    auto& resources = context.resources;
    for (const auto id : context.scene.GetEntities<ReflectionProbeComponent>()) {
        auto* probe = context.scene.GetComponent<ReflectionProbeComponent>(id);
        if (!probe) {
            continue;
        }
        auto* owner = context.scene.GetGameObject(id);
        auto* material = context.scene.GetComponent<MaterialComponent>(id);
        const bool activeSurface = probe->IsSurfaceCamera() && probe->enabled && owner && owner->activeInHierarchy() && material;
        if (!activeSurface) {
            if (probe->surfaceTarget.IsValid()) {
                if (material) {
                    auto& overrides = material->SlotAt(0).runtimeTextureOverrides;
                    const auto current = overrides.find("albedo");
                    if (current != overrides.end() && current->second.texture == resources.RenderTargets().GetColorTexture(probe->surfaceTarget.Get())) {
                        overrides.erase(current);
                    }
                }
                probe->surfaceTarget.Reset();
                probe->lastSurfaceFrame = UINT64_MAX;
            }
            continue;
        }

        // 同じ鏡の色と深度だけを再利用する。画質変更・GPU の再初期化時は対で取り替える。
        auto width = std::clamp(probe->captureResolution, MIN_PROBE_RESOLUTION, MAX_PROBE_RESOLUTION);
        auto height = static_cast<uint32_t>(std::clamp(probe->surfaceHeight, 1, static_cast<int>(MAX_PROBE_RESOLUTION)));
        if (probe->captureMode == ReflectionProbeCaptureMode::BATCHED_SURFACE_CAMERA) {
            const auto projected = GetProjectedSurfaceDimensions(context, *owner, probe->surfaceAspect);
            if (!projected) {
                continue;
            }
            width = projected->width;
            height = projected->height;
            probe->surfaceDemandFrame = resources.Lifetime().FrameStamp();
        }
        const auto* target = resources.Get(probe->surfaceTarget.Get());
        if (!target || target->GetWidth() != width || target->GetHeight() != height) {
            probe->surfaceTarget.Reset(resources.RenderTargets().Create(width, height, 1));
            probe->lastSurfaceFrame = UINT64_MAX;
            probe->refreshRequested = true;
        }
        const auto texture = resources.RenderTargets().GetColorTexture(probe->surfaceTarget.Get());
        if (texture.IsValid()) {
            material->SlotAt(0).runtimeTextureOverrides["albedo"] = {
                texture, resources.Lifetime().CurrentEpoch(), "texAlbedo"};
        }
    }
}

namespace {

/// @brief サーフェスカメラの撮影対象か。有効で、今フレーム未撮影で、バッチ撮影は要求があったときだけ、通常は更新間隔が過ぎたときだけ撮影する。
bool ShouldCaptureSurfaceProbe(const RenderViewInputs& context, const ReflectionProbeComponent& probe,
    const renderer::IRenderTarget* target, uint64_t frame)
{
    // 撮影対象の選別: 有効なサーフェスカメラのうち、今フレームで未撮影のものだけを対象にする。
    // バッチ撮影は要求があったときだけ、通常は更新間隔が過ぎたときだけ撮影する。
    if (!target || probe.lastSurfaceFrame == frame) {
        return false;
    }
    const bool batched = probe.captureMode == ReflectionProbeCaptureMode::BATCHED_SURFACE_CAMERA;
    if (batched && (probe.surfaceDemandFrame != frame
        || (context.uiOptions && context.uiOptions->targetView != UIRenderTargetView::GameViewport))) {
        return false;
    }
    if (!batched && !probe.refreshRequested && probe.updateInterval > 0.0f && context.time >= probe.lastCaptureTime
        && context.time - probe.lastCaptureTime < probe.updateInterval) {
        return false;
    }
    return true;
}

/// @brief 撮影原点・姿勢は親の回頭・ロールも合成したものを使用する。鏡面の反転は光学 UV が担当する。
renderer::Camera MakeSurfaceCaptureCamera(const GameObject& owner, const ReflectionProbeComponent& probe,
    const renderer::IRenderTarget& target)
{
    renderer::Camera camera;
    camera.m_position = owner.transform.worldPosition;
    camera.m_rotation = owner.transform.worldRotation;
    camera.m_aspect = static_cast<float>(target.GetWidth()) / static_cast<float>(target.GetHeight());
    camera.m_fovY = std::clamp(probe.surfaceVerticalFov, 1.0f, 170.0f);
    camera.m_near = SURFACE_NEAR;
    camera.m_far = SURFACE_FAR;
    return camera;
}

/// @brief バッチ撮影: 積んだビューをまとめて 1 つのパイプラインで描き、撮れたプローブを撮影済みにする。
void ExecuteBatchedSurfaceCapture(RenderViewInputs& context, std::vector<renderer::AuxiliaryRenderView>&& auxiliaryViews,
    const std::vector<EntityID>& batchedProbes, const renderer::AtmosphereCB& atmosphere, uint64_t frame)
{
    // 主ビューの材質はこの HDR 面を参照する。主ビューのグラフを実行する前にまとめて記録する。
    renderer::RenderPipeline capture;
    if (!renderer::AddAuxiliaryViewPass(capture, context.resources, "SurfaceCameraBatch",
        std::move(auxiliaryViews), atmosphere, false)) {
        return;
    }
    renderer::RenderViewInputs captureContext = renderer::MakeCaptureInputs(context, context.camera, {.inheritSurfaceCaptureCB = true});
    // 撮影の出力 (統計など) は主ビューへ足さないので、使い捨ての出力へ書く。
    renderer::RenderPassOutputs captureOutputs;
    capture.SetGpuProfilerHooks(context.gpuScopes.begin, context.gpuScopes.end);
    const bool captured = capture.Execute(captureContext, captureOutputs);
    if (!captured) {
        return;
    }
    for (const auto id : batchedProbes) {
        if (auto* probe = context.scene.GetComponent<ReflectionProbeComponent>(id)) {
            MarkSurfaceCaptured(*probe, frame, context.time);
        }
    }
}

} // namespace

void ExecuteSurfaceCapturePass(RenderViewInputs& context, const renderer::AdvancedGraphicsCB* viewShading)
{
    if (!context.renderInputs) {
        return;
    }
    // 材質が主ビューと同じ IBL と天候で照らされるよう、撮影の間だけ撮影用の b8 を載せる。
    const SurfaceCaptureShadingScope shading(context, viewShading);
    const auto atmosphere = ExtractCaptureAtmosphere(*context.renderInputs);
    const auto frame = context.resources.Lifetime().FrameStamp();
    std::vector<renderer::AuxiliaryRenderView> auxiliaryViews;
    std::vector<EntityID> batchedProbes;
    // 今すぐ撮る面撮影は、描画の束と影の設定だけを読む。束は文脈の部品を指すので、上で載せた撮影用の b8 も見える。
    const renderer::GeometryDrawParts parts{renderer::PartReader{context}};
    const auto& shadow = renderer::ReadPart<renderer::ShadowSettings>(context);
    for (const auto id : context.scene.GetEntities<ReflectionProbeComponent>()) {
        auto* probe = context.scene.GetComponent<ReflectionProbeComponent>(id);
        auto* owner = context.scene.GetGameObject(id);
        if (!owner || !probe || !probe->enabled || !owner->activeInHierarchy()
            || !probe->IsSurfaceCamera()) {
            continue;
        }
        const auto* target = context.resources.Get(probe->surfaceTarget.Get());
        if (!ShouldCaptureSurfaceProbe(context, *probe, target, frame)) {
            continue;
        }
        const bool batched = probe->captureMode == ReflectionProbeCaptureMode::BATCHED_SURFACE_CAMERA;
        renderer::Camera camera = MakeSurfaceCaptureCamera(*owner, *probe, *target);
        auto excluded = CaptureExclusions(context.scene, *owner, probe->excludeParentHierarchy);
        // 撮影の実行: バッチ撮影は補助ビューの列へ積んで後でまとめて撮り、通常は今すぐ撮影する。
        if (batched) {
            camera.m_aspect = probe->surfaceAspect;
            auxiliaryViews.push_back({SURFACE_CAPTURE_TARGETS.At(id.index), probe->surfaceTarget.Get(), camera,
                std::move(excluded)});
            batchedProbes.push_back(id);
            continue;
        }
        renderer::RenderReflectionProbeInput input{};
        input.sourceIndex = id.index;
        input.sourceGeneration = id.generation;
        input.resolution = target->GetHeight();
        input.target = probe->surfaceTarget.Get();
        input.atmosphere = atmosphere;
        if (renderer::CaptureSurfaceView(parts, shadow, input, camera, excluded)) {
            MarkSurfaceCaptured(*probe, frame, context.time);
        }
    }
    if (auxiliaryViews.empty()) {
        return;
    }
    ExecuteBatchedSurfaceCapture(context, std::move(auxiliaryViews), batchedProbes, atmosphere, frame);
}

ReflectionProbeComponent* ExecuteReflectionProbeCapturePass(const RenderViewInputs& context)
{
    const auto& owners = context.scene.GetEntities<ReflectionProbeComponent>();
    if (owners.empty()) {
        return nullptr;
    }
    const bool bounded = context.extensionDemands.boundsProbeCapture;

    // 無制限時はその場で捕捉し、予算がある場合だけ候補を一時保持する。
    std::vector<CaptureCandidate> candidates;
    for (const EntityID id : owners) {
        auto* owner = context.scene.GetGameObject(id);
        auto* probe = owner ? ActiveDynamicProbe(*owner) : nullptr;
        if (!probe) {
            continue;
        }
        const bool due = probe->refreshRequested || probe->lastCaptureTime < -1.0e20f
            || probe->updateInterval <= 0.0f || context.time - probe->lastCaptureTime >= probe->updateInterval;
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
