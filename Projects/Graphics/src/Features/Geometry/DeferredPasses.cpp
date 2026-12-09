/// @file    DeferredPasses.cpp
/// @brief   抽出済み RenderInputs の GBuffer・照明・Forward 合成。
/// @author  Hasegawa Jin
/// @date    2026-06-18
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>
#include <Graphics/Features/Geometry/Lighting/ShadowResources.hpp>
#include <Graphics/Features/Geometry/DeferredResources.hpp>
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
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
void ApplyDirectLightmaps(const RenderViewInputs& context, RenderPassOutputs& out, const DrawCall& lighting, bool rayReflectionRecorded)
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
            || !IsRenderObjectVisible(context, out, object) || !item.Geometry().indexBuffer.IsValid()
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
        SubmitCounted(context, out, draw);
    }
}

}

namespace {
/// GBuffer パス 1 回ぶんの共有状態。メッシュ項目ごとの描画関数が、同じ値を読み書きするためにまとめる。
struct GBufferPassState {
    const RenderViewInputs& ctx;                          ///< 描画の文脈。
    RenderPassOutputs& out;                         ///< 統計と提出数の書き込み先。
    const RenderInputs& input;                       ///< 描画するシーンの入力。
    ResourceHandle<StructuredBufferTag> arguments;   ///< GPU 遮蔽判定の描画引数。使わないビューでは無効。
    const std::vector<uint32_t>& occlusionArguments; ///< 項目ごとの間接描画引数の番号。UINT32_MAX は引数なし。
    const std::vector<bool>& occluderItems;          ///< 遮蔽物を描いた項目の表。
    bool occluderDepthReady = false;                 ///< 遮蔽物の深度が用意できているか。
    PerFrameCB frame{};                              ///< このパスのカメラ定数。
    MeshletClusterView clusterView{};                ///< メッシュレットのクラスター LOD 判定に使うビュー情報。
    GpuHiZ clusterHierarchy;                         ///< メッシュレットの遮蔽判定に使う Hi-Z。
    ResourceHandle<ConstantBufferTag> materialCB;    ///< 材質パラメーターを書き込む共有の定数バッファ (96 バイト)。
    std::array<uint8_t, 96> boundParameters{};       ///< 直前に b2 へ束縛した材質パラメーター。同じ値なら再利用する。
    ResourceHandle<ConstantBufferTag> parameterBuffer; ///< 直前に b2 へ束縛した定数バッファ。
};

/// GPU インスタンシング (同じメッシュを 1 回の描画命令でまとめて描く方式) が視錐台カリングを GPU で行える条件。満たすなら、CPU の可視判定を一部省く。
bool CanCullFrustumOnGpu(const RenderViewInputs& ctx, const RenderObject& object, bool skinned, bool hasOcclusionArguments)
{
    return !hasOcclusionArguments && !skinned && object.boundsRadius > 0 && object.lodDither == 0
        && (ctx.settings.geometryDrawMode == GeometryDrawMode::GPU_INDIRECT
            || ctx.settings.geometryDrawMode == GeometryDrawMode::GPU_INSTANCE_INDIRECT) && ctx.settings.gpuInstancing
        && ctx.info.SupportsIndirectDraw() && ctx.resources.Get(ctx.handles.gbufferInstancedShader);
}

/// スキンド (骨で変形する) 項目が描けるか。材質が有効で、変形済み・準備済みの頂点か、頂点シェーダーでスキニングできる頂点が要る。
bool CanDrawSkinnedItem(const RenderPassHandles& h, const RenderMeshItem& item)
{
    const auto& geometry = item.Geometry();
    return item.material.valid && (geometry.preparedSkinning || geometry.deformedVertexBuffer.IsValid()
        || (geometry.skinningVertexBuffer.IsValid() && h.gbufferSkinnedShader.IsValid()));
}

/// GBuffer へ描くメッシュ項目を集める。見えない物 (カリングで外れる物)、GBuffer の経路ではない材質は除く。
std::vector<MeshEntry> CollectGBufferQueue(const GBufferPassState& s, bool skinned)
{
    auto& ctx = s.ctx;
    auto& out = s.out;
    std::vector<MeshEntry> queue;
    for (const auto& object : s.input.Objects()) {
        if (object.skinned != skinned || !object.colorEligible || !MatchesView(ctx, object)) {
            continue;
        }
        if (!skinned) {
            const auto& item = s.input.items[object.firstItem];
            if (!HasColorGeometry(item) || renderer::ResolveGeometryRoute(item.material.capabilities, true)
                != renderer::GeometryRoute::GBuffer) {
                continue;
            }
            ++out.statsTotalObjects;
        }
        if (!IsRenderObjectVisible(ctx, out, object, CanCullFrustumOnGpu(ctx, object, skinned, s.arguments.IsValid()))) {
            continue;
        }
        for (uint32_t i = object.firstItem; i < object.firstItem + object.itemCount; ++i) {
            const auto& item = s.input.items[i];
            if (!item.visible || !item.Geometry().indexBuffer.IsValid() ||
                renderer::ResolveGeometryRoute(item.material.capabilities, true) != renderer::GeometryRoute::GBuffer) {
                continue;
            }
            if (skinned && !CanDrawSkinnedItem(ctx.handles, item)) {
                continue;
            }
            queue.push_back({ &object, &item, (object.sortPosition - ctx.camera.m_position).LengthSq(),
                MakeMarkedGBufferParams(item.material) });
        }
    }
    return queue;
}

/// 描く順に並べる。不透明は手前から奥へ (距離の近い順)。手前を先に描くと、奥の画素が深度テストで省かれ、無駄な塗りつぶしが減る。
/// 続いて、材質のパラメーターが同じ物が連続するように並べ直す。同じ値が続けば、定数バッファの更新と描画のまとめ (バッチ) が減らせる。
void SortGBufferQueue(std::vector<MeshEntry>& queue, bool skinned)
{
    if (!skinned) {
        std::sort(queue.begin(), queue.end(), [](const MeshEntry& a, const MeshEntry& b) {
            return a.distanceSquared < b.distanceSquared;
        });
    }
    // 不透明材質は正規化した最終値で整列するため、値が同じ個体別バッファは同じ材質グループにまとまる。DrawCall は各バインドを検証する。
    std::stable_sort(queue.begin(), queue.end(), [](const MeshEntry& a, const MeshEntry& b) {
        if (a.params != b.params) {
            return a.params < b.params;
        }
        return a.item->Geometry().vertexBuffer.id < b.item->Geometry().vertexBuffer.id;
    });
}

/// 頂点シェーダーでスキニングするか。変形済み・準備済みの頂点が無いスキンド項目だけが、骨のパレットを GPU の頂点シェーダーで適用する。
bool UsesVertexSkinning(const RenderMeshItem& item, bool skinned)
{
    return skinned && !item.Geometry().preparedSkinning && !item.Geometry().deformedVertexBuffer.IsValid();
}

/// 描画コールの頂点・インデックス・シェーダーを決める。スキンドの準備済み出力を束縛できなければ false。
bool BindGBufferGeometry(const RenderPassHandles& h, const MeshEntry& entry, bool skinned, DrawCall& dc)
{
    const auto& item = *entry.item;
    // 頂点バッファを決める。スキンドで変形済みの頂点があればそれを使う。骨のパレットを GPU の頂点シェーダーで適用する場合は、元の頂点を使う。
    dc.vertexBuffer = skinned ? (item.Geometry().deformedVertexBuffer.IsValid()
        ? item.Geometry().deformedVertexBuffer : item.Geometry().skinningVertexBuffer) : item.Geometry().vertexBuffer;
    if (skinned && !BindPreparedSkinningOutput(item, dc)) {
        return false;
    }
    dc.indexBuffer = item.Geometry().indexBuffer;
    dc.indexCount = item.Geometry().indexCount;
    dc.vertexCount = item.Geometry().vertexCount;
    dc.shader = UsesVertexSkinning(item, skinned) ? h.gbufferSkinnedShader : h.gbufferShader;
    if (skinned && item.Geometry().deformedVertexBuffer.IsValid()) {
        dc.deformationSource = item.Geometry().skinningVertexBuffer;
    }
    return true;
}

/// PSO・カメラ・材質の定数を設定する。材質の定数は、前の項目と値が同じなら同じバッファを使い続け、違うときだけ溜まったバッチを出して中身を更新する。
void BindGBufferMaterial(GBufferPassState& s, InstanceBatcher& batcher, const MeshEntry& entry, DrawCall& dc)
{
    const auto& material = entry.item->material;
    dc.pipelineState = MaterialPipeline(s.ctx, material);
    dc.constantBuffers[cb::CAMERA] = s.ctx.handles.frameCB;
    if (!material.valid) {
        return;
    }
    const auto& params = entry.params;
    if (!s.parameterBuffer.IsValid() || params != s.boundParameters) {
        batcher.Flush();
        s.parameterBuffer = material.directGBufferParams && params == material.gbufferParams
            && s.ctx.resources.Get(material.paramsBuffer) ? material.paramsBuffer
            : renderer::ResourceHandle<renderer::ConstantBufferTag>{};
        if (!s.parameterBuffer.IsValid()) {
            s.ctx.resources.Update(s.materialCB, params.data(), params.size());
            s.parameterBuffer = s.materialCB;
        }
        s.boundParameters = params;
    }
    dc.constantBuffers[cb::MATERIAL] = s.parameterBuffer;
}

/// 骨のパレット・風の定数・拡張グラフィックスの定数・材質のテクスチャを描画コールへ結び付ける。
void BindGBufferObjectInputs(const RenderViewInputs& ctx, const MeshEntry& entry, bool skinned, DrawCall& dc)
{
    // 頂点シェーダーでスキニングするなら、骨のパレットを渡す。葉が風で揺れる物には、風の定数も渡す。
    if (UsesVertexSkinning(*entry.item, skinned)) {
        dc.constantBuffers[cb::SKINNING] = entry.object->skinningPalette;
        BindGpuBonePalette(dc, *entry.object);
    }
    if (entry.object->leafWindBoundsPadding > 0.0f) {
        dc.constantBuffers[cb::POSTPROC] = MeshletWindFrame(ctx);
    }
    dc.constantBuffers[cb::ADVANCED_GRAPHICS] = ctx.handles.advancedGraphicsCB;
    // 材質のテクスチャ (色・法線など) をスロットへ結び付ける。
    const auto& material = entry.item->material;
    for (size_t i = 0; i < material.textures.size(); ++i) {
        dc.textures[i] = material.textures[i];
    }
}

/// GPU の遮蔽判定の結果がある項目は、間接描画 (GPU が決めた引数で描く) で 1 つずつ描く。描いたら true。
bool TrySubmitGBufferIndirect(GBufferPassState& s, InstanceBatcher& batcher, const MeshEntry& entry, size_t itemIndex, DrawCall& dc)
{
    if (!s.arguments.IsValid() || itemIndex >= s.occlusionArguments.size() || s.occlusionArguments[itemIndex] == UINT32_MAX) {
        return false;
    }
    auto& ctx = s.ctx;
    auto& out = s.out;
    batcher.Flush();
    const auto constants = ObjectConstants(*entry.object);
    ctx.resources.Update(ctx.handles.objectCB, &constants, sizeof(constants));
    dc.constantBuffers[cb::OBJECT] = ctx.handles.objectCB;
    (void)BindMeshOcclusionArguments(ctx, out, s.input, itemIndex, s.arguments, dc);
    SubmitCounted(ctx, out, dc);
    batcher.InvalidateObjectConstants();
    return true;
}

/// メッシュシェーダー経路なら、メッシュレット (メッシュを小さな塊に分けた物) として描けるかを試す。描けるならその描画を提出して true。
bool TrySubmitGBufferMeshlet(GBufferPassState& s, InstanceBatcher& batcher, const MeshEntry& entry, bool skinned, size_t itemIndex,
    const DrawCall& dc)
{
    auto& ctx = s.ctx;
    auto& out = s.out;
    // メッシュ選択が失敗してもインスタンスが Hi-Z を使う場合、初期描画項目はインデックス付きの面を保持する。
    const bool seeded = s.occluderDepthReady && ctx.renderInputs.get() == &s.input
        && itemIndex < s.occluderItems.size() && s.occluderItems[itemIndex];
    if (seeded || ctx.settings.geometryDrawMode != GeometryDrawMode::MESH_SHADER) {
        return false;
    }
    renderer::DrawCall meshCall = dc;
    const bool clusterEligible = CanUseGBufferClusterLod(*entry.object, *entry.item);
    auto objectClusterView = s.clusterView;
    if (skinned) {
        objectClusterView.skinDisplacement = entry.object->skinClusterDisplacement;
    }
    const MeshletDrawRequest meshRequest{s.frame.viewProjection, entry.object->world, MeshletDrawPass::GBUFFER,
        *entry.item, skinned, ctx.frustumCullingEnabled, false,
        clusterEligible ? &objectClusterView : nullptr, &s.clusterHierarchy};
    if (!TryPrepareMeshletDraw(ctx.resources, ctx.info, ctx.resourceOps, meshRequest, meshCall)) {
        return false;
    }
    batcher.Flush();
    const renderer::PerObjectCB objectCB = ObjectConstants(*entry.object);
    ctx.resources.Update(ctx.handles.objectCB, &objectCB, sizeof(objectCB));
    meshCall.constantBuffers[cb::OBJECT] = ctx.handles.objectCB;
    SubmitMeshletDraw(ctx, out, meshCall, MeshletDrawPass::GBUFFER);
    batcher.InvalidateObjectConstants();
    return true;
}

/// 並べたメッシュ項目 1 つについて、描画コールを組み立てて提出する (またはバッチ処理器へ追加する)。
/// 遮蔽判定の引数があれば間接描画、メッシュシェーダー経路ならメッシュレット、どちらでもなければバッチ処理器へ追加して、同じ設定のものをまとめて描く。
void SubmitGBufferEntry(GBufferPassState& s, InstanceBatcher& batcher, const MeshEntry& entry, bool skinned)
{
    renderer::DrawCall dc;
    if (!BindGBufferGeometry(s.ctx.handles, entry, skinned, dc)) {
        return;
    }
    BindGBufferMaterial(s, batcher, entry, dc);
    BindGBufferObjectInputs(s.ctx, entry, skinned, dc);
    const size_t itemIndex = entry.item - s.input.items.data();
    if (TrySubmitGBufferIndirect(s, batcher, entry, itemIndex, dc)
        || TrySubmitGBufferMeshlet(s, batcher, entry, skinned, itemIndex, dc)) {
        return;
    }
    // どの経路にもならなかった項目は、バッチ処理器へ追加する。
    const auto bounds = RenderBounds(s.ctx, *entry.object);
    batcher.Add(dc, ObjectConstants(*entry.object), {bounds.center.x, bounds.center.y, bounds.center.z,
        bounds.radius > 0 ? bounds.radius : -1.0f});
}
}

