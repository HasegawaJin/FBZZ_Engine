/// @file    ShaderEpoch.hpp
/// @brief   GPU 資源の世代とシェーダーの版を 1 つにまとめた印。
/// @author  Hasegawa Jin
/// @date    2026-12-16
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/RHI/Resources/ResourceEpoch.hpp>
#include <cstdint>

namespace fbzz::renderer {

/// @brief シェーダーの記述子や定数の配置から作った値に添えて持つ印。
/// @note 資源を作り直したとき (ResourceLifetime::Reset) と、シェーダーを読み直したときのどちらでも変わる。
/// @note 既定値は「どの Manager のものでもない」印で、どの Manager に対しても IsCurrent は false。
struct ShaderEpoch {
    ResourceEpoch resources; ///< 印を作った Manager と、その GPU 資源の世代。
    uint64_t shaderVersion = 0; ///< 印を作った時点のシェーダーの版 (ShaderLibrary::Version)。

    /// @brief resources の今の印を作る。
    /// @param[in] manager 印の元にする Manager。
    [[nodiscard]] FBZZ_GRAPHICS_API static ShaderEpoch Current(const ResourceManager& manager);

    /// @brief この印が manager の今の世代と版に一致するか。
    /// @param[in] manager 照合先の Manager。
    [[nodiscard]] bool IsCurrent(const ResourceManager& manager) const { return *this == Current(manager); }

    [[nodiscard]] friend constexpr bool operator==(const ShaderEpoch&, const ShaderEpoch&) = default;
};

} // namespace fbzz::renderer
