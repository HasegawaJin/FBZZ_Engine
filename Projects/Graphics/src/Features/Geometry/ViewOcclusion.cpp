/// @file    ViewOcclusion.cpp
/// @brief   ビュー単位の遮蔽判定 (照会) と、遮蔽物の登録・深度の描画・遮蔽カリングの準備。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Graphics/Features/Geometry/Surfaces/TerrainRasterResources.hpp>
#include <Graphics/Features/Geometry/MeshOcclusionResources.hpp>
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Features/Geometry/Effects/RibbonGeometry.hpp>
#include <Graphics/Features/Geometry/Lighting/ShadowConstants.hpp>
#include <Graphics/Features/Geometry/MaterialPipelines.hpp>
#include <Graphics/Features/Geometry/ViewOcclusion.hpp>
#include <Graphics/Frame/Passes/Blackboard/OcclusionBlackboardKeys.hpp>
#include <Graphics/RHI/Materials/Material.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include <Graphics/RHI/Geometry/GeometryRoute.hpp>
#include "MeshOccluderRaster.hpp"
#include "RenderScenePassHelpers.hpp"
#include <Graphics/Frame/Culling/OcclusionCuller.hpp>
#include <Graphics/Frame/Culling/GpuHiZ.hpp>
#include <Graphics/Features/Pipeline/Geometry/MeshletDrawHelpers.hpp>
#include <Graphics/Features/Geometry/Instancing/InstanceRenderPasses.hpp>
#include <Graphics/RHI/Resources/Buffers/DynamicBufferPool.hpp>
#include <Core/Profiler/ProfileScope.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/RHI/Geometry/Mesh.hpp>
#include <Graphics/Frame/Constants/CameraConstantsCB.hpp>
#include <Math/Geometry/Frustum.hpp>
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <map>
#include <Graphics/Features/Geometry/DeferredResources.hpp>
#include <Graphics/Frame/Passes/PassPartSource.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>

