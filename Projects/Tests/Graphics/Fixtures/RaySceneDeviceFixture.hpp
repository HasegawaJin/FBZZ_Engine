/// @file    RaySceneDeviceFixture.hpp
/// @brief   RT のテストが、手で組んだビューの入力からシーン単位の持ち主 (RayTracingScene) と準備の値の束 (RaySceneDevice) を得る補助。
/// @author  Hasegawa Jin
/// @date    2026-12-12
#pragma once
#include <Graphics/Features/Pipeline/RenderPipeline.hpp>
#include <Graphics/Features/RayTracing/Scene/RayTracingScene.hpp>
#include <Graphics/Features/RayTracing/RayResourceNames.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include <Graphics/RHI/Commands/GraphBarrier.hpp>
#include <Graphics/RHI/IRenderGraphCommands.hpp>

#include <span>

namespace fbzz::renderer_test {

/// @brief 拡張のフック (RayTracingRenderExtension::PrepareView) と同じ形で、ビューの入力から準備の値の束を作る。
/// @param[in] context 準備するビューの入力。
/// @return context の今の値 (資源の管理器・フレーム番号・実験機能の許可・能力) を写した値の束。context の値を変えたら作り直すこと。
[[nodiscard]] inline renderer::RaySceneDevice RaySceneDeviceFor(const renderer::RenderViewInputs& context)
{
    return renderer::RaySceneDevice{renderer::ViewCore{context}};
}

/// @param[in] context 準備するビューの入力。
/// @return context の資源の管理器が持つシーン単位の持ち主 (拡張のフックが使うものと同じ実体)。
[[nodiscard]] inline renderer::RayTracingScene& RayTracingSceneFor(const renderer::RenderViewInputs& context)
{
    return context.resources.Lifetime().AcquireOwnedSystem<renderer::RayTracingScene>();
}

/// @brief ここまでの加速構造の構築の完了を、後の読み (TLAS の構築・レイの追跡) に待たせる。
/// @note 構築の命令は同期を出さず、本番では描画グラフの計画が置く。グラフを通さずに構築を直接呼ぶテストが、読む前に呼ぶ。
/// @param[in,out] commands 構築を記録した描画器。
/// @param[in,out] resources 描画器の資源の管理器。
/// @see https://microsoft.github.io/DirectX-Specs/d3d/Raytracing.html#synchronizing-acceleration-structure-memory-writesreads DXR: Synchronizing acceleration structure memory writes/reads
inline void SyncAccelerationStructureBuilds(renderer::IRenderGraphCommands& commands, renderer::ResourceManager& resources)
{
    renderer::GraphBarrierCommand sync;
    sync.kind = renderer::GraphBarrierKind::AS_SYNC;
    commands.SubmitGraphBarriers(std::span(&sync, 1), resources);
}

/// @brief 持ち主が予約した BLAS・TLAS の構築を、ビューと同じ構築のパスで今すぐ実行する。
/// @note ビューの描画を通さずに TLAS を直接トレースするテスト用。ビューのグラフは TLAS を取り込むときに同じパスを足す。
/// @param[in,out] context 実行するビューの入力。実行の後で資源の登録簿はこのグラフの中身になる。
/// @param[in,out] scene 構築を予約した持ち主。予約は消える。
/// @param[in] gpu 構築する準備結果。
/// @return グラフを実行できたら true。構築の成否は AS の IsBuilt で確かめること。
inline bool BuildPendingRayScene(renderer::RenderViewInputs& context, renderer::RayTracingScene& scene,
    const renderer::RaySceneGpu& gpu)
{
    renderer::RenderPipeline graph;
    graph.BeginBuild();
    renderer::RenderGraphResourceDesc imported;
    imported.external = true;
    imported.transient = false;
    imported.allowAliasing = false;
    graph.DeclareAccelerationStructure(renderer::resname::RAY_SCENE_TLAS, gpu.topLevel, imported);
    scene.AddPendingBuilds(graph, context.resources, gpu, renderer::resname::RAY_SCENE_TLAS);
    graph.SetOutputs(renderer::resname::RAY_SCENE_TLAS);
    renderer::RenderPassOutputs outputs;
    return graph.Execute(context, outputs);
}

} // namespace fbzz::renderer_test
