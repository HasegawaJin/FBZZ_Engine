/// @file    ResourceOwnerBinding.hpp
/// @brief   呼び出しごとに ResourceManager を受け取る部品が、持ち主として自分を登録し続けるための結び付き。
/// @author  Hasegawa Jin
/// @date    2026-12-07

/// @note AcquireOwnedSystem は Manager が持ち主を所有する。こちらは «部品自身が持ち主» で、Manager を
/// @note 構築時に知らない部品 (Prepare / Ensure のたびに Manager を受け取るもの) の寿命を IGpuResourceOwner へ移す。
#pragma once

#include <Graphics/Renderer/Resources/GpuResourceOwner.hpp>
#include <Graphics/Renderer/Resources/ResourceManager.hpp>
#include <cstdint>

namespace fbzz::renderer {

/// @brief 部品を ResourceManager の持ち主として登録し、Manager が変わったら付け替える。
/// @note 使い方: 部品が IGpuResourceOwner を実装し、このクラスをメンバーに持つ。資源を使う入口で Bind を呼ぶ。
/// @note 部品のデストラクターの先頭で Unbind を呼ぶこと。メンバーの破棄後にフックが走らないようにするため。
/// @note 登録した部品のアドレスを Manager が保持するので、Bind 後の部品は移動・コピーしない。
class ResourceOwnerBinding {
public:
    ResourceOwnerBinding() = default;
    ~ResourceOwnerBinding() { Unbind(); }
    ResourceOwnerBinding(const ResourceOwnerBinding&) = delete;
    ResourceOwnerBinding& operator=(const ResourceOwnerBinding&) = delete;

    /// @brief この Manager の持ち主として登録する。同じ Manager で登録済みなら何もしない。
    /// @param[in] resources 登録先の Manager。
    /// @param[in,out] owner 登録する持ち主 (この結び付きを持つ部品自身)。
    /// @note 別の Manager に登録済みなら、先にそちらから外す (外す側で ReleaseResources が呼ばれる)。
    void Bind(ResourceManager& resources, IGpuResourceOwner& owner)
    {
        if (m_owner == &owner && m_instanceId == resources.GetInstanceId()) {
            return;
        }
        Unbind();
        m_owner = &owner;
        m_instanceId = resources.GetInstanceId();
        resources.Lifetime().RegisterResourceOwner(owner);
    }

    /// @brief 登録を外し、持ち主の ReleaseResources を呼ぶ。未登録、または Manager が既に無ければ何もしない。
    void Unbind()
    {
        if (!m_owner) {
            return;
        }
        IGpuResourceOwner* owner = m_owner;
        const uint64_t instanceId = m_instanceId;
        m_owner = nullptr;
        m_instanceId = 0;
        if (ResourceManager* resources = ResourceLifetime::FindOwner(instanceId)) {
            resources->Lifetime().UnregisterResourceOwner(*owner);
        }
    }

    /// @brief 登録先の Manager が instanceId か。
    /// @param[in] instanceId ResourceManager::GetInstanceId の値。
    [[nodiscard]] bool IsBoundTo(uint64_t instanceId) const { return m_owner && m_instanceId == instanceId; }

private:
    IGpuResourceOwner* m_owner = nullptr; ///< 登録した持ち主。非所有。
    uint64_t m_instanceId = 0;            ///< 登録先 Manager のインスタンス ID。0 は未登録。
};

} // namespace fbzz::renderer