/// @name GBuffer パス
void ExecuteGBufferPass(const RenderViewInputs& ctx, RenderPassOutputs& out)
{
    // GBuffer パス。Deferred 描画で、不透明なメッシュの色・法線・粗さなどを、画面と同じ大きさの複数のテクスチャ (GBuffer) へ書き込む。
    // 後のライティングパスが GBuffer を読み、画素ごとに光を計算する。フレームの描画の前半で 1 回実行される。
    auto& resources = ctx.resources;
    auto& h = ctx.handles;
    const auto sceneOwner = ctx.renderInputs;
    const auto& input = sceneOwner ? *sceneOwner : SceneInput(ctx);
    // GPU の遮蔽判定を使うビューでは、判定結果の描画引数と、遮蔽物を描いた項目の表を取り出しておく。使わないビューでは空の表を使う。
    const auto arguments = ctx.isDeferred && ctx.gpuOcclusionEnabled
        ? ctx.Res().Blackboard(bbkey::OCCLUSION_ARGUMENTS_BUFFER) : ResourceHandle<StructuredBufferTag>{};
    // GPU 遮蔽の作業領域は、遮蔽を使うビューだけが引く。項目ごとのループの外で 1 度だけ参照を取る。
    const std::vector<uint32_t> noArguments;
    const std::vector<bool> noItems;
    GBufferPassState state{ctx, out, input, arguments,
        ctx.gpuOcclusionEnabled ? ctx.Res().Blackboard(bbkey::OCCLUSION_MESH_ARGUMENTS) : noArguments,
        ctx.gpuOcclusionEnabled ? ctx.Res().Blackboard(bbkey::OCCLUDER_ITEMS) : noItems};
    state.occluderDepthReady = ctx.gpuOcclusionEnabled && ctx.Res().Blackboard(bbkey::OCCLUDER_DEPTH_READY);
    // 描き込み先を GBuffer に切り替え、全チャンネルを 0 で消去する。前フレームの内容が残らないようにするため。
    ctx.commands.SetRenderTarget(ctx.Res().Target(resname::GBUFFER), resources);
    ctx.commands.Clear({ 0.0f, 0.0f, 0.0f, 0.0f });
    // カメラの定数 (ビュー・射影行列、TAA ジッター) を作る。メッシュシェーダー経路では、クラスターの LOD 判定に使うビュー情報も用意する。
    state.frame = MakeCameraFrameCB(ctx.camera, ctx.taaJitterNdcX, ctx.taaJitterNdcY);
    if (ctx.settings.geometryDrawMode == GeometryDrawMode::MESH_SHADER) {
        state.clusterView = {ctx.camera.GetGpuProjectionMatrix() * state.frame.view, ctx.width, ctx.height};
        if (ctx.isDeferred) {
            state.clusterHierarchy = ReadViewGpuHiZ(ctx);
        }
    }
    // フレーム・ライト・影の定数を GPU へ書き込む。後の描画コールは、これらを定数バッファとして読む。
    resources.Update(h.frameCB, &state.frame, sizeof(state.frame));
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
    state.materialCB = materialCB;
    if (!resources.Get(materialCB)) {
        return;
    }
    // 材質の値が同じ項目は、同じ定数バッファ (b2 のスロット) を共有して使う。前のグループの描画を確定してから中身を書き換えないと、描画前に値が変わってしまう。
    // 整列済みの値グループは b2 を共有する。ビュー所有の代替バッファを更新する前に前グループの描画を確定し、キューの更新が入力バイト列を所有する。
    // ネイティブ Submit は後続の順序付き更新より先に CB の内容を転送領域へ写す。材質スロットのバッファは変更しない。
    /// @see Docs/design/runtime-workset-optimization.md GBuffer材質の同値共有。
    // 通常のメッシュと、スキンド (骨で変形する) メッシュを別々の組として処理する。
    for (bool skinned : { false, true }) {
        auto queue = CollectGBufferQueue(state, skinned);
        SortGBufferQueue(queue, skinned);
        // インスタンシングのバッチ処理器を用意する。同じ設定の描画を溜めて、まとめて 1 回で描く。
        const auto gpuFrustum = math::Frustum::FromViewProjection(state.frame.viewProjection);
        InstanceBatcher batcher(ctx, out, h.gbufferShader,
            ctx.settings.gpuInstancing ? h.gbufferInstancedShader : renderer::ResourceHandle<renderer::ShaderTag>{}, false, &gpuFrustum);
        // 並べたメッシュ項目ごとに、描画コールを組み立てて提出する。
        for (const auto& entry : queue) {
            SubmitGBufferEntry(state, batcher, entry, skinned);
        }
        batcher.Flush();
    }
    // 最後に、インスタンシングで描くメッシュの GBuffer 描画を実行する。Hi-Z (遮蔽判定用の深度の階層) があればそれを使って隠れた物を省く。
    const auto hierarchy = ctx.isDeferred ? ReadViewGpuHiZ(ctx) : GpuHiZ{};
    if (hierarchy.depths.IsValid()) {
        ExecuteInstanceGBuffer(ctx, out, hierarchy);
    }
    else {
        ExecuteInstanceGBuffer(ctx, out);
    }
}

