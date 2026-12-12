/// @file    RayReflectionPipeline.hpp
/// @brief   Hybrid のレイ反射のビューの計画 (被覆の判定・資源の準備) と、反射のパスのグラフへの登録。
/// @author  Hasegawa Jin
/// @date    2026-12-12
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Features/RayTracing/RayViewParts.hpp>
#include <Graphics/Features/RayTracing/Scene/RayTracingScene.hpp>

namespace fbzz::renderer {
struct RenderViewResources;
struct CommonRenderResources;
struct OpaqueRenderPlan;

/// @brief 反射先の拡散の間接光 (IBL の放射照度とライトプローブ) を、反射のシェーダーが読めるかを返す。
/// @param[in] resources テクスチャ・定数バッファを引く資源の管理器。
/// @param[in] environment IBL の放射照度とライトプローブの SH テクスチャ。
/// @param[in] view 拡張グラフィックスの定数バッファ (b8) とその写し (プローブボリュームの格子・強度)。
/// @return すべて有限で束縛できるなら true。
/// @note Enables shared point diffuse only for a typed finite b8 snapshot and live, dimension-correct irradiance/SH inputs.
[[nodiscard]] FBZZ_GRAPHICS_API bool IsRayDiffuseIndirectReady(ResourceManager& resources,
    const RenderEnvironmentState& environment, const RenderViewResources& view);
/// @brief このビューがレイ反射を記録できるかを決め、加速構造・光源表・出力・再構成を準備する。
/// @param[in] parts 効果の計画が読む部品 (解像度・カメラ・照明と環境・表示と品質の設定)。
/// @param[in,out] rayScene シーン単位の持ち主。このフレームの対象集合と TLAS を受け取る。
/// @param[in,out] screenSpace 計画値の書き込み先。外部の反射を記録できるか・再構成を準備したかを書く。
/// @param[in,out] view このビューの資源。RT のビュー別の状態を預ける。
/// @param[in,out] shared 共有資源。RT の共有状態 (シェーダー) を預ける。
/// @param[in] opaquePlan 不透明の描き方。反射の結果はディファード照明が読む。
/// @return レイ反射を記録できるなら true。
/// @note 保証済み PBR と滑らかな Hybrid 誘電体の被覆を確認し、未対応表面・照明・資源失敗では従来反射へ戻す。
/// @note 実験 RT のセッション許可なしでは Scene 走査・AS 構築・専用資源生成を行わない。
[[nodiscard]] FBZZ_GRAPHICS_API bool PrepareRayReflectionView(const RayViewParts& parts, RayTracingScene& rayScene,
    RenderScreenSpaceState& screenSpace, RenderViewResources& view, CommonRenderResources& shared,
    const OpaqueRenderPlan& opaquePlan);
/// @brief レイ反射の資源をグラフへ宣言し、反射と再構成のパスを登録する。
/// @param[in,out] pipeline 登録先のグラフ。
/// @param[in] parts 資源の管理器・IBL とライトプローブ・環境の入力。
/// @param[in] screenSpace 画面空間の計画値 (SSR を先に試す反射か)。
/// @param[in,out] view このビューの資源。RT のビュー別の状態を読む。
/// @param[in,out] shared 共有資源。RT の共有状態 (シェーダー) を読む。
/// @pre PrepareRayReflectionView が成功済み。GBuffer の書き込み後、DeferredLighting より前に登録する。
FBZZ_GRAPHICS_API void BuildRayReflectionPipeline(RenderPipeline& pipeline, const RayViewParts& parts,
    const RenderScreenSpaceState& screenSpace, RenderViewResources& view, CommonRenderResources& shared);

} // namespace fbzz::renderer
