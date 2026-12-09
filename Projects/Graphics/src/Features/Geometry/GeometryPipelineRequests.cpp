/// @file    GeometryPipelineRequests.cpp
/// @brief   Forward / GBuffer のメッシュ描画が引く PSO を、描画の前に要求する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "GeometryPipelineRequests.hpp"

#include "RenderScenePassHelpers.hpp"
#include <Graphics/Features/Pipeline/Geometry/MeshletDrawHelpers.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include <Graphics/RHI/Materials/Material.hpp>

namespace fbzz::renderer {

namespace {

/// @brief 材質の PSO 記述 (MaterialPipeline と同じ規則) を返す。
ResourceHandle<PipelineStateTag> MaterialPsoDesc(const RenderViewInputs& ctx, const RenderMaterial& material)
{
    // PSO (パイプラインステートオブジェクト: シェーダー・ブレンド・カリングなど描画方法一式を GPU 用に固めたもの) を、材質の設定から引く。
    // 実際の描画 (MaterialPipeline) と同じ規則で引くので、事前に要求した PSO がそのまま描画で使われる。
    return GetOrCreateMaterialPSO(ctx.resources, material.capabilities.blend, material.doubleSided, material.depthBias,
                                  material.depthBiasSlope, ctx.settings.IsWireframe() ? renderer::MaterialFillMode::WIREFRAME : renderer::MaterialFillMode::SOLID);
}

/// @brief 材質の PSO 記述 (MaterialPipeline と同じ規則) を引いて要求を足す。
void AddMaterialRequest(PipelineRequestSink& sink, const RenderViewInputs& ctx, const RenderMaterial& material,
                        ResourceHandle<ShaderTag> shader, ResourceHandle<RenderTargetTag> target)
{
    // 材質 1 つぶんの PSO 要求を作り、要求の受け皿 (sink) へ足す。
    // 要求は受け皿が重複を 1 つにまとめて順序を保ち、描画スレッドへ送られる。パスは描画機 (renderer) を直接触らない。
    PipelineRequest request;
    request.shader = shader;
    request.pipelineState = MaterialPsoDesc(ctx, material);
    request.target = target;
    sink.Add(request);
}

} // namespace

void RequestDrawPipeline(PipelineRequestSink& sink, ResourceHandle<ShaderTag> shader,
                         ResourceHandle<PipelineStateTag> pipelineState, ResourceHandle<RenderTargetTag> target)
{
    // シェーダー・PSO・描画先を指定して、PSO の要求を 1 件足す。材質に依らない描画 (影や補助パスなど) 向けの汎用の入口。
    PipelineRequest request;
    request.shader = shader;
    request.pipelineState = pipelineState;
    request.target = target;
    sink.Add(request);
}

void RequestDrawPipelineWithLayout(PipelineRequestSink& sink, ResourceHandle<ShaderTag> shader,
                                   ResourceHandle<PipelineStateTag> pipelineState, const PipelineTargetLayout& layout)
{
    // RequestDrawPipeline と同じだが、描画先を個別のハンドルではなく、ターゲットの並び (レイアウト) で指定する。
    PipelineRequest request;
    request.shader = shader;
    request.pipelineState = pipelineState;
    request.layout = layout;
    sink.Add(request);
}

void RequestForwardRoutePipelines(PipelineRequestSink& sink, const RenderViewInputs& ctx, GeometryRoute route,
                                  bool waterfalls)
{
    // Forward 描画 (材質ごとにライティングまで 1 回で描く方式) の指定の経路 (route) について、使う PSO を前もって要求する。
    // 滝 (waterfall) の描画物だけを別に扱う場合は waterfalls を真にする。
    // このフレームの描画データが無ければ要求するものが無い。
    if (!ctx.renderInputs) {
        return;
    }
    const auto& input = *ctx.renderInputs;
    // Forward の描き先は HDR バッファ (明るさを 1 を超えて保持できる浮動小数点のバッファ)。名前で登録された資源から引く。
    const auto target = ctx.resourceRegistry.Target(resname::HDR);
    const auto objects = input.Objects();
    // 描画物 1 つぶんについて、その材質ごとの PSO を要求する関数。
    const auto addObject = [&](const RenderObject& object) {
        // 滝かどうかが今回の対象と違う物、色の描画に出ない物、現在の描画ビューに属さない物は飛ばす。
        if ((object.waterfallFarIndexStart != 0) != waterfalls || !object.colorEligible || !MatchesView(ctx, object)) {
            return;
        }
        // 描画物は複数のメッシュ項目 (item) を持つ。項目ごとに、色用のジオメトリがあり、材質が有効で、指定の経路になるものだけ要求する。
        for (uint32_t i = object.firstItem; i < object.firstItem + object.itemCount; ++i) {
            const auto& item = input.items[i];
            if (!HasColorGeometry(item) || !item.material.valid || !item.material.shader.IsValid()
                || ResolveGeometryRoute(item.material.capabilities, ctx.isDeferred) != route) {
                continue;
            }
            AddMaterialRequest(sink, ctx, item.material, item.material.shader, target);
        }
    };
    // 滝以外は全描画物を順に調べ、滝は滝として登録された描画物の添字だけを調べる。
    if (!waterfalls) {
        for (const auto& object : objects) {
            addObject(object);
        }
        return;
    }
    for (const auto index : input.View().waterfallObjects) {
        if (index < objects.size()) {
            addObject(objects[index]);
        }
    }
}

void RequestForwardOpaquePipelines(PipelineRequestSink& sink, const RenderViewInputs& ctx)
{
    // Forward 描画のうち不透明な物 (透過合成しない材質) の PSO を要求する。透明な物は並べ替えが要るため、ここでは対象外。
    if (!ctx.renderInputs) {
        return;
    }
    const auto& input = *ctx.renderInputs;
    const auto target = ctx.resourceRegistry.Target(resname::HDR);
    for (const auto& object : input.Objects()) {
        if (!object.colorEligible || !MatchesView(ctx, object)) {
            continue;
        }
        // スキンド (骨で変形する) でないのに色用のジオメトリが無い物は、描画されないので飛ばす。
        if (!object.skinned && !HasColorGeometry(input.items[object.firstItem])) {
            continue;
        }
        for (uint32_t i = object.firstItem; i < object.firstItem + object.itemCount; ++i) {
            const auto& item = input.items[i];
            if (!HasColorGeometry(item) || !item.material.valid || !item.material.shader.IsValid()) {
                continue;
            }
            // 透明の経路になる材質は、不透明の要求から外す。
            if (ResolveGeometryRoute(item.material.capabilities, false) == GeometryRoute::ForwardTransparent) {
                continue;
            }
            AddMaterialRequest(sink, ctx, item.material, item.material.shader, target);
        }
    }
}

void RequestGBufferPipelines(PipelineRequestSink& sink, const RenderViewInputs& ctx)
{
    // Deferred 描画 (先に材質情報を GBuffer という複数枚のテクスチャへ書き、後でまとめてライティングする方式) の GBuffer 書き込み用 PSO を要求する。
    if (!ctx.renderInputs) {
        return;
    }
    const auto& input = *ctx.renderInputs;
    const auto& handles = ctx.handles;
    // 描き先は GBuffer。メッシュシェーダー (頂点の代わりにメッシュレットという小さな塊単位で処理する新しい描画経路) を使うかは、設定と GPU の対応で決まる。
    const auto target = ctx.resourceRegistry.Target(resname::GBUFFER);
    const bool meshlets = ctx.settings.geometryDrawMode == GeometryDrawMode::MESH_SHADER && ctx.info.SupportsMeshShaders();
    for (const auto& object : input.Objects()) {
        if (!object.colorEligible || !MatchesView(ctx, object)) {
            continue;
        }
        for (uint32_t i = object.firstItem; i < object.firstItem + object.itemCount; ++i) {
            const auto& item = input.items[i];
            // 見えない項目、インデックスバッファの無い項目、GBuffer 経路にならない材質は飛ばす。
            if (!item.visible || !item.Geometry().indexBuffer.IsValid()
                || ResolveGeometryRoute(item.material.capabilities, true) != GeometryRoute::GBuffer) {
                continue;
            }
            // スキニング済みの頂点を使う描画は通常の GBuffer シェーダー、頂点シェーダーで変形する描画は専用シェーダーを引く。
            AddMaterialRequest(sink, ctx, item.material, handles.gbufferShader, target);
            if (object.skinned) {
                AddMaterialRequest(sink, ctx, item.material, handles.gbufferSkinnedShader, target);
            }
            // メッシュシェーダー経路は TryPrepareMeshletDraw が元の描画命令の PSO 記述を引き継ぐ。
            // メッシュシェーダーで描く候補なら、その PSO も要求する。
            if (meshlets && IsMeshletDrawCandidate(item, object.skinned, MeshletDrawPass::GBUFFER)) {
                RequestMeshletPipeline(sink, ctx.resources, MeshletDrawPass::GBUFFER, MaterialPsoDesc(ctx, item.material), target);
            }
        }
    }
}

} // namespace fbzz::renderer
