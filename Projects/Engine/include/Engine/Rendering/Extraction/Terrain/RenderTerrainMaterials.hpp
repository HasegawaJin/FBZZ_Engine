/// @file    RenderTerrainMaterials.hpp
/// @brief   地形レイヤーの材質値と代替テクスチャを解決する。
/// @author  Hasegawa Jin
/// @date    2026-06-18

#pragma once
#include <Engine/Api.hpp>
#include <Graphics/Frame/Constants/TerrainConstantsCB.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <string_view>

namespace fbzz::asset {
struct MaterialAsset;
struct MaterialAssetAuthoring;
}
namespace fbzz::renderer { class ResourceManager; }

namespace fbzz::scene {

/// @brief テクスチャの無い層へ詰める 1x1 の代替。シェーダーは添字の有効判定をしないので必ず埋める。
struct TerrainFallbackTextures {
    renderer::ResourceHandle<renderer::TextureTag> white; ///< 拡散反射色
    renderer::ResourceHandle<renderer::TextureTag> flatNormal; ///< 法線
    renderer::ResourceHandle<renderer::TextureTag> black; ///< ao_roughness (hasAoRoughness = 0 なので読まれない)
    renderer::ResourceHandle<renderer::TextureTag> gray; ///< 高さ
    /// @brief 4 枚すべてが有効か。
    /// @return すべて有効なら true。
    [[nodiscard]] FBZZ_ENGINE_API bool IsValid() const;
};

/// @brief 代替テクスチャ 4 枚を作る。所有は呼び出し側。
/// @param[in,out] resources テクスチャの作成先。
/// @return 作成した 4 枚のハンドル。
FBZZ_ENGINE_API TerrainFallbackTextures CreateTerrainFallbackTextures(renderer::ResourceManager& resources);

/// @brief 代替テクスチャ 4 枚を解放し、ハンドルを空にする。
/// @param[in,out] resources テクスチャの解放先。
/// @param[in,out] textures 解放する代替テクスチャ。呼び出し後は空。
FBZZ_ENGINE_API void ReleaseTerrainFallbackTextures(renderer::ResourceManager& resources, TerrainFallbackTextures& textures);

/// @brief 層の .mat からテクスチャ添字以外の GPU パラメーターを読む。
/// @param[in] material null なら既定値の層。
/// @param[in] keyPrefix キーの接頭辞 (マテリアルプレビューの "layer0_" 等)。本編は空。
/// @note 既定値の正本。Inspector の既定値もこれに揃える (Docs/design/terrain-layers.md §3)。
FBZZ_ENGINE_API renderer::TerrainLayerGpu ReadTerrainLayerParams(const asset::MaterialAsset* material, std::string_view keyPrefix = {});
/// @note 所有済みの設定値から、アセット所有者を介さず同じ規則でパラメーターと既定値を解決する。
FBZZ_ENGINE_API renderer::TerrainLayerGpu ReadTerrainLayerParams(const asset::MaterialAssetAuthoring& material, std::string_view keyPrefix = {});

/// @brief 層テクスチャをロードし、bindless 添字を layer へ書く。無いテクスチャは fallback の添字。
FBZZ_ENGINE_API void FillTerrainLayerTextureIndices(renderer::ResourceManager& resources,
                                    const asset::MaterialAsset* material,
                                    std::string_view keyPrefix,
                                    const TerrainFallbackTextures& fallback,
                                    renderer::TerrainLayerGpu& layer);

/// @pre テクスチャ解決時のコールバックが終わるまで、設定値またはスナップショットを保持すること。
FBZZ_ENGINE_API void FillTerrainLayerTextureIndices(renderer::ResourceManager& resources,
                                    const asset::MaterialAssetAuthoring& material,
                                    std::string_view keyPrefix,
                                    const TerrainFallbackTextures& fallback,
                                    renderer::TerrainLayerGpu& layer);

} // namespace fbzz::scene
