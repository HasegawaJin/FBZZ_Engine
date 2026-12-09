/// @file    MeshletDrawHelpers.cpp
/// @brief   メッシュレット描画のシェーダー状態 (所有者ごと) と、メッシュシェーダーで直接描く準備。
/// @author  Hasegawa Jin
/// @date    2026-10-10
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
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
namespace {

/// メッシュレット描画の対象にする最小の三角形数。これより小さいメッシュは、通常の描画にする。
constexpr uint32_t kMeshletMinimumTriangleCount = 8192u;
/// メッシュシェーダーの起動 1 回で指定できるグループ数の上限 (65535)。これを超えるメッシュは扱わない。
constexpr uint32_t kMeshletMaximumDispatchGroups = 65535u;
/// 視錐台 (カメラに映る範囲) の面のどれかで、境界ボックスのこの割合以上が外へはみ出すときだけ、メッシュレット単位の棄却を使う (Docs/design/gpu-driven-geometry.md)。
constexpr float kMinimumMeshletClippedFraction = 0.25f;

struct MeshletGeometryConstants {
    std::array<math::Vector4, math::Frustum::PLANE_COUNT> frustumPlanes{};  ///< 視錐台の平面。
    uint32_t meshletCount = 0;  ///< meshlet の数。
    uint32_t vertexStride = 0;  ///< 頂点のストライド [byte]。
    uint32_t positionOffset = 0;  ///< 位置のオフセット [byte]。
    uint32_t cullingEnabled = 0;  ///< カリングを行うか (0/1)。
    std::array<std::array<float, 4>, 4> clusterClipRows{};  ///< クラスターの投影誤差を求めるクリップ行。
    std::array<float, 2> clusterViewportHalfSize{};  ///< ビューポートの半分のサイズ [px]。
    float clusterErrorPixels = 0;  ///< クラスターの許容誤差 [px]。
    uint32_t clusterNodeOffsetBytes = 0;  ///< クラスターノードの先頭のバイト位置。
    std::array<uint32_t, 2> hizSize{};  ///< Hi-Z のサイズ [px]。
    uint32_t hizPadding = 0;  ///< 16 バイト境界へ合わせる詰め物。
    float windPadding = 0.0f;  ///< 16 バイト境界へ合わせる詰め物。
    std::array<float, 4> clipPadding{};  ///< 16 バイト境界へ合わせる詰め物。
    uint32_t vertexSkinning = 0;  ///< 頂点スキニングを行うか (0/1)。
    uint32_t nodeCount = 0;  ///< クラスターノードの数。
    uint32_t residentDepth = 0;  ///< 常駐させる階層の深さ。
    uint32_t instanceMode = 0;  ///< インスタンスの扱いのモード。
    uint32_t instanceCapacity = 0;  ///< インスタンスの容量。
    uint32_t argumentIndex = 0;  ///< 間接引数の番号。
    std::array<uint32_t, 2> instancePadding{};  ///< 16 バイト境界へ合わせる詰め物。
};
static_assert(sizeof(MeshletGeometryConstants) == 256);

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

bool HasStandardPbrVariant(const RenderMeshItem& item)
{
    // 標準の PBR (物理ベースの材質) 用の頂点・サーフェスの形式で、標準のバリアントを持つ材質かを判定する。メッシュレットはこの形式だけを扱える。
    const ShaderCapabilities& shader = item.material.shaderCapabilities;
    return (shader.vertex == ShaderVertexContract::STANDARD_SURFACE || shader.vertex == ShaderVertexContract::STANDARD_SKINNED)
        && shader.surface == ShaderSurfaceContract::STANDARD_PBR
        && shader.HasStandardVariants();
}

bool HasClusterLodMaterial(const RenderMeshItem& item)
{
    // クラスター LOD (詳細度を塊ごとに切り替える方式) で描ける材質かを判定する。不透明で、深度のバイアス (ずらし) が無いことが条件。
    return item.Geometry().clusterLod && IsOpaqueBlend(item.material.capabilities.blend)
        && item.material.depthBias == 0 && item.material.depthBiasSlope == 0.0f;
}

float MaterialGeometryParameter(const RenderMaterial& material, size_t byteOffset)
{
    // 材質の GBuffer 用パラメーターの byteOffset の位置から float 値を 1 つ読み出す (風の揺れ量など)。
    float value = 0.0f;
    std::memcpy(&value, material.gbufferParams.data() + byteOffset, sizeof(value));
    return value;
}

/// @brief PrepareMeshletDraw の途中で決まる、クラスター LOD を使うかどうかの計画。
struct ClusterPlan {
    bool tryClusters = false;  ///< クラスター LOD (視点からの距離に応じて、塊ごとに詳細度を切り替える方式) を試すか。
    float leafWindStrength = 0.0f;  ///< 葉の風の揺れ量 (材質の GBuffer パラメーター)。
};

/// @brief メッシュシェーダーの描画命令を組み立てる途中の状態。成功したときだけ呼び出し側の描画命令へ反映する。
struct MeshletDrawBuild {
    ClusterPlan plan;  ///< クラスター LOD を使うかどうかの計画。
    DrawCall meshCall;  ///< 書き換え中の描画命令。
    MeshletGeometryConstants pageConstants;  ///< ページの準備で決まる値 (ノード数と常駐させる深さ)。
    MeshletGeometryConstants constants;  ///< メッシュシェーダーへ渡す定数。
    MeshletGeometry geometry;  ///< 用意したメッシュレットのデータ。
    bool paged = false;  ///< ストリーミングされたページを使うか。
    bool clustered = false;  ///< クラスター LOD のメッシュレットを使うか。
    bool useHiZ = false;  ///< Hi-Z (階層的な深度) で隠れたクラスターを棄却するか。
};

/// @brief ストリームが持つ GPU バッファ (ページとページ表) を解放し、全体の使用量から差し引く。
void ReleaseStream(ResourceManager& resources, MeshletDrawResources& state, const MeshletDrawResources::Stream& stream)
{
    for (const auto page : stream.pages) {
        resources.Release(page);
    }
    if (stream.table.IsValid()) {
        resources.Release(stream.table);
    }
    state.streamBytes -= stream.bytes;
}

/// @brief フレームが変わったときの整理。そのフレームの転送量を 0 に戻し、使われなくなったストリーム (元データが消えた、または 90 フレーム未使用) を解放する。
/// @note 容量が逼迫しているときは、新しいページを受け入れる前に、使われていない古いエントリーも解放する。
void SweepStreams(ResourceManager& resources, MeshletDrawResources& state, uint64_t frame)
{
    constexpr size_t STREAM_BUDGET = 64u * 1024u * 1024u;
    constexpr size_t UPLOAD_BUDGET = 512u * 1024u;
    state.streamFrame = frame;
    state.uploadedBytes = 0;
    for (auto it = state.streams.begin(); it != state.streams.end();) {
        if (!it->second.source.expired() && frame - it->second.lastFrame < 90u) {
            ++it;
            continue;
        }
        ReleaseStream(resources, state, it->second);
        it = state.streams.erase(it);
    }
    if (state.streamBytes < STREAM_BUDGET - UPLOAD_BUDGET) {
        return;
    }
    for (auto it = state.streams.begin(); it != state.streams.end();) {
        if (frame - it->second.lastFrame < 3u) {
            ++it;
            continue;
        }
        ReleaseStream(resources, state, it->second);
        it = state.streams.erase(it);
        if (state.streamBytes < STREAM_BUDGET - UPLOAD_BUDGET) {
            break;
        }
    }
}

/// @brief 浅い階層 (大まかな形) のページから順に、予算の範囲内でできるだけ GPU へ送る。
void UploadStreamPages(ResourceManager& resources, MeshletDrawResources& state, MeshletDrawResources::Stream& stream,
                       const MeshletClusterData& source, uint32_t desiredDepth)
{
    constexpr size_t STREAM_BUDGET = 64u * 1024u * 1024u;
    constexpr size_t UPLOAD_BUDGET = 512u * 1024u;
    while (stream.nextPage < source.streamPages.size()) {
        const auto& page = source.streamPages[stream.nextPage];
        if (page.depth > desiredDepth) {
            break;
        }
        const size_t bytes = page.words.size() * sizeof(uint32_t);
        if (bytes > STREAM_BUDGET - state.streamBytes || bytes > UPLOAD_BUDGET - state.uploadedBytes) {
            break;
        }
        const auto handle = resources.Buffers().CreateGpuLocalStructured(page.words.data(),
            static_cast<uint32_t>(page.words.size()), sizeof(uint32_t));
        if (!handle.IsValid()) {
            break;
        }
        stream.pages.push_back(handle);
        ++stream.nextPage;
        stream.bytes += bytes;
        state.streamBytes += bytes;
        state.uploadedBytes += bytes;
    }
}

/// @brief ページ表 (ページの場所を引く表) を作り直す。どのページも GPU 上の番号 (bindless index) が付いてからでないと作れない。
bool RebuildPageTable(ResourceManager& resources, IRenderResourceFactory& resourceOps, MeshletDrawResources::Stream& stream,
                      const MeshletClusterData& source, uint32_t residentDepth, uint32_t nodeCount)
{
    resourceOps.ExecuteResourceOperation([&] {
        while (stream.descriptors.size() < stream.pages.size()) {
            const auto* buffer = resources.Get(stream.pages[stream.descriptors.size()]);
            const auto descriptor = buffer ? buffer->GetBindlessIndex() : INVALID_BINDLESS_INDEX;
            if (descriptor == INVALID_BINDLESS_INDEX) {
                break;
            }
            stream.descriptors.push_back(descriptor);
        }
    });
    if (stream.descriptors.size() != stream.pages.size()) {
        return false;
    }
    auto rows = source.streamTable;
    for (size_t i = nodeCount; i < rows.size(); i += 3) {
        const uint32_t page = rows[i];
        rows[i] = page < stream.descriptors.size() && source.streamPages[page].depth <= residentDepth
            ? stream.descriptors[page] : INVALID_BINDLESS_INDEX;
    }
    const auto table = resources.Buffers().CreateGpuLocalStructured(rows.data(),
        static_cast<uint32_t>(rows.size()), sizeof(uint32_t));
    if (!table.IsValid()) {
        return false;
    }
    if (stream.table.IsValid()) {
        resources.Release(stream.table);
    }
    stream.table = table;
    stream.tableDepth = residentDepth;
    return true;
}

bool PrepareClusterPages(ResourceManager& resources, IRenderResourceFactory& resourceOps, MeshletDrawResources& state, const RenderMeshItem& item,
    uint32_t desiredDepth, MeshletDrawBuild& build)
{
    // クラスター LOD の詳細データ (ページ) を、予算の範囲内で GPU へ少しずつ送り (ストリーミング)、描画命令へ結び付ける。
    // 呼ばれる時期: 描画の準備で、メッシュごとに。成功したら true。
    // 予算: 全体で 64MiB、1 フレームで送る量は 512KiB まで。frame が変わったときだけ、古いストリームの掃除を行う。
    FBZZ_PROFILE_SCOPE("Meshlet::PreparePages");
    const auto frame = resources.Lifetime().FrameStamp();
    if (state.streamFrame != frame) {
        SweepStreams(resources, state, frame);
    }
    // このメッシュ専用のストリームを取り出す。メッシュの元データが入れ替わっていたら、古いページを解放して作り直す。
    const auto& source = *item.Geometry().clusterLod;
    if (source.streamPages.empty()) {
        return false;
    }
    const uint64_t key = (static_cast<uint64_t>(item.Geometry().vertexBuffer.gen) << 32u) | item.Geometry().vertexBuffer.id;
    auto& stream = state.streams[key];
    if (stream.source.lock() != item.Geometry().clusterLod) {
        ReleaseStream(resources, state, stream);
        stream = {};
        stream.source = item.Geometry().clusterLod;
    }
    stream.lastFrame = frame;
    UploadStreamPages(resources, state, stream, source, desiredDepth);
    if (stream.nextPage == 0) {
        return false;
    }
    // いま GPU に載っている階層の深さ (residentDepth) を求める。同じ深さのページが一部しか載っていなければ、1 つ浅い深さまでを使う。
    uint32_t residentDepth = source.streamPages[stream.nextPage - 1].depth;
    if (stream.nextPage < source.streamPages.size() && source.streamPages[stream.nextPage].depth == residentDepth) {
        if (residentDepth == 0) {
            return false;
        }
        --residentDepth;
    }
    const auto nodeCount = static_cast<uint32_t>(source.streamTable.size() - source.meshletCount * 3u);
    if (stream.tableDepth != residentDepth && !RebuildPageTable(resources, resourceOps, stream, source, residentDepth, nodeCount)) {
        return false;
    }
    // 必要な値をシェーダーの定数と描画命令へ設定して終了する。
    build.pageConstants.nodeCount = nodeCount;
    build.pageConstants.residentDepth = residentDepth;
    build.meshCall.auxiliaryPsBuffers[AuxiliaryPixelBufferIndex(srv::MESHLET_PAGE_TABLE)] = stream.table;
    build.meshCall.meshletPages = stream.pages;
    return true;
}

/// @brief Vector3 の 3 成分がすべて有限か (NaN や無限大を含まないか)。
bool IsFiniteVector(const math::Vector3& value)
{
    return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
}

/// @brief 視錐台の平面として使えるか。法線と距離が有限で、法線が (ほぼ) 0 の長さではないこと。
bool IsUsablePlane(const math::Plane& plane)
{
    const float normalLengthSquared = plane.normal.LengthSq();
    return IsFiniteVector(plane.normal) && std::isfinite(plane.distance)
        && std::isfinite(normalLengthSquared) && normalLengthSquared > 1.0e-20f;
}

bool BuildConstants(const math::Frustum& frustum, uint32_t meshletCount,
                    uint32_t vertexStride, bool frustumCullingEnabled,
                    MeshletGeometryConstants& out)
{
    // 視錐台の 6 つの平面を、メッシュシェーダーの定数へ詰める。法線が壊れた平面があれば false を返す。
    out = {};
    out.meshletCount = meshletCount;
    out.vertexStride = vertexStride;
    out.positionOffset = 0;
    bool validFrustum = true;
    for (int i = 0; i < math::Frustum::PLANE_COUNT; ++i) {
        const math::Plane plane = frustum.GetPlane(i);
        if (!IsUsablePlane(plane)) {
            validFrustum = false;
            continue;
        }
        out.frustumPlanes[static_cast<size_t>(i)] = {
            plane.normal.x, plane.normal.y, plane.normal.z, plane.distance
        };
    }
    out.cullingEnabled = validFrustum && frustumCullingEnabled ? 1u : 0u;
    return validFrustum;
}

/// @brief メッシュの境界ボックス (AABB) を、ワールド座標の中心と半分の大きさへ変換する。ローカルの境界が壊れている、
/// @note またはワールド行列が平行移動と拡縮だけの形 (最下行が 0,0,0,1) でない、変換結果が非有限なら false。
bool ComputeWorldBounds(const MeshletGeometry& geometry, const math::Matrix4& world,
                        math::Vector3& worldCenter, math::Vector3& worldExtents)
{
    const math::Vector3 localMin{geometry.boundsMin[0], geometry.boundsMin[1], geometry.boundsMin[2]};
    const math::Vector3 localMax{geometry.boundsMax[0], geometry.boundsMax[1], geometry.boundsMax[2]};
    if (!IsFiniteVector(localMin) || !IsFiniteVector(localMax)
        || localMin.x > localMax.x || localMin.y > localMax.y || localMin.z > localMax.z) {
        return false;
    }
    const math::Vector3 localCenter = (localMin + localMax) * 0.5f;
    const math::Vector3 localExtents = (localMax - localMin) * 0.5f;
    if (std::abs(world.m[3][0]) > 1.0e-6f || std::abs(world.m[3][1]) > 1.0e-6f
        || std::abs(world.m[3][2]) > 1.0e-6f || std::abs(world.m[3][3] - 1.0f) > 1.0e-6f) {
        return false;
    }
    const math::Vector4 worldCenter4 = world * math::Vector4{localCenter, 1.0f};
    const auto projectRow = [&](size_t row) {
        return std::abs(world.m[row][0]) * localExtents.x
            + std::abs(world.m[row][1]) * localExtents.y
            + std::abs(world.m[row][2]) * localExtents.z;
    };
    worldExtents = math::Vector3{projectRow(0), projectRow(1), projectRow(2)};
    worldCenter = math::Vector3{worldCenter4.x, worldCenter4.y, worldCenter4.z};
    if (!IsFiniteVector(worldCenter) || !std::isfinite(worldCenter4.w) || !IsFiniteVector(worldExtents)) {
        return false;
    }
    const float boundsMagnitude = (std::max)({
        std::abs(worldCenter.x), std::abs(worldCenter.y), std::abs(worldCenter.z),
        worldExtents.x, worldExtents.y, worldExtents.z });
    // 丸め誤差で、はみ出しの判定が不安定にならないよう、範囲をわずかに広げる。
    const float roundingGuard = (std::max)(1.0e-5f, boundsMagnitude * 1.0e-6f);
    worldExtents.x += roundingGuard;
    worldExtents.y += roundingGuard;
    worldExtents.z += roundingGuard;
    return true;
}

/// @brief メッシュレット単位の棄却が、メッシュシェーダーの起動費用を上回るかを見積もる。
/// @note 平面への食い込み量の閾値は計測を参考にした値で、実際の効果はメッシュレットの分布で決まる。
/// @see Docs/design/gpu-driven-geometry.md partial visibility crossover.
bool HasMeaningfulFrustumClipping(const MeshletGeometry& geometry,
    const math::Matrix4& world, const math::Frustum& frustum)
{
    // メッシュの境界ボックス (AABB) を、ワールド座標へ変換して、視錐台のどれかの面から十分にはみ出しているかを調べる。
    // 手順: ローカルの境界を検証 -> ワールドの中心と大きさに変換 -> 各面について、はみ出す割合を計算し、閾値以上なら true。
    math::Vector3 worldCenter;
    math::Vector3 worldExtents;
    if (!ComputeWorldBounds(geometry, world, worldCenter, worldExtents)) {
        return false;
    }
    // 6 つの面を順に調べる。support は、面の法線方向へ見たボックスの半分の幅。centerDistance は、ボックスの中心から面までの符号付き距離 (負なら内側の反対側)。
    for (int planeIndex = 0; planeIndex < math::Frustum::PLANE_COUNT; ++planeIndex) {
        const math::Plane plane = frustum.GetPlane(planeIndex);
        if (!IsUsablePlane(plane)) {
            return false;
        }
        const float support = std::abs(plane.normal.x) * worldExtents.x
            + std::abs(plane.normal.y) * worldExtents.y
            + std::abs(plane.normal.z) * worldExtents.z;
        const float centerDistance = math::Vector3::Dot(plane.normal, worldCenter) + plane.distance;
        if (!std::isfinite(support) || !std::isfinite(centerDistance)) {
            return false;
        }
        if (support <= 1.0e-20f) {
            if (centerDistance < 0.0f) {
                return true;
            }
            continue;
        }
        // はみ出す割合 = (半分の幅 - 中心の距離) / 全幅。閾値以上ならメッシュレット単位の棄却に意味がある。
        const float clippedFraction = (support - centerDistance) / (2.0f * support);
        if (std::isfinite(clippedFraction) && clippedFraction >= kMinimumMeshletClippedFraction) {
            return true;
        }
    }
    return false;
}

} // namespace

