/// @file    GeometryPassHelpers.cpp
/// @brief   Graphics の共通 PSO・定数バッファとビュー単位の遮蔽準備。
/// @author  Hasegawa Jin
/// @date    2026-09-21
#include <Graphics/Features/Geometry/Surfaces/TerrainRasterResources.hpp>
#include <Graphics/Features/Geometry/MeshOcclusionResources.hpp>
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Features/Geometry/Effects/RibbonGeometry.hpp>
#include <Graphics/Features/Geometry/Lighting/ShadowConstants.hpp>
#include <Graphics/Features/Geometry/MaterialPipelines.hpp>
#include <Graphics/Features/Geometry/ViewOcclusion.hpp>
#include <Graphics/Frame/Passes/Blackboard/OcclusionBlackboardKeys.hpp>
#include <Graphics/RHI/Materials/Material.hpp>
#include "GeometryPipelineRequests.hpp"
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
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <map>
namespace fbzz::renderer {
namespace {
std::array<uint32_t, 96> CaptureOcclusionView(const RenderPassContext& ctx)
{
    // 遮蔽判定 (オクルージョンカリング: 手前の物に隠れて見えない物を描かない処理) の準備時点の「視点と設定」を、96 個の uint32 の配列へ写し取る。
    // 後で IsViewOcclusionCurrent が今の値と見比べ、準備した後にカメラや設定が変わっていないか (深度画像がまだ使えるか) を判定する。
    // float は bit_cast で整数にそのまま移すので、1 ビットでも違えば「別の視点」と判定される。
    std::array<uint32_t, 96> result{};
    size_t offset = 0;
    // float を整数のビット列へ変えて、配列へ順に書き込む小さな関数。
    const auto put = [&](float value) { result[offset++] = std::bit_cast<uint32_t>(value); };
    const auto& camera = ctx.camera;
    // カメラの位置・回転・画角・クリップ距離・TAA ジッター (時間方向のアンチエイリアス用に毎フレームずらす画素の微小量)・カリング距離などを順に書く。
    for (float value : {camera.m_position.x, camera.m_position.y, camera.m_position.z,
        camera.m_rotation.x, camera.m_rotation.y, camera.m_rotation.z, camera.m_rotation.w,
        camera.m_fovY, camera.m_aspect, camera.m_near, camera.m_far, camera.m_orthoHeight,
        ctx.taaJitterNdcX, ctx.taaJitterNdcY, ctx.cullingBoundsPadding, ctx.cullMaxDistance,
        ctx.smallObjectScreenHeight, ctx.cullProjScaleY,
        ctx.cullCameraForward.x, ctx.cullCameraForward.y, ctx.cullCameraForward.z}) {
        put(value);
    }
    // レイヤーごとの描画距離の上限も、結果に影響するので含める。
    for (float distance : ctx.cullLayerDistances) {
        put(distance);
    }
    // 視錐台 (カメラに見える空間を囲む 6 枚の平面) の各平面を、法線と距離で書く。視錐台が無いときは、位置を進めるだけで 0 のままにする。
    if (ctx.cameraFrustum) {
        for (int index = 0; index < math::Frustum::PLANE_COUNT; ++index) {
            const auto plane = ctx.cameraFrustum->GetPlane(index);
            put(plane.normal.x);
            put(plane.normal.y);
            put(plane.normal.z);
            put(plane.distance);
        }
    } else {
        offset += math::Frustum::PLANE_COUNT * 4;
    }
    // 解像度・投影方式・描画設定などの整数値を書く。
    result[offset++] = ctx.cullingMask;
    result[offset++] = ctx.width;
    result[offset++] = ctx.height;
    result[offset++] = static_cast<uint32_t>(camera.m_projection);
    result[offset++] = static_cast<uint32_t>(ctx.settings.pipeline);
    result[offset++] = static_cast<uint32_t>(ctx.settings.geometryDrawMode);
    result[offset++] = static_cast<uint32_t>(ctx.settings.rasterGeometryMode);
    result[offset++] = static_cast<uint32_t>(ctx.settings.viewMode);
    // 真偽値の設定は、1 ビットずつ 1 つの整数へ詰める (視錐台カリング・遮蔽カリング・Deferred かどうか等)。
    result[offset++] = static_cast<uint32_t>(ctx.frustumCullingEnabled)
        | (static_cast<uint32_t>(ctx.occlusionCullingEnabled) << 1)
        | (static_cast<uint32_t>(ctx.hasLayerCullDistances) << 2)
        | (static_cast<uint32_t>(ctx.cullDistanceSpherical) << 3)
        | (static_cast<uint32_t>(ctx.cullOrthographic) << 4)
        | (static_cast<uint32_t>(ctx.isDeferred) << 5)
        | (static_cast<uint32_t>(ctx.cameraFrustum != nullptr) << 6)
        | (static_cast<uint32_t>(ctx.waterMediumPlanned) << 7);
    return result;
}

/// @brief GPU の遮蔽判定シェーダーへ渡す、候補メッシュ 1 件ぶんの入力。HLSL 側の構造体と同じ並びで、32 バイト固定。
struct MeshOcclusionCandidate {
    math::Vector4 bounds;  ///< ワールド空間の境界球 (xyz=中心、w=半径)。
    uint32_t indexCount;  ///< メッシュのインデックス数。
    uint32_t padding[3]{};  ///< GPU 構造体の 16 バイト境界へ合わせる詰め物。
};
static_assert(sizeof(MeshOcclusionCandidate) == 32);

/// @brief GPU の遮蔽判定シェーダーへ渡す、ビュー全体の定数。ビュー射影行列と、深度画像の大きさ、候補数を持つ。80 バイト固定。
struct MeshOcclusionView {
    math::Matrix4 viewProjection;  ///< オクルージョン判定に使うビュー射影行列。
    uint32_t width, height, candidateCount, padding = 0;  ///< 深度バッファの幅・高さ [px]、候補数と詰め物。
};
static_assert(sizeof(MeshOcclusionView) == 80);

const RenderMaterial* MeshOcclusionMaterial(const RenderPassContext& ctx, const RenderMeshItem& item)
{
    // このメッシュ項目の材質が、遮蔽判定用の深度を作る対象として使えるかを調べ、使えるなら材質を返し、使えないなら nullptr を返す。
    // 描画経路 (GBuffer か Forward か) と、そのパスが有効かを調べる。透明な物や、不透明でない・深度バイアスのある材質は遮蔽物にしない。
    const auto route = ResolveGeometryRoute(item.material.capabilities, ctx.isDeferred);
    if (route != GeometryRoute::GBuffer && route != GeometryRoute::ForwardOpaque) {
        return nullptr;
    }
    const auto& material = item.material;
    if (!HasColorGeometry(item) || !item.Geometry().indexCount) {
        return nullptr;
    }

    // 対象にできるのは、通常の不透明描画と同じ標準シェーダーで深度を作れる材質だけ。深度バイアス (深度のずらし) がある材質は、深度がずれて判定が狂うので除く。
    // 遮蔽用の深度を通常の不透明描画と同じ標準シェーダーで作れる材質に限る。
    const bool standardOpaqueMaterial = material.valid && IsOpaqueBlend(material.capabilities.blend)
        && material.shaderCapabilities.vertex == ShaderVertexContract::STANDARD_SURFACE
        && material.shaderCapabilities.HasStandardGeometry();
    if (!standardOpaqueMaterial) {
        return nullptr;
    }
    const bool hasDepthBias = material.depthBias != 0 || material.depthBiasSlope != 0.0f;
    if (hasDepthBias) {
        return nullptr;
    }
    return &material;
}

bool UsesClusteredDepth(const RenderPassContext& ctx, const RenderObject& object, const RenderMeshItem& item)
{
    // このメッシュ項目が、クラスター LOD (メッシュを小さな塊 (クラスター) に分け、距離に応じて粗さを変える方式) の GBuffer 経路で描かれるかを返す。
    // この経路の深度は別の処理が作るので、ここでの深度の描画からは外す。
    return ctx.settings.geometryDrawMode == GeometryDrawMode::MESH_SHADER && ctx.frustumCullingEnabled
        && ctx.isDeferred && ctx.info.SupportsMeshShaders()
        && ResolveGeometryRoute(item.material.capabilities, true) == GeometryRoute::GBuffer
        && CanUseGBufferClusterLod(object, item);
}

/// @brief 1 つのビューで、通常メッシュから遮蔽物として検査する三角形数の上限。超えた分は読み取らず、処理時間が際限なく増えないようにする。
constexpr size_t MESH_OCCLUDER_TRIANGLE_BUDGET = 100000;

/// @brief 遮蔽物のメッシュを読み取るときの作業用配列をまとめた構造体。ビュー内で使い回し、物ごとにメモリを確保し直さないようにする。
struct OccluderMeshScratch {
    std::vector<Vertex> vertices; ///< 通常描画用の頂点バッファからコピーしたローカル頂点。
    std::vector<uint32_t> indices; ///< 通常描画用のインデックスバッファからコピーした三角形の添字。
    std::vector<math::Vector3> worldPositions; ///< この遮蔽物のワールド空間へ変換した頂点 [m]。
    float projectionScaleY = 0.0f; ///< 現在の射影行列がビュー空間の Y に掛ける係数の絶対値。
    size_t remainingTriangles = MESH_OCCLUDER_TRIANGLE_BUDGET; ///< このビューで通常メッシュから検査できる残り三角形数。
};

/// @note 作成時の不変バッファだけを使い、別版の境界で更新済み頂点を採用しない。
bool HasInitialOccluderBuffers(ResourceManager& resources, const RenderMeshItem& item)
{
    // 頂点・インデックスのバッファが、作成時のまま変わっていない CPU から読める静的バッファかを確かめる。
    // GPU が書き換えるバッファや、内容が更新された (版番号が 1 でない) バッファは、描画と同じ形状とは限らないので採用しない。
    BufferResourceMetadata vertexMetadata{};
    BufferResourceMetadata indexMetadata{};
    if (!resources.Buffers().GetMetadata(item.Geometry().vertexBuffer, vertexMetadata)
        || !resources.Buffers().GetMetadata(item.Geometry().indexBuffer, indexMetadata)) {
        return false;
    }
    const bool readableVertices = vertexMetadata.live && vertexMetadata.cpuReadable && !vertexMetadata.gpuWritable
        && !vertexMetadata.indexBuffer && vertexMetadata.contentVersion == 1
        && vertexMetadata.stride == sizeof(Vertex)
        && vertexMetadata.sizeBytes >= size_t{item.Geometry().vertexCount} * sizeof(Vertex);
    const bool readableIndices = indexMetadata.live && indexMetadata.cpuReadable && !indexMetadata.gpuWritable
        && indexMetadata.indexBuffer && indexMetadata.contentVersion == 1
        && indexMetadata.sizeBytes >= size_t{item.Geometry().indexCount} * sizeof(uint32_t);
    return readableVertices && readableIndices;
}

/// @brief 開いた不透明メッシュから、通常描画と同じ頂点列・添字を取り出す。
/// @param[in,out] resources 描画用バッファの所有者。読み取り前後の内容版を照合する。
/// @param[in] item 通常描画が参照する資源と描画個数。
/// @param[in,out] scratch このビューで再利用する配列と三角形予算。
/// @return 実描画と同じ読み取り可能な形状を取得できたときだけ true。
bool ReadOccluderMesh(ResourceManager& resources, const RenderMeshItem& item, OccluderMeshScratch& scratch)
{
    // 遮蔽物にする静的メッシュの頂点とインデックスを、GPU 用バッファから CPU の配列へ読み戻す。
    // 三角形の数や頂点の形式を検査し、読み取りの前後でバッファが変わっていないことも確かめる。
    const size_t triangleCount = item.Geometry().indexCount / 3;
    if (triangleCount == 0 || item.Geometry().indexCount % 3 != 0 || triangleCount > scratch.remainingTriangles
        || item.Geometry().vertexCount > item.Geometry().indexCount || item.Geometry().vertexStride != sizeof(Vertex) || item.Geometry().vertexPositionOffset != 0
        || !HasInitialOccluderBuffers(resources, item)) {
        return false;
    }
    // 先に三角形の予算を減らす。読み取りに失敗しても予算は戻さないので、失敗が続いても全体の作業量が上限を超えない。
    // 読み取り失敗を含め、ビュー全体で調べるバッファ量が予算を超えないようにする。
    scratch.remainingTriangles -= triangleCount;
    scratch.vertices.resize(item.Geometry().vertexCount);
    scratch.indices.resize(item.Geometry().indexCount);
    // 頂点バッファとインデックスバッファの内容を、CPU 側の配列へコピーする。
    const auto* vertices = resources.Get(item.Geometry().vertexBuffer);
    if (!vertices || !vertices->CopyData(0, scratch.vertices.size() * sizeof(Vertex), scratch.vertices.data())) {
        return false;
    }
    const auto* indices = resources.Get(item.Geometry().indexBuffer);
    if (!indices || !indices->CopyData(0, scratch.indices.size() * sizeof(uint32_t), scratch.indices.data())) {
        return false;
    }
    return HasInitialOccluderBuffers(resources, item);
}

/// @brief 内接球のない静的メッシュから、CPU の色パスが描く面の深度を登録する。
void RasterMeshOccluder(RenderPassContext& ctx, const RenderObject& object, const RenderMeshItem& item,
    const WorldBounds& bounds, ResourceHandle<ShaderTag> shader, OccluderMeshScratch& scratch)
{
    // 内接球 (形状の内側にぴったり収まる球。無い形状もある) を持たない静的メッシュを、CPU 描画の深度画像へ三角形として直接書き込む (ラスタライズ)。
    // 十分に大きい物だけを対象にし、書いた深度は後続の可視判定 (TestAndRaster) で「隠れているか」の判定に使われる。
    // CPU 描画モードで遮蔽器があり、滝ではない物だけを対象にする。
    auto* const culler = ctx.occlusionCuller;
    if (!culler || ctx.settings.geometryDrawMode != GeometryDrawMode::CPU || object.waterfallFarIndexStart != 0) {
        return;
    }
    if (!std::isfinite(bounds.radius) || bounds.radius <= 0) {
        return;
    }
    // ワールド行列の最終行が (0,0,0,1) の「アフィン変換」(平行移動・回転・拡大のみ) の物だけを扱う。透視を含む行列では頂点の変換が単純にできないため。
    const auto& lastWorldRow = object.world.m[3];
    const bool affineWorld = lastWorldRow[0] == 0 && lastWorldRow[1] == 0 && lastWorldRow[2] == 0 && lastWorldRow[3] == 1;
    if (!affineWorld) {
        return;
    }

    // 画面上の大きさ (深度画像のセル数) を概算する。小さすぎる物はセルをほとんど埋められないので、三角形の予算を大きい遮蔽物へ回す。
    // ごく小さい投影はセルを十分に埋めにくいため、大きい遮蔽物へ三角形予算を使う。
    const float viewDepth = math::Vector3::Dot(bounds.center - ctx.camera.m_position, ctx.cullCameraForward);
    const float nearestDepth = IsOrthographicProjection(ctx.camera.m_projection)
        ? 1.0f : std::max(viewDepth - bounds.radius, ctx.camera.m_near);
    // 遮蔽物として登録する最小の大きさ。深度画像のセルで約 8 個ぶん。
    constexpr float MIN_OCCLUDER_CELLS = 8.0f;
    const float diameter = bounds.radius * scratch.projectionScaleY * OcclusionCuller::kHeight / nearestDepth;
    if (!std::isfinite(diameter) || diameter < MIN_OCCLUDER_CELLS) {
        return;
    }

    // 資源の取得では待ちが入り、その間に別のビューが同じ遮蔽器を初期化 (深度を消去) する場合がある。初期化の回数を前後で比べ、変わっていたら書き込まない。
    // 資源の解決中に別ビューが同じ遮蔽器を初期化した場合、そこへ書き込まない。
    const uint64_t depthResetCount = culler->GetDepthResetCount();
    if (!ctx.resources.Get(shader) || !ReadOccluderMesh(ctx.resources, item, scratch)) {
        return;
    }
    if (ctx.occlusionCuller != culler || culler->GetDepthResetCount() != depthResetCount) {
        return;
    }

    // 頂点をワールド空間へ変換し、三角形を深度画像へ書き込む。
    scratch.worldPositions.resize(scratch.vertices.size());
    std::transform(scratch.vertices.begin(), scratch.vertices.end(), scratch.worldPositions.begin(),
        [&](const Vertex& vertex) { return (object.world * math::Vector4{vertex.position, 1.0f}).XYZ(); });
    culler->RasterIndexedTriangles(scratch.worldPositions, scratch.indices, item.material.doubleSided);
}
} // namespace

bool SupportsViewGpuOcclusion(const RenderPassContext& ctx)
{
    // このビューで GPU による遮蔽判定 (GPU が深度の階層 Hi-Z を読んで見えない物を描かない) を使えるかを返す。
    // 遮蔽カリングが有効で、ワイヤーフレームではなく、間接描画 (GPU が描画命令を作る方式) に対応し、描画モードが GPU 駆動かメッシュシェーダーのときだけ真。
    const auto mode = ctx.settings.geometryDrawMode;
    return ctx.occlusionCullingEnabled && ctx.occlusionCuller && !ctx.settings.IsWireframe()
        && ctx.width != 0 && ctx.height != 0 && ctx.renderInputs && ctx.info.SupportsIndirectDraw()
        && (mode == GeometryDrawMode::GPU_INDIRECT || mode == GeometryDrawMode::MESH_SHADER)
        && (!ctx.renderInputs->items.empty() || HasTerrainHiZInstanceCandidates(ctx));
}

bool IsViewOcclusionCurrent(const RenderPassContext& ctx)
{
    // PrepareViewOcclusion で作った遮蔽用の深度が、今の描画でも使ってよいかを調べる。
    // 準備のあとで、遮蔽器の初期化・描画データの差し替え・カメラや設定の変更が起きていたら偽を返す (古い深度で物を消してしまわないため)。
    const auto& prepared = ctx.occlusionPreparedScene;
    if (!ctx.occlusionCullingEnabled || !ctx.occlusionCuller || !prepared || !ctx.renderInputs) {
        return false;
    }

    // 遮蔽器が同じ物で、初期化の回数も変わっていないかを確かめる。
    // 初期化し直した遮蔽判定器や別のスナップショットの深度を再利用できないようにする。
    const bool sameCuller = ctx.occlusionPreparedCuller == ctx.occlusionCuller
        && ctx.occlusionPreparedCullerVersion == ctx.occlusionCuller->GetDepthResetCount();
    if (!sameCuller) {
        return false;
    }
    // 描画データ (スナップショット) が準備時と同じ物か (同じ持ち主の同じオブジェクトか) を確かめる。
    const bool sameSnapshotOwner = prepared.get() == ctx.renderInputs.get()
        && !prepared.owner_before(ctx.renderInputs) && !ctx.renderInputs.owner_before(prepared);
    if (!sameSnapshotOwner) {
        return false;
    }
    // スナップショットの通し番号・シーンの世代・フレーム番号が準備時と同じかを確かめる。
    const bool sameSnapshotVersion = ctx.renderInputs->snapshotSerial == ctx.occlusionPreparedSerial
        && ctx.renderInputs->sceneGeneration == ctx.occlusionPreparedSceneGeneration
        && ctx.renderInputs->frameStamp == ctx.occlusionPreparedFrame;
    if (!sameSnapshotVersion) {
        return false;
    }
    // 資源の世代と資源のフレーム番号が同じで、視点と設定の写し (CaptureOcclusionView) も変わっていないかを確かめる。
    const bool sameResourceFrame = ctx.occlusionPreparedResourceEpoch.IsCurrent(ctx.resources)
        && ctx.resources.Lifetime().FrameStamp() == ctx.occlusionPreparedResourceFrame;
    if (!sameResourceFrame || CaptureOcclusionView(ctx) != ctx.occlusionPreparedView) {
        return false;
    }

    // パスごとの設定 (有効・無効、カリング可否、追加の読み取り) も、深度の内容を左右するので、準備時と同じ順序で比べる。
    // 実際に描画される遮蔽面はパス設定にも依存するため、同じ順序で設定を比較する。
    if (ctx.settings.passOverrides.size() != ctx.occlusionPreparedPassOverrides.size()) {
        return false;
    }
    for (size_t index = 0; index < ctx.settings.passOverrides.size(); ++index) {
        const auto& current = ctx.settings.passOverrides[index];
        const auto& prior = ctx.occlusionPreparedPassOverrides[index];
        if (current.name != prior.name || current.enabled != prior.enabled
            || current.allowCulling != prior.allowCulling || current.extraReads != prior.extraReads) {
            return false;
        }
    }
    return true;
}

bool IsViewOccluded(const RenderPassContext& ctx, const math::Vector3& center, float radius)
{
    // 球 (中心と半径) が、手前の不透明な面に完全に隠れているかを返す。深度が使えない状態なら「隠れていない」(偽) を返す。
    return IsViewOcclusionCurrent(ctx)
        && !ctx.occlusionCuller->TestAndRaster(center, radius);
}

bool IsViewAabbOccluded(const RenderPassContext& ctx, const math::Matrix4& world,
    const math::Vector3& low, const math::Vector3& high, float worldMargin)
{
    // ローカル空間の箱 (AABB) をワールド行列で変換した範囲が、完全に隠れているかを返す。球より薄い物 (水面など) に向いた、より正確な判定。
    if (!IsViewOcclusionCurrent(ctx)) {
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
    const float padding = std::max(worldMargin, 0.0f) + std::max(ctx.cullingBoundsPadding, 0.0f);
    const math::Vector3 extents{extent(0) + padding, extent(1) + padding, extent(2) + padding};
    const math::Vector3 origin{center.x, center.y, center.z};
    return !ctx.occlusionCuller->TestAabb(origin - extents, origin + extents);
}

namespace {

/// @brief 深度だけで遮蔽物にできる静的なオブジェクトか (スキンド・風・LOD ディザー・範囲外の項目を除く)。
bool IsOpaqueOccluderObject(const RenderPassContext& ctx, const RenderInputs& scene, const RenderObject& object)
{
    if (!object.colorEligible || object.skinned || object.waterfallFarIndexStart || !MatchesView(ctx, object)
        || object.lodDither != 0.0f || object.leafWindBoundsPadding != 0.0f) {
        return false;
    }
    return object.itemCount && object.firstItem < scene.items.size()
        && object.itemCount <= scene.items.size() - object.firstItem;
}

/// @brief 遮蔽深度の描画に要るシェーダーと定数バッファを、無ければ作る。1 つでも欠けたら false。
bool PrepareOccluderDepthResources(RenderPassContext& ctx, MeshOcclusionResources& occlusion)
{
    auto& resources = ctx.resources;
    if (!resources.Get(occlusion.opaqueOccluderDepthShader)) {
        occlusion.opaqueOccluderDepthShader = resources.Shaders().Load("Assets/Shaders/Pipeline/OpaqueOccluderDepth.hlsl");
    }
    if (ctx.isDeferred && !resources.Get(occlusion.opaqueOccluderMaterialCB)) {
        occlusion.opaqueOccluderMaterialCB = resources.Buffers().CreateConstant(96);
    }
    return resources.Get(occlusion.opaqueOccluderDepthShader) && resources.Get(ctx.handles.frameCB)
        && resources.Get(ctx.handles.objectCB)
        && !(ctx.isDeferred && (!resources.Get(ctx.handles.gbufferShader)
            || !resources.Get(occlusion.opaqueOccluderMaterialCB)));
}

/// @brief オブジェクトが、見えていて画面上で十分大きい (遮蔽物にする価値がある) か。
bool IsLargeVisibleOccluder(RenderPassContext& ctx, const RenderObject& object, const PerFrameCB& frame)
{
    const auto bounds = RenderBounds(ctx, object);
    const auto clip = frame.viewProjection * math::Vector4{bounds.center, 1.0f};
    // 画面上の直径 (ピクセル) を概算し、小さい物は深度だけの描画の手間に見合わないので省く。
    // 遮蔽物にする最小の大きさ。画面上の直径で約 64 ピクセル。
    constexpr float MIN_OCCLUDER_PIXELS = 64.0f;
    const float diameter = bounds.radius * std::abs(frame.projection.m[1][1]) * static_cast<float>(ctx.height) / clip.w;
    return !(clip.w <= 0.0f || !std::isfinite(diameter) || diameter < MIN_OCCLUDER_PIXELS
        || EvaluateVisibility(CullingView(ctx), {bounds.center, bounds.radius, DrawDistance(ctx, object)})
            != VisibilityResult::VISIBLE
        || IsViewOccluded(ctx, bounds.center, bounds.radius));
}

/// @brief 項目 1 件の深度描画コールを組み立てる。深度に使えない項目なら false。
bool BuildOccluderDraw(RenderPassContext& ctx, MeshOcclusionResources& occlusion, const RenderObject& object,
                       const RenderMeshItem& item, DrawCall& draw)
{
    auto& resources = ctx.resources;
    const auto* material = MeshOcclusionMaterial(ctx, item);
    if (!material || UsesClusteredDepth(ctx, object, item) || !material->shaderCapabilities.SupportsGBuffer()
        || (ctx.isDeferred && ResolveGeometryRoute(item.material.capabilities, true) != GeometryRoute::GBuffer)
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
    draw.pipelineState = MaterialPipeline(ctx, item.material);
    draw.constantBuffers[cb::CAMERA] = ctx.handles.frameCB;
    draw.constantBuffers[cb::OBJECT] = ctx.handles.objectCB;
    draw.textures[srv::ALBEDO] = material->textures[srv::ALBEDO];
    // Deferred では GBuffer 用の材質定数を専用バッファへ書く。Forward では材質自身の定数バッファを使う。
    if (ctx.isDeferred) {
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

bool DrawOpaqueOccluderDepth(RenderPassContext& ctx)
{
    // 大きな不透明物を、遮蔽判定に使う深度として先に描く (深度だけを書く簡易パス)。
    // GPU の遮蔽判定は深度の階層 (Hi-Z) を読むので、その元になる深度を、見える大きな物だけで先に作っておく。1 つでも描けたら真を返す。
    const auto scene = ctx.renderInputs;
    if (!scene || scene->items.empty() || !IsViewOcclusionCurrent(ctx)) {
        return false;
    }
    auto& resources = ctx.resources;
    // 必要なシェーダーと定数バッファを、無ければここで作る。1 つでも欠けたら描かずに終わる。
    auto& occlusion = resources.Lifetime().AcquireOwnedSystem<MeshOcclusionResources>();
    if (!PrepareOccluderDepthResources(ctx, occlusion)) {
        return false;
    }

    // カメラの定数 (ビュー行列や射影行列) を作って GPU へ書き込む。
    const auto frame = MakeCameraFrameCB(ctx.camera, ctx.taaJitterNdcX, ctx.taaJitterNdcY);
    resources.Update(ctx.handles.frameCB, &frame, sizeof(frame));
    // 描いた項目に印を付ける表を作る。後続の処理が、どの項目をすでに深度へ描いたかを知るために使う。
    auto& occluderItems = ctx.Res().Blackboard(bbkey::OCCLUDER_ITEMS);
    occluderItems.assign(scene->items.size(), false);
    bool submitted = false;
    // オブジェクトごとに、遮蔽物としてふさわしいかを調べる。スキンド・風で揺れる葉・LOD ディザー (距離で切り替える際の細かい点描の遷移) 中の物などは形が一定でないため除く。
    for (const auto& object : scene->Objects()) {
        if (!IsOpaqueOccluderObject(ctx, *scene, object) || !IsLargeVisibleOccluder(ctx, object, frame)) {
            continue;
        }
        const auto& first = scene->items[object.firstItem];
        if (!HasColorGeometry(first) || (ctx.isDeferred
            && ResolveGeometryRoute(first.material.capabilities, true) != GeometryRoute::GBuffer)) {
            continue;
        }
        // オブジェクトの定数 (ワールド行列など) を書き込み、項目ごとに描画コールを組み立てる。
        const auto constants = ObjectConstants(object);
        resources.Update(ctx.handles.objectCB, &constants, sizeof(constants));
        for (uint32_t index = object.firstItem; index < object.firstItem + object.itemCount; ++index) {
            DrawCall draw;
            if (!BuildOccluderDraw(ctx, occlusion, object, scene->items[index], draw)) {
                continue;
            }
            if (!IsViewOcclusionCurrent(ctx)) {
                return false;
            }
            // 描画コールを提出し、この項目を描いたと記録する。
            SubmitCounted(ctx, draw);
            occluderItems[index] = true;
            submitted = true;
        }
    }
    return submitted;
}

void RequestOpaqueOccluderPipelines(PipelineRequestSink& sink, const RenderPassContext& ctx,
    ResourceHandle<RenderTargetTag> target)
{
    // DrawOpaqueOccluderDepth が使う PSO を、描画の前に要求しておく。対象の絞り込みは描画側と同じ条件にそろえてある。
    const auto scene = ctx.renderInputs;
    if (!target.IsValid() || !scene || scene->items.empty()) {
        return;
    }
    auto& resources = ctx.resources;
    auto& occlusion = resources.Lifetime().AcquireOwnedSystem<MeshOcclusionResources>();
    if (!resources.Get(occlusion.opaqueOccluderDepthShader)) {
        occlusion.opaqueOccluderDepthShader = resources.Shaders().Load("Assets/Shaders/Pipeline/OpaqueOccluderDepth.hlsl");
    }
    for (const auto& object : scene->Objects()) {
        if (!IsOpaqueOccluderObject(ctx, *scene, object)) {
            continue;
        }
        for (uint32_t index = object.firstItem; index < object.firstItem + object.itemCount; ++index) {
            const auto& item = scene->items[index];
            const auto* material = MeshOcclusionMaterial(ctx, item);
            if (!material || UsesClusteredDepth(ctx, object, item) || !material->shaderCapabilities.SupportsGBuffer()) {
                continue;
            }
            RequestDrawPipeline(sink, occlusion.opaqueOccluderDepthShader, MaterialPipeline(ctx, item.material), target);
        }
    }
}

GpuHiZ ReadViewGpuHiZ(const RenderPassContext& ctx)
{
    // GPU の遮蔽判定が読む Hi-Z (深度を縮小して階層にしたバッファ。遠い側の深度を代表値にして、粗く速く隠れ判定ができる) の情報を返す。
    // 遮蔽用の深度がまだ準備できていない・古いときは空の値を返す。
    if (!ctx.gpuOcclusionEnabled || !ctx.Res().Blackboard(bbkey::OCCLUDER_DEPTH_READY) || !IsViewOcclusionCurrent(ctx)) {
        return {};
    }
    return {ctx.Res().StructuredBuffer(OCCLUSION_HIZ), ctx.width, ctx.height, true};
}

namespace {

/// @brief 判定対象のメッシュ項目を、境界球とインデックス数の組として集める。視錐台の外の物は先に除く。
/// @param[in,out] ctx 描画の文脈。OCCLUSION_MESH_ARGUMENTS の対応表を書く。
/// @param[in] scene 描画データ。
/// @param[out] candidates 集めた候補。
void CollectMeshOcclusionCandidates(RenderPassContext& ctx, const RenderInputs& scene,
                                    std::vector<MeshOcclusionCandidate>& candidates)
{
    auto& occlusionArguments = ctx.Res().Blackboard(bbkey::OCCLUSION_MESH_ARGUMENTS);
    occlusionArguments.assign(scene.items.size(), UINT32_MAX);
    ctx.Res().Blackboard(bbkey::OCCLUSION_COUNTED).assign(scene.Objects().size(), false);
    for (const auto& object : scene.Objects()) {
        if (!object.colorEligible || object.skinned || object.waterfallFarIndexStart
            || !MatchesView(ctx, object) || object.leafWindBoundsPadding < 0.0f) {
            continue;
        }
        if (object.firstItem > scene.items.size() || object.itemCount > scene.items.size() - object.firstItem) {
            continue;
        }
        const auto bounds = RenderBounds(ctx, object);
        if (bounds.radius <= 0.0f
            || EvaluateVisibility(CullingView(ctx), {bounds.center, bounds.radius, DrawDistance(ctx, object)})
                != VisibilityResult::VISIBLE) {
            continue;
        }
        for (uint32_t index = object.firstItem; index < object.firstItem + object.itemCount; ++index) {
            const auto& item = scene.items[index];
            // 候補になった項目ごとに、候補の番号を occlusionArguments へ控える。描画側が、自分の項目の判定結果が何番目かを引くための対応表。
            if (!MeshOcclusionMaterial(ctx, item) || UsesClusteredDepth(ctx, object, item)) {
                continue;
            }
            occlusionArguments[index] = static_cast<uint32_t>(candidates.size());
            candidates.push_back({{bounds.center, bounds.radius}, item.Geometry().indexCount});
        }
    }
}

} // namespace

void CullOccludedMeshes(RenderPassContext& ctx, const GpuHiZ& hierarchy)
{
    // GPU のコンピュートシェーダーで、各メッシュが Hi-Z の深度に隠れているかを一括で判定する。
    // 候補を集めて GPU へ送り、判定結果 (描画引数) を GPU バッファに書かせる。この結果は、描画側が間接描画の引数として使う。
    const auto scene = ctx.renderInputs;
    if (!scene || !hierarchy.depths.IsValid()) {
        return;
    }
    // シェーダーのスレッドグループの大きさ (1 グループ 64 スレッド)。候補数の上限は、Dispatch の X 方向のグループ数の上限 65535 から決まる。
    constexpr uint32_t GROUP_SIZE = 64;
    constexpr uint32_t MAX_CANDIDATES = 65535u * GROUP_SIZE;
    if (scene->items.size() > MAX_CANDIDATES) {
        return;
    }
    // 判定の対象になるメッシュ項目を、境界球とインデックス数の組として集める。視錐台の外の物は先に除く。
    std::vector<MeshOcclusionCandidate> candidates;
    CollectMeshOcclusionCandidates(ctx, *scene, candidates);
    if (candidates.empty()) {
        return;
    }

    auto& resources = ctx.resources;
    auto& occlusion = resources.Lifetime().AcquireOwnedSystem<MeshOcclusionResources>();
    // 判定用のシェーダーとビューの定数バッファを、無ければ作る。
    if (!resources.Get(occlusion.meshOcclusionShader)) {
        occlusion.meshOcclusionShader = resources.Shaders().Load("Assets/Shaders/Pipeline/MeshOcclusionCull.cs.hlsl");
    }
    if (!resources.Get(occlusion.meshOcclusionViewCB)) {
        occlusion.meshOcclusionViewCB = resources.Buffers().CreateConstant(sizeof(MeshOcclusionView));
    }
    if (!resources.Get(occlusion.meshOcclusionShader) || !resources.Get(occlusion.meshOcclusionViewCB)) {
        return;
    }
    // 入力 (候補) と出力 (描画引数) のバッファをプールから借りる。借りている間に遮蔽用の深度が古くなっていないかも確かめる。
    const auto inputs = occlusion.meshOcclusionCandidates.Acquire(resources, candidates.size(), sizeof(MeshOcclusionCandidate));
    const auto arguments = occlusion.meshOcclusionArguments.Acquire(resources, candidates.size(), OCCLUSION_DRAW_ARGUMENT_STRIDE);
    if (!resources.Get(inputs) || !resources.Get(arguments) || !IsViewOcclusionCurrent(ctx)) {
        return;
    }
    const auto frame = MakeCameraFrameCB(ctx.camera, ctx.taaJitterNdcX, ctx.taaJitterNdcY);
    // ビューの定数と候補を GPU へ書き込む。
    const MeshOcclusionView view{frame.viewProjection, ctx.width, ctx.height, static_cast<uint32_t>(candidates.size())};
    resources.Update(occlusion.meshOcclusionViewCB, &view, sizeof(view));
    resources.Update(inputs, candidates.data(), candidates.size() * sizeof(MeshOcclusionCandidate));
    // コンピュートの呼び出しを組み立てる。候補と Hi-Z は読み取り (SRV)、描画引数は書き込み (UAV) として渡す。
    ComputeCall compute;
    compute.shader = occlusion.meshOcclusionShader;
    compute.constantBuffers[cb::MESH_OCCLUSION_VIEW] = occlusion.meshOcclusionViewCB;
    compute.srvBuffers[srv::CULL_CANDIDATES] = inputs;
    compute.srvBuffers[srv::TERRAIN_HIZ] = hierarchy.depths;
    compute.uavBuffers[StructuredUavIndex(uav::MESH_OCCLUSION_ARGUMENTS)] = arguments;
    compute.dispatchX = (view.candidateCount + GROUP_SIZE - 1) / GROUP_SIZE;
    // Dispatch の前後で深度がまだ有効なことを確かめ、成功したときだけ描画引数のバッファを公開 (登録) する。
    if (IsViewOcclusionCurrent(ctx) && ctx.commands.TryDispatch(compute, resources) && IsViewOcclusionCurrent(ctx)) {
        ctx.resourceRegistry.BindStructuredBuffer(OCCLUSION_DRAW_ARGUMENTS, arguments);
    }
}

bool BindMeshOcclusionArguments(RenderPassContext& ctx, const RenderInputs& scene, size_t index,
    ResourceHandle<StructuredBufferTag> arguments, DrawCall& draw)
{
    // 遮蔽判定の結果 (描画引数) を、描画コールの間接引数として結び付ける。
    // 結果が無い項目や、深度が古い場合は偽を返し、呼び出し側は通常の描画へ戻る。
    if (!arguments.IsValid() || ctx.renderInputs.get() != &scene) {
        return false;
    }
    const auto& occlusionArguments = ctx.Res().Blackboard(bbkey::OCCLUSION_MESH_ARGUMENTS);
    if (index >= occlusionArguments.size() || occlusionArguments[index] == UINT32_MAX || !IsViewOcclusionCurrent(ctx)) {
        return false;
    }
    const auto& item = scene.items[index];
    // 間接描画の引数バッファと、その中での位置 (バイト) を設定する。GPU が書いた個数・インスタンス数で描かれる。
    draw.indirectArguments = arguments;
    draw.indirectArgumentOffset = uint64_t{occlusionArguments[index]} * OCCLUSION_DRAW_ARGUMENT_STRIDE;
    // 同じオブジェクトを 1 回だけ「GPU に任せた物」として統計に数える。
    auto& counted = ctx.Res().Blackboard(bbkey::OCCLUSION_COUNTED);
    if (item.Geometry().objectIndex < counted.size() && !counted[item.Geometry().objectIndex]) {
        counted[item.Geometry().objectIndex] = true;
        ++ctx.statsGpuVisibilityUnknownObjects;
    }
    return true;
}

namespace {

/// @brief 準備の途中で、遮蔽器が準備を始めた時のままかを確かめる見張り。
/// @note 資源の取得などで待ちが入ると、その間に別のビューが同じ遮蔽器を初期化する場合がある。
struct OcclusionCullerGuard {
    RenderPassContext& ctx; ///< 描画の文脈。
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
        || material.depthBiasSlope != 0 || !HasOpaqueOccluderCoverage(ctx, object, material)) {
        return true;
    }
    const auto bounds = RenderBounds(ctx, object);
    if (EvaluateVisibility(CullingView(ctx), {bounds.center, bounds.radius, DrawDistance(ctx, object)})
        != VisibilityResult::VISIBLE) {
        return true;
    }
    // 内接球の半径が無い (0 以下) 形状は、三角形を直接書き込む。内接球がある形状は、下で球として登録する。
    const auto shader = gbuffer ? ctx.handles.gbufferShader : material.shader;
    const float interior = item.Geometry().occluderRadius;
    if (interior <= 0) {
        RasterMeshOccluder(ctx, object, item, bounds, shader, meshScratch);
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
    meshScratch.projectionScaleY = std::abs(guard.ctx.camera.GetProjectionMatrix().m[1][1]);
    for (const auto& object : input.Objects()) {
        if (!object.colorEligible || !MatchesView(guard.ctx, object)) {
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

void PrepareViewOcclusion(RenderPassContext& ctx, OcclusionPasses passes)
{
    // フレームの描画準備で、ビューの遮蔽用の深度画像を作り直す。地形・メッシュの遮蔽物を CPU の低解像度深度へ書き、後続の可視判定がそれを使う。
    // 最後に「この準備は今のビューに有効」と記録する (IsViewOcclusionCurrent が参照する)。
    // 前回の準備結果を捨て、遮蔽器があって有効なときだけ続ける。
    ctx.occlusionGpuRows = {};
    ctx.occlusionPreparedScene.reset();
    ctx.occlusionPreparedCuller = nullptr;
    auto* const culler = ctx.occlusionCuller;
    if (!culler || !ctx.occlusionCullingEnabled) {
        return;
    }
    FBZZ_PROFILE_SCOPE("ViewOcclusion::Prepare");
    // 遮蔽器の深度画像を、今のカメラで初期化する。
    culler->Reset(ctx.camera, ctx.taaJitterNdcX, ctx.taaJitterNdcY);
    const uint64_t cullerVersion = culler->GetDepthResetCount();
    // 資源の取得などで待ちが入ると、その間に別のビューが同じ遮蔽器を初期化する場合がある。そのたびに、遮蔽器が準備を始めた時のままかを確かめる。
    const OcclusionCullerGuard guard{ctx, culler, cullerVersion};
    const auto sameCuller = [&guard] { return guard.Same(); };
    ctx.occlusionPreparedCullerVersion = cullerVersion;
    const auto input = ctx.renderInputs;
    if (!input || ctx.settings.IsWireframe()) {
        return;
    }
    // 準備の条件 (描画データ・通し番号・視点・設定・資源の世代) を記録する。IsViewOcclusionCurrent が後で照合する。
    ctx.occlusionPreparedScene = input;
    ctx.occlusionPreparedSerial = input->snapshotSerial;
    ctx.occlusionPreparedSceneGeneration = input->sceneGeneration;
    ctx.occlusionPreparedFrame = input->frameStamp;
    ctx.occlusionPreparedView = CaptureOcclusionView(ctx);
    ctx.occlusionPreparedPassOverrides = ctx.settings.passOverrides;
    ctx.occlusionPreparedResourceEpoch = ctx.resources.Lifetime().CurrentEpoch();
    ctx.occlusionPreparedResourceFrame = ctx.resources.Lifetime().FrameStamp();
    auto& terrainRaster = ctx.resources.Lifetime().AcquireOwnedSystem<TerrainRasterResources>();
    if (!sameCuller()) {
        return;
    }
    // 地形が深度を描くパスを使うなら、地形の遮蔽物を先に書き込む。
    const bool terrainEnabled = ctx.isDeferred ? passes.terrainGBuffer : passes.terrainForward;
    const auto terrainShader = ctx.isDeferred ? terrainRaster.terrainGBufferShader : terrainRaster.terrainShader;
    const bool terrainReady = terrainEnabled && ctx.resources.Get(terrainShader);
    if (!sameCuller()) {
        return;
    }
    if (terrainReady) {
        RasterTerrainOccluders(ctx);
        if (!sameCuller()) {
            return;
        }
    }
    FBZZ_PROFILE_SCOPE("ViewOcclusion::Meshes");
    // 次に、通常メッシュを遮蔽物として登録していく。
    if (!RegisterMeshOccluders(guard, passes, *input)) {
        return;
    }
    if (ctx.occlusionPreparedScene == input && ctx.renderInputs == input
        && sameCuller()) {
        ctx.occlusionPreparedCuller = culler;
    }
}

namespace {

/// @brief 描画状態が一致する PSO を再利用し、無ければ登録する。
ResourceHandle<PipelineStateTag> GetOrCreateCachedMaterialPSO(
    ResourceManager& resources, const PipelineStateDesc& desc)
{
    // 描画状態 (ラスタライザー・ブレンド・深度・バイアス) が同じ PSO を使い回し、無ければ新しく作る。PSO の作成は重いので、同じ設定では 1 回だけにする。
    // ビットパッキングは enum 値追加時にサイレントなキー衝突が起きるため、構造体を直接比較する std::map を使う。
    // PSO の記述同士を大小比較する関数オブジェクト。std::map のキーにするために必要。
    struct DescLess {
        bool operator()(const renderer::PipelineStateDesc& a,
                        const renderer::PipelineStateDesc& b) const noexcept {
            if (a.rasterizer != b.rasterizer) {
                return a.rasterizer < b.rasterizer;
            }
            if (a.blend      != b.blend) {
                return a.blend      < b.blend;
            }
            if (a.depth      != b.depth) {
                return a.depth      < b.depth;
            }
            if (a.depthBias  != b.depthBias) {
                return a.depthBias  < b.depthBias;
            }
            return a.depthBiasSlope < b.depthBiasSlope;
        }
    };
    // 作った PSO を覚える表。プロセス全体で共有する。
    static std::map<renderer::PipelineStateDesc,
                    renderer::ResourceHandle<renderer::PipelineStateTag>,
                    DescLess> s_cache;
    auto it = s_cache.find(desc);
    if (it != s_cache.end()) {
        // Reset や別 ResourceManager で同じ番号が再利用されても、失効・別設定の PSO を返さない。
        // 表にあるハンドルが今も有効で、記述が同じことを確かめてから返す。リセットなどで番号が再利用されていると、別の PSO を指している可能性があるため。
        if (const auto* existing = resources.Get(it->second)) {
            const auto& cached = existing->GetDesc();
            if (!DescLess{}(cached, desc) && !DescLess{}(desc, cached)) {
                return it->second;
            }
        }
    }
    auto handle = resources.Pipelines().Create(desc);
    s_cache[desc] = handle;
    return handle;
}

} // namespace

renderer::ResourceHandle<renderer::PipelineStateTag> GetOrCreateMaterialPSO(
    renderer::ResourceManager& resources,
    renderer::BlendMode        blend,
    bool                       doubleSided,
    int32_t                    depthBias,
    float                      depthBiasSlope,
    bool                       wireframe)
{
    // 材質の描画設定から、描画用 PSO を取得 (無ければ作成) する。
    // 両面描画はバックフェースカリングを無効化する。
    const renderer::RasterizerMode raster = wireframe
        ? (doubleSided ? renderer::RasterizerMode::WIREFRAME_NOCULL : renderer::RasterizerMode::WIREFRAME)
        : (doubleSided ? renderer::RasterizerMode::SOLID_NOCULL : renderer::RasterizerMode::SOLID);
    // 不透明なら深度テストと書き込みの両方を有効 (DEPTH_ON)、半透明などなら読み取りのみ (DEPTH_READ) にする。
    // 半透明・加算は深度書き込みをオフにし、背後のオブジェクトが透けて見えるようにする。
    const renderer::DepthMode depth = (IsOpaqueBlend(blend))
        ? renderer::DepthMode::DEPTH_ON
        : renderer::DepthMode::DEPTH_READ;

    return GetOrCreateCachedMaterialPSO(resources, {raster, blend, depth, depthBias, depthBiasSlope});
}

ResourceHandle<PipelineStateTag> GetOrCreateOpaqueShadowPSO(
    ResourceManager& resources, bool doubleSided, int32_t depthBias, float depthBiasSlope)
{
    // 影用の不透明 PSO を取得 (無ければ作成) する。影は深度だけを書けばよいので、ピクセルシェーダーを使わない深度書き込みの設定にする。
    const auto raster = doubleSided ? RasterizerMode::SOLID_NOCULL : RasterizerMode::SOLID;
    return GetOrCreateCachedMaterialPSO(resources,
        {raster, BlendMode::OPAQUE_BLEND, DepthMode::DEPTH_WRITE_NO_PS, depthBias, depthBiasSlope});
}


ShadowConstantsCB MakeShadowConstants(const RenderPassContext& ctx)
{
    // 太陽光などの平行光源の影 (カスケードシャドウマップ) をシェーダーが読むための定数を作る。
    // カスケードは、視点からの距離で複数に分けた影の範囲。その行列・位置・バイアス・雲の影の設定を、シェーダー側の構造体へ詰める。
    const auto& rs = ctx.settings;
    ShadowConstantsCB data{};

    // 全カスケードが共有する 1 枚のアトラスなので、テクセルサイズはアトラス全体基準。
    // カスケード内 UV → アトラス UV への写像は HLSL 側 (cascadeAtlasRect) が行う。
    const float texel = 1.0f / static_cast<float>((std::max)(rs.shadow.mapResolution, 1u));
    data.shadowMapTexelSize[0] = texel;
    data.shadowMapTexelSize[1] = texel;

    // カスケード数は 1 から上限の間に収める。ぼかし幅 (cascadeBlend) は 0 から 0.5 に収める。
    const int count = std::clamp(ctx.Lighting().shadowCascadeCount, 1, renderer::kMaxShadowCascades);
    data.cascadeCount     = count;
    data.cascadeBlend     = std::clamp(rs.shadow.cascadeBlend, 0.0f, 0.5f);
    // 可視化は分割している時だけ意味がある。1 分割で有効なままだと画面全体が
    // カスケード 0 の色に染まるだけなので、ここで落とす。
    data.cascadeDebugView = (rs.shadow.debugVisualizeCascades && count > 1) ? 1 : 0;

    // カスケードごとの行列・アトラス上の位置・バイアスを書く。
    float bias[renderer::kMaxShadowCascades] = {};
    for (int i = 0; i < renderer::kMaxShadowCascades; ++i) {
        // 未使用スロットは最遠カスケードで埋める。HLSL 側は cascadeCount までしか
        // 見ないが、未初期化の行列が残ると RenderDoc 等で追うときに紛らわしい。
        const ShadowCascade& cascade = ctx.Lighting().shadowCascades[(i < count) ? i : count - 1];
        data.cascadeViewProjection[i] = cascade.viewProjection;
        data.cascadeAtlasRect[i]      = cascade.atlasRect;
        bias[i]                       = cascade.biasNDC;
    }
    // カスケードごとの奥行きの境界 (splitFar) を書く。カスケード数が少ないときは、最後のカスケードの値で埋める。
    data.cascadeBias = { bias[0], bias[1], bias[2], bias[3] };
    data.cascadeSplitFar = {
        ctx.Lighting().shadowCascades[0].splitFar,
        ctx.Lighting().shadowCascades[(std::min)(1, count - 1)].splitFar,
        ctx.Lighting().shadowCascades[(std::min)(2, count - 1)].splitFar,
        ctx.Lighting().shadowCascades[(std::min)(3, count - 1)].splitFar
    };
    // カメラの位置と向きを書く (カスケードの選択に使う)。
    const math::Vector3 forward = ctx.camera.GetForward();
    data.shadowCameraPosition = { ctx.camera.m_position.x, ctx.camera.m_position.y, ctx.camera.m_position.z, 0.0f };
    data.shadowCameraForward = { forward.x, forward.y, forward.z, 0.0f };

    // 単一のライト行列で足りるパス向け (= 最遠カスケード)。
    // cascadeCount == 1 のときはカスケード 0 と同一なので、従来の単一シャドウマップ経路と一致する。
    data.lightViewProjection = ctx.Lighting().lightVP;
    data.shadowBias          = ctx.Lighting().shadowBiasNDC;
    data.shadowStrength      = ctx.Lighting().shadowStrength;
    data.shadowPcfRadius     = rs.shadow.pcfRadius;

    data.cloudShadowStrength = ctx.Lighting().cloudShadowStrength;
    data.cloudShadowCoverage = ctx.Lighting().cloudShadowCoverage;
    data.cloudShadowScale    = ctx.Lighting().cloudShadowScale;
    data.cloudShadowSpeed    = ctx.Lighting().cloudShadowSpeed;
    data.cloudShadowTime     = ctx.Lighting().cloudShadowTime;
    data.cloudShadowWindX    = ctx.Lighting().cloudShadowWindX;
    data.cloudShadowWindZ    = ctx.Lighting().cloudShadowWindZ;

    return data;
}

void UpdateShadowConstants(RenderPassContext& ctx)
{
    // 作った影の定数を GPU の定数バッファへ書き込む。
    const auto data = MakeShadowConstants(ctx);
    ctx.resources.Update(ctx.handles.shadowCB, &data, sizeof(data));
}

PunctualShadowConstantsCB MakePunctualShadowConstants(const RenderPassContext& ctx)
{
    // 点光源・スポットライト (一点から出る光) の影、ライトクッキー (光の形を決める型紙のテクスチャ)、大きさを持つ光源の定数を作る。
    const auto& rs = ctx.settings;
    PunctualShadowConstantsCB data{};

    // 全スロットが 1 枚のアトラスを共有するので、テクセルサイズはアトラス全体基準。
    // タイル内 UV → アトラス UV への写像は HLSL 側 (punctualShadowRect) が行う。
    const float texel =
        1.0f / static_cast<float>((std::max)(ctx.Lighting().punctualShadowResolution, 1u));
    data.punctualShadowTexel[0] = texel;
    data.punctualShadowTexel[1] = texel;
    data.punctualShadowPcf      = std::clamp(rs.shadow.punctualPcfRadius, 0, 3);

    // 影のスロットごとに、行列・アトラス上の範囲・パラメーターを書く。
    // 未使用スロットは 0 のまま残す。HLSL 側は punctualShadowCount までしか見ない。
    const int count = std::clamp(ctx.Lighting().punctualShadowViewCount, 0, kMaxPunctualShadows);
    data.punctualShadowCount = count;
    for (int i = 0; i < count; ++i) {
        const PunctualShadowView& view = ctx.Lighting().punctualShadowViews[i];
        data.punctualShadowVP[i]     = view.viewProjection;
        data.punctualShadowRect[i]   = view.atlasRect;
        data.punctualShadowParams[i] =
            { view.biasNDC, view.shadowStrength, view.penumbraTexels, 0.0f };
    }

    // ライトクッキーも 1 枚のアトラスにまとめられているので、アトラスの大きさからテクセルの大きさを求め、各クッキーの行列と範囲を書く。
    data.lightCookieTexel[0] = 1.0f / static_cast<float>(kLightCookieAtlasWidth);
    data.lightCookieTexel[1] = 1.0f / static_cast<float>(kLightCookieAtlasHeight);
    const int cookieCount = std::clamp(ctx.Lighting().lightCookieViewCount, 0, kMaxLightCookies);
    data.lightCookieCount = cookieCount;
    for (int i = 0; i < cookieCount; ++i) {
        data.lightCookieVP[i]   = ctx.Lighting().lightCookieViews[i].viewProjection;
        data.lightCookieRect[i] = ctx.Lighting().lightCookieViews[i].atlasRect;
    }

    // レガシー経路の「大きさを持つ光源」。b3 に型が無いので実体ごと載せる。
    // レイアウトは PunctualShadowConstants.hlsli のコメントと FBZZ_PunctualAt が正本。
    // 大きさを持つ光源 (面光源) を、定数バッファの中へ 1 件あたり固定の行数で並べて書く。
    const int shapedCount = std::clamp(ctx.Lighting().legacyShapedLightCount, 0, kMaxLegacyShapedLights);
    data.legacyShapedLightCount = shapedCount;
    for (int i = 0; i < shapedCount; ++i) {
        const PunctualLightGPU& a = ctx.Lighting().legacyShapedLights[i];
        math::Vector4* dst = &data.legacyShapedLight[i * kLegacyShapedLightStride];
        dst[0] = { a.position,  a.range };
        dst[1] = { a.color,     a.intensity };
        dst[2] = { a.direction, 0.0f };
        dst[3] = { a.tangent,   a.halfWidth };
        dst[4] = { a.bitangent, a.halfHeight };
        // y は両面フラグ。PunctualLightGPU では outerCos の枠に載せてある。
        // z は影のスロット番号。legacyPunctualSlots は b3 の 12 枠に紐付いた表なので、
        // b3 に席の無い「大きさを持つ光源」はそこから引けない。空いている枠へ載せる。
        dst[5] = { static_cast<float>(a.type), a.outerCos,
                   static_cast<float>(a.shadowIndex), 0.0f };
    }

    // レガシー経路のスロット番号と光源半径。「無し」は -1 (ctx 側の既定値がそう)。0 は「スロット 0」という有効な番号のため 0 埋めでは済ませられず、影を持たないライトが他のライトのシャドウマップを引いてしまう。
    for (int i = 0; i < kMaxLegacyPunctualLights; ++i) {
        data.legacyPunctualSlots[i] = {
            static_cast<float>(ctx.Lighting().legacyShadowSlots[i]),
            static_cast<float>(ctx.Lighting().legacyCookieSlots[i]),
            ctx.Lighting().legacySourceRadius[i],
            0.0f
        };
    }

    return data;
}

void UpdatePunctualShadowConstants(RenderPassContext& ctx)
{
    // 点光源の影の定数を GPU へ書き込む。定数バッファが作られていないなら何もしない。
    if (!ctx.handles.punctualShadowCB.IsValid()) {
        return;
    }
    const auto data = MakePunctualShadowConstants(ctx);
    ctx.resources.Update(ctx.handles.punctualShadowCB, &data, sizeof(data));
}


math::Vector3 ComputeCameraFacingRibbonNormal(
    const math::Vector3& direction, const math::Vector3& cameraPos, const math::Vector3& point)
{
    // 帯状の形 (リボン・トレイル) の面が、カメラの方を向くように、帯の幅方向を表す法線を返す。
    // 帯の面をカメラへ向けるには、幅方向を「進行方向 × 視線方向」に取る。
    // カメラへの向きを求める。距離が 0 に近いときは、上方向を使う。
    math::Vector3 up = cameraPos - point;
    if (up.LengthSq() > math::EPSILON * math::EPSILON) {
        up = up.Normalized();
    }
    else {
        up = math::Vector3::UP;
    }
    // 進行方向と視線がほぼ平行だと外積が退化して帯が消える。安定な軸へ逃がす。
    if (std::abs(math::Vector3::Dot(direction, up)) > 0.99f) {
        up = math::Vector3::UP;
    }
    if (std::abs(math::Vector3::Dot(direction, up)) > 0.99f) {
        up = math::Vector3::RIGHT;
    }

    // 外積で「進行方向」と「視線方向」の両方に垂直な向きを求める。これが帯の幅方向になる。結果が 0 に近ければ右方向を返す。
    const math::Vector3 normal = math::Vector3::Cross(direction, up);
    return normal.LengthSq() > math::EPSILON * math::EPSILON
        ? normal.Normalized() : math::Vector3::RIGHT;
}



}
