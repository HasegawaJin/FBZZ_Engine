/// @file    PathTracingInternal.hpp
/// @brief   Path 描画のビュー構成と Game プロファイルの資源準備が共有する、src 内部だけの宣言。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Features/RayTracing/RayRenderPayloads.hpp>
#include <Graphics/Features/RayTracing/RayTracingExtensionState.hpp>
#include <Graphics/Features/Pipeline/View/ViewPipeline.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>
#include <Graphics/Frame/Resources/OwnerHandles.hpp>
#include <Graphics/Features/Geometry/DeferredResources.hpp>
#include <Graphics/Features/RayTracing/Passes/RayPathTracePass.hpp>
#include <Graphics/Features/RayTracing/Passes/RayGameReconstructionPass.hpp>
#include <Graphics/Features/Geometry/GBufferPass.hpp>
#include <Graphics/RHI/Materials/Material.hpp>
#include <Graphics/Features/PostProcess/PostProcessPasses.hpp>
#include <Graphics/RHI/IRenderer.hpp>
#include <Graphics/Frame/RenderData/RenderInputs.hpp>
#include <Graphics/RHI/Commands/DrawCall.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include <Graphics/Features/RayTracing/RayResourceNames.hpp>
#include <Graphics/Frame/View/RenderPassNames.hpp>
#include <Math/Scalar/MathUtils.hpp>
#include "../../PostProcess/PostProcessGraphPasses.hpp"
#include "../RayGraphDeclarations.hpp"
#include <algorithm>
#include <bit>
#include <limits>


namespace fbzz::renderer::path_tracing_detail {

/// @brief Game プロファイルの再構成の資源を揃え、履歴を使い回せるかを決める。
/// @param[in] core ビューの共通部分 (資源・カメラ・解像度・シーン入力・フレーム番号)。
/// @param[in,out] view このビューの資源。RT のビュー別の状態と GBuffer を持つ。
/// @param[in,out] shared 共有資源。再構成のシェーダーを一度だけ読み込んで持つ。
/// @return 再構成の資源がすべて束縛できるなら true。
bool PrepareGameResources(const ViewCore& core, RenderViewResources& view, CommonRenderResources& shared);

} // namespace fbzz::renderer::path_tracing_detail
