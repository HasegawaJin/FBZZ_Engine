/// @file    InstanceRenderPasses.hpp
/// @brief   GPU に保持した樹木・ディテールの集合を、カラー、影、選択、モーションベクトルの各パスで描く。
/// @author  Hasegawa Jin
/// @date    2026-10-10
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Features/Geometry/GeometryDrawParts.hpp>
#include <Graphics/Frame/Passes/ViewCore.hpp>
#include <Graphics/Frame/Passes/ViewVisibility.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include <Graphics/RHI/Resources/Format.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <Graphics/RHI/State/RenderState.hpp>
#include <span>
namespace fbzz::renderer {
struct GpuHiZ;
/// @brief 破棄したシーンの配置物とそのプレビューの常駐データを返す。ほかのシーンと共用の描画資源は残す。
/// @param[in,out] resources 描画に使った資源管理器。配置物を描いていなければ何もしない。
/// @param[in] sceneGeneration 配置入力の識別子に使ったシーンの世代。
/// @pre このシーンの描画パスを記録していないこと。
FBZZ_GRAPHICS_API void ReleaseInstanceSceneResources(ResourceManager& resources, uint64_t sceneGeneration);

/// @brief 現在のカラービューに、地形の深度で GPU 可視判定できる InstanceSet があるか調べる。
[[nodiscard]] FBZZ_GRAPHICS_API bool HasTerrainHiZInstanceCandidates(const ViewVisibility& visibility);
FBZZ_GRAPHICS_API void ExecuteInstanceGBuffer(const GeometryDrawParts& parts, RenderPassOutputs& out);
FBZZ_GRAPHICS_API void ExecuteInstanceForward(const GeometryDrawParts& parts, RenderPassOutputs& out);
/// @note 現在のカラービューとビューポートから作った階層深度を、このパスの実行中に読み取る。
FBZZ_GRAPHICS_API void ExecuteInstanceGBuffer(const GeometryDrawParts& parts, RenderPassOutputs& out,const GpuHiZ& hierarchy);
/// @copydoc ExecuteInstanceGBuffer(const GeometryDrawParts&,RenderPassOutputs&,const GpuHiZ&)
FBZZ_GRAPHICS_API void ExecuteInstanceForward(const GeometryDrawParts& parts, RenderPassOutputs& out,const GpuHiZ& hierarchy);
FBZZ_GRAPHICS_API void ExecuteInstanceSelection(const GeometryDrawParts& parts, RenderPassOutputs& out);
FBZZ_GRAPHICS_API void ExecuteInstanceVelocity(const GeometryDrawParts& parts, RenderPassOutputs& out);
/// @brief 撮影のカメラの視点で、配置物を撮影先へ描く。
/// @param[in] core 主ビューの共通部分。ここから撮影用の入れ子のビュー (ViewCore::Capture) を作る。
/// @param[in] captureCamera 撮影のカメラ。
/// @param[in] resolution 撮影の高さ [px]。幅はカメラの縦横比から決める。
/// @param[in] excludedIndex 描かない持ち主 (撮影するプローブ自身) の添字。
/// @param[in] excludedGeneration 描かない持ち主の世代。
/// @param[in] excludedIndices 描かない元物体の添字 (昇順)。
/// @note 通常 Z のプローブキャプチャでは専用のカメラと影・ライトクッキーを使い、プローブの所有オブジェクトを除外する。
FBZZ_GRAPHICS_API void ExecuteInstanceCapture(const ViewCore& core,const Camera& captureCamera,uint32_t resolution,
    uint32_t excludedIndex,uint32_t excludedGeneration,std::span<const uint32_t> excludedIndices = {});
FBZZ_GRAPHICS_API void SubmitInstanceShadows(const GeometryDrawParts& parts, RenderPassOutputs& out,const math::Frustum& frustum,
    ResourceHandle<ConstantBufferTag> frameConstants);

} // namespace fbzz::renderer