namespace fbzz::renderer {

using occluder_detail::MakeOcclusionFrameCB;
using occluder_detail::MeshOcclusionMaterial;
using occluder_detail::RasterMeshOccluder;
using occluder_detail::UsesClusteredDepth;
using occluder_detail::OcclusionCamera;
using occluder_detail::CaptureOcclusionView;
using occluder_detail::OccluderMeshScratch;

bool SupportsViewGpuOcclusion(const RenderViewInputs& ctx)
{
    // このビューで GPU による遮蔽判定 (GPU が深度の階層 Hi-Z を読んで見えない物を描かない) を使えるかを返す。
    // 遮蔽カリングが有効で、ワイヤーフレームではなく、間接描画 (GPU が描画命令を作る方式) に対応し、描画モードが GPU 駆動かメッシュシェーダーのときだけ真。
    const auto mode = ctx.settings.geometry.drawMode;
    return ctx.occlusionCullingEnabled && ctx.occlusionCuller && !ctx.settings.IsWireframe()
        && ctx.width != 0 && ctx.height != 0 && ctx.renderInputs && ctx.info.SupportsIndirectDraw()
        && (mode == GeometryDrawMode::GPU_INDIRECT || mode == GeometryDrawMode::MESH_SHADER)
        && (!ctx.renderInputs->items.empty() || HasTerrainHiZInstanceCandidates(ViewVisibility{ctx}));
}

bool IsViewOcclusionCurrent(const ViewVisibility& view)
{
    // PrepareViewOcclusion で作った遮蔽用の深度が、今の描画でも使ってよいかを調べる。
    // 準備のあとで、遮蔽器の初期化・描画データの差し替え・カメラや設定の変更が起きていたら偽を返す (古い深度で物を消してしまわないため)。
    const auto& occlusion = view.occlusion;
    const auto& prepared = occlusion.occlusionPrepared.scene;
    const auto& renderInputs = view.core.PassInputs().renderInputs;
    ResourceManager& resources = view.core.Resources();
    if (!view.culling.occlusionCullingEnabled || !occlusion.occlusionCuller || !prepared || !renderInputs) {
        return false;
    }

    // 遮蔽器が同じ物で、初期化の回数も変わっていないかを確かめる。
    // 初期化し直した遮蔽判定器や別のスナップショットの深度を再利用できないようにする。
    const bool sameCuller = occlusion.occlusionPrepared.culler == occlusion.occlusionCuller
        && occlusion.occlusionPrepared.cullerVersion == occlusion.occlusionCuller->GetDepthResetCount();
    if (!sameCuller) {
        return false;
    }
    // 描画データ (スナップショット) が準備時と同じ物か (同じ持ち主の同じオブジェクトか) を確かめる。
    const bool sameSnapshotOwner = prepared.get() == renderInputs.get()
        && !prepared.owner_before(renderInputs) && !renderInputs.owner_before(prepared);
    if (!sameSnapshotOwner) {
        return false;
    }
    // スナップショットの通し番号・シーンの世代・フレーム番号が準備時と同じかを確かめる。
    const bool sameSnapshotVersion = renderInputs->snapshotSerial == occlusion.occlusionPrepared.serial
        && renderInputs->sceneGeneration == occlusion.occlusionPrepared.sceneGeneration
        && renderInputs->frameStamp == occlusion.occlusionPrepared.frame;
    if (!sameSnapshotVersion) {
        return false;
    }
    // 資源の世代と資源のフレーム番号が同じで、視点と設定の写し (CaptureOcclusionView) も変わっていないかを確かめる。
    const bool sameResourceFrame = occlusion.occlusionPrepared.resourceEpoch.IsCurrent(resources)
        && resources.Lifetime().FrameStamp() == occlusion.occlusionPrepared.resourceFrame;
    if (!sameResourceFrame || CaptureOcclusionView(view) != occlusion.occlusionPrepared.view) {
        return false;
    }

    // パスごとの設定 (有効・無効、カリング可否、追加の読み取り) も、深度の内容を左右するので、準備時と同じ順序で比べる。
    // 実際に描画される遮蔽面はパス設定にも依存するため、同じ順序で設定を比較する。
    return view.graph.passOverrides == occlusion.occlusionPrepared.passOverrides;
}

bool IsViewOccluded(const ViewVisibility& view, const math::Vector3& center, float radius)
{
    // 球 (中心と半径) が、手前の不透明な面に完全に隠れているかを返す。深度が使えない状態なら「隠れていない」(偽) を返す。
    return IsViewOcclusionCurrent(view)
        && !view.occlusion.occlusionCuller->TestAndRaster(center, radius);
}

bool IsViewAabbOccluded(const ViewVisibility& view, const math::Matrix4& world,
    const math::Vector3& low, const math::Vector3& high, float worldMargin)
{
    // ローカル空間の箱 (AABB) をワールド行列で変換した範囲が、完全に隠れているかを返す。球より薄い物 (水面など) に向いた、より正確な判定。
    if (!IsViewOcclusionCurrent(view)) {
        return false;
    }
    if (low.x > high.x || low.y > high.y || low.z > high.z) {
        return false;
    }
    // ワールド行列の各行の絶対値と箱の半径から、ワールド空間で軸に平行な箱の半径 (extent) を求める。回転しても漏れなく囲うための標準的な計算。
    const auto center = world * math::Vector4{(low + high) * 0.5f, 1};
    const auto local = (high - low) * 0.5f;
    const auto extent = [&](int r) {
        return std::abs(world.m[r][0]) * local.x + std::abs(world.m[r][1]) * local.y + std::abs(world.m[r][2]) * local.z;
    };
    // 余白 (世代ごとの誤差を見込むカリング用の余白) を足して、箱を少し大きめにする。大きめなら「隠れている」と誤判定しにくい。
    const float padding = std::max(worldMargin, 0.0f) + std::max(view.culling.cullingBoundsPadding, 0.0f);
    const math::Vector3 extents{extent(0) + padding, extent(1) + padding, extent(2) + padding};
    const math::Vector3 origin{center.x, center.y, center.z};
    return !view.occlusion.occlusionCuller->TestAabb(origin - extents, origin + extents);
}

namespace {

/// @brief 深度だけで遮蔽物にできる静的なオブジェクトか (スキンド・風・LOD ディザー・範囲外の項目を除く)。
bool IsOpaqueOccluderObject(const ViewVisibility& visibility, const RenderInputs& scene, const RenderObject& object)
{
    if (!object.colorEligible || object.skinned || object.waterfallFarIndexStart || !MatchesView(visibility.core.CullingMask(), object)
        || object.lodDither != 0.0f || object.leafWindBoundsPadding != 0.0f) {
        return false;
    }
    return object.itemCount && object.firstItem < scene.items.size()
        && object.itemCount <= scene.items.size() - object.firstItem;
}

/// @brief 遮蔽深度の描画に要るシェーダーと定数バッファを、無ければ作る。1 つでも欠けたら false。
bool PrepareOccluderDepthResources(const ViewVisibility& visibility, MeshOcclusionResources& occlusion)
{
    const ViewCore& core = visibility.core;
    ResourceManager& resources = core.Resources();
    const bool isDeferred = core.Layout().isDeferred;
    const auto& common = core.Owner<CommonRenderResources>();
    if (!resources.Get(occlusion.opaqueOccluderDepthShader)) {
        occlusion.opaqueOccluderDepthShader = resources.Shaders().Load("Assets/Shaders/Pipeline/OpaqueOccluderDepth.hlsl");
    }
    if (isDeferred && !resources.Get(occlusion.opaqueOccluderMaterialCB)) {
        occlusion.opaqueOccluderMaterialCB = resources.Buffers().CreateConstant(96);
    }
    return resources.Get(occlusion.opaqueOccluderDepthShader) && resources.Get(common.frameCB)
        && resources.Get(common.objectCB)
        && !(isDeferred && (!resources.Get(core.Owner<DeferredResources>().gbufferShader)
            || !resources.Get(occlusion.opaqueOccluderMaterialCB)));
}

/// @brief オブジェクトが、見えていて画面上で十分大きい (遮蔽物にする価値がある) か。
bool IsLargeVisibleOccluder(const ViewVisibility& visibility, const RenderObject& object, const PerFrameCB& frame)
{
    const auto bounds = RenderBounds(visibility.culling, object);
    const auto clip = frame.viewProjection * math::Vector4{bounds.center, 1.0f};
    // 画面上の直径 (ピクセル) を概算し、小さい物は深度だけの描画の手間に見合わないので省く。
    // 遮蔽物にする最小の大きさ。画面上の直径で約 64 ピクセル。
    constexpr float MIN_OCCLUDER_PIXELS = 64.0f;
    const float diameter = bounds.radius * std::abs(frame.projection.m[1][1]) * static_cast<float>(visibility.core.Layout().height) / clip.w;
    return !(clip.w <= 0.0f || !std::isfinite(diameter) || diameter < MIN_OCCLUDER_PIXELS
        || EvaluateVisibility(CullingView(visibility), {bounds.center, bounds.radius, DrawDistance(visibility.culling, object)})
            != VisibilityResult::VISIBLE
        || IsViewOccluded(visibility, bounds.center, bounds.radius));
}

/// @brief 項目 1 件の深度描画コールを組み立てる。深度に使えない項目なら false。
bool BuildOccluderDraw(const ViewVisibility& visibility, MeshOcclusionResources& occlusion, const RenderObject& object,
                       const RenderMeshItem& item, DrawCall& draw)
{
    const ViewCore& core = visibility.core;
    ResourceManager& resources = core.Resources();
    const bool isDeferred = core.Layout().isDeferred;
    const auto* material = MeshOcclusionMaterial(visibility, item);
    if (!material || UsesClusteredDepth(visibility, object, item) || !material->shaderCapabilities.SupportsGBuffer()
        || (isDeferred && ResolveGeometryRoute(item.material.capabilities, true) != GeometryRoute::GBuffer)
        || !resources.Get(item.Geometry().vertexBuffer) || !resources.Get(item.Geometry().indexBuffer)) {
        return false;
    }
    // 風で揺れる材質は頂点が動くので、静的な深度として使えない。材質の定数の中身を読んで除く。
    float wind;
    std::memcpy(&wind, material->gbufferParams.data() + 68, sizeof(wind));
    if (wind != 0.0f) {
        return false;
    }
    // アルベド (色の基本となるテクスチャ) を使う材質なのに、そのテクスチャがまだ読み込めていなければ飛ばす。
    uint32_t textureMask;
    std::memcpy(&textureMask, material->gbufferParams.data() + 80, sizeof(textureMask));
    if ((textureMask & (1u << srv::ALBEDO)) != 0 && !resources.Get(material->textures[srv::ALBEDO])) {
        return false;
    }
    // 描画コール 1 件ぶんを組み立てる。頂点・インデックス・シェーダー・PSO と、カメラ・オブジェクト・材質の定数を渡す。
    draw.vertexBuffer = item.Geometry().vertexBuffer;
    draw.indexBuffer = item.Geometry().indexBuffer;
    draw.indexCount = item.Geometry().indexCount;
    draw.vertexCount = item.Geometry().vertexCount;
    draw.shader = occlusion.opaqueOccluderDepthShader;
    draw.pipelineState = MaterialPipeline(visibility, item.material);
    const auto& common = core.Owner<CommonRenderResources>();
    draw.constantBuffers[cb::CAMERA] = common.frameCB;
    draw.constantBuffers[cb::OBJECT] = common.objectCB;
    draw.textures[srv::ALBEDO] = material->textures[srv::ALBEDO];
    // Deferred では GBuffer 用の材質定数を専用バッファへ書く。Forward では材質自身の定数バッファを使う。
    if (isDeferred) {
        const auto params = MakeMarkedGBufferParams(*material);
        resources.Update(occlusion.opaqueOccluderMaterialCB, params.data(), params.size());
        draw.constantBuffers[cb::MATERIAL] = occlusion.opaqueOccluderMaterialCB;
        return true;
    }
    if (!resources.Get(material->shader) || !resources.Get(material->paramsBuffer)) {
        return false;
    }
    draw.constantBuffers[cb::MATERIAL] = material->paramsBuffer;
    return true;
}

} // namespace

bool DrawOpaqueOccluderDepth(const ViewVisibility& visibility, RenderPassOutputs& out)
{
    // 大きな不透明物を、遮蔽判定に使う深度として先に描く (深度だけを書く簡易パス)。
    // GPU の遮蔽判定は深度の階層 (Hi-Z) を読むので、その元になる深度を、見える大きな物だけで先に作っておく。1 つでも描けたら真を返す。
    const ViewCore& core = visibility.core;
    const auto scene = core.PassInputs().renderInputs;
    if (!scene || scene->items.empty() || !IsViewOcclusionCurrent(visibility)) {
        return false;
    }
    ResourceManager& resources = core.Resources();
    const bool isDeferred = core.Layout().isDeferred;
    const auto& common = core.Owner<CommonRenderResources>();
    // 必要なシェーダーと定数バッファを、無ければここで作る。1 つでも欠けたら描かずに終わる。
    auto& occlusion = resources.Lifetime().AcquireOwnedSystem<MeshOcclusionResources>();
    if (!PrepareOccluderDepthResources(visibility, occlusion)) {
        return false;
    }

    // カメラの定数 (ビュー行列や射影行列) を作って GPU へ書き込む。遮蔽の深度なので、遮蔽判定に使うカメラから見て描く。
    const auto frame = MakeOcclusionFrameCB(visibility);
    resources.Update(common.frameCB, &frame, sizeof(frame));
    // 描いた項目に印を付ける表を作る。後続の処理が、どの項目をすでに深度へ描いたかを知るために使う。
    auto& occluderItems = core.Res().Blackboard(bbkey::OCCLUDER_ITEMS);
    occluderItems.assign(scene->items.size(), false);
    bool submitted = false;
    // オブジェクトごとに、遮蔽物としてふさわしいかを調べる。スキンド・風で揺れる葉・LOD ディザー (距離で切り替える際の細かい点描の遷移) 中の物などは形が一定でないため除く。
    for (const auto& object : scene->Objects()) {
        if (!IsOpaqueOccluderObject(visibility, *scene, object) || !IsLargeVisibleOccluder(visibility, object, frame)) {
            continue;
        }
        const auto& first = scene->items[object.firstItem];
        if (!HasColorGeometry(first) || (isDeferred
            && ResolveGeometryRoute(first.material.capabilities, true) != GeometryRoute::GBuffer)) {
            continue;
        }
        // オブジェクトの定数 (ワールド行列など) を書き込み、項目ごとに描画コールを組み立てる。
        const auto constants = ObjectConstants(object);
        resources.Update(common.objectCB, &constants, sizeof(constants));
        for (uint32_t index = object.firstItem; index < object.firstItem + object.itemCount; ++index) {
            DrawCall draw;
            if (!BuildOccluderDraw(visibility, occlusion, object, scene->items[index], draw)) {
                continue;
            }
            if (!IsViewOcclusionCurrent(visibility)) {
                return false;
            }
            // 描画コールを提出し、この項目を描いたと記録する。
            SubmitCounted(core, out, draw);
            occluderItems[index] = true;
            submitted = true;
        }
    }
    return submitted;
}

GpuHiZ ReadViewGpuHiZ(const ViewVisibility& visibility)
{
    // GPU の遮蔽判定が読む Hi-Z (深度を縮小して階層にしたバッファ。遠い側の深度を代表値にして、粗く速く隠れ判定ができる) の情報を返す。
    // 遮蔽用の深度がまだ準備できていない・古いときは空の値を返す。
    const ViewCore& core = visibility.core;
    if (!visibility.occlusion.gpuOcclusionEnabled || !core.Res().Blackboard(bbkey::OCCLUDER_DEPTH_READY) || !IsViewOcclusionCurrent(visibility)) {
        return {};
    }
    return {core.Res().Blackboard(bbkey::OCCLUSION_HIZ_BUFFER), core.Layout().width, core.Layout().height, true};
}

namespace {

/// @brief このビューで、遮蔽の GPU 判定に回す通常メッシュの視錐台判定を GPU で行うか。
/// @note 候補集め (CPU で視錐台を見ない) とシェーダーの flags (MESH_CULL_FRUSTUM) は、必ずこの 1 つの式で揃える。
bool TestsFrustumOnGpu(const ViewVisibility& visibility)
{
    return visibility.culling.gpuFrustumCulling && visibility.culling.frustumCullingEnabled && visibility.core.Layout().cameraFrustum;
}

/// @brief 判定対象のメッシュ項目を、境界球とインデックス数の組として集める。
/// @note 視錐台を CPU で判定するときは、視錐台の外の物を先に除く。GPU で判定するときは、距離と極小物だけを見る。
/// @param[in] visibility このビューの可視性の部品の束。OCCLUSION_MESH_ARGUMENTS の対応表はブラックボードへ書く。
/// @param[in] scene 描画データ。
/// @param[out] candidates 集めた候補。
void CollectMeshOcclusionCandidates(const ViewVisibility& visibility, const RenderInputs& scene,
                                    std::vector<MeshOcclusionCandidate>& candidates)
{
    const ViewCore& core = visibility.core;
    auto& occlusionArguments = core.Res().Blackboard(bbkey::OCCLUSION_MESH_ARGUMENTS);
    occlusionArguments.assign(scene.items.size(), UINT32_MAX);
    core.Res().Blackboard(bbkey::OCCLUSION_COUNTED).assign(scene.Objects().size(), false);
    auto view = CullingView(visibility);
    if (TestsFrustumOnGpu(visibility)) {
        view.frustum = nullptr;
    }
    for (const auto& object : scene.Objects()) {
        if (!object.colorEligible || object.skinned || object.waterfallFarIndexStart
            || !MatchesView(core.CullingMask(), object) || object.leafWindBoundsPadding < 0.0f) {
            continue;
        }
        if (object.firstItem > scene.items.size() || object.itemCount > scene.items.size() - object.firstItem) {
            continue;
        }
        const auto bounds = RenderBounds(visibility.culling, object);
        if (bounds.radius <= 0.0f
            || EvaluateVisibility(view, {bounds.center, bounds.radius, DrawDistance(visibility.culling, object)}) != VisibilityResult::VISIBLE) {
            continue;
        }
        for (uint32_t index = object.firstItem; index < object.firstItem + object.itemCount; ++index) {
            const auto& item = scene.items[index];
            // 候補になった項目ごとに、候補の番号を occlusionArguments へ控える。描画側が、自分の項目の判定結果が何番目かを引くための対応表。
            if (!MeshOcclusionMaterial(visibility, item) || UsesClusteredDepth(visibility, object, item)) {
                continue;
            }
            occlusionArguments[index] = static_cast<uint32_t>(candidates.size());
            candidates.push_back({{bounds.center, bounds.radius}, item.Geometry().indexCount});
        }
    }
}

} // namespace

void WriteFrustumPlanes(const math::Frustum& frustum, MeshOcclusionView& view)
{
    // CPU の Frustum::IntersectsSphere が使う平面をそのまま渡し、GPU と CPU で同じ式・同じ値で判定させる。
    for (int index = 0; index < math::Frustum::PLANE_COUNT; ++index) {
        const auto plane = frustum.GetPlane(index);
        view.planes[index] = {plane.normal.x, plane.normal.y, plane.normal.z, plane.distance};
    }
}

ResourceHandle<StructuredBufferTag> DispatchMeshCull(IRenderContext& commands, ResourceManager& resources,
    MeshOcclusionView view, std::span<const MeshOcclusionCandidate> candidates,
    ResourceHandle<StructuredBufferTag> hierarchy, const std::function<bool()>& isCurrent)
{
    // シェーダーのスレッドグループの大きさ (1 グループ 64 スレッド)。候補数の上限は、Dispatch の X 方向のグループ数の上限 65535 から決まる。
    constexpr uint32_t GROUP_SIZE = 64;
    constexpr uint32_t MAX_CANDIDATES = 65535u * GROUP_SIZE;
    if (candidates.empty() || candidates.size() > MAX_CANDIDATES || !hierarchy.IsValid()) {
        return {};
    }
    const auto stillCurrent = [&isCurrent] { return !isCurrent || isCurrent(); };
    auto& occlusion = resources.Lifetime().AcquireOwnedSystem<MeshOcclusionResources>();
    // 判定用のシェーダーとビューの定数バッファを、無ければ作る。
    if (!resources.Get(occlusion.meshOcclusionShader)) {
        occlusion.meshOcclusionShader = resources.Shaders().Load("Assets/Shaders/Pipeline/MeshOcclusionCull.cs.hlsl");
    }
    if (!resources.Get(occlusion.meshOcclusionViewCB)) {
        occlusion.meshOcclusionViewCB = resources.Buffers().CreateConstant(sizeof(MeshOcclusionView));
    }
    if (!resources.Get(occlusion.meshOcclusionShader) || !resources.Get(occlusion.meshOcclusionViewCB)) {
        return {};
    }
    // 入力 (候補) と出力 (描画引数) のバッファをプールから借りる。借りている間に遮蔽用の深度が古くなっていないかも確かめる。
    const auto inputs = occlusion.meshOcclusionCandidates.Acquire(resources, candidates.size(), sizeof(MeshOcclusionCandidate));
    const auto arguments = occlusion.meshOcclusionArguments.Acquire(resources, candidates.size(), OCCLUSION_DRAW_ARGUMENT_STRIDE);
    if (!resources.Get(inputs) || !resources.Get(arguments) || !stillCurrent()) {
        return {};
    }
    // ビューの定数と候補を GPU へ書き込む。
    view.candidateCount = static_cast<uint32_t>(candidates.size());
    resources.Update(occlusion.meshOcclusionViewCB, &view, sizeof(view));
    resources.Update(inputs, candidates.data(), candidates.size_bytes());
    // コンピュートの呼び出しを組み立てる。候補と Hi-Z は読み取り (SRV)、描画引数は書き込み (UAV) として渡す。
    ComputeCall compute;
    compute.shader = occlusion.meshOcclusionShader;
    compute.constantBuffers[cb::MESH_OCCLUSION_VIEW] = occlusion.meshOcclusionViewCB;
    compute.srvBuffers[srv::CULL_CANDIDATES] = inputs;
    compute.srvBuffers[srv::TERRAIN_HIZ] = hierarchy;
    compute.uavBuffers[StructuredUavIndex(uav::MESH_OCCLUSION_ARGUMENTS)] = arguments;
    compute.dispatchX = (view.candidateCount + GROUP_SIZE - 1) / GROUP_SIZE;
    // Dispatch の後も条件が変わっていないときだけ、結果のバッファを返す。
    if (!commands.TryDispatch(compute, resources) || !stillCurrent()) {
        return {};
    }
    return arguments;
}

void CullOccludedMeshes(const ViewVisibility& visibility, const GpuHiZ& hierarchy)
{
    // GPU のコンピュートシェーダーで、各メッシュが Hi-Z の深度に隠れているかを一括で判定する。
    // gpuFrustumCulling が有効なら視錐台の判定も同じシェーダーで行い、CPU の候補集めでは視錐台を見ない。
    // 候補を集めて GPU へ送り、判定結果 (描画引数) を GPU バッファに書かせる。この結果は、描画側が間接描画の引数として使う。
    FBZZ_PROFILE_SCOPE("CullOccludedMeshes");
    const ViewCore& core = visibility.core;
    const auto scene = core.PassInputs().renderInputs;
    if (!scene || !hierarchy.depths.IsValid()) {
        return;
    }
    std::vector<MeshOcclusionCandidate> candidates;
    CollectMeshOcclusionCandidates(visibility, *scene, candidates);
    if (candidates.empty()) {
        return;
    }
    const auto frame = MakeOcclusionFrameCB(visibility);
    MeshOcclusionView view{frame.viewProjection};
    view.width = core.Layout().width;
    view.height = core.Layout().height;
    view.flags = MESH_CULL_OCCLUSION;
    if (TestsFrustumOnGpu(visibility)) {
        WriteFrustumPlanes(*core.Layout().cameraFrustum, view);
        view.flags |= MESH_CULL_FRUSTUM;
    }
    // 借りた後と Dispatch の後に、遮蔽用の深度がまだ有効か確かめる。成功したときだけ描画引数のバッファをブラックボードへ公開する。
    const auto arguments = DispatchMeshCull(core.Commands(), core.Resources(), view, candidates, hierarchy.depths,
        [&visibility] { return IsViewOcclusionCurrent(visibility); });
    if (arguments.IsValid()) {
        core.Res().Blackboard(bbkey::OCCLUSION_ARGUMENTS_BUFFER) = arguments;
    }
}

bool CullsFrustumOnGpu(const ViewVisibility& visibility, const RenderObject& object)
{
    // 物の項目がすべて GPU の判定結果 (描画引数) を持つときだけ、視錐台の判定を GPU に任せる。
    // 1 つでも外れた項目があると、その項目は通常の描画で視錐台の判定を受けないまま描かれるので、CPU で判定する。
    const ViewCore& core = visibility.core;
    if (!TestsFrustumOnGpu(visibility) || !core.Res().Blackboard(bbkey::OCCLUSION_ARGUMENTS_BUFFER).IsValid() || object.itemCount == 0) {
        return false;
    }
    const auto& occlusionArguments = core.Res().Blackboard(bbkey::OCCLUSION_MESH_ARGUMENTS);
    if (object.firstItem > occlusionArguments.size() || object.itemCount > occlusionArguments.size() - object.firstItem) {
        return false;
    }
    return std::all_of(occlusionArguments.begin() + object.firstItem, occlusionArguments.begin() + object.firstItem + object.itemCount,
        [](uint32_t row) { return row != UINT32_MAX; });
}

math::Matrix4 OcclusionViewProjection(const ViewVisibility& visibility)
{
    // 遮蔽深度 (DrawOpaqueOccluderDepth) と、そこから作る Hi-Z は、MakeOcclusionFrameCB のカメラ定数で描く。
    // Hi-Z を読む判定 (メッシュ・インスタンス) が同じ行列で候補を投影しないと、深度の画素と候補の画素がずれる。
    return MakeOcclusionFrameCB(visibility).viewProjection;
}

math::Frustum ViewCullingFrustum(const ViewVisibility& visibility)
{
    // 視錐台の判定は、通常はこのビューを描くカメラの錐台で行う。
    // 検証用の別カメラ (Scene View の Game Camera Culling) では、RenderSystem がそのカメラから作った錐台をビューに置くので、それを使う。
    const ViewCore& core = visibility.core;
    const Camera* occlusionCamera = visibility.occlusion.occlusionCamera;
    if (!occlusionCamera) {
        return math::Frustum::FromViewProjection(core.GetCamera().GetGpuViewProjection());
    }
    if (core.Layout().cameraFrustum) {
        return *core.Layout().cameraFrustum;
    }
    return math::Frustum::FromViewProjection(occlusionCamera->GetGpuViewProjection());
}

bool BindMeshOcclusionArguments(const ViewVisibility& visibility, RenderPassOutputs& out, const RenderInputs& scene, size_t index,
    ResourceHandle<StructuredBufferTag> arguments, DrawCall& draw)
{
    const ViewCore& core = visibility.core;
    // 遮蔽判定の結果 (描画引数) を、描画コールの間接引数として結び付ける。
    // 結果が無い項目や、深度が古い場合は偽を返し、呼び出し側は通常の描画へ戻る。
    if (!arguments.IsValid() || core.PassInputs().renderInputs.get() != &scene) {
        return false;
    }
    const auto& occlusionArguments = core.Res().Blackboard(bbkey::OCCLUSION_MESH_ARGUMENTS);
    if (index >= occlusionArguments.size() || occlusionArguments[index] == UINT32_MAX || !IsViewOcclusionCurrent(visibility)) {
        return false;
    }
    const auto& item = scene.items[index];
    // 間接描画の引数バッファと、その中での位置 (バイト) を設定する。GPU が書いた個数・インスタンス数で描かれる。
    draw.indirectArguments = arguments;
    draw.indirectArgumentOffset = uint64_t{occlusionArguments[index]} * OCCLUSION_DRAW_ARGUMENT_STRIDE;
    // 同じオブジェクトを 1 回だけ「GPU に任せた物」として統計に数える。
    auto& counted = core.Res().Blackboard(bbkey::OCCLUSION_COUNTED);
    if (item.Geometry().objectIndex < counted.size() && !counted[item.Geometry().objectIndex]) {
        counted[item.Geometry().objectIndex] = true;
        ++out.statsGpuVisibilityUnknownObjects;
    }
    return true;
}

namespace {

/// @brief 準備の途中で、遮蔽器が準備を始めた時のままかを確かめる見張り。
/// @note 資源の取得などで待ちが入ると、その間に別のビューが同じ遮蔽器を初期化する場合がある。
struct OcclusionCullerGuard {
    RenderViewInputs& ctx; ///< 描画の文脈。
    OcclusionCuller* culler; ///< 準備を始めた遮蔽器。
    uint64_t version; ///< 準備を始めた時の深度リセット回数。