void ExecuteDeferredDepthCopyPass(const RenderViewInputs& ctx)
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

namespace {
/// Deferred ライティングが AO (アンビエントオクルージョン) として使うテクスチャと強さ。
struct LightingAmbientOcclusion {
    ResourceHandle<TextureTag> texture; ///< AO テクスチャ。使わなければ無効。
    float intensity = 0.0f;             ///< シェーダーが乗算する強さ。0 なら乗算しない。
};

/// AO 入力の選択: GTAO が有効ならそれを、無ければ SSAO を DeferredLighting の AO として供給する。水中では使わない。
/// DeferredLighting は AO テクスチャ (TEX_SSAO=t9) を ssaoIntensity>0 のとき乗算する 1 経路設計のため、GTAO もこの共通経路に流し込む。
/// GTAO.cs は出力に gtaoIntensity を織り込み済みのため、二重適用を避けて ssaoIntensity=1.0 で「そのまま乗算」する。SSAO は raw 出力なので intensity をここで適用する。
LightingAmbientOcclusion SelectLightingAmbientOcclusion(const RenderViewInputs& ctx)
{
    const auto& rs = ctx.settings;
    LightingAmbientOcclusion ao;
    const bool underwater = ctx.Environment().underwater.enabled;
    const bool gtaoActive = rs.IsGtaoActive() && ctx.Res().Texture(resname::GTAO_RESULT).IsValid();
    if (gtaoActive && !underwater) {
        ao.texture = ctx.Res().Texture(resname::GTAO_RESULT);
        ao.intensity = 1.0f;
    } else if (ctx.ssaoEnabled && !underwater) {
        ao.texture = ctx.Res().Texture(resname::SSAO);
        ao.intensity = rs.postProcess.ambientOcclusion.intensity;
    }
    return ao;
}

/// ライティングが使う反射の状態 (レイトレーシング・画面空間・従来のどれを使うか)。
struct LightingReflectionState {
    bool rayRecorded = false;               ///< レイ反射が記録される (ライトマップの寄与を置き換える) か。
    bool rayActive = false;                 ///< レイ反射の結果を読むか。
    ResourceHandle<TextureTag> rayResult;   ///< レイ反射の結果。rayActive のときだけ有効。
    bool ssrActive = false;                 ///< 画面空間反射の結果を読むか。
    ResourceHandle<TextureTag> ssrResult;   ///< 画面空間反射の結果。
    float resolveStage = 0.0f;              ///< シェーダーへ渡す反射解決の段階 (ReflectionResolveStage の値)。
};

/// 反射の使い方を、このパスより前に記録されたかどうかで決める。
/// 最終の照明はレイ反射の記録結果を読む。反射ソースの照明はレイ反射より前に走るので、計画の値を見る。
LightingReflectionState ResolveLightingReflection(const RenderViewInputs& ctx, bool reflectionSource)
{
    LightingReflectionState state;
    const bool rayReflectionDispatched = !reflectionSource && ctx.rayReflectionPlanned
        && ctx.Res().Blackboard(bbkey::RAY_REFLECTION_DISPATCHED);
    state.rayRecorded = reflectionSource ? ctx.rayReflectionPlanned : rayReflectionDispatched;
    if (rayReflectionDispatched) {
        // 記録に成功したときは RayReflectionPass が結果を書いている。
        state.rayResult = ctx.Res().Blackboard(bbkey::RAY_REFLECTION_RESULT);
    }
    state.rayActive = rayReflectionDispatched && ctx.resources.Get(state.rayResult);
    const bool reflectionResolveActive = ctx.externalReflectionResolvePlanned && !reflectionSource;
    state.ssrResult = ctx.IsScreenFirstReflectionPlanned() && !reflectionSource && ctx.Res().Blackboard(bbkey::SSR_DISPATCH_RECORDED)
        ? ctx.Res().Texture(resname::SSR_RESULT) : ResourceHandle<TextureTag>{};
    state.ssrActive = state.ssrResult == ctx.handles.ssrResult && ctx.resources.Get(state.ssrResult);
    state.resolveStage = static_cast<float>(reflectionSource
        ? ReflectionResolveStage::SOURCE : (reflectionResolveActive
            ? ReflectionResolveStage::FINAL : ReflectionResolveStage::LEGACY));
    return state;
}

/// 水中の媒質 (水の濁りや色) の情報があれば、その表とアトラスを渡す。無ければ空にして、前の描画の値を引かないようにする。
void BindLightingWaterMedium(const RenderViewInputs& ctx, DrawCall& dc)
{
    auto& h = ctx.handles;
    const auto mediumAtlas = IsWaterMediumActive(ctx) && h.waterMediumAtlasRT
        && h.waterMediumAtlasRT->IsValid()
        ? ctx.resources.RenderTargets().GetColorTexture(*h.waterMediumAtlasRT, 0)
        : renderer::ResourceHandle<renderer::TextureTag>{};
    if (IsWaterMediumActive(ctx) && h.waterMediumTable.IsValid() && mediumAtlas.IsValid()) {
        dc.auxiliaryPsBuffers[AuxiliaryPixelBufferIndex(srv::WATER_MEDIUM_TABLE)] = h.waterMediumTable;
        dc.textures[srv::WATER_MEDIUM_ATLAS] = mediumAtlas;
    } else {
        dc.auxiliaryPsBuffers[AuxiliaryPixelBufferIndex(srv::WATER_MEDIUM_TABLE)] = {};
        dc.textures[srv::WATER_MEDIUM_ATLAS] = {};
    }
}

/// ライティングの描画コールへ、定数バッファ・水中媒質・クラスターライティング・点光源の影を結び付ける。
void BindLightingBuffers(const RenderViewInputs& ctx, DrawCall& dc)
{
    auto& h = ctx.handles;
    dc.constantBuffers[cb::CAMERA] = h.frameCB;
    dc.constantBuffers[cb::LIGHT] = h.lightCB;
    dc.constantBuffers[cb::SHADOW] = h.shadowCB;
    dc.constantBuffers[cb::POSTPROC] = h.postprocCB;
    // b8: iblIntensity など IBL パラメータを含む AdvancedGraphicsCB
    // iblIntensity == 0.0 のとき HLSL は IBL テクスチャをサンプルせず fallback ambient を使う
    dc.constantBuffers[cb::ADVANCED_GRAPHICS] = h.advancedGraphicsCB;
    BindLightingWaterMedium(ctx, dc);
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
        auto& targets = ctx.resources.RenderTargets();
        dc.constantBuffers[cb::PUNCTUAL_SHADOW] = h.punctualShadowCB;
        dc.textures[srv::PUNCTUAL_SHADOW]        = targets.GetDepthTexture(ctx.Res().Target(resname::PUNCTUAL_SHADOW_MAP));
        dc.textures[srv::LIGHT_COOKIE]        = targets.GetColorTexture(ctx.Res().Target(resname::LIGHT_COOKIE_ATLAS), 0);
    }
}

