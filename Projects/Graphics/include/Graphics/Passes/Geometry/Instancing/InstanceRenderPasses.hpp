/// @file    InstanceRenderPasses.hpp
/// @brief   GPU に保持した樹木・ディテールの集合を、カラー、影、選択、モーションベクトルの各パスで描く。
/// @author  Hasegawa Jin
/// @date    2026-10-10
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Pipeline/Passes/RenderPassContext.hpp>
#include <span>
namespace fbzz::renderer {
struct GpuHiZ;
/// @brief 現在のカラービューに、地形の深度で GPU 可視判定できる InstanceSet があるか調べる。
[[nodiscard]] FBZZ_GRAPHICS_API bool HasTerrainHiZInstanceCandidates(const RenderPassContext& context);
FBZZ_GRAPHICS_API void ExecuteInstanceGBuffer(RenderPassContext& context);
FBZZ_GRAPHICS_API void ExecuteInstanceForward(RenderPassContext& context);
/// @note 現在のカラービューとビューポートから作った階層深度を、このパスの実行中に読み取る。
FBZZ_GRAPHICS_API void ExecuteInstanceGBuffer(RenderPassContext& context,const GpuHiZ& hierarchy);
/// @copydoc ExecuteInstanceGBuffer(RenderPassContext&,const GpuHiZ&)
FBZZ_GRAPHICS_API void ExecuteInstanceForward(RenderPassContext& context,const GpuHiZ& hierarchy);
FBZZ_GRAPHICS_API void ExecuteInstanceSelection(RenderPassContext& context);
FBZZ_GRAPHICS_API void ExecuteInstanceVelocity(RenderPassContext& context);
/// @note 通常 Z のプローブキャプチャでは専用のカメラと影・ライトクッキーを使い、プローブの所有オブジェクトを除外する。
FBZZ_GRAPHICS_API void ExecuteInstanceCapture(RenderPassContext& context,const Camera& captureCamera,uint32_t resolution,
    uint32_t excludedIndex,uint32_t excludedGeneration,std::span<const uint32_t> excludedIndices = {});
FBZZ_GRAPHICS_API void SubmitInstanceShadows(RenderPassContext& context,const math::Frustum& frustum,
    ResourceHandle<ConstantBufferTag> frameConstants);
} // namespace fbzz::renderer
