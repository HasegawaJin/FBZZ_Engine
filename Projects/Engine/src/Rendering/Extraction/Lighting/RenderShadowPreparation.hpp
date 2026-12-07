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

/// @param[in] frameCount 現在のフレーム番号 (RenderPassContext::frameCount)。静的カスケードのキャッシュ世代に使う。
[[nodiscard]] ViewShadowPreparation PrepareViewShadows(Scene& scene, renderer::IRenderer& renderer,
    renderer::ResourceManager& resources, const renderer::Camera& camera, const renderer::RenderSettings& rs,
    const renderer::CommonRenderResources& shared, renderer::RenderViewResources& viewTargets,
    const RenderLightExtraction& lighting, const math::Vector3& lightDir, fbzz::LayerMask cullingMask,
    uint64_t frameCount);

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
