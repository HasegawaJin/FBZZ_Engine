/// @file    RenderPassBinding.hpp
/// @brief   パス文脈の GraphicsContext・RenderView・ビュー資源への参照。
/// @author  Hasegawa Jin
/// @date    2026-12-06
#pragma once
#include <Graphics/Frame/View/Lighting/RenderLightingInput.hpp>
#include <Graphics/RHI/Geometry/SurfacePatchLod.hpp>
#include <Graphics/RHI/IRenderer.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Graphics/Frame/View/Camera.hpp>
#include <Graphics/Frame/View/RenderSettings.hpp>
#include <cstdint>
#include <Graphics/Frame/RenderData/Effects/RenderSkinningInput.hpp>
#include <Graphics/Frame/Resources/RenderPassHandles.hpp>
#include <array>
#include <functional>
#include <memory>
#include <vector>

namespace fbzz::renderer {

/// @brief GraphicsContext (デバイス・資源管理)、RenderView (カメラ・設定・出力)、ビューが持つ資源ハンドルへの参照。
/// @note RenderPassContext が束ねる基底型の 1 つ。メンバー名は束ねる前と同じ。
/// @note 全メンバーが参照・値の必須初期化子を持つので、RenderPassContext の集成体初期化では
/// @note { {}, { renderer, resources, camera, settings, outputRT, cullingMask, handles } } の 2 つ目で埋める
/// @note (先頭の {} は RenderPassInputs)。ここへ既定値付きのフィールドを挿すと呼び出し側の初期化子が
/// @note 1 つずつずれるため、新しい設定は足さず、機能別の基底型 (RenderCullingState・RenderFrameStats など) へ足すこと。
/// @see Docs/design/graphics-library.md
struct RenderPassBinding {
    renderer::IRenderer& renderer; ///< 描画コマンドを記録する呼び出し元所有のレンダラー。
    renderer::ResourceManager& resources; ///< GPU 資源を解決・更新する呼び出し元所有の管理器。
    const renderer::Camera& camera; ///< このビューの姿勢・射影を提供する借用カメラ。
    const renderer::RenderSettings& settings; ///< 当該ビューの有効パスと表示品質を決める借用設定。
    renderer::ResourceHandle<renderer::RenderTargetTag> outputRT; ///< 最終出力先となる非所有レンダーターゲット。
    uint32_t cullingMask; ///< 当該ビューで描画を許すレイヤーのビット集合。
    RenderPassHandles& handles; ///< 当該ビューへ割り当てたパス資源の非所有参照。
};

}