/// GBuffer の各チャンネル・深度・影・AO・接触影・IBL・反射・ライトプローブ (空間の光を記録した点) のテクスチャを、シェーダーのスロットへ結び付ける。
void BindLightingTextures(const RenderViewInputs& ctx, const LightingAmbientOcclusion& ao, const LightingReflectionState& reflection, DrawCall& dc)
{
    auto& h = ctx.handles;
    auto& targets = ctx.resources.RenderTargets();
    const auto gbuffer = ctx.Res().Target(resname::GBUFFER);
    dc.textures[srv::GBUFFER0]        = targets.GetColorTexture(gbuffer, 0);
    dc.textures[srv::GBUFFER1]        = targets.GetColorTexture(gbuffer, 1);
    // Deferred の t3 は材質の emissive texture ではなく、GBuffer に保持した線形 HDR emission。
    dc.textures[srv::EMISSIVE]        = targets.GetColorTexture(gbuffer, 2);
    dc.textures[srv::DEPTH]        = targets.GetDepthTexture(gbuffer);
    dc.textures[srv::SHADOW]        = targets.GetDepthTexture(ctx.Res().Target(resname::SHADOW_MAP));
    // TEX_SSAO スロット: GTAO(優先) or SSAO の AO テクスチャ
    dc.textures[srv::SSAO]        = ao.texture;
    // TEX_CONTACT_SHADOW: 有効時のみ接触影マスクを供給。無効時は未バインド (シェーダーが
    // contactShadowStrength>0 のガードでサンプルを回避する)。
    dc.textures[srv::CONTACT_SHADOW]       = (ctx.settings.contactShadow.enabled && ctx.Res().Texture(resname::CONTACT_SHADOW_RESULT).IsValid())
        ? ctx.Res().Texture(resname::CONTACT_SHADOW_RESULT)
        : renderer::ResourceHandle<renderer::TextureTag>{};
    dc.textures[srv::IBL_IRRADIANCE]       = h.iblIrradiance;
    dc.textures[srv::IBL_PREFILTER]       = h.iblPrefilter;
    dc.textures[srv::IBL_BRDF_LUT]       = h.iblBrdfLut;
    // t20 はこのパスと Composite のレイ反射用。無効時は b5 の gate で読まない。
    if (reflection.rayActive) {
        dc.textures[srv::RAY_REFLECTION] = reflection.rayResult;
    }
    if (reflection.ssrActive) {
        dc.textures[srv::SCREEN_REFLECTION] = reflection.ssrResult;
    }
    // TEX_LIGHT_PROBE_SH / _OUTER: 無効ハンドルなら未束縛 (b8 の probeVolumes[i].intensity が 0 で引かない)
    dc.textures[srv::LIGHT_PROBE_SH]       = h.lightProbeSH[0];
    dc.textures[srv::LIGHT_PROBE_SH_OUTER]       = h.lightProbeSH[1];
    dc.indirectReadTextures = { h.lightProbeVisibility[0], h.lightProbeVisibility[1] };
}
}

