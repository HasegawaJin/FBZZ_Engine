/// @file    InstanceRenderPasses.hpp
/// @brief   GPU に保持した樹木・ディテールの集合を、カラー、影、選択、モーションベクトルの各パスで描く。
/// @author  Hasegawa Jin
/// @date    2026-10-10
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include <Graphics/RHI/State/PipelineRequest.hpp>
#include <span>
namespace fbzz::renderer {
struct GpuHiZ;
/// @brief 現在のカラービューに、地形の深度で GPU 可視判定できる InstanceSet があるか調べる。
[[nodiscard]] FBZZ_GRAPHICS_API bool HasTerrainHiZInstanceCandidates(const RenderViewInputs& context);
FBZZ_GRAPHICS_API void ExecuteInstanceGBuffer(const RenderViewInputs& context, RenderPassOutputs& out);
FBZZ_GRAPHICS_API void ExecuteInstanceForward(const RenderViewInputs& context, RenderPassOutputs& out);
/// @note 現在のカラービューとビューポートから作った階層深度を、このパスの実行中に読み取る。
FBZZ_GRAPHICS_API void ExecuteInstanceGBuffer(const RenderViewInputs& context, RenderPassOutputs& out,const GpuHiZ& hierarchy);
/// @copydoc ExecuteInstanceGBuffer(const RenderViewInputs&,RenderPassOutputs&,const GpuHiZ&)
FBZZ_GRAPHICS_API void ExecuteInstanceForward(const RenderViewInputs& context, RenderPassOutputs& out,const GpuHiZ& hierarchy);
FBZZ_GRAPHICS_API void ExecuteInstanceSelection(const RenderViewInputs& context, RenderPassOutputs& out);
FBZZ_GRAPHICS_API void ExecuteInstanceVelocity(const RenderViewInputs& context, RenderPassOutputs& out);
/// @note 通常 Z のプローブキャプチャでは専用のカメラと影・ライトクッキーを使い、プローブの所有オブジェクトを除外する。
FBZZ_GRAPHICS_API void ExecuteInstanceCapture(const RenderViewInputs& context,const Camera& captureCamera,uint32_t resolution,
    uint32_t excludedIndex,uint32_t excludedGeneration,std::span<const uint32_t> excludedIndices = {});
FBZZ_GRAPHICS_API void SubmitInstanceShadows(const RenderViewInputs& context, RenderPassOutputs& out,const math::Frustum& frustum,
    ResourceHandle<ConstantBufferTag> frameConstants);

/// @brief ExecuteInstanceGBuffer が引く PSO (常駐シェーダー・個別描画シェーダー・クラスターのメッシュシェーダー) を GBuffer へ要求する。
/// @param[in,out] sink 要求の受け取り口。
/// @param[in] context 描画対象の RenderInputs と描画先の登録簿。配置物が無ければ何もしない。
FBZZ_GRAPHICS_API void RequestInstanceGBufferPipelines(PipelineRequestSink& sink, const RenderViewInputs& context);
/// @brief ExecuteInstanceForward が引く PSO を HDR へ要求する。
/// @param[in,out] sink 要求の受け取り口。
/// @param[in] context 描画対象の RenderInputs と描画先の登録簿。
FBZZ_GRAPHICS_API void RequestInstanceForwardPipelines(PipelineRequestSink& sink, const RenderViewInputs& context);
/// @brief ExecuteInstanceVelocity が引く PSO を速度バッファへ要求する。
/// @param[in,out] sink 要求の受け取り口。
/// @param[in] context 描画対象の RenderInputs と描画先の登録簿。
FBZZ_GRAPHICS_API void RequestInstanceVelocityPipelines(PipelineRequestSink& sink, const RenderViewInputs& context);
/// @brief SubmitInstanceShadows が引く PSO を、影の描画先すべてへ要求する。
/// @param[in,out] sink 要求の受け取り口。
/// @param[in] context 描画対象の RenderInputs と描画先の登録簿。
/// @param[in] targets 影の描画先。無効なハンドルは読み飛ばす。
FBZZ_GRAPHICS_API void RequestInstanceShadowPipelines(PipelineRequestSink& sink, const RenderViewInputs& context,
    std::span<const ResourceHandle<RenderTargetTag>> targets);
/// @brief ExecuteInstanceCapture (反射プローブの撮影) が引く PSO を撮影先へ要求する。
/// @param[in,out] sink 撮影の入口で集める要求の受け取り口。
/// @param[in] context 描画対象の RenderInputs。配置物が無ければ何もしない。
/// @param[in] target 撮影先。無効なら何もしない。
/// @note 除外する所有者や面ごとの視錐台では絞らず、上位集合を要求する。
FBZZ_GRAPHICS_API void RequestInstanceCapturePipelines(PipelineRequestSink& sink, const RenderViewInputs& context,
    ResourceHandle<RenderTargetTag> target);
} // namespace fbzz::renderer
