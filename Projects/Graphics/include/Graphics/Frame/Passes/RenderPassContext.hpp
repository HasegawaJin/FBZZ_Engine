/// @file    RenderPassContext.hpp
/// @brief   RenderGraph 注入パスと各描画パスが共有する実行コンテキスト。
/// @author  Hasegawa Jin
/// @date    2026-06-18
#pragma once
#include <Graphics/Frame/View/Lighting/RenderLightingInput.hpp>
#include <Graphics/RHI/Geometry/SurfacePatchLod.hpp>
#include <cstdint>
#include <Graphics/Frame/RenderData/Effects/RenderSkinningInput.hpp>
#include <array>
#include <memory>
#include <Graphics/Frame/Passes/Blackboard/WaterBlackboardKeys.hpp>
#include <Graphics/Frame/Passes/Context/RenderPassInputs.hpp>
#include <Graphics/Frame/Passes/Context/RenderPassBinding.hpp>
#include <Graphics/Frame/Passes/Context/RenderPassResourceAccess.hpp>
#include <Graphics/Frame/Passes/Context/RenderViewState.hpp>
#include <Graphics/Frame/Passes/Context/RenderFeatureState.hpp>
#include <Graphics/Frame/Passes/Context/RenderShadowState.hpp>
#include <Graphics/Frame/Passes/Context/RenderEnvironmentState.hpp>
#include <Graphics/Frame/Passes/Context/RenderFrameStats.hpp>
#include <Graphics/Frame/Passes/Context/RenderDebugDrawState.hpp>
namespace fbzz::renderer {

/// @brief RenderGraph 注入パスと各描画パスが共有する実行コンテキスト。
/// @note 機能別の基底型を 1 ビュー分に束ねる。基底型は集成体の初期化順どおりに並ぶ。
/// @note 作り方: RenderPassContext{ {}, { device, resources, camera, settings, outputRT, cullingMask, handles } }。
/// @note 先頭の {} は RenderPassInputs、2 つ目が RenderPassBinding で、残りは既定値で始まる。
/// @note デバイスは IRenderer 全体ではなく、commands (記録)・info (問い合わせ)・resourceOps (資源操作) の 3 つの窓口として持つ。
/// @note IRenderer 全体 (フレーム制御・GPU 計測) が要る組み立て側は、文脈とは別に IRenderer を受け取る。
/// @note パスや補助関数が一部だけを
/// @note 必要とするときは、対応する基底型 (例: const RenderCullingState&) で受けられる。
/// @note Scene / physics::World / Component / Asset Model は含めない。Engine 側は派生型で持つ。
/// @see Docs/design/graphics-library.md
struct RenderPassContext :
    RenderPassInputs,
    RenderPassBinding,
    RenderPassResourceAccess,
    RenderViewLayout,
    RenderCullingState,
    RenderOcclusionState,
    RenderScreenSpaceState,
    RenderRayTracingState,
    RenderWaterState,
    RenderShadowState,
    RenderEnvironmentState,
    RenderSkinningState,
    RenderFrameStats,
    RenderDebugDrawState {};

/// @brief Execute 中に、水域の媒質 (テーブルと世界 XZ アトラス) を使えるかどうか。
/// @param[in] ctx 当該ビューの文脈。
/// @return 計画で使える見込みで、かつ WaterMediumAtlasPass が失敗を記録していなければ true。
/// @note 計画時 (Setup / RequestPipelines) は ctx.waterMediumPlanned を直接読むこと。失敗の記録は申告したパスだけが読める。
/// @note 失敗の記録を申告していないパスは、計画の値をそのまま使う。
[[nodiscard]] inline bool IsWaterMediumActive(const RenderPassContext& ctx)
{
    if (!ctx.waterMediumPlanned) {
        return false;
    }
    if (ctx.passResources && !ctx.passResources->IsBlackboardDeclared(bbkey::WATER_MEDIUM_INVALIDATED.name)) {
        return true;
    }
    return !ctx.Res().Blackboard(bbkey::WATER_MEDIUM_INVALIDATED);
}

/// @brief Execute 中に、水面界面マスクを使えるかどうか。
/// @param[in] ctx 当該ビューの文脈。
/// @return 計画で生成する見込みで、かつ媒質アトラスと界面マスクの失敗が記録されていなければ true。
/// @note 失敗の記録を申告していないパスは、計画の値をそのまま使う。
[[nodiscard]] inline bool IsWaterInterfaceActive(const RenderPassContext& ctx)
{
    if (!ctx.waterInterfacePlanned) {
        return false;
    }
    if (ctx.passResources && !ctx.passResources->IsBlackboardDeclared(bbkey::WATER_INTERFACE_INVALIDATED.name)) {
        return true;
    }
    return !ctx.Res().Blackboard(bbkey::WATER_INTERFACE_INVALIDATED);
}

/// @note DrawCall 1 件が描く三角形数。
/// @note indexCount=0 の非インデックス描画 (フルスクリーン三角形・SV_VertexID 生成ジオメトリ) は
/// @note vertexCount を 3 で割る必要があり、加算側で毎回書き分けると数え間違いが起きる。
[[nodiscard]] inline int DrawCallTriangleCount(const renderer::DrawCall& call)
{
    uint32_t perInstance = 0;
    switch (call.topology) {
    case renderer::PrimitiveTopology::TRIANGLE_LIST:
        perInstance = (call.indexCount > 0 ? call.indexCount : call.vertexCount) / 3u;
        break;
    case renderer::PrimitiveTopology::TRIANGLE_STRIP:
        perInstance = call.indexCount > 0 ? call.stripTriangleCount : (std::max)(call.vertexCount, 2u) - 2u;
        break;
    case renderer::PrimitiveTopology::LINE_LIST:
        break;
    }
    return static_cast<int>(perInstance * (call.instanceCount > 0 ? call.instanceCount : 1u));
}

/// @note DrawCall 1 件が描く頂点数 (インスタンシングを含む)。
/// @note インデックス描画では「メッシュのユニーク頂点数」を表示したいので vertexCount を
/// @note 優先し、埋めていないパスのために indexCount へフォールバックする。
[[nodiscard]] inline int DrawCallVertexCount(const renderer::DrawCall& call)
{
    const uint32_t perInstance = call.vertexCount > 0 ? call.vertexCount : call.indexCount;
    return static_cast<int>(perInstance * (call.instanceCount > 0 ? call.instanceCount : 1u));
}

/// @note ジオメトリ系パス共通の Submit ラッパー。カメラ視点の描画統計を同時に加算する。
/// @note Stats パネルは「実際に GPU へ投げた描画」の数値でなければ意味がない。各パスが
/// @note このヘルパーを使うことで、パスを増やしても統計が自動的に追従する。
inline void SubmitCounted(RenderPassContext& ctx, const renderer::DrawCall& call)
{
    ctx.commands.Submit(call, ctx.resources);
    ++ctx.statsDrawCalls;
    ctx.statsVertexCount   += DrawCallVertexCount(call);
    ctx.statsTriangleCount += DrawCallTriangleCount(call);
}

/// @note シャドウマップ用 Submit ラッパー。光源視点の描画をカメラ統計と分けて集計する。
inline void SubmitCountedShadow(RenderPassContext& ctx, const renderer::DrawCall& call)
{
    ctx.commands.Submit(call, ctx.resources);
    ++ctx.statsShadowDrawCalls;
    ctx.statsShadowTriangleCount += DrawCallTriangleCount(call);
}

}