/// @name Deferred ライティング (フルスクリーン PBR)
void ExecuteDeferredLightingPass(const RenderViewInputs& ctx, RenderPassOutputs& out, bool reflectionSource)
{
    // Deferred のライティングパス。GBuffer の情報から画素ごとに光の計算 (PBR: 物理に基づく反射) を行い、結果を HDR バッファへ書く。
    // フルスクリーン描画 (画面全体を覆う 1 枚の三角形) を使い、影・IBL (空の光を環境として使う照明)・AO・反射・ライトプローブなどを 1 回で合成する。
    auto& renderer  = ctx.commands;
    auto& resources = ctx.resources;
    auto& h         = ctx.handles;

    // Sky 色・深度を保持したまま上書きするため SetRenderTarget のみ (Clear しない)。
    renderer.SetRenderTarget(ctx.Res().Target(resname::HDR), resources);
    // アンビエントオクルージョン (AO: 隅など光が回り込みにくい場所を暗くする効果) の入力を選ぶ。
    const auto ao = SelectLightingAmbientOcclusion(ctx);

    // 反射の使い方 (レイトレーシング・画面空間・従来) を、シェーダーへの定数で伝える。結果は、このパスより前に記録されたかどうかで決まる。
    PostProcCB lightingPostData{};
    lightingPostData.ssaoIntensity = ao.intensity;
    const auto reflection = ResolveLightingReflection(ctx, reflectionSource);
    lightingPostData.rayReflectionEnabled = reflection.rayActive ? 1.0f : 0.0f;
    lightingPostData.reflectionResolveEnabled = reflection.resolveStage;
    lightingPostData.reflectionSsrEnabled = reflection.ssrActive ? 1.0f : 0.0f;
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
    BindLightingBuffers(ctx, dc);
    BindLightingTextures(ctx, ao, reflection, dc);
    renderer.Submit(dc, resources);
    // ステンシルシャドウ (形から作る影) があれば、その影を重ね、最後に直接ライトマップを加算する。
    if (ctx.Lighting().stencilLight.w > 0.0f && DrawStencilShadowVolumes(ctx)) {
        lightingPostData.stencilShadowStrength = ctx.Lighting().stencilLight.w;
        resources.Update(h.postprocCB, &lightingPostData, sizeof(lightingPostData));
        dc.pipelineState = ctx.resources.Lifetime().AcquireOwnedSystem<ShadowResources>().stencilShadePso;
        renderer.Submit(dc, resources);
    }
    ApplyDirectLightmaps(ctx, out, dc, reflection.rayRecorded);
    if (reflection.ssrActive) {
        ctx.Res().Blackboard(bbkey::SSR_CONTRIBUTION_SUBMITTED) = true;
    }
}

