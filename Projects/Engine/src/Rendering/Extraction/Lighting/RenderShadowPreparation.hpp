/// @file    RenderShadowPreparation.hpp
/// @brief   Scene の描画候補を所有順で読み、影の境界を合成する。
/// @author  Hasegawa Jin
/// @date    2026-10-16
#pragma once
#include <Engine/Api.hpp>
#include <Graphics/Features/Pipeline/View/ViewPreparation.hpp>
#include <Physics/Collision/Filtering/Layer.hpp>

namespace fbzz::scene {
class Scene;
struct RenderLightExtraction;
namespace shadow_preparation_detail {

struct ViewShadowPreparation {
    renderer::ShadowBounds bounds; ///< ビューの影に含める Scene の境界。
    renderer::PreparedShadows shadows; ///< ビューで使う方向ライトのカスケード。
    renderer::StaticShadowCacheView cache; ///< Graphics が準備した静的カスケードの状態。
};

/// @brief ビューの影の準備に渡す入力。
struct ViewShadowRequest {
    Scene& scene;                                  ///< 影の境界を求める Scene。
    renderer::IRenderer& renderer;                 ///< 能力 (深度領域クリアなど) を問い合わせる描画器。
    renderer::ResourceManager& resources;          ///< GPU 資源の管理器。
    const renderer::Camera& camera;                ///< ビューのカメラ。
    const renderer::RenderSettings& settings;      ///< 描画と影の設定。
    const renderer::CommonRenderResources& shared; ///< 共通の描画資源。
    renderer::RenderViewResources& viewTargets;    ///< ビューごとの資源。静的カスケードの状態を持つ。
    const RenderLightExtraction& lighting;         ///< 抽出済みのライト。
    const math::Vector3& lightDir;                 ///< 方向ライトの向き (正規化済み)。
    fbzz::LayerMask cullingMask;                   ///< 描画を許すレイヤー。
    uint64_t frameCount;                           ///< 現在のフレーム番号 (RenderViewInputs::frameCount)。静的カスケードのキャッシュ世代に使う。
};

[[nodiscard]] ViewShadowPreparation PrepareViewShadows(const ViewShadowRequest& request);

/// @note 現在の描画候補だけを読み、同じ Entity の static・skinned・terrain の合成順を保つ。
[[nodiscard]] FBZZ_ENGINE_API renderer::ShadowBounds ComputeSceneBounds(Scene& scene, fbzz::LayerMask cullingMask);

/// @brief 変更がない静的境界を再利用し、スキン付きメッシュと地形は現在の値を読む。
/// @param[in,out] scene 対象の Scene。採用した静的メッシュを変更通知の対象にする。
/// @param[in] cullingMask 境界に含めるレイヤー。
/// @return 描画候補がなければ無効な境界。静的な入力の変更番号が一致すると候補走査を省く。
[[nodiscard]] FBZZ_ENGINE_API renderer::ShadowBounds ResolveSceneBounds(
    Scene& scene, fbzz::LayerMask cullingMask);
}
}