namespace {
/// @brief 形状の条件 (頂点・インデックスの形式、三角形の数、標準 PBR の材質があるか) を満たすか。パスには依存しない。
bool HasMeshletCompatibleGeometry(const RenderMeshItem& item, bool skinned)
{
    const auto& mesh = item.Geometry();
    return !(skinned ? !mesh.clusterLod || mesh.vertexStride != sizeof(SkinnedVertex) : mesh.deformedVertexBuffer.IsValid())
        && mesh.vertexBuffer.IsValid() && mesh.indexBuffer.IsValid()
        && item.material.valid
        && mesh.vertexCount != 0 && mesh.indexCount >= (mesh.clusterLod ? CLUSTER_MIN_TRIANGLES : kMeshletMinimumTriangleCount) * 3u
        && mesh.indexCount % 3u == 0 && mesh.vertexPositionOffset == 0
        && HasStandardPbrVariant(item);
}

/// @brief 影のパス (通常の影・マスク付きの影) の候補条件。位置だけを読むので頂点形式の制約はゆるい。
/// @note マスク付きの影はクラスター LOD でアルファや風を持つ材質、通常の影はアルファも風も持たない材質だけが対象になる。
bool IsShadowMeshletCandidate(const RenderMeshItem& item, bool skinned, MeshletDrawPass pass)
{
    const auto& mesh = item.Geometry();
    const bool alphaOrWind = item.material.alphaCutoff > 0.0f
        || MaterialGeometryParameter(item.material, 64u) > 0.0f
        || MaterialGeometryParameter(item.material, 68u) > 0.0f;
    if (mesh.vertexStride < sizeof(math::Vector3) || mesh.vertexStride % sizeof(uint32_t) != 0
        || !IsOpaqueBlend(item.material.capabilities.blend)) {
        return false;
    }
    if (pass == MeshletDrawPass::SHADOW_MASKED) {
        return mesh.clusterLod && alphaOrWind && (skinned || mesh.vertexStride == sizeof(Vertex));
    }
    return !alphaOrWind;
}
} // namespace

