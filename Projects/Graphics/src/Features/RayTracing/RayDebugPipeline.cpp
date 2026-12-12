/// @file    RayDebugPipeline.cpp
/// @brief   レイの交差診断表示 (距離・法線・インスタンス ID) のビューの準備と、診断のパスのグラフへの登録。
/// @author  Hasegawa Jin
/// @date    2026-12-12
#include <Graphics/Features/RayTracing/RayDebugPipeline.hpp>
#include <Graphics/Features/RayTracing/RayTracingExtensionState.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>
#include <Graphics/Features/RayTracing/Passes/RayDebugPass.hpp>
#include <Graphics/Frame/RenderData/RenderInputs.hpp>
#include <Graphics/Features/RayTracing/RayResourceNames.hpp>
#include "RayGraphDeclarations.hpp"

namespace fbzz::renderer {

bool IsRayDebugView(ViewMode mode)
{
    return mode == ViewMode::RayHitDistance || mode == ViewMode::RayGeometricNormal
        || mode == ViewMode::RayInstanceId;
}

bool PrepareRayDebugView(const ViewCore& core, const RenderPlanSettings& plan, const RaySceneDevice& device,
    RenderViewResources& view, CommonRenderResources& shared)
{
    // ビューの準備の段で、交差診断の表示に要る出力・定数・シェーダーと、レイの対象集合の加速構造を揃える。
    auto& rayView = RayTracingView(view);
    auto& rayShared = RayTracingShared(shared);
    auto& state = rayView.debug;
    auto& resources = core.Resources();
    const auto& layout = core.Layout();
    const auto& frame = core.PassInputs();
    state.gpu = {};
    state.scene = {};
    if (!frame.experimentalFeaturesEnabled) {
        return false;
    }
    // 診断を表示しないフレームでも、しばらく使われていない BLAS・TLAS をここで退役させる。
    rayShared.geometry.Trim(device.resources, device.frameStamp);
    if (!IsRayDebugView(plan.viewMode) || !core.Info().GetCapabilities().inlineRayQuery
        || !frame.renderInputs || !layout.width || !layout.height) {
        return false;
    }
    RayDebugConstants cameraConstants{};
    if (!MakeRayDebugCameraConstants(core.GetCamera(), cameraConstants)) {
        return false;
    }
    if (!resources.Get(rayShared.debugShader)) {
        rayShared.debugShader = resources.Shaders().Load("Assets/Shaders/RayTracing/RayDebug.cs.hlsl");
    }
    if (!resources.Get(rayShared.debugShader) || !resources.Get(shared.copyColorShader)
        || !resources.Get(shared.postprocPSO)) {
        return false;
    }
    // 解像度が変わったら、診断の出力テクスチャを作り直す。
    if (!resources.Get(state.output) || state.width != layout.width || state.height != layout.height) {
        resources.Release(state.output);
        state.output = resources.RenderTargets().CreateComputeTexture(layout.width, layout.height);
        state.width = layout.width;
        state.height = layout.height;
    }
    if (!resources.Get(state.constants)) {
        state.constants = resources.Buffers().CreateConstant(sizeof(RayDebugConstants));
    }
    if (!resources.Get(state.output) || !resources.Get(state.constants)
        || resources.Get(state.output)->GetBindlessIndex() == INVALID_BINDLESS_INDEX
        || resources.Get(state.output)->GetBindlessUavIndex() == INVALID_BINDLESS_INDEX) {
        return false;
    }
    // 描画を許すレイヤーの物を集め、シーン単位の加速構造を準備する。
    state.scene = BuildRayScene(*frame.renderInputs, {core.CullingMask()});
    state.gpu = rayShared.geometry.Prepare(state.scene, device);
    return state.gpu.ready;
}

void BuildRayDebugPipeline(RenderPipeline& pipeline, RenderViewResources& view,
    CommonRenderResources& shared, ResourceManager& resources, std::string_view outputName)
{
    auto& rayView = RayTracingView(view);
    auto& rayShared = RayTracingShared(shared);
    auto& state = rayView.debug;
    using Kind = RenderGraphResourceKind;
    RenderGraphResourceDesc texture;
    texture.kind = Kind::Texture;
    texture.width = state.width;
    texture.height = state.height;
    texture.external = false;
    texture.transient = false;
    texture.allowAliasing = false;
    pipeline.DeclareTexture(resname::RAY_DEBUG_RESULT, state.output, texture);
    if (state.gpu.instanceCount) {
        DeclareRaySceneBuffers(pipeline, resources, state.gpu, {resname::RAY_SCENE_TLAS, resname::RAY_HIT_RECORDS, {},
            resname::RAY_READ_BUFFER_PREFIX});
    }
    pipeline.AddPass<RayDebugPass>(state.gpu, state.constants, rayShared.debugShader, !state.scene.diagnostics.empty());
    pipeline.AddPass<RayDebugCopyPass>(std::string(outputName), shared.copyColorShader, shared.postprocPSO);
}
} // namespace fbzz::renderer

