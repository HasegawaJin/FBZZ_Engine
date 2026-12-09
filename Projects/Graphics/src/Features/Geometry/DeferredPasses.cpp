/// @file    DeferredPasses.cpp
/// @brief   抽出済み RenderInputs の GBuffer・照明・Forward 合成。
/// @author  Hasegawa Jin
/// @date    2026-06-18
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>
#include <Graphics/Features/Geometry/Lighting/ShadowResources.hpp>
#include <Graphics/Features/Geometry/DeferredResources.hpp>
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include "RenderScenePassHelpers.hpp"
#include "Lighting/StencilShadowVolume.hpp"
#include "GeometryPipelineRequests.hpp"
#include <Graphics/Frame/Passes/Blackboard/OcclusionBlackboardKeys.hpp>
#include <Graphics/Frame/Passes/Blackboard/RayTracingBlackboardKeys.hpp>
#include <Graphics/Frame/Passes/Blackboard/ScreenSpaceBlackboardKeys.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Frame/Culling/GpuHiZ.hpp>
#include <Graphics/Features/Geometry/Animation/ComputedSkinningOutput.hpp>
#include <Graphics/Features/Geometry/Surfaces/FiberRenderPass.hpp>
#include <Graphics/Features/Pipeline/Geometry/MeshletDrawHelpers.hpp>
#include <Graphics/Frame/Visibility/InstanceBatch.hpp>
#include <Graphics/Features/Geometry/Instancing/InstanceRenderPasses.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include <Graphics/Frame/View/RenderPassNames.hpp>
#include <Graphics/Frame/Constants/CameraConstantsCB.hpp>
#include <Graphics/Features/Geometry/CameraClear.hpp>
#include <Graphics/Features/Geometry/CullStatsRollback.hpp>
#include <Graphics/Features/Geometry/DeferredDepthCopyPass.hpp>
#include <Graphics/Features/Geometry/DeferredForwardOpaquePass.hpp>
#include <Graphics/Features/Geometry/DeferredLightingPass.hpp>
#include <Graphics/Features/Geometry/ForwardTransparentPass.hpp>
#include <Graphics/Features/Geometry/GBufferPass.hpp>
#include <Graphics/Features/Geometry/Lighting/ShadowConstants.hpp>
#include <Graphics/Features/Geometry/ScreenSpaceOcclusionReads.hpp>
#include <Core/Logger/Logger.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <vector>
#include <optional>
#include <tuple>