    /// @brief 同じ遮蔽器が、リセットされずに残っているか。
    bool Same() const { return ctx.occlusionCuller == culler && culler->GetDepthResetCount() == version; }
};

/// @brief 資源の確認結果。LOST は確認中に遮蔽器が変わったことを表す。
enum class OccluderReady { LOST, MISSING, READY };

/// @brief 資源が使えるかを確かめる。Get は CPU 描画の完了待ちを伴うことがあるので、その直後に遮蔽器の同一性も確かめる。
template<class Handle>
OccluderReady CheckOccluderReady(const OcclusionCullerGuard& guard, const Handle& handle)
{
    const bool ready = guard.ctx.resources.Get(handle) != nullptr;
    if (!guard.Same()) {
        return OccluderReady::LOST;
    }
    return ready ? OccluderReady::READY : OccluderReady::MISSING;
}

/// @brief メッシュ項目 1 つを遮蔽物として登録する。遮蔽器が変わったら false (準備を打ち切る)。
bool RegisterMeshOccluder(const OcclusionCullerGuard& guard, const OcclusionPasses& passes, const RenderObject& object,
                          const RenderMeshItem& item, OccluderMeshScratch& meshScratch)
{
    auto& ctx = guard.ctx;
    if (!HasColorGeometry(item) || item.Geometry().indexCount == 0 || item.Geometry().vertexCount == 0) {
        return true;
    }
    const auto route = ResolveGeometryRoute(item.material.capabilities, ctx.isDeferred);
    const bool gbuffer = route == GeometryRoute::GBuffer;
    if (route == GeometryRoute::ForwardTransparent || (gbuffer ? !passes.meshGBuffer : !passes.meshForward)) {
        return true;
    }
    const auto& material = item.material;
    if (!IsOpaqueBlend(material.capabilities.blend) || material.depthBias != 0
        || material.depthBiasSlope != 0 || !HasOpaqueOccluderCoverage(ctx.settings.plan, object, material)) {
        return true;
    }
    const auto bounds = RenderBounds(ctx, object);
    if (EvaluateVisibility(CullingView(ViewVisibility{ctx}), {bounds.center, bounds.radius, DrawDistance(ctx, object)})
        != VisibilityResult::VISIBLE) {
        return true;
    }
    // 内接球の半径が無い (0 以下) 形状は、三角形を直接書き込む。内接球がある形状は、下で球として登録する。
    const auto shader = gbuffer ? ReadPart<DeferredResources>(ctx).gbufferShader : material.shader;
    const float interior = item.Geometry().occluderRadius;
    if (interior <= 0) {
        RasterMeshOccluder(ViewVisibility{ctx}, object, item, bounds, shader, meshScratch);
        return guard.Same();
    }
    // Get は CPU 描画の完了待ちを伴うことがある。被覆を確かめられない候補と、画面外の候補には呼ばない。
    // 頂点・インデックス・シェーダーの順に確かめ、1 つでも欠けた物は登録しない。
    const auto vertexState = CheckOccluderReady(guard, item.Geometry().vertexBuffer);
    if (vertexState != OccluderReady::READY) {
        return vertexState == OccluderReady::MISSING;
    }
    const auto indexState = CheckOccluderReady(guard, item.Geometry().indexBuffer);
    if (indexState != OccluderReady::READY) {
        return indexState == OccluderReady::MISSING;
    }
    const auto shaderState = CheckOccluderReady(guard, shader);
    if (shaderState != OccluderReady::READY) {
        return shaderState == OccluderReady::MISSING;
    }
    // 頂点・インデックス・シェーダーがそろった物だけ、内接球で遮蔽物として登録する (同時に自分が隠れているかも判定される)。
    guard.culler->TestAndRaster(bounds.center, bounds.radius, interior);
    return true;
}

/// @brief 通常メッシュを遮蔽物として登録していく。遮蔽器が変わったら false。
bool RegisterMeshOccluders(const OcclusionCullerGuard& guard, const OcclusionPasses& passes, const RenderInputs& input)
{
    // 作業用配列と、射影の縮尺 (画面上の大きさの概算に使う) を用意する。
    OccluderMeshScratch meshScratch;
    meshScratch.projectionScaleY = std::abs(OcclusionCamera(ViewVisibility{guard.ctx}).GetProjectionMatrix().m[1][1]);
    for (const auto& object : input.Objects()) {
        if (!object.colorEligible || !MatchesView(guard.ctx.cullingMask, object)) {
            continue;
        }
        if (object.firstItem > input.items.size() || object.itemCount > input.items.size() - object.firstItem) {
            continue;
        }
        for (uint32_t i = object.firstItem; i < object.firstItem + object.itemCount; ++i) {
            if (!RegisterMeshOccluder(guard, passes, object, input.items[i], meshScratch)) {
                return false;
            }
        }
    }
    return true;
}

} // namespace

void PrepareViewOcclusion(RenderViewInputs& ctx, OcclusionPasses passes)
{
    // フレームの描画準備で、ビューの遮蔽用の深度画像を作り直す。地形・メッシュの遮蔽物を CPU の低解像度深度へ書き、後続の可視判定がそれを使う。
    // 最後に「この準備は今のビューに有効」と記録する (IsViewOcclusionCurrent が参照する)。
    // 前回の準備結果を捨て、遮蔽器があって有効なときだけ続ける。
    ctx.occlusionPrepared.scene.reset();
    ctx.occlusionPrepared.culler = nullptr;
    auto* const culler = ctx.occlusionCuller;
    if (!culler || !ctx.occlusionCullingEnabled) {
        return;
    }
    FBZZ_PROFILE_SCOPE("ViewOcclusion::Prepare");
    // 遮蔽器の深度画像を、遮蔽判定に使うカメラで初期化する。検証用の別カメラには描画の TAA ジッターを掛けない。
    if (ctx.occlusionCamera) {
        culler->Reset(*ctx.occlusionCamera);
    } else {
        culler->Reset(ctx.camera, ctx.taaJitterNdcX, ctx.taaJitterNdcY);
    }
    const uint64_t cullerVersion = culler->GetDepthResetCount();
    // 資源の取得などで待ちが入ると、その間に別のビューが同じ遮蔽器を初期化する場合がある。そのたびに、遮蔽器が準備を始めた時のままかを確かめる。
    const OcclusionCullerGuard guard{ctx, culler, cullerVersion};
    const auto sameCuller = [&guard] { return guard.Same(); };
    ctx.occlusionPrepared.cullerVersion = cullerVersion;
    const auto input = ctx.renderInputs;
    if (!input || ctx.settings.IsWireframe()) {
        return;
    }
    // 準備の条件 (描画データ・通し番号・視点・設定・資源の世代) を記録する。IsViewOcclusionCurrent が後で照合する。
    ctx.occlusionPrepared.scene = input;
    ctx.occlusionPrepared.serial = input->snapshotSerial;
    ctx.occlusionPrepared.sceneGeneration = input->sceneGeneration;
    ctx.occlusionPrepared.frame = input->frameStamp;
    ctx.occlusionPrepared.view = CaptureOcclusionView(ViewVisibility{ctx});
    ctx.occlusionPrepared.passOverrides = ctx.settings.graph.passOverrides;
    ctx.occlusionPrepared.resourceEpoch = ctx.resources.Lifetime().CurrentEpoch();
    ctx.occlusionPrepared.resourceFrame = ctx.resources.Lifetime().FrameStamp();
    auto& terrainRaster = ctx.resources.Lifetime().AcquireOwnedSystem<TerrainRasterResources>();
    if (!sameCuller()) {
        return;
    }
    // 地形が深度を描くパスを使うなら、地形の遮蔽物を先に書き込む。
    // 地形の遮蔽は描くカメラの視点で組んであるので、検証用の別カメラで判定するときは載せない。
    const bool terrainEnabled = !ctx.occlusionCamera
        && (ctx.isDeferred ? passes.terrainGBuffer : passes.terrainForward);
    const auto terrainShader = ctx.isDeferred ? terrainRaster.terrainGBufferShader : terrainRaster.terrainShader;
    const bool terrainReady = terrainEnabled && ctx.resources.Get(terrainShader);
    if (!sameCuller()) {
        return;
    }
    if (terrainReady) {
        RasterTerrainOccluders(ViewVisibility{ctx});
        if (!sameCuller()) {
            return;
        }
    }
    FBZZ_PROFILE_SCOPE("ViewOcclusion::Meshes");
    // 次に、通常メッシュを遮蔽物として登録していく。
    if (!RegisterMeshOccluders(guard, passes, *input)) {
        return;
    }
    if (ctx.occlusionPrepared.scene == input && ctx.renderInputs == input
        && sameCuller()) {
        ctx.occlusionPrepared.culler = culler;
    }
}

} // namespace fbzz::renderer
