/// @file    MeshletDrawHelpers.cpp
/// @brief   メッシュレット描画のシェーダー状態 (所有者ごと) と、メッシュシェーダーの描画命令の準備・提出。
/// @author  Hasegawa Jin
/// @date    2026-10-10
#include <Graphics/Frame/Constants/PostProcessConstantsCB.hpp>
#include <Graphics/Frame/Passes/ViewCore.hpp>
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include "MeshletDrawInternal.hpp"
#include <Graphics/Features/Pipeline/Geometry/MeshletDrawHelpers.hpp>
#include <Graphics/Features/Pipeline/Geometry/MeshletDrawResources.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>

#include <Graphics/RHI/Shaders/IShader.hpp>
#include <Graphics/RHI/Resources/Buffers/IStructuredBuffer.hpp>
#include <Graphics/RHI/Geometry/Mesh.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include "../../../RHI/Commands/GpuCullDrawQueue.hpp"
#include <Core/Profiler/ProfileScope.hpp>
#include <Math/Geometry/Frustum.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <limits>

namespace fbzz::renderer {

using meshlet_draw_detail::BuildConstants;
using meshlet_draw_detail::ClusterPlan;
using meshlet_draw_detail::HasClusterLodMaterial;
using meshlet_draw_detail::HasMeaningfulFrustumClipping;
using meshlet_draw_detail::HasStandardPbrVariant;
using meshlet_draw_detail::MaterialGeometryParameter;
using meshlet_draw_detail::MeshletDrawBuild;
using meshlet_draw_detail::MeshletGeometryConstants;
using meshlet_draw_detail::PrepareClusterPages;
using meshlet_draw_detail::kMeshletMaximumDispatchGroups;
using meshlet_draw_detail::kMeshletMinimumTriangleCount;
using meshlet_draw_detail::kMinimumMeshletClippedFraction;

namespace {

MeshletDrawResources& StateFor(ResourceManager& resources)
{
    // この ResourceManager が持つメッシュレット描画の状態 (シェーダーや一時バッファ) を返す。無ければ作る。
    // シェーダーが再読み込みされて版が変わっていたら、古いシェーダーのハンドルを捨てて、読み直しを許す。
    MeshletDrawResources& state = resources.Lifetime().AcquireOwnedSystem<MeshletDrawResources>();

    // 状態は MeshletDrawResources が持つ。Reset では持ち主の ReleaseResources が状態を捨てるので、世代は比べない。
    const uint64_t shaderVersion = resources.Shaders().Version();
    if (state.shaderVersion != shaderVersion) {
        state.shaderVersion = shaderVersion;
        state.gbufferShader = {};
        state.shadowShader = {};
        state.maskedShadowShader = {};
        state.compactShader = {};
        state.resetShader = {};
        state.gbufferShaderAttempted = false;
        state.shadowShaderAttempted = false;
        state.maskedShadowShaderAttempted = false;
    }
    return state;
}

ResourceHandle<ShaderTag> MeshletShader(ResourceManager& resources, MeshletDrawResources& state,
                                         MeshletDrawPass pass)
{
    // パスの種類 (GBuffer・影・マスク付きの影) に合うメッシュシェーダーを返す。初回だけ読み込みを試し、結果は保存する。
    // 読み込めない、またはメッシュシェーダーでなければ、無効なハンドルを返す (呼び出し側は通常の描画へ戻す)。
    if (pass == MeshletDrawPass::SHADOW_MASKED) {
        if (!state.maskedShadowShaderAttempted) {
            state.maskedShadowShaderAttempted = true;
            state.maskedShadowShader = resources.Shaders().Load("Assets/Shaders/Pipeline/Shadow/AlphaShadowMesh.ms.hlsl");
        }
        const auto* shader = resources.Get(state.maskedShadowShader);
        return shader && shader->IsMeshShader() ? state.maskedShadowShader : ResourceHandle<ShaderTag>{};
    }
    bool& attempted = pass == MeshletDrawPass::GBUFFER
        ? state.gbufferShaderAttempted : state.shadowShaderAttempted;
    ResourceHandle<ShaderTag>& shader = pass == MeshletDrawPass::GBUFFER
        ? state.gbufferShader : state.shadowShader;
    if (!attempted) {
        attempted = true;
        shader = resources.Shaders().Load(pass == MeshletDrawPass::GBUFFER
            ? "Assets/Shaders/Pipeline/Deferred/GBufferMesh.ms.hlsl"
            : "Assets/Shaders/Pipeline/Shadow/ShadowMapMesh.ms.hlsl");
    }
    const IShader* shaderObject = resources.Get(shader);
    return shaderObject && shaderObject->IsMeshShader() ? shader : ResourceHandle<ShaderTag>{};
}

} // namespace

namespace {

/// @brief メッシュシェーダーで描く前提条件 (GPU の対応・候補の条件・視錐台カリングまたは強制) を満たすか。
bool CanTryMeshDraw(const IRendererInfo& info, const MeshletDrawRequest& request)
{
    if (!info.SupportsMeshShaders() || !IsMeshletDrawCandidate(request.item, request.skinned, request.pass)) {
        return false;
    }
    return request.forceMesh || request.frustumCullingEnabled;
}

/// @brief クラスター LOD を試すかを決め、スキニングや風の条件を満たさない組み合わせを弾く。
bool PlanClusters(const MeshletDrawRequest& request, const DrawCall& draw, ClusterPlan& plan)
{
    const auto* clusterView = request.clusterView;
    const auto& item = request.item;
    plan.tryClusters = clusterView && clusterView->width > 0 && clusterView->height > 0
        && draw.startIndex == 0 && draw.baseVertex == 0 && HasClusterLodMaterial(item);
    if (request.skinned && (!plan.tryClusters || !(clusterView->skinDisplacement >= 0.0f)
        || !std::isfinite(clusterView->skinDisplacement) || item.Geometry().skinningVertexBuffer != item.Geometry().vertexBuffer)) {
        return false;
    }
    plan.leafWindStrength = MaterialGeometryParameter(item.material, 68u);
    return std::isfinite(plan.leafWindStrength)
        && !(request.pass == MeshletDrawPass::GBUFFER && plan.leafWindStrength > 0.0f && !plan.tryClusters);
}

/// @brief 画面上の大きさから、要求するページの深さを決める。
/// @note 画面上で小さいメッシュは、浅い階層 (最小の詳細) だけで十分。誤差が画面の 0.5 画素未満ならば 0 (最も浅い階層)、そうでなければ全階層を要求する。
uint32_t DesiredPageDepth(const MeshletDrawRequest& request)
{
    const auto& cluster = *request.item.Geometry().clusterLod;
    const auto localToClip = request.clusterView->viewProjection * request.world;
    const auto center = localToClip * math::Vector4{cluster.streamBoundsCenter, 1.0f};
    const auto rowLength = [&](size_t row) {
        const float* values = localToClip.m[row];
        return math::Vector3{values[0], values[1], values[2]}.Length();
    };
    const float screenScale = (std::max)(rowLength(0) * request.clusterView->width, rowLength(1) * request.clusterView->height);
    const float depth = center.w - rowLength(3) * cluster.streamBoundsRadius;
    return depth > 1.0e-6f && screenScale * cluster.streamRootError / depth < 0.5f ? 0u : UINT32_MAX;
}

/// @brief ページ (ストリーミングされた詳細データ) を使う条件を満たすなら、ページを準備して描画命令へ結び付ける。使わない条件なら何もせず true。
/// @note 使うのは、クラスター LOD で、インスタンスなし・スキニングなし・アルファや風なしのときだけ。
bool PreparePagedClusters(ResourceManager& resources, IRenderResourceOperations& resourceOps, MeshletDrawResources& state,
                          const MeshletDrawRequest& request, MeshletDrawBuild& build)
{
    const auto& item = request.item;
    const bool usePages = build.plan.tryClusters && !request.instances && !request.skinned && item.material.alphaCutoff <= 0.0f
        && MaterialGeometryParameter(item.material, 64u) <= 0.0f && build.plan.leafWindStrength <= 0.0f
        && !request.forceMesh && !item.Geometry().clusterLod->streamPages.empty();
    if (!usePages) {
        return true;
    }
    build.paged = PrepareClusterPages(resources, resourceOps, state, item, DesiredPageDepth(request), build);
    return build.paged;
}

/// @brief メッシュレット (メッシュを小さな三角形の塊に分けたデータ) を用意する。クラスターで使えなければ、通常のメッシュレット分割を試す。
bool ResolveMeshletGeometry(ResourceManager& resources, const MeshletDrawRequest& request, MeshletDrawBuild& build)
{
    const auto& mesh = request.item.Geometry();
    auto& meshlets = resources.Buffers().Meshlets();
    build.clustered = build.plan.tryClusters && meshlets.Prepare(resources,
        {.vertexBuffer = mesh.vertexBuffer, .indexBuffer = mesh.indexBuffer, .vertexCount = mesh.vertexCount,
         .vertexStride = mesh.vertexStride, .indexCount = mesh.indexCount, .clusters = mesh.clusterLod.get(),
         .paged = build.paged},
        build.geometry);
    if (build.paged && !build.clustered) {
        return false;
    }
    if (build.clustered) {
        return true;
    }
    if (request.instances || request.skinned || request.pass == MeshletDrawPass::SHADOW_MASKED
        || (request.pass == MeshletDrawPass::GBUFFER && build.plan.leafWindStrength > 0.0f)) {
        return false;
    }
    if (mesh.indexCount < kMeshletMinimumTriangleCount * 3u) {
        return false;
    }
    return meshlets.Prepare(resources,
        {.vertexBuffer = mesh.vertexBuffer, .indexBuffer = mesh.indexBuffer, .vertexCount = mesh.vertexCount,
         .vertexStride = mesh.vertexStride, .indexCount = mesh.indexCount},
        build.geometry);
}

/// @brief メッシュレットのデータが、メッシュと一致して、起動のグループ数の上限内かを確かめ、
/// @note 頂点バッファとメッシュレットのデータが、実際に GPU 上で、想定したサイズ・ストライドを持つかも確かめる。
bool ValidateMeshletBuffers(ResourceManager& resources, const RenderMeshItem& item, const MeshletGeometry& geometry)
{
    const auto& mesh = item.Geometry();
    if (!geometry.blob.IsValid() || geometry.meshletCount == 0
        || geometry.meshletCount > kMeshletMaximumDispatchGroups
        || geometry.vertexCount != mesh.vertexCount || geometry.vertexStride != mesh.vertexStride
        || geometry.indexCount != mesh.indexCount) {
        return false;
    }
    BufferResourceMetadata vertexMetadata;
    BufferResourceMetadata blobMetadata;
    if (!resources.Buffers().GetMetadata(mesh.vertexBuffer, vertexMetadata)
        || !resources.Buffers().GetMetadata(geometry.blob, blobMetadata)
        || vertexMetadata.stride != mesh.vertexStride
        || blobMetadata.sizeBytes < static_cast<uint64_t>(geometry.meshletCount) * sizeof(MeshletDescriptor)) {
        return false;
    }
    const uint64_t vertexBytes = static_cast<uint64_t>(mesh.vertexCount) * mesh.vertexStride;
    return vertexBytes <= vertexMetadata.sizeBytes && vertexBytes <= std::numeric_limits<uint32_t>::max();
}

/// @brief クラスター LOD の場合の定数を設定する。画面上の誤差を判定する行列・ビューポートの大きさ・許容誤差 (1 画素) など。
/// @note 行列に非有限の値があれば false。
bool ApplyClusterConstants(const MeshletDrawRequest& request, const DrawCall& draw, MeshletDrawBuild& build)
{
    auto& constants = build.constants;
    const auto* clusterView = request.clusterView;
    const auto localToClip = clusterView->viewProjection * request.world;
    for (size_t row = 0; row < 4; ++row) {
        for (size_t column = 0; column < 4; ++column) {
            if (!std::isfinite(localToClip.m[row][column])) {
                return false;
            }
            constants.clusterClipRows[row][column] = localToClip.m[row][column];
        }
    }
    constants.clusterViewportHalfSize = {clusterView->width * 0.5f, clusterView->height * 0.5f};
    constants.clusterErrorPixels = 1.0f;
    constants.clusterNodeOffsetBytes = build.geometry.clusterNodeOffsetBytes;
    constants.nodeCount = build.pageConstants.nodeCount;
    constants.residentDepth = build.pageConstants.residentDepth;
    constants.windPadding = 2.0f * (std::max)(build.plan.leafWindStrength, 0.0f);
    if (request.instances) {
        constants.instanceMode = request.instances->indexedArguments.IsValid() ? 2u : 1u;
        constants.instanceCapacity = request.instances->capacity;
        constants.argumentIndex = request.instances->argumentIndex;
    }
    if (request.skinned) {
        constants.cullingEnabled = 0u;
        const auto& vp = clusterView->viewProjection;
        for (size_t row = 0; row < constants.clipPadding.size(); ++row) {
            constants.clipPadding[row] = math::Vector3{vp.m[row][0], vp.m[row][1], vp.m[row][2]}.Length()
                * clusterView->skinDisplacement;
        }
        constants.vertexSkinning = draw.vertexBuffer == request.item.Geometry().vertexBuffer ? 1u : 0u;
    }
    return true;
}

/// @brief 視錐台から、メッシュシェーダー用の定数を作る。視錐台が不正、またははみ出しが小さいメッシュは、通常の描画のほうが速いので false。
/// @note クラスター LOD や Hi-Z の定数もここで設定する。
bool BuildMeshConstants(ResourceManager& resources, const MeshletDrawRequest& request, const DrawCall& draw, MeshletDrawBuild& build)
{
    const auto& geometry = build.geometry;
    const math::Frustum frustum = math::Frustum::FromViewProjection(request.cullViewProjection);
    const bool validFrustum = BuildConstants(frustum, geometry.meshletCount,
        request.skinned && draw.vertexBuffer != request.item.Geometry().vertexBuffer ? sizeof(Vertex) : geometry.vertexStride,
        request.frustumCullingEnabled, build.constants);
    if (!request.forceMesh && (!validFrustum || (!build.clustered && !HasMeaningfulFrustumClipping(geometry, request.world, frustum)))) {
        return false;
    }
    // Hi-Z でクラスターを判定する行列は、細かさの選択に使う clusterView (描くカメラ) と分けて渡す。
    // Hi-Z を作った行列 (カメラは判定ビュー、影は光源) で投影しないと、深度の画素と候補の画素が食い違う。視錐台の平面も同じ行列から作っている。
    for (size_t row = 0; row < 4; ++row) {
        for (size_t column = 0; column < 4; ++column) {
            build.constants.cullViewProjection[row][column] = request.cullViewProjection.m[row][column];
        }
    }
    if (build.clustered && !ApplyClusterConstants(request, draw, build)) {
        return false;
    }
    // Hi-Z (階層的な深度) が使える GBuffer の描画では、他の物に隠れたクラスターも棄却できるよう、それを渡す。
    const auto* hierarchy = request.hierarchy;
    build.useHiZ = build.clustered && !request.skinned && request.pass == MeshletDrawPass::GBUFFER && hierarchy
        && hierarchy->reversedZ && hierarchy->width && hierarchy->height && resources.Get(hierarchy->depths);
    if (build.useHiZ) {
        build.constants.hizSize = {hierarchy->width, hierarchy->height};
    }
    return true;
}

/// @brief メッシュシェーダーと定数バッファを用意して、定数を書き込む。メッシュシェーダーを返す (用意できなければ無効なハンドル)。
ResourceHandle<ShaderTag> UploadMeshConstants(ResourceManager& resources, MeshletDrawResources& state,
                                              MeshletDrawPass pass, const MeshletGeometryConstants& constants)
{
    const ResourceHandle<ShaderTag> meshShader = MeshletShader(resources, state, pass);
    if (!meshShader.IsValid()) {
        return {};
    }
    if (!state.geometryConstants.IsValid()) {
        state.geometryConstants = resources.Buffers().CreateConstant(sizeof(MeshletGeometryConstants));
    }
    if (!state.geometryConstants.IsValid()) {
        return {};
    }
    resources.Update(state.geometryConstants, &constants, sizeof(constants));
    return meshShader;
}

/// @brief 通常の描画 (頂点・インデックスバッファ) の設定を外し、メッシュシェーダー用 (頂点を生のバッファで読む、メッシュレット表を結ぶ、起動するグループ数を指定) の設定に書き換える。
void ConfigureMeshCall(const MeshletDrawRequest& request, const DrawCall& draw, const MeshletDrawResources& state,
                       ResourceHandle<ShaderTag> meshShader, MeshletDrawBuild& build)
{
    auto& meshCall = build.meshCall;
    meshCall.vertexBuffer = {};
    meshCall.indexBuffer = {};
    meshCall.startIndex = 0;
    meshCall.baseVertex = 0;
    meshCall.shader = meshShader;
    meshCall.constantBuffers[cb::MESHLET_GEOMETRY] = state.geometryConstants;
    meshCall.instanceBuffer = build.constants.vertexSkinning ? draw.vsBuffers[VertexBufferIndex(vsSlot::BUFFER0)] : ResourceHandle<StructuredBufferTag>{};
    meshCall.vsBuffers = {};
    if (build.useHiZ) {
        meshCall.auxiliaryPsBuffers[AuxiliaryPixelBufferIndex(srv::MESHLET_HIZ_DRAW)] = request.hierarchy->depths;
    }
    if (request.instances) {
        meshCall.instanceBuffer = request.instances->rows;
    }
    meshCall.vsRawBuffers[VertexBufferIndex(vsSlot::BUFFER0)] = request.skinned ? draw.vertexBuffer : request.item.Geometry().vertexBuffer;
    meshCall.vsRawBuffers[VertexBufferIndex(vsSlot::BUFFER1)] = build.geometry.blob;
    meshCall.indirectArguments = {};
    meshCall.indirectArgumentOffset = 0;
    meshCall.indirectCommandCount = 1;
    meshCall.indirectInstanceOffset = false;
    meshCall.meshGroupCountX = build.geometry.meshletCount;
    meshCall.meshGroupCountY = 1;
    meshCall.meshGroupCountZ = 1;
    meshCall.topology = PrimitiveTopology::TRIANGLE_LIST;
}
} // namespace

bool TryPrepareMeshletDraw(ResourceManager& resources, const IRendererInfo& info, IRenderResourceOperations& resourceOps,
    const MeshletDrawRequest& request, DrawCall& inOut)
{
    // 描画命令を、メッシュシェーダー (メッシュレット単位で処理するシェーダー) で描く形へ書き換える。成功したら true。
    // 手順: (1) 使える条件の確認、(2) クラスター LOD のページ準備、(3) メッシュレットのデータ準備、(4) 視錐台などの定数作成、(5) 描画命令の書き換え。
    // 失敗した (false) 場合、呼び出し側は元の描画命令をそのまま使う。
    MeshletDrawBuild build;
    if (!CanTryMeshDraw(info, request) || !PlanClusters(request, inOut, build.plan)) {
        return false;
    }
    // 描画命令のコピーを作り、書き換える準備をする。
    MeshletDrawResources& state = StateFor(resources);
    build.meshCall = inOut;
    if (!PreparePagedClusters(resources, resourceOps, state, request, build)
        || !ResolveMeshletGeometry(resources, request, build)
        || !ValidateMeshletBuffers(resources, request.item, build.geometry)
        || !BuildMeshConstants(resources, request, inOut, build)) {
        return false;
    }
    const ResourceHandle<ShaderTag> meshShader = UploadMeshConstants(resources, state, request.pass, build.constants);
    if (!meshShader.IsValid()) {
        return false;
    }
    ConfigureMeshCall(request, inOut, state, meshShader, build);
    inOut = build.meshCall;
    return true;
}

namespace {

bool QueueCompactedMeshletDraw(const ViewCore& core, const DrawCall& draw, MeshletDrawPass pass,
    const DrawCall& fallback, const MeshletClusterInstances* instances)
{
    // GPU 側で「見えるメッシュレットだけ」を選び出し (コンパクション)、その数だけ間接描画 (描く数を GPU が決める描画) する、2 段の処理を積む。
    // 手順: (1) リセット用の Compute で出力をクリア、(2) 選別用の Compute でメッシュレットごとに可視判定して ID と数を書く、(3) その結果で描画。
    // 失敗した (false) 場合、呼び出し側は選別なしで描く。
    FBZZ_PROFILE_SCOPE("Meshlet::Compact");
    auto& resources = core.Resources();
    auto& state = StateFor(resources);
    // GPU が間接描画に対応していない、または候補が少なすぎる (32 未満) ときは、選別の費用に見合わないので使わない。
    if (!core.Info().SupportsIndirectDraw() || (!instances && draw.meshGroupCountX < 32u)) {
        return false;
    }
    // 選別の対象になるメッシュレットの数 (インスタンスがあれば掛け算)。
    const uint32_t candidates = draw.meshGroupCountX * (instances ? instances->capacity : 1u);
    if (!state.compactShader.IsValid()) {
        state.compactShader = resources.Shaders().Load("Assets/Shaders/Pipeline/ClusterMeshletCompact.cs.hlsl");
    }
    if (!state.resetShader.IsValid()) {
        state.resetShader = resources.Shaders().Load("Assets/Shaders/Pipeline/ClusterMeshletReset.cs.hlsl");
    }
    // 選別結果の置き場 (見えるメッシュレットの ID の並び)、間接描画の引数 (3 つの数) の置き場を用意する。
    const auto ids = state.compactIds.Acquire(resources, instances ? 1u + candidates * 2u : candidates, sizeof(uint32_t));
    const auto args = state.compactArguments.Acquire(resources, 1, 3 * sizeof(uint32_t));
    if (!state.compactShader.IsValid() || !state.resetShader.IsValid() || !ids.IsValid() || !args.IsValid()) {
        return false;
    }
    // リセット用の Compute の設定。
    ComputeCall reset;
    reset.shader = state.resetShader;
    reset.constantBuffers[cb::MESHLET_GEOMETRY] = draw.constantBuffers[cb::MESHLET_GEOMETRY];
    reset.uavBuffers[StructuredUavIndex(uav::MESHLET_DISPATCH)] = args;
    if (instances) {
        reset.uavBuffers[StructuredUavIndex(uav::MESHLET_VISIBLE)] = ids;
    }
    // 選別用の Compute の設定。カメラ・オブジェクトの定数、メッシュレットのデータ、(あれば) インスタンスや Hi-Z を読み、見えるものの ID を ids へ書く。
    ComputeCall compact;
    compact.shader = state.compactShader;
    compact.constantBuffers[cb::CAMERA] = draw.constantBuffers[cb::CAMERA];
    compact.constantBuffers[cb::OBJECT] = draw.constantBuffers[cb::OBJECT];
    compact.constantBuffers[cb::MESHLET_GEOMETRY] = draw.constantBuffers[cb::MESHLET_GEOMETRY];
    compact.srvRawBuffers[srv::MESHLET_RAW_DATA_CS] = draw.vsRawBuffers[VertexBufferIndex(vsSlot::BUFFER1)];
    compact.srvBuffers[srv::MESHLET_PAGE_TABLE_CS] = draw.auxiliaryPsBuffers[AuxiliaryPixelBufferIndex(srv::MESHLET_PAGE_TABLE)];
    if (instances) {
        compact.srvBuffers[srv::MESHLET_INSTANCE_ROWS] = instances->rows;
        compact.srvBuffers[srv::MESHLET_INSTANCE_IDS] = instances->ids;
        compact.srvBuffers[srv::MESHLET_INDEXED_ARGUMENTS] = instances->indexedArguments;
    } else if (pass == MeshletDrawPass::GBUFFER) {
        compact.srvBuffers[srv::MESHLET_HIZ] = draw.auxiliaryPsBuffers[AuxiliaryPixelBufferIndex(srv::MESHLET_HIZ_DRAW)];
    }
    compact.uavBuffers[StructuredUavIndex(uav::MESHLET_VISIBLE)] = ids;
    compact.uavBuffers[StructuredUavIndex(uav::MESHLET_DISPATCH)] = args;
    // 32 スレッドを 1 グループとして、全候補を覆うグループ数 (切り上げ)。
    compact.dispatchX = (candidates + 31u) / 32u;
    // 選別結果 (ids) と間接描画の引数 (args) を設定した描画命令を作り、選別と描画をまとめて登録する。
    DrawCall indirect = draw;
    indirect.meshletSelection = ids;
    indirect.indirectArguments = args;
    gpu_cull_detail::SubmitCullDraw(core.Commands(), resources, compact, indirect, fallback, &reset);
    return true;
}

void CountMeshletDraw(const ViewCore& core, RenderPassOutputs& out, const DrawCall& draw, MeshletDrawPass pass)
{
    // 描画の統計 (描画命令数・頂点数・三角形数、または影用の数) を加算する。
    if (pass == MeshletDrawPass::GBUFFER) {
        ++out.statsDrawCalls;
        out.statsVertexCount += DrawCallVertexCount(draw);
        out.statsTriangleCount += DrawCallTriangleCount(draw);
    } else {
        ++out.statsShadowDrawCalls;
        out.statsShadowTriangleCount += DrawCallTriangleCount(draw);
    }
}

} // namespace

ResourceHandle<ConstantBufferTag> MeshletWindFrame(const ViewCore& core)
{
    // メッシュレット描画で風の揺れに使う時間の定数バッファを返す。フレームごとに 1 回だけ時間を書き込み、同じフレームの描画で共有する。
    auto& resources = core.Resources();
    auto& state = StateFor(resources);
    if (!state.windFrame.IsValid()) {
        state.windFrame = resources.Buffers().CreateConstant(sizeof(PostProcCB));
    }
    if (state.windFrame.IsValid() && state.windFrameStamp != resources.Lifetime().FrameStamp()) {
        PostProcCB wind{};
        wind.time = core.PassInputs().time;
        resources.Update(state.windFrame, &wind, sizeof(wind));
        state.windFrameStamp = resources.Lifetime().FrameStamp();
    }
    return state.windFrame;
}

void SubmitMeshletDraw(const ViewCore& core, RenderPassOutputs& out, const DrawCall& draw, MeshletDrawPass pass)
{
    // メッシュレットの描画を送る。GPU 側の選別が使えればそれを積み、使えなければ通常の描画として送る (GBuffer か影かで統計の数え方が異なる)。
    if (QueueCompactedMeshletDraw(core, draw, pass, draw, nullptr)) {
        CountMeshletDraw(core, out, draw, pass);
    }
    else if (pass == MeshletDrawPass::GBUFFER) {
        SubmitCounted(core, out, draw);
    }
    else {
        SubmitCountedShadow(core, out, draw);
    }
}

bool TrySubmitInstancedClusterDraw(const ViewCore& core, RenderPassOutputs& out, const MeshletDrawRequest& request, const DrawCall& indexedDraw)
{
    const auto& item = request.item;
    const auto& instances = *request.instances;
    // 同じメッシュを多数並べたインスタンス (木々など) を、クラスター単位で GPU が選別して描く。使えない条件では false を返し、呼び出し側が通常の描画を行う。
    // 一時メモリを抑えるため、クラスター数 x インスタンス数の組み合わせが大きすぎるときは、この経路を使わず、既存の常駐メッシュの描画を保つ。
    constexpr uint32_t MAX_PAIR_CANDIDATES = 512u * 1024u;
    if (!item.Geometry().clusterLod || !instances.capacity || !core.Info().SupportsIndirectDraw()
        || !instances.rows.IsValid() || !instances.ids.IsValid()
        || item.Geometry().clusterLod->meshletCount > MAX_PAIR_CANDIDATES / instances.capacity) {
        return false;
    }
    auto draw = indexedDraw;
    if (!TryPrepareMeshletDraw(core.Resources(), core.Info(), core.ResourceOps(), request, draw)) {
        return false;
    }
    if (!QueueCompactedMeshletDraw(core, draw, request.pass, indexedDraw, &instances)) {
        return false;
    }
    CountMeshletDraw(core, out, indexedDraw, request.pass);
    return true;
}

} // namespace fbzz::renderer
