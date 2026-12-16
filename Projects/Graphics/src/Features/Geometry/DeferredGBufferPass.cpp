/// @file    DeferredGBufferPass.cpp
/// @brief   Deferred の GBuffer パス (不透明メッシュの材質・法線・深度の書き込み) と、深度のコピーパスの実行。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>
#include <Graphics/Frame/Passes/ViewCore.hpp>
#include <Graphics/Features/Geometry/Lighting/ShadowResources.hpp>
#include <Graphics/Features/Geometry/DeferredResources.hpp>
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include "DeferredPassInternal.hpp"
#include "RenderScenePassHelpers.hpp"
#include "Lighting/StencilShadowVolume.hpp"
#include <Graphics/RHI/Geometry/GeometryRoute.hpp>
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
#include <Graphics/Frame/Passes/PassPartSource.hpp>
namespace fbzz::renderer {

using deferred_detail::MeshEntry;

namespace {
/// GBuffer パス 1 回ぶんの共有状態。メッシュ項目ごとの描画関数が、同じ値を読み書きするためにまとめる。
struct GBufferPassState {
    const GeometryDrawParts& parts;                       ///< 描画先・設定・環境・資源を読む部品の束。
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
bool CanCullFrustumOnGpu(const ViewVisibility& visibility, const RenderObject& object, bool skinned, bool hasOcclusionArguments)
{
    const GeometrySettings& geometry = visibility.geometry;
    const ViewCore& core = visibility.core;
    return !hasOcclusionArguments && !skinned && object.boundsRadius > 0 && object.lodDither == 0
        && (geometry.drawMode == GeometryDrawMode::GPU_INDIRECT
            || geometry.drawMode == GeometryDrawMode::GPU_INSTANCE_INDIRECT) && geometry.gpuInstancing
        && core.Info().SupportsIndirectDraw() && core.Resources().Get(core.Owner<DeferredResources>().gbufferInstancedShader);
}

/// スキンド (骨で変形する) 項目が描けるか。材質が有効で、変形済み・準備済みの頂点か、頂点シェーダーでスキニングできる頂点が要る。
bool CanDrawSkinnedItem(const DeferredResources& deferred, const RenderMeshItem& item)
{
    const auto& geometry = item.Geometry();
    return item.material.valid && (geometry.preparedSkinning || geometry.deformedVertexBuffer.IsValid()
        || (geometry.skinningVertexBuffer.IsValid() && deferred.gbufferSkinnedShader.IsValid()));
}

/// GBuffer へ描くメッシュ項目を集める。見えない物 (カリングで外れる物)、GBuffer の経路ではない材質は除く。
std::vector<MeshEntry> CollectGBufferQueue(const GBufferPassState& s, bool skinned)
{
    const ViewVisibility& visibility = s.parts.visibility;
    const ViewCore& core = visibility.core;
    auto& out = s.out;
    std::vector<MeshEntry> queue;
    for (const auto& object : s.input.Objects()) {
        if (object.skinned != skinned || !object.colorEligible || !MatchesView(core.CullingMask(), object)) {
            continue;
        }
        if (!skinned) {
            const auto& item = s.input.items[object.firstItem];
            if (!HasColorGeometry(item) || renderer::ResolveGeometryRoute(item.material.capabilities, true)
                != renderer::GeometryRoute::GBuffer) {
                continue;
            }
            ++out.stats.totalObjects;
        }
        // GPU インスタンシングか、遮蔽の GPU 判定が視錐台も見るときは、CPU は視錐台で落とさない。
        const bool gpuFrustum = CanCullFrustumOnGpu(visibility, object, skinned, s.arguments.IsValid()) || CullsFrustumOnGpu(visibility, object);
        if (!IsRenderObjectVisible(visibility, out, object, gpuFrustum)) {
            continue;
        }
        for (uint32_t i = object.firstItem; i < object.firstItem + object.itemCount; ++i) {
            const auto& item = s.input.items[i];
            if (!item.visible || !item.Geometry().indexBuffer.IsValid() ||
                renderer::ResolveGeometryRoute(item.material.capabilities, true) != renderer::GeometryRoute::GBuffer) {
                continue;
            }
            if (skinned && !CanDrawSkinnedItem(core.Owner<DeferredResources>(), item)) {
                continue;
            }
            queue.push_back({ &object, &item, (object.sortPosition - core.GetCamera().m_position).LengthSq(),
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
bool BindGBufferGeometry(const DeferredResources& deferred, const MeshEntry& entry, bool skinned, DrawCall& dc)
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
    dc.shader = UsesVertexSkinning(item, skinned) ? deferred.gbufferSkinnedShader : deferred.gbufferShader;
    if (skinned && item.Geometry().deformedVertexBuffer.IsValid()) {
        dc.deformationSource = item.Geometry().skinningVertexBuffer;
    }
    return true;
}

/// PSO・カメラ・材質の定数を設定する。材質の定数は、前の項目と値が同じなら同じバッファを使い続け、違うときだけ溜まったバッチを出して中身を更新する。
void BindGBufferMaterial(GBufferPassState& s, InstanceBatcher& batcher, const MeshEntry& entry, DrawCall& dc)
{
    const auto& material = entry.item->material;
    const ViewCore& core = s.parts.visibility.core;
    dc.pipelineState = MaterialPipeline(s.parts.visibility, material);
    dc.constantBuffers[cb::CAMERA] = core.Owner<CommonRenderResources>().frameCB;
    if (!material.valid) {
        return;
    }
    const auto& params = entry.params;
    if (!s.parameterBuffer.IsValid() || params != s.boundParameters) {
        batcher.Flush();
        s.parameterBuffer = material.directGBufferParams && params == material.gbufferParams
            && core.Resources().Get(material.paramsBuffer) ? material.paramsBuffer
            : renderer::ResourceHandle<renderer::ConstantBufferTag>{};
        if (!s.parameterBuffer.IsValid()) {
            core.Resources().Update(s.materialCB, params.data(), params.size());
            s.parameterBuffer = s.materialCB;
        }
        s.boundParameters = params;
    }
    dc.constantBuffers[cb::MATERIAL] = s.parameterBuffer;
}

/// 骨のパレット・風の定数・拡張グラフィックスの定数・材質のテクスチャを描画コールへ結び付ける。
void BindGBufferObjectInputs(const GeometryDrawParts& parts, const MeshEntry& entry, bool skinned, DrawCall& dc)
{
    // 頂点シェーダーでスキニングするなら、骨のパレットを渡す。葉が風で揺れる物には、風の定数も渡す。
    if (UsesVertexSkinning(*entry.item, skinned)) {
        dc.constantBuffers[cb::SKINNING] = entry.object->skinningPalette;
        BindGpuBonePalette(dc, *entry.object);
    }
    if (entry.object->leafWindBoundsPadding > 0.0f) {
        dc.constantBuffers[cb::POSTPROC] = MeshletWindFrame(parts.visibility.core);
    }
    dc.constantBuffers[cb::ADVANCED_GRAPHICS] = parts.view.advancedGraphicsCB;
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
    const ViewCore& core = s.parts.visibility.core;
    auto& out = s.out;
    batcher.Flush();
    const auto constants = ObjectConstants(*entry.object);
    const auto objectCB = core.Owner<CommonRenderResources>().objectCB;
    core.Resources().Update(objectCB, &constants, sizeof(constants));
    dc.constantBuffers[cb::OBJECT] = objectCB;
    (void)BindMeshOcclusionArguments(s.parts.visibility, out, s.input, itemIndex, s.arguments, dc);
    SubmitCounted(core, out, dc);
    batcher.InvalidateObjectConstants();
    return true;
}

/// メッシュシェーダー経路なら、メッシュレット (メッシュを小さな塊に分けた物) として描けるかを試す。描けるならその描画を提出して true。
bool TrySubmitGBufferMeshlet(GBufferPassState& s, InstanceBatcher& batcher, const MeshEntry& entry, bool skinned, size_t itemIndex,
    const DrawCall& dc)
{
    const ViewVisibility& visibility = s.parts.visibility;
    const ViewCore& core = visibility.core;
    auto& out = s.out;
    // メッシュ選択が失敗してもインスタンスが Hi-Z を使う場合、初期描画項目はインデックス付きの面を保持する。
    const bool seeded = s.occluderDepthReady && core.PassInputs().renderInputs.get() == &s.input
        && itemIndex < s.occluderItems.size() && s.occluderItems[itemIndex];
    if (seeded || visibility.geometry.drawMode != GeometryDrawMode::MESH_SHADER) {
        return false;
    }
    renderer::DrawCall meshCall = dc;
    const bool clusterEligible = CanUseGBufferClusterLod(*entry.object, *entry.item);
    auto objectClusterView = s.clusterView;
    if (skinned) {
        objectClusterView.skinDisplacement = entry.object->skinClusterDisplacement;
    }
    // メッシュレットの視錐台判定と Hi-Z の投影は判定ビューの行列で行う (見えるか)。クラスターの細かさの選択は clusterView (描くカメラ) で行う (見え方)。
    const MeshletDrawRequest meshRequest{visibility.culling.cullingView.viewProjection, entry.object->world, MeshletDrawPass::GBUFFER,
        *entry.item, skinned, visibility.culling.frustumCullingEnabled, false,
        clusterEligible ? &objectClusterView : nullptr, &s.clusterHierarchy};
    if (!TryPrepareMeshletDraw(core.Resources(), core.Info(), core.ResourceOps(), meshRequest, meshCall)) {
        return false;
    }
    batcher.Flush();
    const renderer::PerObjectCB objectConstants = ObjectConstants(*entry.object);
    const auto objectCB = core.Owner<CommonRenderResources>().objectCB;
    core.Resources().Update(objectCB, &objectConstants, sizeof(objectConstants));
    meshCall.constantBuffers[cb::OBJECT] = objectCB;
    SubmitMeshletDraw(core, out, meshCall, MeshletDrawPass::GBUFFER);
    batcher.InvalidateObjectConstants();
    return true;
}

/// 並べたメッシュ項目 1 つについて、描画コールを組み立てて提出する (またはバッチ処理器へ追加する)。
/// 遮蔽判定の引数があれば間接描画、メッシュシェーダー経路ならメッシュレット、どちらでもなければバッチ処理器へ追加して、同じ設定のものをまとめて描く。
void SubmitGBufferEntry(GBufferPassState& s, InstanceBatcher& batcher, const MeshEntry& entry, bool skinned)
{
    renderer::DrawCall dc;
    if (!BindGBufferGeometry(s.parts.visibility.core.Owner<DeferredResources>(), entry, skinned, dc)) {
        return;
    }
    BindGBufferMaterial(s, batcher, entry, dc);
    BindGBufferObjectInputs(s.parts, entry, skinned, dc);
    const size_t itemIndex = entry.item - s.input.items.data();
    if (TrySubmitGBufferIndirect(s, batcher, entry, itemIndex, dc)
        || TrySubmitGBufferMeshlet(s, batcher, entry, skinned, itemIndex, dc)) {
        return;
    }
    // どの経路にもならなかった項目は、バッチ処理器へ追加する。
    const auto bounds = RenderBounds(s.parts.visibility.culling, *entry.object);
    batcher.Add(dc, ObjectConstants(*entry.object), {bounds.center.x, bounds.center.y, bounds.center.z,
        bounds.radius > 0 ? bounds.radius : -1.0f});
}

/// 通常のメッシュとスキンド (骨で変形する) メッシュを、別々の組として集め、並べ、インスタンシングのバッチ処理器を通して提出する。
void DrawGBufferMeshes(GBufferPassState& state, const DeferredResources& deferred)
{
    // 材質の値が同じ項目は、同じ定数バッファ (b2 のスロット) を共有して使う。前のグループの描画を確定してから中身を書き換えないと、描画前に値が変わってしまう。
    // 整列済みの値グループは b2 を共有する。ビュー所有の代替バッファを更新する前に前グループの描画を確定し、キューの更新が入力バイト列を所有する。
    // ネイティブ Submit は後続の順序付き更新より先に CB の内容を転送領域へ写す。材質スロットのバッファは変更しない。
    /// @see Docs/design/runtime-workset-optimization.md GBuffer材質の同値共有。
    // 通常のメッシュと、スキンド (骨で変形する) メッシュを別々の組として処理する。
    const ViewVisibility& visibility = state.parts.visibility;
    for (bool skinned : { false, true }) {
        auto queue = CollectGBufferQueue(state, skinned);
        SortGBufferQueue(queue, skinned);
        // インスタンシングのバッチ処理器を用意する。同じ設定の描画を溜めて、まとめて 1 回で描く。
        const auto gpuFrustum = math::Frustum::FromViewProjection(state.frame.viewProjection);
        InstanceBatcher batcher(visibility, state.out, deferred.gbufferShader,
            visibility.geometry.gpuInstancing ? deferred.gbufferInstancedShader : renderer::ResourceHandle<renderer::ShaderTag>{}, false, &gpuFrustum);
        // 並べたメッシュ項目ごとに、描画コールを組み立てて提出する。
        for (const auto& entry : queue) {
            SubmitGBufferEntry(state, batcher, entry, skinned);
        }
        batcher.Flush();
    }
}
}

/// @name GBuffer パス
void RecordGBufferPass(const GBufferPassInputs& in, RenderPassOutputs& out)
{
    // GBuffer パス。Deferred 描画で、不透明なメッシュの色・法線・粗さなどを、画面と同じ大きさの複数のテクスチャ (GBuffer) へ書き込む。
    // 後のライティングパスが GBuffer を読み、画素ごとに光を計算する。フレームの描画の前半で 1 回実行される。
    const GeometryDrawParts parts{in.core, in.view, in.environment, in.access, in.screenSpace};
    const ViewVisibility& visibility = parts.visibility;
    const ViewCore& core = in.core;
    const RenderViewLayout& layout = core.Layout();
    ResourceManager& resources = core.Resources();
    const auto& common = core.Owner<CommonRenderResources>();
    const auto& deferred = core.Owner<DeferredResources>();
    const auto sceneOwner = core.PassInputs().renderInputs;
    const auto& input = sceneOwner ? *sceneOwner : SceneInput(core.PassInputs());
    // GPU の遮蔽判定を使うビューでは、判定結果の描画引数と、遮蔽物を描いた項目の表を取り出しておく。使わないビューでは空の表を使う。
    const bool gpuOcclusion = visibility.occlusion.gpuOcclusionEnabled;
    const auto arguments = layout.isDeferred && gpuOcclusion
        ? core.Res().Blackboard(bbkey::OCCLUSION_ARGUMENTS_BUFFER) : ResourceHandle<StructuredBufferTag>{};
    // GPU 遮蔽の作業領域は、遮蔽を使うビューだけが引く。項目ごとのループの外で 1 度だけ参照を取る。
    const std::vector<uint32_t> noArguments;
    const std::vector<bool> noItems;
    GBufferPassState state{parts, out, input, arguments,
        gpuOcclusion ? core.Res().Blackboard(bbkey::OCCLUSION_MESH_ARGUMENTS) : noArguments,
        gpuOcclusion ? core.Res().Blackboard(bbkey::OCCLUDER_ITEMS) : noItems};
    state.occluderDepthReady = gpuOcclusion && core.Res().Blackboard(bbkey::OCCLUDER_DEPTH_READY);
    // 描き込み先を GBuffer に切り替え、全チャンネルを 0 で消去する。前フレームの内容が残らないようにするため。
    core.Commands().SetRenderTarget(core.Res().Target(resname::GBUFFER), resources);
    core.Commands().Clear({ 0.0f, 0.0f, 0.0f, 0.0f });
    // カメラの定数 (ビュー・射影行列、TAA ジッター) を作る。メッシュシェーダー経路では、クラスターの LOD 判定に使うビュー情報も用意する。
    const Camera& camera = core.GetCamera();
    state.frame = MakeCameraFrameCB(camera, layout.taaJitterNdcX, layout.taaJitterNdcY);
    if (visibility.geometry.drawMode == GeometryDrawMode::MESH_SHADER) {
        state.clusterView = {camera.GetGpuProjectionMatrix() * state.frame.view, layout.width, layout.height};
        // クラスターの遮蔽判定は、Hi-Z を作った判定ビューの行列 (MeshletDrawRequest::cullViewProjection) で Hi-Z を読む。
        if (layout.isDeferred) {
            state.clusterHierarchy = ReadViewGpuHiZ(visibility);
        }
    }
    // フレーム・ライト・影の定数を GPU へ書き込む。後の描画コールは、これらを定数バッファとして読む。
    resources.Update(common.frameCB, &state.frame, sizeof(state.frame));
    resources.Update(common.lightCB, &core.PassInputs().Lighting().lightData, sizeof(renderer::LightConstantsCB));
    UpdateShadowConstants(core, in.shadow);
    UpdatePunctualShadowConstants(core, in.shadow);
    // GBuffer シェーダーが無ければ描けない。材質定数用の 96 バイトの定数バッファも無ければ作る。
    if (!deferred.gbufferShader.IsValid()) {
        return;
    }
    auto& materialCB = in.view.gbufferMaterialCB;
    if (!resources.Get(materialCB)) {
        materialCB = resources.Buffers().CreateConstant(96);
    }
    state.materialCB = materialCB;
    if (!resources.Get(materialCB)) {
        return;
    }
    DrawGBufferMeshes(state, deferred);
    // 最後に、インスタンシングで描くメッシュの GBuffer 描画を実行する。Hi-Z (遮蔽判定用の深度の階層) があればそれを使って隠れた物を省く。
    const auto hierarchy = layout.isDeferred ? ReadViewGpuHiZ(visibility) : GpuHiZ{};
    if (hierarchy.depths.IsValid()) {
        ExecuteInstanceGBuffer(parts, out, hierarchy);
    }
    else {
        ExecuteInstanceGBuffer(parts, out);
    }
}

void ExecuteDeferredDepthCopyPass(const ViewCore& core, const CommonRenderResources& common)
{
    // GBuffer が持つ深度を、HDR バッファの深度へ複写する。Deferred の途中で、Forward 描画の物が GBuffer の物と正しく前後関係を判定できるようにするため。
    auto& renderer  = core.Commands();
    auto& resources = core.Resources();

    // hdrRT をクリア (カラー・深度を最遠 = Reversed-Z の 0 にリセット) してから GBuffer 深度を転写する。
    // この深度は Sky (DEPTH_SKY) と DeferredForwardOpaque (DEPTH_ON) が参照する。
    // HDR バッファの色と深度を初期化してから、全画面の三角形 (頂点 3 つで画面全体を覆う描き方) で深度を書き写す。
    renderer.SetRenderTarget(core.Res().Target(resname::HDR), resources);
    ClearForCamera(renderer, core.GetCamera());

    if (!common.depthCopyShader.IsValid() || !core.Res().Target(resname::GBUFFER).IsValid()) {
        return;
    }

    renderer::DrawCall dc;
    dc.shader        = common.depthCopyShader;
    dc.pipelineState = common.defaultPSO;
    dc.vertexCount   = 3;
    dc.textures[srv::DEPTH]   = resources.RenderTargets().GetDepthTexture(core.Res().Target(resname::GBUFFER));
    renderer.Submit(dc, resources);
}

} // namespace fbzz::renderer
