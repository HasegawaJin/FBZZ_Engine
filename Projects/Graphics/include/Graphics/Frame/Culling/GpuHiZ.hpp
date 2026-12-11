/// @file    GpuHiZ.hpp
/// @brief   現在の描画深度から作る GPU 遮蔽階層。
/// @author  Hasegawa Jin
/// @date    2026-11-07
#pragma once
#include <Graphics/Frame/RenderData/RenderInputsFwd.hpp>
#include <Graphics/Api.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <Math/LinearAlgebra/Matrix4.hpp>
#include <Math/LinearAlgebra/Vector4.hpp>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <string_view>

namespace fbzz::math {
struct Frustum;
}

namespace fbzz::renderer {

class IRenderContext;
class IRendererInfo;
class ResourceManager;
struct DrawCall;
struct RenderViewInputs;
struct RenderPassOutputs;

inline constexpr std::string_view OCCLUDER_DEPTH = "OccluderDepth";
inline constexpr std::string_view OCCLUSION_HIZ = "OcclusionHiZ";
inline constexpr std::string_view OCCLUSION_DRAW_ARGUMENTS = "OcclusionDrawArguments";
inline constexpr std::string_view DEPTH_PREPASS = "DepthPrePass";
inline constexpr std::string_view BUILD_OCCLUSION_HIZ = "BuildOcclusionHiZ";
inline constexpr std::string_view CULL_OCCLUDED_MESHES = "CullOccludedMeshes";
inline constexpr uint32_t OCCLUSION_DRAW_ARGUMENT_STRIDE = 20;
/// @note MeshOcclusionView::flags のビット。MeshOcclusionCull.cs.hlsl と同じ値。
inline constexpr uint32_t MESH_CULL_FRUSTUM = 1u; ///< 視錐台の 6 平面で判定する。
inline constexpr uint32_t MESH_CULL_OCCLUSION = 2u; ///< Hi-Z で遮蔽を判定する。

/// @brief GPU のメッシュ判定シェーダーへ渡す、候補メッシュ 1 件ぶんの入力。HLSL 側の Candidate と同じ並びで、32 バイト固定。
struct MeshOcclusionCandidate {
    math::Vector4 bounds;  ///< ワールド空間の境界球 (xyz=中心、w=半径)。
    uint32_t indexCount;  ///< メッシュのインデックス数。
    uint32_t padding[3]{};  ///< GPU 構造体の 16 バイト境界へ合わせる詰め物。
};
static_assert(sizeof(MeshOcclusionCandidate) == 32);

/// @brief GPU のメッシュ判定シェーダーへ渡す、ビュー全体の定数。HLSL 側の OcclusionView と同じ並びで、176 バイト固定。
struct MeshOcclusionView {
    math::Matrix4 viewProjection;  ///< 遮蔽の判定に使うビュー射影行列。
    math::Vector4 planes[6]{};  ///< 視錐台の 6 平面 (xyz = 内向きの単位法線、w = 距離)。MESH_CULL_FRUSTUM のときだけ読む。
    uint32_t width = 0;  ///< Hi-Z の元になった深度の幅 [px]。
    uint32_t height = 0;  ///< Hi-Z の元になった深度の高さ [px]。
    uint32_t candidateCount = 0;  ///< 候補数。
    uint32_t flags = 0;  ///< MESH_CULL_FRUSTUM と MESH_CULL_OCCLUSION の組み合わせ。
};
static_assert(sizeof(MeshOcclusionView) == 176);

/// @note float の各段を row-major で連結する。先頭段は 4×4 ピクセルを覆い、各軸の段寸法は切り上げる。
/// @note 寸法はビュー内のピクセル数。描画を続ける同じビューと深度書き込みだけに対応する。
struct GpuHiZ {
    ResourceHandle<StructuredBufferTag> depths; ///< 遮蔽判定で読む縮約済み深度バッファのハンドル。
    uint32_t width = 0; ///< 縮約済み深度の横方向の要素数。
    uint32_t height = 0; ///< 縮約済み深度の縦方向の要素数。
    bool reversedZ = false; ///< 手前ほど深度が大きくなる投影を使用したか。
};

/// @brief Hi-Z を作る描画先上の矩形 [px]。すべて 0 なら描画先全体を示す。
struct HiZViewport {
    uint32_t x = 0; ///< 矩形の左端。
    uint32_t y = 0; ///< 矩形の上端。
    uint32_t width = 0; ///< 矩形の幅。
    uint32_t height = 0; ///< 矩形の高さ。
};

/// @param[in] source 現在の描画先。深度を書いた後、後続の描画が始まる前に呼ぶ。
/// @param[in] viewport 対象の矩形。すべて 0 なら描画先全体。
/// @return 構築できなければ depths は無効。構築後は source と指定ビューポートを復元する。
/// @pre DIRECT queue の独立 dispatch。相互依存のない compute batch 内で呼ばないこと。
[[nodiscard]] FBZZ_GRAPHICS_API GpuHiZ BuildGpuHiZ(IRenderContext& commands, const IRendererInfo& info,
    ResourceManager& resources,
    ResourceHandle<RenderTargetTag> source, const HiZViewport& viewport = {});

[[nodiscard]] bool SupportsViewGpuOcclusion(const RenderViewInputs& ctx);
[[nodiscard]] bool DrawOpaqueOccluderDepth(const RenderViewInputs& ctx, RenderPassOutputs& out);
void CullOccludedMeshes(const RenderViewInputs& ctx, const GpuHiZ& hierarchy);
[[nodiscard]] GpuHiZ ReadViewGpuHiZ(const RenderViewInputs& ctx);
[[nodiscard]] bool BindMeshOcclusionArguments(const RenderViewInputs& ctx, RenderPassOutputs& out, const RenderInputs& scene, std::size_t itemIndex,
    ResourceHandle<StructuredBufferTag> arguments, DrawCall& draw);

/// @brief 視錐台の 6 平面を、MeshOcclusionView::planes の形 (xyz = 内向きの単位法線、w = 距離) で書き込む。
/// @param[in] frustum CPU の視錐台判定と同じ視錐台。並びは Frustum::GetPlane と同じ。
/// @param[out] view 平面を書き込む先。ほかの項目は変えない。
FBZZ_GRAPHICS_API void WriteFrustumPlanes(const math::Frustum& frustum, MeshOcclusionView& view);

/// @brief 候補を GPU へ送り、メッシュ判定のコンピュート (MeshOcclusionCull.cs.hlsl) を 1 回呼ぶ。
/// @param[in] view ビューの定数。candidateCount は candidates の数で上書きする。
/// @param[in] candidates 判定する候補。空なら何もしない。
/// @param[in] hierarchy MESH_CULL_OCCLUSION のとき読む Hi-Z。視錐台だけのときも、シェーダーの束縛のため有効なバッファを渡す。
/// @param[in] isCurrent バッファを借りた後と dispatch の後に呼び、false ならそこで打ち切る。空なら確かめない。
/// @return 描画引数 (候補 1 件につき OCCLUSION_DRAW_ARGUMENT_STRIDE バイトの D3D12_DRAW_INDEXED_ARGUMENTS) のバッファ。呼べなければ無効なハンドル。
[[nodiscard]] FBZZ_GRAPHICS_API ResourceHandle<StructuredBufferTag> DispatchMeshCull(IRenderContext& commands,
    ResourceManager& resources, MeshOcclusionView view, std::span<const MeshOcclusionCandidate> candidates,
    ResourceHandle<StructuredBufferTag> hierarchy, const std::function<bool()>& isCurrent = {});

} // namespace fbzz::renderer