/// @name Deferred 内の Forward 描画
namespace {
/// @brief 透明な屈折面を描く直前の HDR を、ビュー内で読み出せる別のターゲットへ退避する。
/// @param[in,out] ctx 現在のビューと描画コマンドの状態。
/// @return 退避した色。ターゲットまたはコピー用シェーダーが使えない場合は無効。
ResourceHandle<TextureTag> CaptureForwardRefractionSource(const RenderViewInputs& ctx)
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
    void Bind(const RenderViewInputs& ctx, DrawCall& draw)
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

/// 描画物の可視判定。Forward の前段で既に数えた統計を二重に数えないよう、必要な場合は統計を巻き戻して判定する。
bool IsForwardObjectVisible(const RenderViewInputs& ctx, RenderPassOutputs& out, renderer::GeometryRoute route, const RenderObject& object)
{
    if (route == renderer::GeometryRoute::ForwardTransparent && (!ctx.isDeferred || object.skinned)) {
        CullStatsRollback rollback(out);
        return IsRenderObjectVisible(ctx, out, object);
    }
    return IsRenderObjectVisible(ctx, out, object);
}

/// Forward の描画物を集めるときの条件。経路 (不透明か透明か) と、滝だけを集めるかどうか。
struct ForwardQueueFilter {
    renderer::GeometryRoute route; ///< 集める経路。
    bool waterfalls; ///< 滝の物だけを集めるなら true。false なら滝以外を集める。
};

/// 描画物 1 つぶんを、可視判定を通ったら queue へ追加する。滝かどうか、色の描画対象か、現在のビューか、経路が合うかを確かめる。
void AppendForwardObject(const RenderViewInputs& ctx, RenderPassOutputs& out, const RenderInputs& input, const ForwardQueueFilter& filter,
    const RenderObject& object, std::vector<MeshEntry>& queue)
{
    const renderer::GeometryRoute route = filter.route;
    const bool waterfalls = filter.waterfalls;
    if ((object.waterfallFarIndexStart != 0) != waterfalls || !object.colorEligible || !MatchesView(ctx, object)) {
        return;
    }
    if (route == renderer::GeometryRoute::ForwardOpaque && object.skinned) {
        ++out.statsTotalObjects;
    }
    const auto first = input.items.begin() + object.firstItem;
    const auto last = first + object.itemCount;
    if (std::none_of(first, last, [&](const auto& item) {
        return HasColorGeometry(item) && renderer::ResolveGeometryRoute(item.material.capabilities, ctx.isDeferred) == route;
    })) {
        return;
    }
    if (ctx.isDeferred && !object.skinned) {
        ++out.statsTotalObjects;
    }
    if (!IsForwardObjectVisible(ctx, out, route, object)) {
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
}

/// 指定の経路 (不透明か透明か) で描くメッシュ項目を集める。滝だけを描くときは、滝の物のリストだけを調べる。
std::vector<MeshEntry> CollectForwardQueue(const RenderViewInputs& ctx, RenderPassOutputs& out, const RenderInputs& input, renderer::GeometryRoute route, bool waterfalls)
{
    std::vector<MeshEntry> queue;
    const auto objects = input.Objects();
    const ForwardQueueFilter filter{route, waterfalls};
    if (waterfalls) {
        for (const auto index : input.View().waterfallObjects) {
            if (index < objects.size()) {
                AppendForwardObject(ctx, out, input, filter, objects[index], queue);
            }
        }
        return queue;
    }
    for (const auto& object : objects) {
        AppendForwardObject(ctx, out, input, filter, object, queue);
    }
    return queue;
}

/// 描画順を決める。まず材質の描画キュー (renderQueue) の番号の小さい順。同じキューでは、透明は奥から手前 (後ろの物を先に描かないと、合成結果が正しくならない)、不透明は手前から奥へ並べる。距離も同じなら、決まった順になるように識別子で並べる。
void SortForwardQueue(std::vector<MeshEntry>& queue, renderer::GeometryRoute route)
{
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
}

/// 滝は、遠くから見る用の粗い形と、近くで見る用の細かい形が、インデックスバッファの途中で分かれている。
/// 画面上の直径が約 170 ピクセルより小さければ遠景用だけ、大きければ近景用だけを描くように、描画範囲を狭める。
void SelectWaterfallLodRange(const RenderViewInputs& ctx, const RenderObject& object, float projectionY,
    const math::Vector3& viewForward, DrawCall& draw)
{
    const auto farStart = object.waterfallFarIndexStart;
    if (farStart >= draw.indexCount) {
        return;
    }
    const float frontDepth = math::Vector3::Dot(object.boundsCenter - ctx.camera.m_position, viewForward)
        - object.boundsRadius;
    const float divisor = IsOrthographicProjection(ctx.camera.m_projection) ? 1.0f
        : (std::max)(frontDepth, ctx.camera.m_near);
    const float diameterPx = object.boundsRadius * projectionY * static_cast<float>(ctx.height) / divisor;
    if (diameterPx < 170.0f) {
        draw.startIndex = farStart;
        draw.indexCount -= farStart;
    } else {
        draw.indexCount = farStart;
    }
}

void SubmitForwardRoute(const RenderViewInputs& ctx, RenderPassOutputs& out, renderer::GeometryRoute route, bool waterfalls = false)
{
    // Forward 描画の指定の経路 (不透明か透明か) のメッシュを集め、並べ替えて提出する。
    // Deferred で描けない材質 (透明・特殊なシェーダー) は、GBuffer ではなくこの経路で、ライティングを材質のシェーダーが直接行う。
    const auto sceneOwner = ctx.renderInputs;
    const auto& input = sceneOwner ? *sceneOwner : SceneInput(ctx);
    // GPU の遮蔽判定の結果は、不透明の経路でだけ使う。
    const auto arguments = route == GeometryRoute::ForwardOpaque && ctx.gpuOcclusionEnabled
        ? ctx.Res().Blackboard(bbkey::OCCLUSION_ARGUMENTS_BUFFER) : ResourceHandle<StructuredBufferTag>{};
    auto queue = CollectForwardQueue(ctx, out, input, route, waterfalls);
    SortForwardQueue(queue, route);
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
        (void)BindMeshOcclusionArguments(ctx, out, input, entry.item - input.items.data(), arguments, draw);
        if (waterfalls) {
            SelectWaterfallLodRange(ctx, *entry.object, projectionY, viewForward, draw);
        }
        SubmitCounted(ctx, out, draw);
    }
}
}

