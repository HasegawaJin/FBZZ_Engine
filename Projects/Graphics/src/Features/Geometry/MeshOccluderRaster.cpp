/// @file    MeshOccluderRaster.cpp
/// @brief   遮蔽判定用のカメラ定数と、静的メッシュの遮蔽物 (オクルーダー) の深度を CPU で描く処理。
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
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <map>

namespace fbzz::renderer::occluder_detail {

/// @brief 遮蔽判定に使うカメラ。検証用の別カメラ (occlusionCamera) があればそれ、なければ描くカメラ。
const Camera& OcclusionCamera(const ViewVisibility& view)
{
    return view.occlusion.occlusionCamera ? *view.occlusion.occlusionCamera : view.core.GetCamera();
}


/// @brief 遮蔽判定に使うカメラ定数。検証用の別カメラは描画しないので、描画の TAA ジッターを掛けない。
PerFrameCB MakeOcclusionFrameCB(const ViewVisibility& visibility)
{
    const RenderViewLayout& layout = visibility.core.Layout();
    return visibility.occlusion.occlusionCamera ? MakeCameraFrameCB(*visibility.occlusion.occlusionCamera, 0.0f, 0.0f)
        : MakeCameraFrameCB(visibility.core.GetCamera(), layout.taaJitterNdcX, layout.taaJitterNdcY);
}

std::array<uint32_t, 96> CaptureOcclusionView(const ViewVisibility& view)
{
    // 遮蔽判定 (オクルージョンカリング: 手前の物に隠れて見えない物を描かない処理) の準備時点の「視点と設定」を、96 個の uint32 の配列へ写し取る。
    // 後で IsViewOcclusionCurrent が今の値と見比べ、準備した後にカメラや設定が変わっていないか (深度画像がまだ使えるか) を判定する。
    // float は bit_cast で整数にそのまま移すので、1 ビットでも違えば「別の視点」と判定される。
    std::array<uint32_t, 96> result{};
    size_t offset = 0;
    // float を整数のビット列へ変えて、配列へ順に書き込む小さな関数。
    const auto put = [&](float value) { result[offset++] = std::bit_cast<uint32_t>(value); };
    const auto& camera = OcclusionCamera(view);
    const auto& layout = view.core.Layout();
    const auto& culling = view.culling;
    // カメラの位置・回転・画角・クリップ距離・TAA ジッター (時間方向のアンチエイリアス用に毎フレームずらす画素の微小量)・カリング距離などを順に書く。
    for (float value : {camera.m_position.x, camera.m_position.y, camera.m_position.z,
        camera.m_rotation.x, camera.m_rotation.y, camera.m_rotation.z, camera.m_rotation.w,
        camera.m_fovY, camera.m_aspect, camera.m_near, camera.m_far, camera.m_orthoHeight,
        layout.taaJitterNdcX, layout.taaJitterNdcY, culling.cullingBoundsPadding, culling.cullMaxDistance,
        culling.smallObjectScreenHeight, culling.cullProjScaleY,
        culling.cullCameraForward.x, culling.cullCameraForward.y, culling.cullCameraForward.z}) {
        put(value);
    }
    // レイヤーごとの描画距離の上限も、結果に影響するので含める。
    for (float distance : culling.cullLayerDistances) {
        put(distance);
    }
    // 視錐台 (カメラに見える空間を囲む 6 枚の平面) の各平面を、法線と距離で書く。視錐台が無いときは、位置を進めるだけで 0 のままにする。
    if (layout.cameraFrustum) {
        for (int index = 0; index < math::Frustum::PLANE_COUNT; ++index) {
            const auto plane = layout.cameraFrustum->GetPlane(index);
            put(plane.normal.x);
            put(plane.normal.y);
            put(plane.normal.z);
            put(plane.distance);
        }
    } else {
        offset += math::Frustum::PLANE_COUNT * 4;
    }
    // 解像度・投影方式・描画設定などの整数値を書く。
    result[offset++] = view.core.CullingMask();
    result[offset++] = layout.width;
    result[offset++] = layout.height;
    result[offset++] = static_cast<uint32_t>(camera.m_projection);
    result[offset++] = static_cast<uint32_t>(view.plan.pipeline);
    result[offset++] = static_cast<uint32_t>(view.geometry.drawMode);
    result[offset++] = static_cast<uint32_t>(view.geometry.rasterMode);
    result[offset++] = static_cast<uint32_t>(view.plan.viewMode);
    // 真偽値の設定は、1 ビットずつ 1 つの整数へ詰める (視錐台カリング・遮蔽カリング・Deferred かどうか等)。
    result[offset++] = static_cast<uint32_t>(culling.frustumCullingEnabled)
        | (static_cast<uint32_t>(culling.occlusionCullingEnabled) << 1)
        | (static_cast<uint32_t>(culling.hasLayerCullDistances) << 2)
        | (static_cast<uint32_t>(culling.cullDistanceSpherical) << 3)
        | (static_cast<uint32_t>(culling.cullOrthographic) << 4)
        | (static_cast<uint32_t>(layout.isDeferred) << 5)
        | (static_cast<uint32_t>(layout.cameraFrustum != nullptr) << 6)
        | (static_cast<uint32_t>(view.water.waterMediumPlanned) << 7);
    return result;
}

const RenderMaterial* MeshOcclusionMaterial(const ViewVisibility& visibility, const RenderMeshItem& item)
{
    // このメッシュ項目の材質が、遮蔽判定用の深度を作る対象として使えるかを調べ、使えるなら材質を返し、使えないなら nullptr を返す。
    // 描画経路 (GBuffer か Forward か) と、そのパスが有効かを調べる。透明な物や、不透明でない・深度バイアスのある材質は遮蔽物にしない。
    const auto route = ResolveGeometryRoute(item.material.capabilities, visibility.core.Layout().isDeferred);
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

bool UsesClusteredDepth(const ViewVisibility& visibility, const RenderObject& object, const RenderMeshItem& item)
{
    // このメッシュ項目が、クラスター LOD (メッシュを小さな塊 (クラスター) に分け、距離に応じて粗さを変える方式) の GBuffer 経路で描かれるかを返す。
    // この経路の深度は別の処理が作るので、ここでの深度の描画からは外す。
    // 検証用の別カメラ (occlusionCamera) で遮蔽を判定するビューでは使わない。クラスターの遮蔽判定は描くカメラの行列で Hi-Z を読むため、別カメラで作った Hi-Z と画素が合わない。
    // 代わりに通常の遮蔽深度・メッシュの遮蔽判定 (別カメラの行列で投影する) に回す。
    return !visibility.occlusion.occlusionCamera && visibility.geometry.drawMode == GeometryDrawMode::MESH_SHADER && visibility.culling.frustumCullingEnabled
        && visibility.core.Layout().isDeferred && visibility.core.Info().SupportsMeshShaders()
        && ResolveGeometryRoute(item.material.capabilities, true) == GeometryRoute::GBuffer
        && CanUseGBufferClusterLod(object, item);
}

namespace {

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

} // namespace

/// @brief 内接球のない静的メッシュから、CPU の色パスが描く面の深度を登録する。
void RasterMeshOccluder(const ViewVisibility& visibility, const RenderObject& object, const RenderMeshItem& item,
    const WorldBounds& bounds, ResourceHandle<ShaderTag> shader, OccluderMeshScratch& scratch)
{
    // 内接球 (形状の内側にぴったり収まる球。無い形状もある) を持たない静的メッシュを、CPU 描画の深度画像へ三角形として直接書き込む (ラスタライズ)。
    // 十分に大きい物だけを対象にし、書いた深度は後続の可視判定 (TestAndRaster) で「隠れているか」の判定に使われる。
    // CPU 描画モードで遮蔽器があり、滝ではない物だけを対象にする。
    auto* const culler = visibility.occlusion.occlusionCuller;
    if (!culler || visibility.geometry.drawMode != GeometryDrawMode::CPU || object.waterfallFarIndexStart != 0) {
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
    const Camera& occlusionCamera = OcclusionCamera(visibility);
    const math::Vector3 occlusionForward = visibility.occlusion.occlusionCamera
        ? occlusionCamera.GetForward() : visibility.culling.cullCameraForward;
    const float viewDepth = math::Vector3::Dot(bounds.center - occlusionCamera.m_position, occlusionForward);
    const float nearestDepth = IsOrthographicProjection(occlusionCamera.m_projection)
        ? 1.0f : std::max(viewDepth - bounds.radius, occlusionCamera.m_near);
    // 遮蔽物として登録する最小の大きさ。深度画像のセルで約 8 個ぶん。
    constexpr float MIN_OCCLUDER_CELLS = 8.0f;
    const float diameter = bounds.radius * scratch.projectionScaleY * OcclusionCuller::kHeight / nearestDepth;
    if (!std::isfinite(diameter) || diameter < MIN_OCCLUDER_CELLS) {
        return;
    }

    // 資源の取得では待ちが入り、その間に別のビューが同じ遮蔽器を初期化 (深度を消去) する場合がある。初期化の回数を前後で比べ、変わっていたら書き込まない。
    // 資源の解決中に別ビューが同じ遮蔽器を初期化した場合、そこへ書き込まない。
    const uint64_t depthResetCount = culler->GetDepthResetCount();
    ResourceManager& resources = visibility.core.Resources();
    if (!resources.Get(shader) || !ReadOccluderMesh(resources, item, scratch)) {
        return;
    }
    if (visibility.occlusion.occlusionCuller != culler || culler->GetDepthResetCount() != depthResetCount) {
        return;
    }

    // 頂点をワールド空間へ変換し、三角形を深度画像へ書き込む。
    scratch.worldPositions.resize(scratch.vertices.size());
    std::transform(scratch.vertices.begin(), scratch.vertices.end(), scratch.worldPositions.begin(),
        [&](const Vertex& vertex) { return (object.world * math::Vector4{vertex.position, 1.0f}).XYZ(); });
    culler->RasterIndexedTriangles(scratch.worldPositions, scratch.indices, item.material.doubleSided);
}

} // namespace fbzz::renderer::occluder_detail
