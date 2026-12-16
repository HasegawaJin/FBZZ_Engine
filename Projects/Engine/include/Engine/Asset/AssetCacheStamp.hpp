/// @file    AssetCacheStamp.hpp
/// @brief   アセットの解決結果をキャッシュした時点の版の組。
/// @author  Hasegawa Jin
/// @date    2026-12-16
#pragma once
#include <Engine/Api.hpp>
#include <Graphics/RHI/Resources/ShaderEpoch.hpp>
#include <cstdint>

namespace fbzz::asset {

/// @brief アセットのパスやハンドルから作ったキャッシュが、いつの状態で作られたかを表す版の組。
/// @note どれか 1 つでも今の値と違えば、キャッシュの中身は古い。失効の条件をここへ集め、キャッシュごとに書き分けない。
struct AssetCacheStamp {
    renderer::ShaderEpoch shaders; ///< GPU 資源の世代とシェーダーの版。GPU 資源に依存しないキャッシュでは既定値のまま。
    int assetGeneration = -1; ///< アセットの中身の世代 (AssetManager::GetAssetGeneration)。-1 は未作成。
    uint64_t indexRevision = 0; ///< GUID とパスの対応表の版 (AssetDatabase::Revision)。

    /// @brief アセットだけに依存するキャッシュの、今の版。
    [[nodiscard]] FBZZ_ENGINE_API static AssetCacheStamp Current();
    /// @brief アセットと GPU 資源の両方に依存するキャッシュの、今の版。
    /// @param[in] resources キャッシュした GPU 資源の管理元。
    [[nodiscard]] FBZZ_ENGINE_API static AssetCacheStamp Current(const renderer::ResourceManager& resources);

    /// @brief 今の版へ進める。
    /// @param[in] current 今の版。
    /// @return 版が変わっていたら true。呼び出し側は、そのときキャッシュの中身を捨てる。
    [[nodiscard]] bool Advance(const AssetCacheStamp& current)
    {
        if (*this == current) {
            return false;
        }
        *this = current;
        return true;
    }

    [[nodiscard]] friend bool operator==(const AssetCacheStamp&, const AssetCacheStamp&) = default;
};

} // namespace fbzz::asset
