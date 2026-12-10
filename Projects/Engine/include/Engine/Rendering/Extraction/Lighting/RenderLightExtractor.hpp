/// @file    RenderLightExtractor.hpp
/// @brief   ライト・影・Cookie の抽出入力。
/// @author  Hasegawa Jin
/// @date    2026-09-21
#pragma once
#include <Engine/Api.hpp>
#include <Engine/Reflection/References/Entity.hpp>
#include <Graphics/Frame/View/Lighting/RenderLightingInput.hpp>
#include <Graphics/Frame/View/Camera.hpp>
namespace fbzz::scene {
class Scene;
struct RenderLightExtraction : renderer::RenderLightingInput {
    bool dirCastShadows = true;
    float dirShadowBias = 1;
    float dirShadowDistance = 0;
    EntityID dirShadowBakeLight = EntityID::INVALID;
    EntityID dirCachedFarShadowLight = EntityID::INVALID;
};
/// @note 実験機能の許可なしでは Raster の照明だけを抽出する。許可があれば、登録された拡張 (レイトレーシングなど) の光源入力を
/// @note       RenderLightExtraction::extensionPayloads へ載せる。
FBZZ_ENGINE_API RenderLightExtraction ExtractRenderLights(Scene&, const renderer::Camera&, const renderer::RenderSettings&,
    uint32_t punctualShadowRes, bool experimentalFeaturesEnabled = false, bool stencilSupported = true);

/// @brief 局所影の割り当てに関する設定。
struct PunctualShadowOptions {
    bool stencilSupported = true; ///< ステンシル影が使用できる場合は true。
    renderer::PunctualShadowTileHistory* tileHistory = nullptr; ///< 同じビューの割り当て履歴。nullptr の場合は先頭から順に割り当てる。
};

/// @brief ビューの以前の割り当てを使い、固定 Spot の影タイルを維持する。
/// @param[in] scene 抽出元のシーン。
/// @param[in] camera ライトの優先順位を決めるカメラ。
/// @param[in] settings 描画と影の設定。
/// @param[in] atlasResolution 局所影アトラスの一辺の画素数。
/// @param[in] experimentalFeaturesEnabled 実験機能を許可し、拡張の光源入力 (レイトレーシングなど) も集める場合は true。
/// @param[in] shadowOptions ステンシル影の可否と、同じビューの割り当て履歴。
FBZZ_ENGINE_API RenderLightExtraction ExtractRenderLights(Scene& scene, const renderer::Camera& camera,
    const renderer::RenderSettings& settings, uint32_t atlasResolution, bool experimentalFeaturesEnabled,
    const PunctualShadowOptions& shadowOptions);
}
