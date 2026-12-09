/// @file    GpuHiZ.hpp
/// @brief   現在の描画深度から作る GPU 遮蔽階層。
/// @author  Hasegawa Jin
/// @date    2026-11-07
#pragma once
#include <Graphics/Frame/RenderData/RenderInputsFwd.hpp>
#include <Graphics/Api.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace fbzz::renderer {

class IRenderContext;
class IRendererInfo;
class ResourceManager;
struct DrawCall;
struct RenderViewInputs;
struct RenderPassOutputs;
class PipelineRequestSink;

inline constexpr std::string_view OCCLUDER_DEPTH = "OccluderDepth";
inline constexpr std::string_view OCCLUSION_HIZ = "OcclusionHiZ";
inline constexpr std::string_view OCCLUSION_DRAW_ARGUMENTS = "OcclusionDrawArguments";
inline constexpr std::string_view DEPTH_PREPASS = "DepthPrePass";
inline constexpr std::string_view BUILD_OCCLUSION_HIZ = "BuildOcclusionHiZ";
inline constexpr std::string_view CULL_OCCLUDED_MESHES = "CullOccludedMeshes";
inline constexpr uint32_t OCCLUSION_DRAW_ARGUMENT_STRIDE = 20;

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
/// @brief DrawOpaqueOccluderDepth が引く PSO (遮蔽用の深度シェーダーと材質ごとの PSO 記述) を要求する。
/// @param[in,out] sink 要求の受け取り口。
/// @param[in] ctx 描画対象の RenderInputs と設定。
/// @param[in] target 遮蔽用の深度の描画先。無効なら何もしない。
/// @note 画面上の大きさや遮蔽による絞り込みは Execute 側で行うため、要求は上位集合になる。
FBZZ_GRAPHICS_API void RequestOpaqueOccluderPipelines(PipelineRequestSink& sink, const RenderViewInputs& ctx,
    ResourceHandle<RenderTargetTag> target);
void CullOccludedMeshes(const RenderViewInputs& ctx, const GpuHiZ& hierarchy);
[[nodiscard]] GpuHiZ ReadViewGpuHiZ(const RenderViewInputs& ctx);
[[nodiscard]] bool BindMeshOcclusionArguments(const RenderViewInputs& ctx, RenderPassOutputs& out, const RenderInputs& scene, std::size_t itemIndex,
    ResourceHandle<StructuredBufferTag> arguments, DrawCall& draw);

} // namespace fbzz::renderer
