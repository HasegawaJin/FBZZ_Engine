/// @file    ReflectionProbeResources.hpp
/// @brief   一つの反射プローブが最後に公開した GPU 資源を所有する。
/// @author  Hasegawa Jin
/// @date    2026-11-28
#pragma once
#include <Graphics/RHI/Resources/OwnedResource.hpp>
#include <Graphics/RHI/Resources/ResourceEpoch.hpp>

namespace fbzz::renderer {
class ResourceManager;
struct GeometryDrawParts;
struct ShadowSettings;
struct RenderReflectionProbeInput;

struct ReflectionProbeResources {
    OwnedResource<RenderTargetTag> runtimeCubeRT; ///< 捕捉用キューブマップ。次回も同じ解像度なら再利用する。
    OwnedResource<TextureTag> runtimeIrradiance; ///< 最後に成功した拡散反射マップ。
    OwnedResource<TextureTag> runtimePrefilter; ///< 最後に成功した鏡面反射マップ。
    uint32_t runtimeResolution = 0; ///< 捕捉ターゲットの一辺の画素数。
    uint32_t runtimePrefilterMipCount = 0; ///< 公開中の鏡面反射マップのミップ数。
    const ResourceManager* runtimePublicationOwner = nullptr; ///< 公開時の資源管理器。所有しない。
    ResourceHandle<TextureTag> runtimePublishedIrradiance; ///< 不変として公開した拡散反射マップの識別子。
    ResourceHandle<TextureTag> runtimePublishedPrefilter; ///< 不変として公開した鏡面反射マップの識別子。
    ResourceEpoch runtimePublicationEpoch; ///< 公開時の資源管理器の世代。
    bool runtimeImmutablePublished = false; ///< 両テクスチャを不変として公開済みか。

    /// @brief キューブ面の捕捉と畳み込みに成功した時だけ公開資源を差し替える。
    /// @param[in] parts 撮影する側のビューの描画の束 (記録・資源の生成・シーン入力・照明の束縛を読む)。
    /// @param[in] shadow 影の設定 (撮影用の影の定数を作る)。
    /// @param[in] input 捕捉位置・解像度・空の設定。描画先はこの所有者が決める。
    /// @return 失敗時は false。以前の公開資源とその世代を保持する。
    FBZZ_GRAPHICS_API bool Update(const GeometryDrawParts& parts, const ShadowSettings& shadow, RenderReflectionProbeInput input);
};
}
