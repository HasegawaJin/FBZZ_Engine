/// @file    ResolvedRenderPlan.hpp
/// @brief   描画の要求を能力・被覆・準備結果から実行可能な構成へ解決する。
/// @author  Hasegawa Jin
/// @date    2026-09-30
#pragma once
#include <Graphics/Api.hpp>

#include <Graphics/Frame/View/OpaqueRenderPlan.hpp>
#include <Graphics/Frame/View/RenderMode.hpp>

namespace fbzz::renderer {

struct RenderSettings;

enum class RenderPlanReason : uint8_t {
    NONE,
    INVALID_REQUEST,
    NO_RAY_EFFECT_REQUESTED,
    INLINE_RAY_QUERY_UNAVAILABLE,
    BINDLESS_UNAVAILABLE,
    RAY_SCENE_UNAVAILABLE,
    RAY_COVERAGE_INCOMPLETE,
    RAY_PIPELINE_UNAVAILABLE,
    RASTER_SURFACE_UNAVAILABLE,
    RASTER_PIPELINE_UNAVAILABLE,
    REQUIRED_OUTPUT_UNAVAILABLE,
    DEVELOPER_MODE_REQUIRED,
    RENDER_MODE_EXTENSION_UNAVAILABLE,
};

/// @note 当該ビュー・資源世代・寸法の準備結果。ハンドルの存在だけで true にしない。
/// @note 拡張が担う描画方式 (レイトレーシングなど) の準備状況は、拡張が自分の状態から決める。
struct RenderAvailability {
    bool outputsReady = false; ///< このビューが要求する出力面の準備ができているか。
    bool rasterPipelineReady = false; ///< フォールバック先にも使うラスタ描画経路が準備できているか。
    OpaqueRenderAvailability opaque; ///< 不透明物の描画方式ごとの利用可否。
    bool clusteredLightingReady = false; ///< クラスター照明の計算と参照に必要な資源を使えるか。
};

struct RayEffectPlan {
    bool enabled = false; ///< この効果で実際にレイ追跡を使うか。
    RenderPlanReason fallbackReason = RenderPlanReason::NONE; ///< 効果を要求した方式で実行できなかった理由。
    /// @brief 全項目が等しいかを比較する。
    bool operator==(const RayEffectPlan&) const = default;
};

struct ResolvedRenderPlan {
    RenderMode requestedMode = RenderMode::RASTER; ///< 描画設定から要求されたモード。
    RenderMode effectiveMode = RenderMode::RASTER; ///< デバイス能力と資源の状態を反映して実行する描画モード。
    PathTracingProfile pathProfile = PathTracingProfile::REFERENCE; ///< パストレーシングで採用する対応範囲と品質のプロファイル。
    PrimaryVisibility primaryVisibility = PrimaryVisibility::RASTER; ///< 最初に見える面を決める描画方式。
    RayExecution rayExecution = RayExecution::NONE; ///< このビューで実際に記録するレイ追跡の実行方式。
    OpaqueRenderPlan rasterPlan; ///< 不透明物をどのラスタ経路で描くかを決めた結果。
    /// @note Raster の受け手向け。Path のヒット照明は RayLightTable を使う。
    bool clusteredLighting = false;
    RayEffectPlan shadow; ///< 影のレイ追跡を実行できるかと、代替経路を使う理由。
    RayEffectPlan reflection; ///< 反射のレイ追跡を実行できるかと、代替経路を使う理由。
    RayEffectPlan diffuseGi; ///< 間接拡散光のレイ追跡を実行できるかと、代替経路を使う理由。
    RenderPlanReason fallbackReason = RenderPlanReason::NONE; ///< 要求した方式から別の描画方式に切り替えた理由。
    RenderPlanReason failureReason = RenderPlanReason::REQUIRED_OUTPUT_UNAVAILABLE; ///< 代替を含めて描画計画を実行できない理由。NONE なら実行可能。
    /// @brief 全項目が等しいかを比較する。
    bool operator==(const ResolvedRenderPlan&) const = default;

    [[nodiscard]] bool IsValid() const { return failureReason == RenderPlanReason::NONE; }
    [[nodiscard]] bool NeedsRayScene() const
    {
        return IsValid() && rayExecution != RayExecution::NONE;
    }
};

/// @brief RASTER 以外の描画方式 (HYBRID / PATH_TRACING) の解決を引き受ける拡張側の入口。
/// @note ResolveRenderPlan が、通常経路で解決できない方式のときだけ呼ぶ。実装は IRenderExtension の ResolveRenderMode を順に呼ぶ。
class IRenderModeResolver {
public:
    virtual ~IRenderModeResolver() = default;

    /// @param[in] request 保存された描画方式の要求。mode は RASTER 以外。
    /// @param[in,out] plan 通常経路が ラスタの計画 (rasterPlan・clusteredLighting など) まで埋めた計画。引き受けたら方式・効果・復帰の結果を書く。
    /// @return 引き受けた場合は true。false なら ResolveRenderPlan が RASTER へ戻す。
    [[nodiscard]] virtual bool Resolve(const RenderModeRequest& request, ResolvedRenderPlan& plan) const = 0;
};

/// @note GPU 資源の生成・Scene 走査・設定変更を行わない。通常経路は RASTER の計画と、ラスタの利用可否だけを解決する。
/// @note HYBRID / PATH_TRACING は resolver に任せる。resolver が無い、または引き受けない場合は RASTER へ戻し、
/// @note       fallbackReason に RENDER_MODE_EXTENSION_UNAVAILABLE を返す。保存された要求 (request) は変更しない。
/// @param[in] settings 描画設定。
/// @param[in] request 保存された描画方式の要求。
/// @param[in] availability 出力面・ラスタ経路の準備結果。
/// @param[in] resolver RASTER 以外の方式を解決する拡張側の入口。null なら拡張なし。
/// @return 復帰先も未準備なら無効な Plan。fallbackReason と failureReason を別々に保持する。
/// @see Docs/design/RayTracing.md
[[nodiscard]] FBZZ_GRAPHICS_API ResolvedRenderPlan ResolveRenderPlan(
    const RenderSettings& settings, const RenderModeRequest& request,
    const RenderAvailability& availability, const IRenderModeResolver* resolver = nullptr);

/// @brief 方式を RASTER のまま実行する計画にし、要求した方式から戻した理由を記録する。
/// @param[in,out] plan 復帰を記録する計画。
/// @param[in] availability ラスタ経路が準備できているかを読む。
/// @param[in] reason 要求した方式から戻した理由。
FBZZ_GRAPHICS_API void ApplyRasterFallback(ResolvedRenderPlan& plan, const RenderAvailability& availability,
    RenderPlanReason reason);

[[nodiscard]] FBZZ_GRAPHICS_API const char* DescribeRenderPlanReason(RenderPlanReason reason);

}
