/// @file    CausticsResources.hpp
/// @brief   水の集光模様 (コースティクス) が使う GPU 資源の持ち主。
/// @author  Hasegawa Jin
/// @date    2026-12-11
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/RHI/Resources/GpuResourceOwner.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>

namespace fbzz::renderer {

/// @brief 水の集光模様が ResourceManager ごとに 1 つ持つ GPU 資源。
/// @note 寿命は ResourceManager::AcquireOwnedSystem が管理し、作成・解放は IGpuResourceOwner のフックで行う。
/// @note WaterCausticsPass の Inputs が部品として読むので、パスのヘッダーから見える場所に置く。
struct FBZZ_GRAPHICS_API CausticsResources final : IGpuResourceOwner {
    ResourceHandle<TextureTag> fallbackCaustics; ///< 模様のテクスチャが無いときに使う手続き生成の模様。
    ResourceHandle<ShaderTag> depthCopyShader; ///< HDR の深度を専用ターゲットへ写すシェーダー。
    ResourceHandle<ShaderTag> causticsShader; ///< 水面を通過する集光模様を加算描画するシェーダー。

    /// @brief 手続き生成の模様とシェーダーを用意する。
    /// @param[in,out] resources 資源の作成先。
    void CreateResources(ResourceManager& resources) override;

    /// @brief 作った資源を手放す。
    /// @param[in,out] resources 資源の返却先。
    void ReleaseResources(ResourceManager& resources) override;
};

}