void ExecuteDeferredForwardOpaquePass(const RenderViewInputs& ctx, RenderPassOutputs& out)
{
    // Deferred の流れの中で、GBuffer では描けない不透明物を HDR へ Forward 描画する。ライティング後に実行され、インスタンシングの物もここで描く。
    ctx.commands.SetRenderTarget(ctx.Res().Target(resname::HDR), ctx.resources);
    SubmitForwardRoute(ctx, out, renderer::GeometryRoute::ForwardOpaque);
    ExecuteInstanceForward(ctx, out);
}

namespace {
void ExecuteForwardTransparency(const RenderViewInputs& ctx, RenderPassOutputs& out, bool waterfalls)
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
    SubmitForwardRoute(ctx, out, renderer::GeometryRoute::ForwardTransparent, waterfalls);
}
}

void ExecuteForwardTransparentPass(const RenderViewInputs& ctx, RenderPassOutputs& out)
{
    // 透明な物の Forward 描画パスの入口。滝以外を描く。
    ExecuteForwardTransparency(ctx, out, false);
}

void ExecuteDeferredForwardTransparentPass(const RenderViewInputs& ctx, RenderPassOutputs& out)
{
    // Deferred 描画での透明パスの入口。Forward と同じ処理を呼ぶ。
    ExecuteForwardTransparentPass(ctx, out);
}

