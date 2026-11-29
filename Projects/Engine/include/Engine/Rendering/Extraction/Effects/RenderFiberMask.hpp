/// @file    RenderFiberMask.hpp
/// @brief   繊維材質のマスクを解決し、bindless テクスチャ添字を設定する。
/// @author  Hasegawa Jin
/// @date    2026-09-17
#pragma once
#include <Engine/Api.hpp>
#include <Graphics/Renderer/Resources/ResourceHandle.hpp>
#include <string>

namespace fbzz::asset { struct MaterialAsset; }
namespace fbzz::renderer { struct FiberMaterialSettings; class ResourceManager; }

namespace fbzz::scene {

/// @brief 直前に読んだ fiberMask。同じパスの読込失敗を毎フレーム繰り返さないために持つ。
struct FiberMaskSlot {
    std::string m_path; ///< 直前に解決したマスクのパス。
    renderer::ResourceHandle<renderer::TextureTag> m_texture; ///< マスクの非所有テクスチャハンドル。
};

/// @brief .mat の fiberMask (textures の tex5) を読み、settings.m_maskIndex へ bindless 添字を書く。
/// @note 未設定・読込失敗・解放済みは白 1×1 の添字にする (マスク無しと同じ見た目)。シェーダーは添字を常に有効として引く。
/// @note 添字はテクスチャの生存に紐づくので、CB へ上げる前に毎フレーム呼ぶ。
FBZZ_ENGINE_API void ResolveFiberMaskTexture(renderer::FiberMaterialSettings& settings, const asset::MaterialAsset* material,
    renderer::ResourceManager& resources, FiberMaskSlot& slot);
/// @brief パスを直接渡す版。FiberComponent::m_maskPath の個体ごとの差し替えに使う。空パスは白 1×1。
FBZZ_ENGINE_API void ResolveFiberMaskTexture(renderer::FiberMaterialSettings& settings, const std::string& path,
    renderer::ResourceManager& resources, FiberMaskSlot& slot);

} // namespace fbzz::scene
