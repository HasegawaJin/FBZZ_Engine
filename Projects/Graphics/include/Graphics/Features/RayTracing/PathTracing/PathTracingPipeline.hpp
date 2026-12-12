/// @file    PathTracingPipeline.hpp
/// @brief   パストレース (REFERENCE・GAME) の専用ビューの準備と、ビュー全体のグラフの組み立て。
/// @author  Hasegawa Jin
/// @date    2026-12-12
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Features/RayTracing/RayViewParts.hpp>
#include <Graphics/Features/RayTracing/Scene/RayTracingScene.hpp>

namespace fbzz::renderer {
struct RenderViewResources;
struct CommonRenderResources;
struct ViewPipelineExtensions;

/// @brief このビューをパストレースの専用ビューとして描けるかを決め、加速構造・シェーダー・出力と履歴を準備する。
/// @param[in] parts 効果の計画が読む部品 (解像度・カメラ・照明と環境・表示と霧と IBL の設定・パスの上書き)。
/// @param[in,out] rayScene シーン単位の持ち主。このフレームの対象集合と TLAS を受け取る。
/// @param[in,out] view このビューの資源。RT のビュー別の状態を預ける。
/// @param[in,out] shared 共有資源。RT の共有状態 (シェーダー) を預ける。
/// @return 専用ビューを組めるなら true。
/// @note 初期 REFERENCE の静的 PBR・発光三角形・方向光・定数環境だけを許可する。
/// @note 実験 RT のセッション許可なしでは Scene 走査・AS 構築・専用資源生成を行わない。
[[nodiscard]] FBZZ_GRAPHICS_API bool PrepareRayPathView(const RayViewParts& parts, RayTracingScene& rayScene,
    RenderViewResources& view, CommonRenderResources& shared);
/// @brief 専用ビューの組み立てを始める。通常経路の計画値 (外部の反射・SSR・TAA のジッター) を切り、出力先を決めて宣言する。
/// @param[in,out] pipeline 組み立てるグラフ。パスの上書きと実行順の方針も設定する。
/// @param[in] parts 効果の計画が読む部品 (最終出力先・解像度・パスの上書き)。
/// @param[in,out] layout ビューの配置。専用ビューであること・ジッター 0・チェーンの出力先を書く。
/// @param[in,out] screenSpace 画面空間の計画値。外部の反射と SSR を切る。
/// @param[in,out] view このビューの資源。TAA の履歴を無効にし、アップスケール元を読む。
/// @param[in] extensions ホストのフック。begin (パスの登録の開始) を呼ぶ。
/// @return 内部解像度から出力解像度へ拡大するか。BuildRayPathViewPipeline へ渡す。
/// @pre PrepareRayPathView が成功済み。この後で中間資源を申告し (DeclareViewTransients)、BuildRayPathViewPipeline を呼ぶ。
FBZZ_GRAPHICS_API bool BeginRayPathView(RenderPipeline& pipeline, const RayViewParts& parts, RenderViewLayout& layout,
    RenderScreenSpaceState& screenSpace, RenderViewResources& view, const ViewPipelineExtensions& extensions);
/// @brief パストレースの資源をグラフへ宣言し、トレース・HDR への書き出し・ポストのパスを登録する。
/// @param[in,out] pipeline 登録先のグラフ。
/// @param[in] parts 効果の計画が読む部品 (資源・解像度・ブルームの設定)。
/// @param[in,out] view このビューの資源。RT のビュー別の状態と GBuffer を読む。
/// @param[in,out] shared 共有資源。色の転写のシェーダーと RT の共有状態を読む。
/// @param[in] extensions ホストのフック。診断の重ね描きと UI を呼ぶ。
/// @param[in] upscale BeginRayPathView が返した、出力解像度へ拡大するか。
/// @pre BeginRayPathView と中間資源の申告が済んでいる。Raster 照明・TAA・HDR 拡張を登録しない。
FBZZ_GRAPHICS_API void BuildRayPathViewPipeline(RenderPipeline& pipeline, const RayViewParts& parts,
    RenderViewResources& view, CommonRenderResources& shared, const ViewPipelineExtensions& extensions, bool upscale);

} // namespace fbzz::renderer