std::string_view GBufferPass::Name() const
{
    // パスの名前を返す。Forward の深度・法線のプリパスと、Deferred の GBuffer パスで、同じクラスを使い分けている。
    return m_mode == GBufferPassMode::DepthNormalPrepass ? "DepthNormalPrepass" : passname::DEFERRED_GBUFFER;
}

void GBufferPass::Setup(PassBuilder& builder, const RenderViewInputs& ctx) const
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
        builder.Read(OCCLUSION_HIZ, PassBuilder::Purpose::SHADER_READ).Read(OCCLUSION_DRAW_ARGUMENTS)
               .ReadBlackboardIfWritten(bbkey::OCCLUSION_HIZ_BUFFER).ReadBlackboardIfWritten(bbkey::OCCLUSION_ARGUMENTS_BUFFER);
        bbkey::DeclareOcclusionWorkspaceUse(builder);
    }
    // どちらの場合も GBuffer へ書き込む。
    builder.Write(resname::GBUFFER);
}

void GBufferPass::RequestPipelines(PipelineRequestSink& sink, const RenderViewInputs& ctx) const
{
    // このパスが使う PSO を、描画の前に要求する。通常メッシュ・インスタンシング・繊維 (Fiber) の GBuffer 描画の分を要求する。
    RequestGBufferPipelines(sink, ctx);
    RequestInstanceGBufferPipelines(sink, ctx);
    RequestFiberGBufferPipelines(sink, ctx);
}

void GBufferPass::Execute(PassResources&, const RenderViewInputs& ctx, RenderPassOutputs& out)
{
    // パスの実行。通常メッシュを描いたあと、繊維 (Fiber) の描画も行う。
    // Forward の前段は ForwardOpaque と同じ物体を同じカメラで判定し直すので、カリング統計を数えない (数えると倍になる)。
    std::optional<CullStatsRollback> rollback;
    if (m_mode == GBufferPassMode::DepthNormalPrepass) {
        rollback.emplace(out);
    }
    ExecuteGBufferPass(ctx, out);
    ExecuteFiberGBufferPass(ctx, out);
}

void DeferredDepthCopyPass::Setup(PassBuilder& builder, const RenderViewInputs&) const
{
    // GBuffer を読み、HDR へ書くことを宣言する。
    builder.Read(resname::GBUFFER).Write(resname::HDR);
}

void DeferredDepthCopyPass::RequestPipelines(PipelineRequestSink& sink, const RenderViewInputs& ctx) const
{
    // 深度複写の全画面描画に使う PSO を要求する。
    RequestDrawPipeline(sink, ctx.handles.depthCopyShader, ctx.handles.defaultPSO, ctx.resourceRegistry.Target(resname::HDR));
}

void DeferredDepthCopyPass::Execute(PassResources&, const RenderViewInputs& ctx, RenderPassOutputs&)
{
    // 深度の複写を実行する。
    ExecuteDeferredDepthCopyPass(ctx);
}

void DeferredForwardOpaquePass::Setup(PassBuilder& builder, const RenderViewInputs& ctx) const
{
    // 影・ライトクッキーを読み、HDR を読み書きすることを宣言する。GPU 遮蔽や水の媒質を使うときは、その資源の読み取りも宣言する。
    builder.Read(resname::SHADOW_MAP).Read(resname::PUNCTUAL_SHADOW_MAP).Read(resname::LIGHT_COOKIE_ATLAS)
           .ReadWrite(resname::HDR);
    if (ctx.gpuOcclusionEnabled) {
        builder.Read(OCCLUSION_DRAW_ARGUMENTS).ReadBlackboardIfWritten(bbkey::OCCLUSION_ARGUMENTS_BUFFER);
        bbkey::DeclareOcclusionWorkspaceUse(builder);
    }
    if (ctx.waterMediumPlanned) {
        builder.Read(resname::WATER_MEDIUM_ATLAS).ReadBlackboardIfWritten(bbkey::WATER_MEDIUM_INVALIDATED);
    }
}

void DeferredForwardOpaquePass::RequestPipelines(PipelineRequestSink& sink, const RenderViewInputs& ctx) const
{
    // 不透明の Forward 描画とインスタンシング描画の PSO を要求する。
    RequestForwardRoutePipelines(sink, ctx, GeometryRoute::ForwardOpaque, false);
    RequestInstanceForwardPipelines(sink, ctx);
}

void DeferredForwardOpaquePass::Execute(PassResources&, const RenderViewInputs& ctx, RenderPassOutputs& out)
{
    // 不透明の Forward 描画を実行する。
    ExecuteDeferredForwardOpaquePass(ctx, out);
}

void ForwardTransparentPass::Setup(PassBuilder& builder, const RenderViewInputs& ctx) const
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

void ForwardTransparentPass::RequestPipelines(PipelineRequestSink& sink, const RenderViewInputs& ctx) const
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

void ForwardTransparentPass::Execute(PassResources&, const RenderViewInputs& ctx, RenderPassOutputs& out)
{
    // 透明な物の描画を実行する。
    ExecuteForwardTransparency(ctx, out, m_waterfalls);
}

void DeferredLightingPass::Setup(PassBuilder& builder, const RenderViewInputs& ctx) const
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
               .ReadBlackboardIfWritten(bbkey::RAY_REFLECTION_DISPATCHED)
               .ReadBlackboardIfWritten(bbkey::RAY_REFLECTION_RESULT);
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

void DeferredLightingPass::RequestPipelines(PipelineRequestSink& sink, const RenderViewInputs& ctx) const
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

void DeferredLightingPass::Execute(PassResources&, const RenderViewInputs& ctx, RenderPassOutputs& out)
{
    // ライティングを実行する。
    ExecuteDeferredLightingPass(ctx, out, m_reflectionSource);
}
}
