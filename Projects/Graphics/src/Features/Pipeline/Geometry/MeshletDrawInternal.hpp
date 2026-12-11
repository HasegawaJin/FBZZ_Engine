/// @file    MeshletDrawInternal.hpp
/// @brief   メッシュレット描画の準備・クラスターのページング・候補判定が共有する、src 内部だけの型と宣言。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Features/Pipeline/Geometry/MeshletDrawHelpers.hpp>
#include <Graphics/Features/Pipeline/Geometry/MeshletDrawResources.hpp>

#include <cstddef>
#include <cstdint>

namespace fbzz::renderer::meshlet_draw_detail {

/// メッシュレット描画の対象にする最小の三角形数。これより小さいメッシュは、通常の描画にする。
inline constexpr uint32_t kMeshletMinimumTriangleCount = 8192u;
/// メッシュシェーダーの起動 1 回で指定できるグループ数の上限 (65535)。これを超えるメッシュは扱わない。
inline constexpr uint32_t kMeshletMaximumDispatchGroups = 65535u;
/// 視錐台 (カメラに映る範囲) の面のどれかで、境界ボックスのこの割合以上が外へはみ出すときだけ、メッシュレット単位の棄却を使う (Docs/design/gpu-driven-geometry.md)。
inline constexpr float kMinimumMeshletClippedFraction = 0.25f;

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
    /// @note 見えるかの行列。クラスターの細かさの選択 (見え方) に使う clusterClipRows とは分ける。通常のビューでは描画の b0 の viewProjection と同じ値。
    std::array<std::array<float, 4>, 4> cullViewProjection{};  ///< Hi-Z でクラスターを判定するときの投影行列 (ワールド → クリップ、Matrix4 の並びのまま)。カメラは判定ビュー、影は光源の行列。
};
/// @note シェーダー (MeshletGeometry.hlsli の MeshletGeometryConstants) と同じ並び。cullViewProjection は 256 バイト目から始まり、16 バイト境界にそろう。
static_assert(sizeof(MeshletGeometryConstants) == 320);
static_assert(offsetof(MeshletGeometryConstants, cullViewProjection) == 256);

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


bool HasStandardPbrVariant(const RenderMeshItem& item);

bool HasClusterLodMaterial(const RenderMeshItem& item);

float MaterialGeometryParameter(const RenderMaterial& material, size_t byteOffset);

bool PrepareClusterPages(ResourceManager& resources, IRenderResourceOperations& resourceOps, MeshletDrawResources& state, const RenderMeshItem& item,
    uint32_t desiredDepth, MeshletDrawBuild& build);

bool BuildConstants(const math::Frustum& frustum, uint32_t meshletCount,
                    uint32_t vertexStride, bool frustumCullingEnabled,
                    MeshletGeometryConstants& out);

/// @brief メッシュレット単位の棄却が、メッシュシェーダーの起動費用を上回るかを見積もる。
/// @note 平面への食い込み量の閾値は計測を参考にした値で、実際の効果はメッシュレットの分布で決まる。
/// @see Docs/design/gpu-driven-geometry.md partial visibility crossover.
bool HasMeaningfulFrustumClipping(const MeshletGeometry& geometry,
    const math::Matrix4& world, const math::Frustum& frustum);

} // namespace fbzz::renderer::meshlet_draw_detail
