/// @file    MeshletDrawHelpers.hpp
/// @brief   Eligibility and draw preparation for static meshlet geometry.
/// @author  Hasegawa Jin
/// @date    2026-10-10
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Frame/Culling/GpuHiZ.hpp>

#include <Graphics/RHI/Commands/DrawCall.hpp>
#include <Graphics/RHI/IRenderer.hpp>
#include <Graphics/Frame/RenderData/RenderInputs.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Graphics/RHI/Resources/Format.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <Graphics/RHI/State/RenderState.hpp>
#include <Math/LinearAlgebra/Matrix4.hpp>
#include <cstdint>

namespace fbzz::renderer {

/// @brief Pass-specific meshlet shader and eligibility rules.
enum class MeshletDrawPass : uint8_t {
    GBUFFER,
    SHADOW,
    SHADOW_MASKED,
};

/// @note The unjittered color-view projection keeps the screen-error decision stable across TAA samples.
struct MeshletClusterView {
    math::Matrix4 viewProjection; ///< ワールド座標をこのビューのクリップ座標に変換する行列。
    uint32_t width; ///< 投影面積の評価に使うビューポートの幅（画素）。
    uint32_t height; ///< 投影面積の評価に使うビューポートの高さ（画素）。
    /// @note Negative means the skinning palette cannot provide a conservative bound.
    float skinDisplacement = -1.0f;
};

/// @note Indexed instance commands provide the visible ID range without GPU readback.
struct MeshletClusterInstances {
    ResourceHandle<StructuredBufferTag> rows; ///< クラスター描画で参照するインスタンス変換のバッファ。
    ResourceHandle<StructuredBufferTag> ids; ///< インスタンスの選別結果から元の変換を引くための ID 列。
    ResourceHandle<StructuredBufferTag> indexedArguments; ///< 選別後の描画数が入るインデックス描画用の間接引数バッファ。
    uint32_t argumentIndex = UINT32_MAX; ///< このバッチが使う間接引数の位置。
    uint32_t capacity = 0; ///< このバッチに渡せるインスタンス数の上限。
};

/// @brief Checks whether a static standard-surface item can use the meshlet path.
/// @param[in] item 解決済みのメッシュとマテリアルのスナップショット。
/// @param[in] skinned 描画対象のオブジェクトがスキニングを使う場合は true。
/// @param[in] pass 描画パスの種類。GBuffer は標準の 60 バイトの頂点形式を使い、影パスは位置だけを読む。
/// @return False for unsupported, small, deformed, custom, or shadow alpha-cutout inputs.
[[nodiscard]] FBZZ_GRAPHICS_API bool IsMeshletDrawCandidate(const RenderMeshItem& item, bool skinned,
                                          MeshletDrawPass pass);

/// @note A clustered color surface needs a matching depth cut and must bypass the full-resolution Hi-Z seed.
[[nodiscard]] bool CanUseGBufferClusterLod(const RenderObject& object, const RenderMeshItem& item);

/// @brief TryPrepareMeshletDraw へ渡す、描画先のビューと対象メッシュの指定。
/// @note 見えるか (メッシュレットの視錐台判定・Hi-Z の投影) は cullViewProjection、見え方 (クラスターの細かさの選択) は clusterView で決める。
/// @see Docs/design/view-culling.md
struct MeshletDrawRequest {
    const math::Matrix4& cullViewProjection; ///< 判定の行列 (ワールド → クリップ)。カメラのパスは判定ビューの行列 (RenderCullingView::viewProjection)、影は光源の行列。視錐台の平面と Hi-Z の投影に使う。
    const math::Matrix4& world; ///< 全メッシュレットのローカル境界をワールド空間へ移す行列。
    MeshletDrawPass pass; ///< 描画パスの種類。
    const RenderMeshItem& item; ///< 描画するメッシュと材質のスナップショット。
    bool skinned; ///< 骨で変形するメッシュか。
    bool frustumCullingEnabled = true; ///< 視錐台カリングを行うか。
    bool forceMesh = false; ///< 経路を明示的に比較するとき、オブジェクト全体が可視でもメッシュシェーダーを使う。
    const MeshletClusterView* clusterView = nullptr; ///< クラスター LOD の誤差判定に使うビュー。使わないなら nullptr。
    const GpuHiZ* hierarchy = nullptr; ///< 隠れたクラスターの棄却に使う Hi-Z。使わないなら nullptr。
    const MeshletClusterInstances* instances = nullptr; ///< インスタンス描画の情報。単体の描画なら nullptr。
};

/// @brief Prepares a mesh-shader DrawCall while leaving the input unchanged on failure.
/// @param[in] request 描画先のビューと対象メッシュの指定。
/// @param[in,out] inOut 元の描画命令。成功したときだけメッシュシェーダー用に書き換える。
/// @return True when inOut is a fully configured direct mesh-shader draw.
/// @note Flat meshlets require at least 25 percent estimated clipping unless forced. Cluster LOD also handles fully visible geometry.
/// @note Callers update b1 and submit immediately after success so the shared b13 upload and draw stay ordered.
/// @see https://microsoft.github.io/DirectX-Specs/d3d/MeshShader.html DispatchMesh groups and mesh output limits.
[[nodiscard]] FBZZ_GRAPHICS_API bool TryPrepareMeshletDraw(ResourceManager& resources, const IRendererInfo& info,
                                         IRenderResourceOperations& resourceOps,
                                         const MeshletDrawRequest& request, DrawCall& inOut);

class ViewCore;

struct RenderPassOutputs;
[[nodiscard]] ResourceHandle<ConstantBufferTag> MeshletWindFrame(const ViewCore& core);
FBZZ_GRAPHICS_API void SubmitMeshletDraw(const ViewCore& core, RenderPassOutputs& out, const DrawCall& draw, MeshletDrawPass pass);
/// @brief 同じメッシュを多数並べたインスタンスを、クラスター単位で GPU が選別して描く。
/// @param[in] core 描画パスの共通部分 (デバイス・資源管理器)。
/// @param[in] request 描画の指定。clusterView と instances が必須。
/// @param[in] indexedDraw 通常のインデックス描画の命令。メッシュシェーダー経路が使えないときの代替にもなる。
/// @return 使えない条件なら false。呼び出し側が通常の描画を行う。
/// @note 描画統計は加算しない。インスタンス数を CPU が知らない (GPU の選別) ことがあるので、呼び出し側が個数に合わせて数える。
[[nodiscard]] bool TrySubmitInstancedClusterDraw(const ViewCore& core, const MeshletDrawRequest& request,
    const DrawCall& indexedDraw);

} // namespace fbzz::renderer