bool IsMeshletDrawCandidate(const RenderMeshItem& item, bool skinned, MeshletDrawPass pass)
{
    // メッシュをメッシュシェーダーで描く候補にできるかを判定する。頂点やインデックスの形式、三角形の数、材質の条件 (標準 PBR、不透明、風・アルファの扱いなど) を全て満たす必要がある。
    // pass は GBuffer、影、マスク付きの影のどれか。skinned は骨で変形するメッシュかどうか。
    if (!HasMeshletCompatibleGeometry(item, skinned)) {
        return false;
    }
    if (pass == MeshletDrawPass::GBUFFER) {
        return (skinned || item.Geometry().vertexStride == sizeof(Vertex))
            && item.material.capabilities.gbufferEquivalentShader
            && !item.material.capabilities.advancedLobe
            && item.material.shaderCapabilities.SupportsGBuffer();
    }
    return IsShadowMeshletCandidate(item, skinned, pass);
}

bool CanUseGBufferClusterLod(const RenderObject& object, const RenderMeshItem& item)
{
    // GBuffer の描画でクラスター LOD を使えるかを判定する。LOD のディザや風のパディングが無く、頂点・インデックスの版が 1 で、候補の条件も満たすとき。
    return object.lodDither == 0.0f && object.leafWindBoundsPadding >= 0.0f
        && item.Geometry().vertexContentVersion == 1u && item.Geometry().indexContentVersion == 1u
        && HasClusterLodMaterial(item) && IsMeshletDrawCandidate(item, object.skinned, MeshletDrawPass::GBUFFER);
}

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
bool PreparePagedClusters(ResourceManager& resources, IRenderResourceFactory& resourceOps, MeshletDrawResources& state,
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
    const math::Frustum frustum = math::Frustum::FromViewProjection(request.viewProjection);
    const bool validFrustum = BuildConstants(frustum, geometry.meshletCount,
        request.skinned && draw.vertexBuffer != request.item.Geometry().vertexBuffer ? sizeof(Vertex) : geometry.vertexStride,
        request.frustumCullingEnabled, build.constants);
    if (!request.forceMesh && (!validFrustum || (!build.clustered && !HasMeaningfulFrustumClipping(geometry, request.world, frustum)))) {
        return false;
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

bool TryPrepareMeshletDraw(ResourceManager& resources, const IRendererInfo& info, IRenderResourceFactory& resourceOps,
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

bool QueueCompactedMeshletDraw(const RenderViewInputs& ctx, const DrawCall& draw, MeshletDrawPass pass,
    const DrawCall& fallback, const MeshletClusterInstances* instances)
{
    // GPU 側で「見えるメッシュレットだけ」を選び出し (コンパクション)、その数だけ間接描画 (描く数を GPU が決める描画) する、2 段の処理を積む。
    // 手順: (1) リセット用の Compute で出力をクリア、(2) 選別用の Compute でメッシュレットごとに可視判定して ID と数を書く、(3) その結果で描画。
    // 失敗した (false) 場合、呼び出し側は選別なしで描く。
    FBZZ_PROFILE_SCOPE("Meshlet::Compact");
    auto& resources = ctx.resources;
    auto& state = StateFor(resources);
    // GPU が間接描画に対応していない、または候補が少なすぎる (32 未満) ときは、選別の費用に見合わないので使わない。
    if (!ctx.info.SupportsIndirectDraw() || (!instances && draw.meshGroupCountX < 32u)) {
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
    gpu_cull_detail::SubmitCullDraw(ctx.commands, resources, compact, indirect, fallback, &reset);
    return true;
}

void CountMeshletDraw(const RenderViewInputs& ctx, RenderPassOutputs& out, const DrawCall& draw, MeshletDrawPass pass)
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

ResourceHandle<ConstantBufferTag> MeshletWindFrame(const RenderViewInputs& ctx)
{
    // メッシュレット描画で風の揺れに使う時間の定数バッファを返す。フレームごとに 1 回だけ時間を書き込み、同じフレームの描画で共有する。
    auto& resources = ctx.resources;
    auto& state = StateFor(resources);
    if (!state.windFrame.IsValid()) {
        state.windFrame = resources.Buffers().CreateConstant(sizeof(PostProcCB));
    }
    if (state.windFrame.IsValid() && state.windFrameStamp != resources.Lifetime().FrameStamp()) {
        PostProcCB wind{};
        wind.time = ctx.time;
        resources.Update(state.windFrame, &wind, sizeof(wind));
        state.windFrameStamp = resources.Lifetime().FrameStamp();
    }
    return state.windFrame;
}

void RequestMeshletPipeline(PipelineRequestSink& sink, ResourceManager& resources, MeshletDrawPass pass,
                            ResourceHandle<PipelineStateTag> pipelineState, ResourceHandle<RenderTargetTag> target)
{
    // メッシュシェーダーを使う描画の PSO を要求する。シェーダーを読み込めない、または描画先が無いときは何もしない。
    const ResourceHandle<ShaderTag> meshShader = MeshletShader(resources, StateFor(resources), pass);
    if (!meshShader.IsValid() || !target.IsValid()) {
        return;
    }
    PipelineRequest request;
    request.shader = meshShader;
    request.pipelineState = pipelineState;
    request.target = target;
    request.meshShader = true;
    sink.Add(request);
}

void SubmitMeshletDraw(const RenderViewInputs& ctx, RenderPassOutputs& out, const DrawCall& draw, MeshletDrawPass pass)
{
    // メッシュレットの描画を送る。GPU 側の選別が使えればそれを積み、使えなければ通常の描画として送る (GBuffer か影かで統計の数え方が異なる)。
    if (QueueCompactedMeshletDraw(ctx, draw, pass, draw, nullptr)) {
        CountMeshletDraw(ctx, out, draw, pass);
    }
    else if (pass == MeshletDrawPass::GBUFFER) {
        SubmitCounted(ctx, out, draw);
    }
    else {
        SubmitCountedShadow(ctx, out, draw);
    }
}

bool TrySubmitInstancedClusterDraw(const RenderViewInputs& ctx, RenderPassOutputs& out, const MeshletDrawRequest& request, const DrawCall& indexedDraw)
{
    const auto& item = request.item;
    const auto& instances = *request.instances;
    // 同じメッシュを多数並べたインスタンス (木々など) を、クラスター単位で GPU が選別して描く。使えない条件では false を返し、呼び出し側が通常の描画を行う。
    // 一時メモリを抑えるため、クラスター数 x インスタンス数の組み合わせが大きすぎるときは、この経路を使わず、既存の常駐メッシュの描画を保つ。
    constexpr uint32_t MAX_PAIR_CANDIDATES = 512u * 1024u;
    if (!item.Geometry().clusterLod || !instances.capacity || !ctx.info.SupportsIndirectDraw()
        || !instances.rows.IsValid() || !instances.ids.IsValid()
        || item.Geometry().clusterLod->meshletCount > MAX_PAIR_CANDIDATES / instances.capacity) {
        return false;
    }
    auto draw = indexedDraw;
    if (!TryPrepareMeshletDraw(ctx.resources, ctx.info, ctx.resourceOps, request, draw)) {
        return false;
    }
    if (!QueueCompactedMeshletDraw(ctx, draw, request.pass, indexedDraw, &instances)) {
        return false;
    }
    CountMeshletDraw(ctx, out, indexedDraw, request.pass);
    return true;
}

} // namespace fbzz::renderer