namespace fbzz::renderer {
namespace {
/// @brief 描画待ちのメッシュ 1 項目の記録。描画順を決めるための並べ替えに使う。
struct MeshEntry {
    const renderer::RenderObject* object;  ///< 描画するオブジェクト。
    const renderer::RenderMeshItem* item;  ///< 描画するメッシュ項目。
    float distanceSquared;  ///< カメラからの距離の 2 乗。描画順の整列に使う。
    std::array<uint8_t, 96> params{};  ///< G-Buffer 用に詰めた材質パラメーター (96 バイト)。
};

/// @param[in] rayReflectionRecorded レイ反射の結果で直接ライトマップの寄与を置き換えるかどうか。
void ApplyDirectLightmaps(RenderPassContext& context, const DrawCall& lighting, bool rayReflectionRecorded)
{
    // 直接ライトマップ (静的な物体に、あらかじめ焼いておいた直接光の明るさ) を、Deferred のライティングの後で HDR バッファへ足し込む。
    // ライティングパスの最後に呼ばれ、対象のメッシュを GBuffer と同じ位置で描き直して明るさの差分だけを加算する。
    // ライトマップが無い、旧方式のライティング、CPU 描画ではない、またはレイ反射が結果を置き換える場合は何もしない。
    if (!context.renderInputs || context.renderInputs->View().directLightmaps.empty()
        || context.Lighting().clusterLightMode == ClusterLightMode::Legacy
        || context.settings.geometryDrawMode != GeometryDrawMode::CPU || rayReflectionRecorded) {
        return;
    }
    const auto& snapshot = *context.renderInputs;
    // 必要なシェーダー・定数バッファ・PSO がそろっていなければ何もしない。
    const auto& deferred = context.resources.Lifetime().AcquireOwnedSystem<DeferredResources>();
    const auto& common = context.resources.Lifetime().AcquireOwnedSystem<CommonRenderResources>();
    if (!deferred.directLightmapShader.IsValid() || !deferred.directLightmapTileConstants.IsValid()
        || !common.causticsPSO.IsValid()) {
        return;
    }

    // 描画コールの共通部分を用意する。頂点バッファからは頂点数を使わず、メッシュのインデックスで描く。
    // GBuffer と同じ姿勢で受光メッシュを描き、拡散直接光の差分だけを HDR に加算する。
    DrawCall draw = lighting;
    draw.shader = deferred.directLightmapShader;
    draw.vertexCount = 0;
    draw.constantBuffers[cb::OBJECT] = context.handles.objectCB;
    draw.constantBuffers[cb::MATERIAL] = deferred.directLightmapTileConstants.Get();
    const auto objects = snapshot.Objects();
    std::array<math::Vector4, DIRECT_LIGHTMAP_MAX_TILES> tiles{};
    // ライトマップを持つオブジェクトごとに、描く対象として有効か (可視・GBuffer 経路・深度バイアス無し) を確かめる。
    for (const auto& lightmap : snapshot.View().directLightmaps) {
        const auto& object = objects[lightmap.objectIndex];
        const auto& item = snapshot.items[object.firstItem];
        if (!object.colorEligible || !item.visible || !MatchesView(context, object)
            || !IsRenderObjectVisible(context, object) || !item.Geometry().indexBuffer.IsValid()
            || ResolveGeometryRoute(item.material.capabilities, true) != GeometryRoute::GBuffer
            || item.material.depthBias != 0 || item.material.depthBiasSlope != 0.0f) {
            continue;
        }
        // 両面描画の材質かどうかで PSO を切り替える。
        draw.pipelineState = item.material.doubleSided ? deferred.directLightmapTwoSided.Get() : common.causticsPSO;
        if (!draw.pipelineState.IsValid()) {
            continue;
        }
        // ライトマップはタイル (小さな区画) に分かれている。このオブジェクトのタイル情報を定数バッファへ書き込む。
        const auto tileCount = (std::min)(lightmap.lights.size(), tiles.size());
        std::copy_n(lightmap.lights.begin(), tileCount, tiles.begin());
        context.resources.Update(draw.constantBuffers[cb::MATERIAL], tiles.data(), sizeof(tiles));
        // オブジェクトの定数に、タイルの列数・行数・解像度・個数を載せてシェーダーへ渡す。
        auto transform = ObjectConstants(object);
        transform.objectParams = {static_cast<float>(lightmap.columns), static_cast<float>(lightmap.rows),
            static_cast<float>(lightmap.resolution), static_cast<float>(tileCount)};
        context.resources.Update(draw.constantBuffers[cb::OBJECT], &transform, sizeof(transform));
        draw.vertexBuffer = item.Geometry().vertexBuffer;
        draw.indexBuffer = item.Geometry().indexBuffer;
        draw.indexCount = item.Geometry().indexCount;
        // ライトマップ用の 2 番目の UV と、ライトマップのアトラス (複数をまとめた 1 枚のテクスチャ) を結び付けて描く。
        draw.vsBuffers[0] = lightmap.uv2;
        draw.textures[srv::ALBEDO] = lightmap.atlas;
        SubmitCounted(context, draw);
    }
}

}

/// @name GBuffer パス
void ExecuteGBufferPass(RenderPassContext& ctx)
{
    // GBuffer パス。Deferred 描画で、不透明なメッシュの色・法線・粗さなどを、画面と同じ大きさの複数のテクスチャ (GBuffer) へ書き込む。
    // 後のライティングパスが GBuffer を読み、画素ごとに光を計算する。フレームの描画の前半で 1 回実行される。
    auto& resources = ctx.resources;
    auto& h = ctx.handles;
    const auto sceneOwner = ctx.renderInputs;
    const auto& input = sceneOwner ? *sceneOwner : SceneInput(ctx);
    // GPU の遮蔽判定を使うビューでは、判定結果の描画引数と、遮蔽物を描いた項目の表を取り出しておく。使わないビューでは空の表を使う。
    const auto arguments = ctx.isDeferred && ctx.gpuOcclusionEnabled
        ? ctx.Res().StructuredBuffer(OCCLUSION_DRAW_ARGUMENTS) : ResourceHandle<StructuredBufferTag>{};
    // GPU 遮蔽の作業領域は、遮蔽を使うビューだけが引く。項目ごとのループの外で 1 度だけ参照を取る。
    const std::vector<uint32_t> noArguments;
    const std::vector<bool> noItems;
    const auto& occlusionArguments = ctx.gpuOcclusionEnabled
        ? ctx.Res().Blackboard(bbkey::OCCLUSION_MESH_ARGUMENTS) : noArguments;
    const auto& occluderItems = ctx.gpuOcclusionEnabled ? ctx.Res().Blackboard(bbkey::OCCLUDER_ITEMS) : noItems;
    const bool occluderDepthReady = ctx.gpuOcclusionEnabled && ctx.Res().Blackboard(bbkey::OCCLUDER_DEPTH_READY);
    // 描き込み先を GBuffer に切り替え、全チャンネルを 0 で消去する。前フレームの内容が残らないようにするため。
    ctx.commands.SetRenderTarget(ctx.Res().Target(resname::GBUFFER), resources);
    ctx.commands.Clear({ 0.0f, 0.0f, 0.0f, 0.0f });
    // カメラの定数 (ビュー・射影行列、TAA ジッター) を作る。メッシュシェーダー経路では、クラスターの LOD 判定に使うビュー情報も用意する。
    const auto frame = MakeCameraFrameCB(ctx.camera, ctx.taaJitterNdcX, ctx.taaJitterNdcY);
    MeshletClusterView clusterView{};
    GpuHiZ clusterHierarchy;
    if (ctx.settings.geometryDrawMode == GeometryDrawMode::MESH_SHADER) {
        clusterView = {ctx.camera.GetGpuProjectionMatrix() * frame.view, ctx.width, ctx.height};
        if (ctx.isDeferred) {
            clusterHierarchy = ReadViewGpuHiZ(ctx);
        }
    }
    // フレーム・ライト・影の定数を GPU へ書き込む。後の描画コールは、これらを定数バッファとして読む。
    resources.Update(h.frameCB, &frame, sizeof(frame));
    resources.Update(h.lightCB, &ctx.Lighting().lightData, sizeof(renderer::LightConstantsCB));
    UpdateShadowConstants(ctx);
    UpdatePunctualShadowConstants(ctx);
    // GBuffer シェーダーが無ければ描けない。材質定数用の 96 バイトの定数バッファも無ければ作る。
    if (!h.gbufferShader.IsValid()) {
        return;
    }
    auto& materialCB = h.gbufferMaterialCB;
    if (!resources.Get(materialCB)) {
        materialCB = resources.Buffers().CreateConstant(96);
    }
    if (!resources.Get(materialCB)) {
        return;
    }
    // 材質の値が同じ項目は、同じ定数バッファ (b2 のスロット) を共有して使う。前のグループの描画を確定してから中身を書き換えないと、描画前に値が変わってしまう。
    // 整列済みの値グループは b2 を共有する。ビュー所有の代替バッファを更新する前に前グループの描画を確定し、キューの更新が入力バイト列を所有する。
    // ネイティブ Submit は後続の順序付き更新より先に CB の内容を転送領域へ写す。材質スロットのバッファは変更しない。
    /// @see Docs/design/runtime-workset-optimization.md GBuffer材質の同値共有。
    std::array<uint8_t, 96> boundParameters{};
    renderer::ResourceHandle<renderer::ConstantBufferTag> parameterBuffer;
    // 通常のメッシュと、スキンド (骨で変形する) メッシュを別々の組として処理する。
    for (bool skinned : { false, true }) {
        // 描くメッシュ項目を集める。見えない物 (カリングで外れる物)、GBuffer の経路ではない材質は除く。
        std::vector<MeshEntry> queue;
        for (const auto& object : input.Objects()) {
            if (object.skinned != skinned || !object.colorEligible || !MatchesView(ctx, object)) {
                continue;
            }
            if (!skinned) {
                const auto& item = input.items[object.firstItem];
                if (!HasColorGeometry(item) || renderer::ResolveGeometryRoute(item.material.capabilities, true)
                    != renderer::GeometryRoute::GBuffer) {
                    continue;
                }
                ++ctx.statsTotalObjects;
            }
            // GPU インスタンシング (同じメッシュを 1 回の描画命令でまとめて描く方式) が視錐台カリングを GPU で行える条件。満たすなら、CPU の可視判定を一部省く。
            const bool gpuFrustum = !arguments.IsValid() && !skinned && object.boundsRadius > 0 && object.lodDither == 0
                && (ctx.settings.geometryDrawMode == GeometryDrawMode::GPU_INDIRECT
                    || ctx.settings.geometryDrawMode == GeometryDrawMode::GPU_INSTANCE_INDIRECT) && ctx.settings.gpuInstancing
                && ctx.info.SupportsIndirectDraw() && resources.Get(h.gbufferInstancedShader);
            if (!IsRenderObjectVisible(ctx, object, gpuFrustum)) {
                continue;
            }
            for (uint32_t i = object.firstItem; i < object.firstItem + object.itemCount; ++i) {
                const auto& item = input.items[i];
                if (!item.visible || !item.Geometry().indexBuffer.IsValid() ||
                    renderer::ResolveGeometryRoute(item.material.capabilities, true) != renderer::GeometryRoute::GBuffer) {
                    continue;
                }
                if (skinned && (!item.material.valid || (!item.Geometry().preparedSkinning && !item.Geometry().deformedVertexBuffer.IsValid() &&
                    (!item.Geometry().skinningVertexBuffer.IsValid() || !h.gbufferSkinnedShader.IsValid())))) {
                    continue;
                }
                queue.push_back({ &object, &item, (object.sortPosition - ctx.camera.m_position).LengthSq(),
                    MakeMarkedGBufferParams(item.material) });
            }
        }
        // 不透明は手前から奥へ並べる (距離の近い順)。手前を先に描くと、奥の画素が深度テストで省かれ、無駄な塗りつぶしが減る。
        if (!skinned) {
            std::sort(queue.begin(), queue.end(), [](const MeshEntry& a, const MeshEntry& b) {
                return a.distanceSquared < b.distanceSquared;
            });
        }
        // 続いて、材質のパラメーターが同じ物が連続するように並べ直す。同じ値が続けば、定数バッファの更新と描画のまとめ (バッチ) が減らせる。
        // 不透明材質は正規化した最終値で整列するため、値が同じ個体別バッファは同じ材質グループにまとまる。DrawCall は各バインドを検証する。
        std::stable_sort(queue.begin(), queue.end(), [](const MeshEntry& a, const MeshEntry& b) {
            if (a.params != b.params) {
                return a.params < b.params;
            }
            return a.item->Geometry().vertexBuffer.id < b.item->Geometry().vertexBuffer.id;
        });
        // インスタンシングのバッチ処理器を用意する。同じ設定の描画を溜めて、まとめて 1 回で描く。
        const auto gpuFrustum = math::Frustum::FromViewProjection(frame.viewProjection);
        InstanceBatcher batcher(ctx, h.gbufferShader,
            ctx.settings.gpuInstancing ? h.gbufferInstancedShader : renderer::ResourceHandle<renderer::ShaderTag>{}, false, &gpuFrustum);
        // 並べた順に描く。オブジェクトの定数を書き込み、描画コールを組み立て、必要なら屈折の色を結び付け、遮蔽判定の引数を結び付けてから提出する。
        // 並べたメッシュ項目ごとに、描画コールを組み立てて提出する。
        for (const auto& entry : queue) {
            const auto& item = *entry.item;
            const auto& material = item.material;
            renderer::DrawCall dc;
            // 頂点バッファを決める。スキンドで変形済みの頂点があればそれを使う。骨のパレットを GPU の頂点シェーダーで適用する場合は、元の頂点を使う。
            dc.vertexBuffer = skinned ? (item.Geometry().deformedVertexBuffer.IsValid()
                ? item.Geometry().deformedVertexBuffer : item.Geometry().skinningVertexBuffer) : item.Geometry().vertexBuffer;
            if (skinned && !BindPreparedSkinningOutput(item, dc)) {
                continue;
            }
            dc.indexBuffer = item.Geometry().indexBuffer;
            dc.indexCount = item.Geometry().indexCount;
            dc.vertexCount = item.Geometry().vertexCount;
            const bool vertexSkinning = skinned && !item.Geometry().preparedSkinning && !item.Geometry().deformedVertexBuffer.IsValid();
            dc.shader = vertexSkinning ? h.gbufferSkinnedShader : h.gbufferShader;
            if (skinned && item.Geometry().deformedVertexBuffer.IsValid()) {
                dc.deformationSource = item.Geometry().skinningVertexBuffer;
            }
            // PSO とカメラの定数を設定する。材質の定数は、前の項目と値が同じなら同じバッファを使い続け、違うときだけ溜まったバッチを出して中身を更新する。
            dc.pipelineState = MaterialPipeline(ctx, material);
            dc.constantBuffers[cb::CAMERA] = h.frameCB;
            if (material.valid) {
                const auto& params = entry.params;
                if (!parameterBuffer.IsValid() || params != boundParameters) {
                    batcher.Flush();
                    parameterBuffer = material.directGBufferParams && params == material.gbufferParams
                        && resources.Get(material.paramsBuffer) ? material.paramsBuffer
                        : renderer::ResourceHandle<renderer::ConstantBufferTag>{};
                    if (!parameterBuffer.IsValid()) {
                        resources.Update(materialCB, params.data(), params.size());
                        parameterBuffer = materialCB;
                    }
                    boundParameters = params;
                }
                dc.constantBuffers[cb::MATERIAL] = parameterBuffer;
            }
            // 頂点シェーダーでスキニングするなら、骨のパレットを渡す。葉が風で揺れる物には、風の定数も渡す。
            if (vertexSkinning) {
                dc.constantBuffers[cb::SKINNING] = entry.object->skinningPalette;
                BindGpuBonePalette(dc, *entry.object);
            }
            if (entry.object->leafWindBoundsPadding > 0.0f) {
                dc.constantBuffers[cb::POSTPROC] = MeshletWindFrame(ctx);
            }
            dc.constantBuffers[cb::ADVANCED_GRAPHICS] = h.advancedGraphicsCB;
            // 材質のテクスチャ (色・法線など) をスロットへ結び付ける。
            for (size_t i = 0; i < material.textures.size(); ++i) {
                dc.textures[i] = material.textures[i];
            }

            // GPU の遮蔽判定の結果がある項目は、間接描画 (GPU が決めた引数で描く) で 1 つずつ描く。
            const size_t itemIndex = &item - input.items.data();
            if (arguments.IsValid() && itemIndex < occlusionArguments.size()
                && occlusionArguments[itemIndex] != UINT32_MAX) {
                batcher.Flush();
                const auto constants = ObjectConstants(*entry.object);
                resources.Update(h.objectCB, &constants, sizeof(constants));
                dc.constantBuffers[cb::OBJECT] = h.objectCB;
                (void)BindMeshOcclusionArguments(ctx, input, itemIndex, arguments, dc);
                SubmitCounted(ctx, dc);
                batcher.InvalidateObjectConstants();
                continue;
            }
            // メッシュシェーダー経路なら、メッシュレット (メッシュを小さな塊に分けた物) として描けるかを試す。描けるならその描画を提出して次の項目へ。
            // メッシュ選択が失敗してもインスタンスが Hi-Z を使う場合、初期描画項目はインデックス付きの面を保持する。
            const bool seeded = occluderDepthReady && ctx.renderInputs.get() == &input
                && itemIndex < occluderItems.size() && occluderItems[itemIndex];
            if (!seeded && ctx.settings.geometryDrawMode == GeometryDrawMode::MESH_SHADER) {
                renderer::DrawCall meshCall = dc;
                const bool clusterEligible = CanUseGBufferClusterLod(*entry.object, item);
                auto objectClusterView = clusterView;
                if (skinned) {
                    objectClusterView.skinDisplacement = entry.object->skinClusterDisplacement;
                }
                if (TryPrepareMeshletDraw(resources, ctx.info, ctx.resourceOps, frame.viewProjection,
                    entry.object->world, MeshletDrawPass::GBUFFER, item, skinned, meshCall,
                    ctx.frustumCullingEnabled, false, clusterEligible ? &objectClusterView : nullptr, &clusterHierarchy)) {
                    batcher.Flush();
                    const renderer::PerObjectCB objectCB = ObjectConstants(*entry.object);
                    resources.Update(h.objectCB, &objectCB, sizeof(objectCB));
                    meshCall.constantBuffers[cb::OBJECT] = h.objectCB;
                    SubmitMeshletDraw(ctx, meshCall, MeshletDrawPass::GBUFFER);
                    batcher.InvalidateObjectConstants();
                    continue;
                }
            }
            // どの経路にもならなかった項目は、バッチ処理器へ追加する。同じ設定のものがまとめて描かれる。
            const auto bounds = RenderBounds(ctx, *entry.object);
            batcher.Add(dc, ObjectConstants(*entry.object), {bounds.center.x, bounds.center.y, bounds.center.z,
                bounds.radius > 0 ? bounds.radius : -1.0f});
        }
        batcher.Flush();
    }
    // 最後に、インスタンシングで描くメッシュの GBuffer 描画を実行する。Hi-Z (遮蔽判定用の深度の階層) があればそれを使って隠れた物を省く。
    const auto hierarchy = ctx.isDeferred ? ReadViewGpuHiZ(ctx) : GpuHiZ{};
    if (hierarchy.depths.IsValid()) {
        ExecuteInstanceGBuffer(ctx, hierarchy);
    }
    else {
        ExecuteInstanceGBuffer(ctx);
    }
}

void ExecuteDeferredDepthCopyPass(RenderPassContext& ctx)
{
    // GBuffer が持つ深度を、HDR バッファの深度へ複写する。Deferred の途中で、Forward 描画の物が GBuffer の物と正しく前後関係を判定できるようにするため。
    auto& renderer  = ctx.commands;
    auto& resources = ctx.resources;
    auto& h         = ctx.handles;

    // hdrRT をクリア (カラー・深度を最遠 = Reversed-Z の 0 にリセット) してから GBuffer 深度を転写する。
    // この深度は Sky (DEPTH_SKY) と DeferredForwardOpaque (DEPTH_ON) が参照する。
    // HDR バッファの色と深度を初期化してから、全画面の三角形 (頂点 3 つで画面全体を覆う描き方) で深度を書き写す。
    renderer.SetRenderTarget(ctx.Res().Target(resname::HDR), resources);
    ClearForCamera(renderer, ctx.camera);

    if (!h.depthCopyShader.IsValid() || !ctx.Res().Target(resname::GBUFFER).IsValid()) {
        return;
    }

    renderer::DrawCall dc;
    dc.shader        = h.depthCopyShader;
    dc.pipelineState = h.defaultPSO;
    dc.vertexCount   = 3;
    dc.textures[srv::DEPTH]   = resources.RenderTargets().GetDepthTexture(ctx.Res().Target(resname::GBUFFER));
    // ライティングの描画を提出する。続いて、ステンシルシャドウ (形から作る影) があれば、その影を重ね、最後に直接ライトマップを加算する。
    renderer.Submit(dc, resources);
}

/// @name Deferred ライティング (フルスクリーン PBR)
void ExecuteDeferredLightingPass(RenderPassContext& ctx, bool reflectionSource)
{
    // Deferred のライティングパス。GBuffer の情報から画素ごとに光の計算 (PBR: 物理に基づく反射) を行い、結果を HDR バッファへ書く。
    // フルスクリーン描画 (画面全体を覆う 1 枚の三角形) を使い、影・IBL (空の光を環境として使う照明)・AO・反射・ライトプローブなどを 1 回で合成する。
    auto& renderer  = ctx.commands;
    auto& resources = ctx.resources;
    auto& h         = ctx.handles;
    const auto& rs  = ctx.settings;

    // Sky 色・深度を保持したまま上書きするため SetRenderTarget のみ (Clear しない)。
    renderer.SetRenderTarget(ctx.Res().Target(resname::HDR), resources);
    // AO 入力の選択: GTAO が有効ならそれを、無ければ SSAO を DeferredLighting の AO として供給する。DeferredLighting は AO テクスチャ (TEX_SSAO=t9) を ssaoIntensity>0 のとき乗算する 1 経路設計のため、GTAO もこの共通経路に流し込む。
    // GTAO.cs は出力に gtaoIntensity を織り込み済みのため、二重適用を避けて ssaoIntensity=1.0 で「そのまま乗算」する。SSAO は raw 出力なので intensity をここで適用する。
    // アンビエントオクルージョン (AO: 隅など光が回り込みにくい場所を暗くする効果) の入力を選ぶ。GTAO が有効ならそれを使い、無ければ SSAO を使う。水中では使わない。
    const bool underwater = ctx.Environment().underwater.enabled;
    const bool gtaoActive = rs.IsGtaoActive() && ctx.Res().Texture(resname::GTAO_RESULT).IsValid();
    renderer::ResourceHandle<renderer::TextureTag> aoTex{};
    float aoIntensity = 0.0f;
    if (gtaoActive && !underwater) {
        aoTex       = ctx.Res().Texture(resname::GTAO_RESULT);
        aoIntensity = 1.0f;
    } else if (ctx.ssaoEnabled && !underwater) {
        aoTex       = ctx.Res().Texture(resname::SSAO);
        aoIntensity = rs.postProcess.ambientOcclusion.intensity;
    }

    // 反射の使い方 (レイトレーシング・画面空間・従来) を、シェーダーへの定数で伝える。結果は、このパスより前に記録されたかどうかで決まる。
    PostProcCB lightingPostData{};
    lightingPostData.ssaoIntensity = aoIntensity;
    // 最終の照明はレイ反射の記録結果を読む。反射ソースの照明はレイ反射より前に走るので、計画の値を見る。
    const bool rayReflectionDispatched = !reflectionSource && ctx.rayReflectionPlanned
        && ctx.Res().Blackboard(bbkey::RAY_REFLECTION_DISPATCHED);
    const bool rayReflectionRecorded = reflectionSource ? ctx.rayReflectionPlanned : rayReflectionDispatched;
    const bool rayReflectionActive = rayReflectionDispatched && resources.Get(ctx.handles.rayReflectionResult);
    lightingPostData.rayReflectionEnabled = rayReflectionActive ? 1.0f : 0.0f;
    const bool reflectionResolveActive = ctx.externalReflectionResolvePlanned && !reflectionSource;
    const auto ssrResult = ctx.IsScreenFirstReflectionPlanned() && !reflectionSource && ctx.Res().Blackboard(bbkey::SSR_DISPATCH_RECORDED)
        ? ctx.Res().Texture(resname::SSR_RESULT) : ResourceHandle<TextureTag>{};
    const bool reflectionSsrActive = ssrResult == h.ssrResult && resources.Get(ssrResult);
    lightingPostData.reflectionResolveEnabled = static_cast<float>(reflectionSource
        ? ReflectionResolveStage::SOURCE : (reflectionResolveActive
            ? ReflectionResolveStage::FINAL : ReflectionResolveStage::LEGACY));
    lightingPostData.reflectionSsrEnabled = reflectionSsrActive ? 1.0f : 0.0f;
    resources.Update(h.postprocCB, &lightingPostData, sizeof(PostProcCB));

    // ライティングのシェーダーか GBuffer が無ければ描けない。
    if (!h.deferredLightingShader.IsValid() || !ctx.Res().Target(resname::GBUFFER).IsValid()) {
        return;
    }

    renderer::DrawCall dc;
    // 描画コールを組み立てる。頂点数 3 は、全画面を覆う 1 枚の大きな三角形を描くため。
    dc.shader             = h.deferredLightingShader;
    dc.pipelineState      = h.postprocPSO;
    dc.vertexCount        = 3;
    dc.constantBuffers[cb::CAMERA] = h.frameCB;
    dc.constantBuffers[cb::LIGHT] = h.lightCB;
    dc.constantBuffers[cb::SHADOW] = h.shadowCB;
    dc.constantBuffers[cb::POSTPROC] = h.postprocCB;
    // b8: iblIntensity など IBL パラメータを含む AdvancedGraphicsCB
    // iblIntensity == 0.0 のとき HLSL は IBL テクスチャをサンプルせず fallback ambient を使う
    dc.constantBuffers[cb::ADVANCED_GRAPHICS] = h.advancedGraphicsCB;
    // 水中の媒質 (水の濁りや色) の情報があれば、その表とアトラスを渡す。無ければ空にして、前の描画の値を引かないようにする。
    const auto mediumAtlas = IsWaterMediumActive(ctx) && h.waterMediumAtlasRT
        && h.waterMediumAtlasRT->IsValid()
        ? resources.RenderTargets().GetColorTexture(*h.waterMediumAtlasRT, 0)
        : renderer::ResourceHandle<renderer::TextureTag>{};
    if (IsWaterMediumActive(ctx) && h.waterMediumTable.IsValid() && mediumAtlas.IsValid()) {
        dc.auxiliaryPsBuffers[AuxiliaryPixelBufferIndex(srv::WATER_MEDIUM_TABLE)] = h.waterMediumTable;
        dc.textures[srv::WATER_MEDIUM_ATLAS] = mediumAtlas;
    } else {
        dc.auxiliaryPsBuffers[AuxiliaryPixelBufferIndex(srv::WATER_MEDIUM_TABLE)] = {};
        dc.textures[srv::WATER_MEDIUM_ATLAS] = {};
    }
    // b9 + t29/t30: クラスタライティング。Legacy モードのときは束縛しない。b9 が未束縛だと clusterLightMode が 0 (= Legacy) として読まれ、シェーダーは b3 の固定長配列へフォールバックするため従来と完全に同じ経路になる。
    // クラスターライティング (画面を小さな区画に分けて、区画ごとに当たる光のリストを持つ方式) の資源を結び付ける。旧方式のときは結び付けない。
    if (ctx.Lighting().clusterLightMode != ClusterLightMode::Legacy) {
        dc.constantBuffers[cb::CLUSTER] = h.clusterCB;
        dc.psBuffers[PixelBufferIndex(srv::PUNCTUAL_LIGHTS)]       = h.punctualLightBuffer;
        // クラスタリストは Clustered モードでしか読まれない (Linear は全数走査)。
        if (UsesClusterLightIndices(ctx.Lighting().clusterLightMode)) {
            dc.psBuffers[PixelBufferIndex(srv::CLUSTER_INDICES)]   = h.clusterIndexBuffer;
        }
    }
    // b12 + t28 + t31: Spot / Point のシャドウと Cookie。
    // 供給経路 (Legacy / Clustered) によらず束縛する。
    // 点光源・スポットライトの影と、ライトクッキーのテクスチャを結び付ける。
    if (h.punctualShadowCB.IsValid()) {
        dc.constantBuffers[cb::PUNCTUAL_SHADOW] = h.punctualShadowCB;
        dc.textures[srv::PUNCTUAL_SHADOW]        = resources.RenderTargets().GetDepthTexture(ctx.Res().Target(resname::PUNCTUAL_SHADOW_MAP));
        dc.textures[srv::LIGHT_COOKIE]        = resources.RenderTargets().GetColorTexture(ctx.Res().Target(resname::LIGHT_COOKIE_ATLAS), 0);
    }
    // GBuffer の各チャンネル・深度・影・AO・接触影・IBL・ライトプローブ (空間の光を記録した点) のテクスチャを、シェーダーのスロットへ結び付ける。
    dc.textures[srv::GBUFFER0]        = resources.RenderTargets().GetColorTexture(ctx.Res().Target(resname::GBUFFER), 0);
    dc.textures[srv::GBUFFER1]        = resources.RenderTargets().GetColorTexture(ctx.Res().Target(resname::GBUFFER), 1);
    // Deferred の t3 は材質の emissive texture ではなく、GBuffer に保持した線形 HDR emission。
    dc.textures[srv::EMISSIVE]        = resources.RenderTargets().GetColorTexture(ctx.Res().Target(resname::GBUFFER), 2);
    dc.textures[srv::DEPTH]        = resources.RenderTargets().GetDepthTexture(ctx.Res().Target(resname::GBUFFER));
    dc.textures[srv::SHADOW]        = resources.RenderTargets().GetDepthTexture(ctx.Res().Target(resname::SHADOW_MAP));
    // TEX_SSAO スロット: GTAO(優先) or SSAO の AO テクスチャ
    dc.textures[srv::SSAO]        = aoTex;
    // TEX_CONTACT_SHADOW: 有効時のみ接触影マスクを供給。無効時は未バインド (シェーダーが
    // contactShadowStrength>0 のガードでサンプルを回避する)。
    dc.textures[srv::CONTACT_SHADOW]       = (rs.contactShadow.enabled && ctx.Res().Texture(resname::CONTACT_SHADOW_RESULT).IsValid())
        ? ctx.Res().Texture(resname::CONTACT_SHADOW_RESULT)
        : renderer::ResourceHandle<renderer::TextureTag>{};
    dc.textures[srv::IBL_IRRADIANCE]       = h.iblIrradiance;
    dc.textures[srv::IBL_PREFILTER]       = h.iblPrefilter;
    dc.textures[srv::IBL_BRDF_LUT]       = h.iblBrdfLut;
    // t20 はこのパスと Composite のレイ反射用。無効時は b5 の gate で読まない。
    if (rayReflectionActive) {
        dc.textures[srv::RAY_REFLECTION] = ctx.handles.rayReflectionResult;
    }
    if (reflectionSsrActive) {
        dc.textures[srv::SCREEN_REFLECTION] = ssrResult;
    }
    // TEX_LIGHT_PROBE_SH / _OUTER: 無効ハンドルなら未束縛 (b8 の probeVolumes[i].intensity が 0 で引かない)
    dc.textures[srv::LIGHT_PROBE_SH]       = h.lightProbeSH[0];
    dc.textures[srv::LIGHT_PROBE_SH_OUTER]       = h.lightProbeSH[1];
    dc.indirectReadTextures = { h.lightProbeVisibility[0], h.lightProbeVisibility[1] };
    renderer.Submit(dc, resources);
    if (ctx.Lighting().stencilLight.w > 0.0f && DrawStencilShadowVolumes(ctx)) {
        lightingPostData.stencilShadowStrength = ctx.Lighting().stencilLight.w;
        resources.Update(h.postprocCB, &lightingPostData, sizeof(lightingPostData));
        dc.pipelineState = ctx.resources.Lifetime().AcquireOwnedSystem<ShadowResources>().stencilShadePso;
        renderer.Submit(dc, resources);
    }
    ApplyDirectLightmaps(ctx, dc, rayReflectionRecorded);
    if (reflectionSsrActive) {
        ctx.Res().Blackboard(bbkey::SSR_CONTRIBUTION_SUBMITTED) = true;
    }
}

/// @name Deferred 内の Forward 描画
namespace {
/// @brief 透明な屈折面を描く直前の HDR を、ビュー内で読み出せる別のターゲットへ退避する。
/// @param[in,out] ctx 現在のビューと描画コマンドの状態。
/// @return 退避した色。ターゲットまたはコピー用シェーダーが使えない場合は無効。
ResourceHandle<TextureTag> CaptureForwardRefractionSource(RenderPassContext& ctx)
{
    // 透明な物が屈折 (背後の景色を歪めて見せる効果) で背後の色を読めるように、今の HDR の内容を別のテクスチャへ複写して返す。
    // 複写先が作れない・シェーダーが無いときは、空のハンドルを返す。
    if (!ctx.handles.particleSceneColorRT) {
        return {};
    }

    // パーティクルが後段で使用するビュー単位の退避先を再利用する。
    const auto hdrTarget = ctx.Res().Target(resname::HDR);
    const auto source = ctx.resources.RenderTargets().GetColorTexture(hdrTarget, 0);
    if (!source.IsValid()) {
        return {};
    }
    const auto shader = ctx.resources.Lifetime().AcquireOwnedSystem<CommonRenderResources>().copyColorShader;
    if (!shader.IsValid() || !ctx.handles.postprocPSO.IsValid()) {
        return {};
    }
    auto& target = *ctx.handles.particleSceneColorRT;
    (void)target.Ensure(ctx.resources, ctx.width, ctx.height, 1);
    if (!target.IsValid()) {
        return {};
    }

    // 全画面の三角形で色を写すだけの描画コールを組み立てて実行し、描き込み先を HDR へ戻す。読み取りと書き込みを同じテクスチャにしないため、複写が必要になる。
    DrawCall copy;
    copy.shader = shader;
    copy.pipelineState = ctx.handles.postprocPSO;
    constexpr uint32_t FULLSCREEN_TRIANGLE_VERTICES = 3u;
    copy.vertexCount = FULLSCREEN_TRIANGLE_VERTICES;
    copy.textures[srv::POST_COLOR] = source;
    ctx.commands.SetRenderTarget(target, ctx.resources);
    ctx.commands.Submit(copy, ctx.resources);
    ctx.commands.SetRenderTarget(hdrTarget, ctx.resources);
    return ctx.resources.RenderTargets().GetColorTexture(target, 0);
}

/// @brief 一つのビューの透明描画で、屈折元の退避を一度だけ行う。
class ForwardRefractionSource {
public:
    /// @brief 屈折を要求した透明シェーダーに退避色を渡す。
    /// @param[in,out] ctx 現在のビューと描画コマンドの状態。
    /// @param[in,out] draw 対応材質なら POST_COLOR と利用可能なシーン深度を更新するドロー。
    void Bind(RenderPassContext& ctx, DrawCall& draw)
    {
        // 屈折を使うシェーダー (surfaceRefractionPixels という変数を持つもの) の描画コールに、複写した色と GBuffer の深度を渡す。
        const auto* shader = ctx.resources.Get(draw.shader);
        if (!shader) {
            return;
        }
        const auto* refraction = shader->GetDescriptor().FindVar("surfaceRefractionPixels");
        if (!refraction || refraction->varType != ShaderVarType::Float || refraction->ValueCount() != 1u) {
            return;
        }

        // 屈折面が複数あっても同じ色を使い、ほかの屈折面の結果を読み戻さない。
        if (!m_captureAttempted) {
            m_captureAttempted = true;
            m_color = CaptureForwardRefractionSource(ctx);
            if (ctx.gbufferDepthReady) {
                m_depth = ctx.resources.RenderTargets().GetDepthTexture(ctx.Res().Target(resname::GBUFFER));
            }
        }
        draw.textures[srv::POST_COLOR] = m_color;
        draw.textures[srv::DEPTH] = m_depth;
    }

private:
    ResourceHandle<TextureTag> m_color; ///< 遅延で退避したビューの HDR 色。寿命はビューが管理する。
    ResourceHandle<TextureTag> m_depth; ///< このビューの GBuffer 深度。輪郭をまたぐ屈折を判定する。
    bool m_captureAttempted = false; ///< 退避失敗時もこのパスの残りの面では取り直さない。
};

void SubmitForwardRoute(RenderPassContext& ctx, renderer::GeometryRoute route, bool waterfalls = false)
{
    // Forward 描画の指定の経路 (不透明か透明か) のメッシュを集め、並べ替えて提出する。
    // Deferred で描けない材質 (透明・特殊なシェーダー) は、GBuffer ではなくこの経路で、ライティングを材質のシェーダーが直接行う。
    const auto sceneOwner = ctx.renderInputs;
    const auto& input = sceneOwner ? *sceneOwner : SceneInput(ctx);
    // GPU の遮蔽判定の結果は、不透明の経路でだけ使う。
    const auto arguments = route == GeometryRoute::ForwardOpaque && ctx.gpuOcclusionEnabled
        ? ctx.Res().StructuredBuffer(OCCLUSION_DRAW_ARGUMENTS) : ResourceHandle<StructuredBufferTag>{};
    std::vector<MeshEntry> queue;
    // 描画物 1 つぶんを、可視判定を通ったら queue へ追加する関数。滝かどうか、色の描画対象か、現在のビューか、経路が合うかを確かめる。
    const auto append = [&](const RenderObject& object) {
        if ((object.waterfallFarIndexStart != 0) != waterfalls || !object.colorEligible || !MatchesView(ctx, object)) {
            return;
        }
        if (route == renderer::GeometryRoute::ForwardOpaque && object.skinned) {
            ++ctx.statsTotalObjects;
        }
        const auto first = input.items.begin() + object.firstItem;
        const auto last = first + object.itemCount;
        if (std::none_of(first, last, [&](const auto& item) {
            return HasColorGeometry(item) && renderer::ResolveGeometryRoute(item.material.capabilities, ctx.isDeferred) == route;
        })) {
            return;
        }
        if (ctx.isDeferred && !object.skinned) {
            ++ctx.statsTotalObjects;
        }
        // Forward の前段で既に数えた統計を二重に数えないよう、必要な場合は統計を巻き戻して可視判定する。
        const bool visible = [&] {
            if (route == renderer::GeometryRoute::ForwardTransparent && (!ctx.isDeferred || object.skinned)) {
                CullStatsRollback rollback(ctx);
                return IsRenderObjectVisible(ctx, object);
            }
            return IsRenderObjectVisible(ctx, object);
        }();
        if (!visible) {
            return;
        }
        for (auto it = first; it != last; ++it) {
            const auto& item = *it;
            if (!HasColorGeometry(item) || !item.material.valid || !item.material.shader.IsValid()
                || renderer::ResolveGeometryRoute(item.material.capabilities, ctx.isDeferred) != route) {
                continue;
            }
            queue.push_back({&object, &item, (object.sortPosition - ctx.camera.m_position).LengthSq()});
        }
    };
    const auto objects = input.Objects();
    if (waterfalls) {
        for (const auto index : input.View().waterfallObjects) {
            if (index < objects.size()) {
                append(objects[index]);
            }
        }
    } else {
        for (const auto& object : objects) {
            append(object);
        }
    }
    // 描画順を決める。まず材質の描画キュー (renderQueue) の番号の小さい順。同じキューでは、透明は奥から手前 (後ろの物を先に描かないと、合成結果が正しくならない)、不透明は手前から奥へ並べる。距離も同じなら、決まった順になるように識別子で並べる。
    std::sort(queue.begin(), queue.end(), [route](const MeshEntry& a, const MeshEntry& b) {
        if (a.item->material.renderQueue != b.item->material.renderQueue) {
            return a.item->material.renderQueue < b.item->material.renderQueue;
        }
        if (a.distanceSquared != b.distanceSquared) {
            return route == renderer::GeometryRoute::ForwardTransparent
                ? a.distanceSquared > b.distanceSquared : a.distanceSquared < b.distanceSquared;
        }
        return std::tie(a.object->sourceIndex, a.object->sourceGeneration, a.item->Geometry().materialSlot, a.item->Geometry().sourceSubmesh)
            < std::tie(b.object->sourceIndex, b.object->sourceGeneration, b.item->Geometry().materialSlot, b.item->Geometry().sourceSubmesh);
    });
    std::optional<DrawCall> bindings;
    ForwardRefractionSource refractionSource;
    const float projectionY = waterfalls ? std::abs(ctx.camera.GetProjectionMatrix().m[1][1]) : 0.0f;
    const auto viewForward = waterfalls ? ctx.camera.GetForward() : math::Vector3{};
    for (const auto& entry : queue) {
        if (!bindings) {
            bindings = ForwardPassBindings(ctx);
        }
        const auto constants = ObjectConstants(*entry.object);
        ctx.resources.Update(ctx.handles.objectCB, &constants, sizeof(constants));
        auto draw = ForwardDrawWithBindings(ctx, *entry.object, *entry.item, *bindings);
        if (route == GeometryRoute::ForwardTransparent && !waterfalls) {
            refractionSource.Bind(ctx, draw);
        }
        (void)BindMeshOcclusionArguments(ctx, input, entry.item - input.items.data(), arguments, draw);
        const auto farStart = entry.object->waterfallFarIndexStart;
        // 滝は、遠くから見る用の粗い形と、近くで見る用の細かい形が、インデックスバッファの途中で分かれている。画面上の直径が約 170 ピクセルより小さければ遠景用だけ、大きければ近景用だけを描く。
        if (waterfalls && farStart < draw.indexCount) {
            const float frontDepth = math::Vector3::Dot(entry.object->boundsCenter - ctx.camera.m_position, viewForward)
                - entry.object->boundsRadius;
            const float divisor = IsOrthographicProjection(ctx.camera.m_projection) ? 1.0f
                : (std::max)(frontDepth, ctx.camera.m_near);
            const float diameterPx = entry.object->boundsRadius * projectionY * static_cast<float>(ctx.height) / divisor;
            if (diameterPx < 170.0f) {
                draw.startIndex = farStart;
                draw.indexCount -= farStart;
            } else {
                draw.indexCount = farStart;
            }
        }
        SubmitCounted(ctx, draw);
    }
}
}

void ExecuteDeferredForwardOpaquePass(RenderPassContext& ctx)
{
    // Deferred の流れの中で、GBuffer では描けない不透明物を HDR へ Forward 描画する。ライティング後に実行され、インスタンシングの物もここで描く。
    ctx.commands.SetRenderTarget(ctx.Res().Target(resname::HDR), ctx.resources);
    SubmitForwardRoute(ctx, renderer::GeometryRoute::ForwardOpaque);
    ExecuteInstanceForward(ctx);
}

namespace {
void ExecuteForwardTransparency(RenderPassContext& ctx, bool waterfalls)
{
    // 透明な物を HDR へ描く。毎回、カメラ・ライト・影の定数を最新にしてから提出する。滝を描くときは、滝があるときだけ実行する。
    if (waterfalls && SceneInput(ctx).View().waterfallObjects.empty()) {
        return;
    }
    ctx.commands.SetRenderTarget(ctx.Res().Target(resname::HDR), ctx.resources);
    const auto frame = MakeCameraFrameCB(ctx.camera, ctx.taaJitterNdcX, ctx.taaJitterNdcY);
    ctx.resources.Update(ctx.handles.frameCB, &frame, sizeof(frame));
    ctx.resources.Update(ctx.handles.lightCB, &ctx.Lighting().lightData, sizeof(renderer::LightConstantsCB));
    UpdateShadowConstants(ctx);
    UpdatePunctualShadowConstants(ctx);
    SubmitForwardRoute(ctx, renderer::GeometryRoute::ForwardTransparent, waterfalls);
}
}

void ExecuteForwardTransparentPass(RenderPassContext& ctx)
{
    // 透明な物の Forward 描画パスの入口。滝以外を描く。
    ExecuteForwardTransparency(ctx, false);
}

void ExecuteDeferredForwardTransparentPass(RenderPassContext& ctx)
{
    // Deferred 描画での透明パスの入口。Forward と同じ処理を呼ぶ。
    ExecuteForwardTransparentPass(ctx);
}

std::string_view GBufferPass::Name() const
{
    // パスの名前を返す。Forward の深度・法線のプリパスと、Deferred の GBuffer パスで、同じクラスを使い分けている。
    return m_mode == GBufferPassMode::DepthNormalPrepass ? "DepthNormalPrepass" : passname::DEFERRED_GBUFFER;
}

void GBufferPass::Setup(PassBuilder& builder, const RenderPassContext& ctx) const
{
    // このパスが読む資源と書く資源を、フレームの描画の組み立て (レンダーグラフ) へ宣言する。宣言に基づいて、パスの実行順や資源の状態遷移 (バリア) が決まる。
    // Forward のプリパスだけが影と Cookie を読む。Deferred 本経路は
    // ライティングをしないので、法線・深度・roughness を書くだけ。
    if (m_mode == GBufferPassMode::DepthNormalPrepass) {
        builder.Read(resname::SHADOW_MAP).Read(resname::PUNCTUAL_SHADOW_MAP).Read(resname::LIGHT_COOKIE_ATLAS);
        if (ctx.gpuOcclusionEnabled) {
            // 間接引数は使わないが、遮蔽深度に描いた項目の列を GBuffer 描画の選別が読む。
            bbkey::DeclareOcclusionWorkspaceUse(builder);
        }
    }
    else if (ctx.gpuOcclusionEnabled) {
        builder.Read(OCCLUSION_HIZ, PassBuilder::Purpose::SHADER_READ).Read(OCCLUSION_DRAW_ARGUMENTS);
        bbkey::DeclareOcclusionWorkspaceUse(builder);
    }
    // どちらの場合も GBuffer へ書き込む。
    builder.Write(resname::GBUFFER);
}

void GBufferPass::RequestPipelines(PipelineRequestSink& sink, const RenderPassContext& ctx) const
{
    // このパスが使う PSO を、描画の前に要求する。通常メッシュ・インスタンシング・繊維 (Fiber) の GBuffer 描画の分を要求する。
    RequestGBufferPipelines(sink, ctx);
    RequestInstanceGBufferPipelines(sink, ctx);
    RequestFiberGBufferPipelines(sink, ctx);
}

void GBufferPass::Execute(PassResources&, RenderPassContext& ctx)
{
    // パスの実行。通常メッシュを描いたあと、繊維 (Fiber) の描画も行う。
    // Forward の前段は ForwardOpaque と同じ物体を同じカメラで判定し直すので、カリング統計を数えない (数えると倍になる)。
    std::optional<CullStatsRollback> rollback;
    if (m_mode == GBufferPassMode::DepthNormalPrepass) {
        rollback.emplace(ctx);
    }
    ExecuteGBufferPass(ctx);
    ExecuteFiberGBufferPass(ctx);
}

void DeferredDepthCopyPass::Setup(PassBuilder& builder, const RenderPassContext&) const
{
    // GBuffer を読み、HDR へ書くことを宣言する。
    builder.Read(resname::GBUFFER).Write(resname::HDR);
}

void DeferredDepthCopyPass::RequestPipelines(PipelineRequestSink& sink, const RenderPassContext& ctx) const
{
    // 深度複写の全画面描画に使う PSO を要求する。
    RequestDrawPipeline(sink, ctx.handles.depthCopyShader, ctx.handles.defaultPSO, ctx.resourceRegistry.Target(resname::HDR));
}

void DeferredDepthCopyPass::Execute(PassResources&, RenderPassContext& ctx)
{
    // 深度の複写を実行する。
    ExecuteDeferredDepthCopyPass(ctx);
}

void DeferredForwardOpaquePass::Setup(PassBuilder& builder, const RenderPassContext& ctx) const
{
    // 影・ライトクッキーを読み、HDR を読み書きすることを宣言する。GPU 遮蔽や水の媒質を使うときは、その資源の読み取りも宣言する。
    builder.Read(resname::SHADOW_MAP).Read(resname::PUNCTUAL_SHADOW_MAP).Read(resname::LIGHT_COOKIE_ATLAS)
           .ReadWrite(resname::HDR);
    if (ctx.gpuOcclusionEnabled) {
        builder.Read(OCCLUSION_DRAW_ARGUMENTS);
        bbkey::DeclareOcclusionWorkspaceUse(builder);
    }
    if (ctx.waterMediumPlanned) {
        builder.Read(resname::WATER_MEDIUM_ATLAS).ReadBlackboardIfWritten(bbkey::WATER_MEDIUM_INVALIDATED);
    }
}

void DeferredForwardOpaquePass::RequestPipelines(PipelineRequestSink& sink, const RenderPassContext& ctx) const
{
    // 不透明の Forward 描画とインスタンシング描画の PSO を要求する。
    RequestForwardRoutePipelines(sink, ctx, GeometryRoute::ForwardOpaque, false);
    RequestInstanceForwardPipelines(sink, ctx);
}

void DeferredForwardOpaquePass::Execute(PassResources&, RenderPassContext& ctx)
{
    // 不透明の Forward 描画を実行する。
    ExecuteDeferredForwardOpaquePass(ctx);
}

void ForwardTransparentPass::Setup(PassBuilder& builder, const RenderPassContext& ctx) const
{
    // 影・ライトクッキーを読み、HDR を読み書きすることを宣言する。GBuffer の深度が使えるときは、屈折や画面空間の遮蔽の読み取りも宣言する。
    builder.Read(resname::SHADOW_MAP).Read(resname::PUNCTUAL_SHADOW_MAP).Read(resname::LIGHT_COOKIE_ATLAS)
           .ReadWrite(resname::HDR);
    if (ctx.gbufferDepthReady) {
        if (!m_waterfalls) {
            builder.Read(resname::GBUFFER, PassBuilder::Purpose::SHADER_READ);
        }
        DeclareScreenSpaceOcclusionReads(builder, ctx);
    }
    if (ctx.waterMediumPlanned) {
        builder.Read(resname::WATER_MEDIUM_ATLAS).ReadBlackboardIfWritten(bbkey::WATER_MEDIUM_INVALIDATED);
    }
}

void ForwardTransparentPass::RequestPipelines(PipelineRequestSink& sink, const RenderPassContext& ctx) const
{
    // 透明の Forward 描画の PSO を要求する。屈折用の複写 (CaptureForwardRefractionSource) が使う PSO も、複写先があれば要求する。
    RequestForwardRoutePipelines(sink, ctx, GeometryRoute::ForwardTransparent, m_waterfalls);
    if (m_waterfalls || !ctx.handles.particleSceneColorRT || !ctx.handles.particleSceneColorRT->IsValid()) {
        return;
    }
    // 屈折面の直前に HDR を退避するコピー (CaptureForwardRefractionSource)。退避先はビューが持ち、作成済みのときだけ引ける。
    RequestDrawPipeline(sink, ctx.resources.Lifetime().AcquireOwnedSystem<CommonRenderResources>().copyColorShader, ctx.handles.postprocPSO,
                        ctx.handles.particleSceneColorRT->Handle());
}

void ForwardTransparentPass::Execute(PassResources&, RenderPassContext& ctx)
{
    // 透明な物の描画を実行する。
    ExecuteForwardTransparency(ctx, m_waterfalls);
}

void DeferredLightingPass::Setup(PassBuilder& builder, const RenderPassContext& ctx) const
{
    // GBuffer・影・ライトクッキーを読み、HDR を読み書きすることを宣言する。反射の結果 (レイ・画面空間) を使う場合は、その読み取りも宣言する。
    builder.Read(resname::GBUFFER).ReadWrite(resname::HDR)
           .Read(resname::SHADOW_MAP).Read(resname::PUNCTUAL_SHADOW_MAP).Read(resname::LIGHT_COOKIE_ATLAS);
    if (ctx.waterMediumPlanned) {
        builder.Read(resname::WATER_MEDIUM_ATLAS).ReadBlackboardIfWritten(bbkey::WATER_MEDIUM_INVALIDATED);
    }
    DeclareScreenSpaceOcclusionReads(builder, ctx);
    if (!m_reflectionSource && ctx.rayReflectionPlanned) {
        builder.Read(resname::EXTERNAL_REFLECTION_RESULT, RenderResourceAccessPurpose::SHADER_READ)
               .ReadBlackboardIfWritten(bbkey::RAY_REFLECTION_DISPATCHED);
    }
    if (!m_reflectionSource && ctx.rayReflectionReconstructionPrepared) {
        builder.Read(resname::EXTERNAL_REFLECTION_RAW, RenderResourceAccessPurpose::SHADER_READ);
    }
    if (!m_reflectionSource && ctx.IsScreenFirstReflectionPlanned()) {
        builder.Read(resname::SSR_RESULT, RenderResourceAccessPurpose::SHADER_READ)
               .ReadBlackboardIfWritten(bbkey::SSR_DISPATCH_RECORDED)
               .WriteBlackboard(bbkey::SSR_CONTRIBUTION_SUBMITTED);
    }
}

void DeferredLightingPass::RequestPipelines(PipelineRequestSink& sink, const RenderPassContext& ctx) const
{
    // ライティングの全画面描画・ステンシルシャドウ・直接ライトマップが使う PSO を要求する。
    const auto& h = ctx.handles;
    const auto hdr = ctx.resourceRegistry.Target(resname::HDR);
    RequestDrawPipeline(sink, h.deferredLightingShader, h.postprocPSO, hdr);
    RequestStencilShadowVolumePipelines(sink, ctx, h.deferredLightingShader);
    // 直接ライトマップの加算 (ApplyDirectLightmaps)。受光メッシュは両面の有無で 2 種類の PSO を引く。
    const auto& deferred = ctx.resources.Lifetime().AcquireOwnedSystem<DeferredResources>();
    const auto& common = ctx.resources.Lifetime().AcquireOwnedSystem<CommonRenderResources>();
    if (ctx.renderInputs && !ctx.renderInputs->View().directLightmaps.empty()) {
        RequestDrawPipeline(sink, deferred.directLightmapShader, common.causticsPSO, hdr);
        RequestDrawPipeline(sink, deferred.directLightmapShader, deferred.directLightmapTwoSided.Get(), hdr);
    }
}

void DeferredLightingPass::Execute(PassResources&, RenderPassContext& ctx)
{
    // ライティングを実行する。
    ExecuteDeferredLightingPass(ctx, m_reflectionSource);
}
}
