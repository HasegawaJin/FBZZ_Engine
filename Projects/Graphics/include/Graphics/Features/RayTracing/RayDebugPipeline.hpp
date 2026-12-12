/// @file    RayDebugPipeline.hpp
/// @brief   レイの交差診断表示 (距離・法線・インスタンス ID) のビューの準備と、診断のパスのグラフへの登録。
/// @author  Hasegawa Jin
/// @date    2026-12-12
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Features/RayTracing/Scene/RayTracingScene.hpp>
#include <Graphics/Frame/RenderGraph/GraphResourceId.hpp>
#include <Graphics/Frame/View/RenderSettings.hpp>

namespace fbzz::renderer {
struct RenderViewResources;
struct CommonRenderResources;

/// @brief 交差診断表示のビュー別の資源と、準備したレイシーン。
struct RayDebugViewResources {
    ResourceHandle<TextureTag> output; ///< レイの交差診断画像を受け取る、このビューのテクスチャ。
    ResourceHandle<ConstantBufferTag> constants; ///< 交差診断シェーダーのビュー・シーン入力を渡す定数バッファ。
    uint32_t width = 0; ///< 診断出力の幅 [px]。
    uint32_t height = 0; ///< 診断出力の高さ [px]。
    RayScene scene; ///< このビューの対象集合から抽出した CPU 側のレイシーン。
    RaySceneGpu gpu; ///< 同じレイシーンの TLAS とヒット表を参照する GPU 公開結果。
};

/// @param[in] mode 表示モード。
/// @return レイの交差診断 (距離・幾何法線・インスタンス ID) の表示なら true。
[[nodiscard]] FBZZ_GRAPHICS_API bool IsRayDebugView(ViewMode mode);
/// @brief 交差診断表示の出力・定数・シェーダーと、レイの対象集合の加速構造を準備する。
/// @param[in] core ビューの共通部分 (資源・解像度・カメラ・描画を許すレイヤー・シーン入力)。
/// @param[in] plan 表示モード (交差診断か)。
/// @param[in,out] rayScene シーン単位の持ち主。このフレームの対象集合と TLAS を受け取る。
/// @param[in,out] view このビューの資源。RT のビュー別の状態を預ける。
/// @param[in,out] shared 共有資源。RT の共有状態 (シェーダー) を預ける。
/// @return 診断のパスを登録できるなら true。
/// @note 実験 RT のセッション許可なしでは資源を生成せず false。未対応 GPU / shader / 入力失敗でも false。
[[nodiscard]] FBZZ_GRAPHICS_API bool PrepareRayDebugView(const ViewCore& core, const RenderPlanSettings& plan,
    RayTracingScene& rayScene, RenderViewResources& view, CommonRenderResources& shared);
/// @pre PrepareRayDebugView が成功済み。output は当該ビューの LDR チェーン終端。
FBZZ_GRAPHICS_API void BuildRayDebugPipeline(RenderPipeline& pipeline, RenderViewResources& view,
    CommonRenderResources& shared, ResourceManager& resources, GraphTargetId output);

} // namespace fbzz::renderer
