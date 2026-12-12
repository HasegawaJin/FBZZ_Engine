/// @file    RayTracingExtensionState.cpp
/// @brief   RayTracing 拡張がビュー資源・共有資源へ預ける状態の取り出しと解放。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Graphics/Features/RayTracing/RayTracingExtensionState.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <cassert>

namespace fbzz::renderer {

void RayTracingViewState::BeginFrame()
{
    // 前フレームの CPU シーンと GPU 公開結果は、今フレームの準備が作り直すまで使えない。
    reflection.gpu = {};
    reflection.scene = {};
    reflectionCovered = false;
    path.gpu = {};
    path.scene = {};
    path.dispatchSucceeded = false;
    pathCovered = false;
    pathPrepared = false;
}

void RayTracingViewState::Release(ResourceManager& resources)
{
    resources.Release(debug.output);
    resources.Release(debug.constants);
    debug = {};

    resources.Release(reflection.output);
    resources.Release(reflection.halfRaw);
    resources.Release(reflection.constants);
    resources.Release(reflection.emitters);
    resources.Release(reflection.deltaLights);
    resources.Release(reflection.shapes);
    resources.Release(reflection.environmentTable);
    for (const auto surface : reflection.reconstruction.surfaces) {
        resources.Release(surface);
    }
    for (const auto history : reflection.reconstruction.histories) {
        resources.Release(history);
    }
    resources.Release(reflection.reconstruction.output);
    resources.Release(reflection.reconstruction.constants);
    reflection = {};

    resources.Release(path.output);
    resources.Release(path.firstSurface);
    resources.Release(path.firstMaterial);
    resources.Release(path.firstGeometry);
    resources.Release(path.historyBuffer);
    resources.Release(path.idsBuffer);
    resources.Release(path.constants);
    resources.Release(path.emitters);
    resources.Release(path.deltaLights);
    resources.Release(path.shapes);
    resources.Release(path.environmentTable);
    resources.Release(path.game.transport);
    resources.Release(path.game.surface);
    for (const auto history : path.game.reconstructionHistory) {
        resources.Release(history);
    }
    resources.Release(path.game.motionInstances);
    resources.Release(path.game.traceConstants);
    resources.Release(path.game.reconstructionConstants);
    path = {};

    reflectionCovered = false;
    pathCovered = false;
    pathPrepared = false;
}

void RayTracingSharedState::Release(ResourceManager& resources)
{
    // 実験機能の許可を外したときは、シーン単位の持ち主の AS と表も返す (持ち主そのものは Manager が持ち続ける)。
    if (auto* scene = resources.Lifetime().TryGetOwnedSystem<RayTracingScene>()) {
        scene->ReleaseResources(resources);
    }
    resources.Release(debugShader);
    resources.Release(reflectionShader);
    resources.Release(reflectionReconstructionShader);
    resources.Release(pathShader);
    resources.Release(pathResolveShader);
    resources.Release(gameReconstructionShader);
    resources.Release(pathResolvePSO);
    debugShader = {};
    reflectionShader = {};
    reflectionReconstructionShader = {};
    pathShader = {};
    pathResolveShader = {};
    gameReconstructionShader = {};
    pathResolvePSO = {};
}

void RegisterRayTracingView(RenderViewResources& view)
{
    view.extensionState.Register<RayTracingViewState>(RAY_TRACING_EXTENSION_ID);
}

void RegisterRayTracingShared(CommonRenderResources& shared)
{
    shared.extensionState.Register<RayTracingSharedState>(RAY_TRACING_EXTENSION_ID);
}

RayTracingViewState& RayTracingView(RenderViewResources& view)
{
    auto* state = view.extensionState.Find<RayTracingViewState>(RAY_TRACING_EXTENSION_ID);
    assert(state && "RayTracingView: RegisterRayTracingView で登録していないビュー");
    return *state;
}

const RayTracingViewState* FindRayTracingView(const RenderViewResources& view)
{
    return view.extensionState.Find<RayTracingViewState>(RAY_TRACING_EXTENSION_ID);
}

RayTracingSharedState& RayTracingShared(CommonRenderResources& shared)
{
    auto* state = shared.extensionState.Find<RayTracingSharedState>(RAY_TRACING_EXTENSION_ID);
    assert(state && "RayTracingShared: RegisterRayTracingShared で登録していない共有資源");
    return *state;
}

const RayTracingSharedState* FindRayTracingShared(const CommonRenderResources& shared)
{
    return shared.extensionState.Find<RayTracingSharedState>(RAY_TRACING_EXTENSION_ID);
}

} // namespace fbzz::renderer
