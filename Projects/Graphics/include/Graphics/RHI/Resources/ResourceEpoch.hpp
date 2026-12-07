/// @file    ResourceEpoch.hpp
/// @brief   ResourceManager の GPU 資源の世代を表す照合用の印。
/// @author  Hasegawa Jin
/// @date    2026-12-07

/// @note 作り直しは持ち主 (IGpuResourceOwner) の CreateResources / ReleaseResources が担う。
/// @note この型は «結果が今の世代で作られたか» を確かめるためだけにある。値から作り直しを判断しない。
#pragma once

#include <Graphics/Api.hpp>
#include <cstdint>

namespace fbzz::renderer {

class ResourceManager;

/// @brief ResourceManager のインスタンスと GPU 資源の世代の組。チケット・結果・読み戻しなどに添えて持つ。
/// @note 既定値は「どの Manager のものでもない」印で、どの Manager に対しても IsCurrent は false。
/// @note 同じ Manager の同じ世代でだけ等しい。Reset で世代が進むか、別の Manager なら等しくない。
class ResourceEpoch {
public:
    constexpr ResourceEpoch() = default;

    /// @brief 印を作る。通常は ResourceLifetime::CurrentEpoch (`resources.Lifetime().CurrentEpoch()`) を使う。
    /// @param[in] instanceId ResourceRegistry::GetInstanceId (ResourceManager::GetInstanceId) の値。
    /// @param[in] generation Reset のたびに進む世代。
    constexpr ResourceEpoch(uint64_t instanceId, uint64_t generation) : m_instanceId(instanceId), m_generation(generation) {}

    /// @brief 印が付いているか (どれかの Manager から取得したものか)。
    [[nodiscard]] constexpr bool IsValid() const { return m_instanceId != 0; }

    /// @brief この印が resources の今の世代と一致するか。
    /// @param[in] resources 照合先の Manager。
    [[nodiscard]] FBZZ_GRAPHICS_API bool IsCurrent(const ResourceManager& resources) const;

    /// @brief 印を作った Manager のインスタンス ID。
    [[nodiscard]] constexpr uint64_t GetInstanceId() const { return m_instanceId; }
    /// @brief 印を作った時点の世代。
    [[nodiscard]] constexpr uint64_t GetGeneration() const { return m_generation; }

    [[nodiscard]] friend constexpr bool operator==(const ResourceEpoch&, const ResourceEpoch&) = default;

private:
    uint64_t m_instanceId = 0; ///< 印を作った Manager のインスタンス ID。0 は無印。
    uint64_t m_generation = 0; ///< 印を作った時点の GPU 資源の世代。
};

} // namespace fbzz::renderer
