/// @file    ResourceLifetime.cpp
/// @brief   ResourceLifetime の実装: 持ち主の登録、Reset、世代の印、描画先の切り離しと終了時の解放、生存 Manager の台帳。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note 持ち主 (IGpuResourceOwner) への通知は「逆順で解放 → 全資源の破棄と世代の更新 → 登録順で作成」。
/// @see Docs/design/graphics-library.md 6.1.1 GPU 資源の寿命（持ち主が作成と解放を持つ）
#include <Graphics/RHI/Resources/ResourceLifetime.hpp>
#include "../Geometry/PreparedSkinningBackend.hpp"
#include <Core/Logger/Logger.hpp>
#include <Graphics/RHI/IRenderer.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <algorithm>
#include <utility>

namespace fbzz::renderer {

namespace {
bool s_managerRegistryAlive = true; ///< 台帳が生きているか。静的破棄の後に FindOwner が呼ばれても台帳へ触れないための印。
struct ManagerRegistry {
    std::unordered_map<uint64_t, ResourceManager*> instances; ///< インスタンス ID から生存中の Manager を引く表。非所有。
    ~ManagerRegistry() { s_managerRegistryAlive = false; }
};
/// @note GPU ハンドルを保持せず、終了した Manager の非所有参照を引かないための描画スレッド専用台帳。
std::unordered_map<uint64_t, ResourceManager*>& LiveResourceManagers()
{
    static ManagerRegistry registry;
    return registry.instances;
}
} // namespace

ResourceLifetime::ResourceLifetime(ResourceManager& manager)
    : m_manager(manager)
{
    LiveResourceManagers().emplace(manager.GetInstanceId(), &manager);
    // 登録簿が返却の通知を届けられるよう、この部品を結び付ける。
    ResourceRegistry& registry = manager;
    registry.m_lifetime = this;
}

ResourceLifetime::~ResourceLifetime()
{
    // 持ち主 (m_ownedSystems) の破棄より前に外す。以後の返却は通知先が無いので何も起きない。
    ResourceRegistry& registry = m_manager;
    registry.m_lifetime = nullptr;
}

ResourceManager* ResourceLifetime::FindOwner(uint64_t owner)
{
    // 関数 static の GPU キャッシュは台帳より遅く破棄され得る。終了済みの台帳へ触れない。
    if (!s_managerRegistryAlive || owner == 0) {
        return nullptr;
    }
    const auto& instances = LiveResourceManagers();
    const auto found = instances.find(owner);
    return found == instances.end() ? nullptr : found->second;
}

ResourceEpoch ResourceLifetime::CurrentEpoch() const
{
    return ResourceEpoch(m_manager.GetInstanceId(), m_resetVersion);
}

bool ResourceEpoch::IsCurrent(const ResourceManager& resources) const
{
    return *this == resources.Lifetime().CurrentEpoch();
}

bool ResourceLifetime::IsRendererDetached() const
{
    const ResourceRegistry& registry = m_manager;
    return registry.m_rendererDetached;
}

void ResourceLifetime::PrepareRendererShutdown()
{
    ResourceRegistry& registry = m_manager;
    if (registry.m_rendererDetached) {
        return;
    }
    prepared_skinning_detail::InvalidateResourceOwner(registry.GetInstanceId());
    registry.m_renderer.WaitForCpuFrame();
    ReleaseAllResourceOwners();
    ReleaseOwnedResourcesForShutdown();
    registry.m_rendererDetached = true;
}

void ResourceLifetime::Reset()
{
    prepared_skinning_detail::InvalidateResourceOwner(m_manager.GetInstanceId());
    // 持ち主へ先に解放を通知する。ハンドルが有効なうちに返させ、旧い実体を持ち越させない。
    ReleaseAllResourceOwners();
    // 所有リソースを全て手放し、ResourceHandle の gen を進めて旧ハンドルを無効化する。
    // ビューの描画状態は上の ReleaseResources で持ち主が返し済みなので、旧デバイスのハンドルやビュー履歴は残らない。
    ReleaseOwnedResourcesForShutdown();
    ++m_resetVersion;
    FBZZ_LOG_INFO("ResourceManager: reset renderer resources (version=%llu)",
                  static_cast<unsigned long long>(m_resetVersion));
    // 新しい世代の資源を登録順に作り直す。通知中に持ち主が増えても今回の対象には含めない。
    const std::vector<IGpuResourceOwner*> owners = m_resourceOwners;
    for (IGpuResourceOwner* owner : owners) {
        owner->CreateResources(m_manager);
    }
}

void ResourceLifetime::RegisterResourceOwner(IGpuResourceOwner& owner)
{
    if (std::find(m_resourceOwners.begin(), m_resourceOwners.end(), &owner) != m_resourceOwners.end()) {
        return;
    }
    m_resourceOwners.push_back(&owner);
    owner.CreateResources(m_manager);
}

void ResourceLifetime::UnregisterResourceOwner(IGpuResourceOwner& owner)
{
    const auto found = std::find(m_resourceOwners.begin(), m_resourceOwners.end(), &owner);
    if (found == m_resourceOwners.end()) {
        return;
    }
    m_resourceOwners.erase(found);
    owner.ReleaseResources(m_manager);
}

IGpuResourceOwner* ResourceLifetime::FindOwnedSystem(std::type_index key) const
{
    const auto found = m_ownedSystems.find(key);
    return found == m_ownedSystems.end() ? nullptr : found->second.get();
}

void ResourceLifetime::AdoptOwnedSystem(std::type_index key, std::unique_ptr<IGpuResourceOwner> system)
{
    IGpuResourceOwner& owner = *system;
    m_ownedSystems[key] = std::move(system);
    RegisterResourceOwner(owner);
}

void ResourceLifetime::ReleaseAllResourceOwners()
{
    // 登録の逆順で返す。後から作った持ち主が先に作った持ち主の資源を使っていても壊れない。
    const std::vector<IGpuResourceOwner*> owners = m_resourceOwners;
    for (auto it = owners.rbegin(); it != owners.rend(); ++it) {
        (*it)->ReleaseResources(m_manager);
    }
}

void ResourceLifetime::NotifyRenderTargetReleased(ResourceHandle<RenderTargetTag> target)
{
    // 通知先が自分の資源を返すと再入するが、登録の増減は無いので添字で走査してよい (コピーを作らない)。
    for (size_t index = 0; index < m_resourceOwners.size(); ++index) {
        m_resourceOwners[index]->OnRenderTargetReleased(target);
    }
}

void ResourceLifetime::ReleaseOwnedResourcesForShutdown()
{
    ResourceRegistry& registry = m_manager;
    if (!registry.m_renderer.IsRenderThread()) {
        registry.m_renderer.ExecuteResourceOperation([&] { ReleaseOwnedResourcesForShutdown(); });
        return;
    }
    // 付随表 (メッシュレット・色と深度の表・シェーダーのキャッシュ) → テクスチャのパスキャッシュ → プールの順。
    // キャッシュは自分のハンドルをプールから返すので、プールを先に畳むと二重に返す。
    registry.ReleaseSideTablesForShutdown();
    m_manager.Textures().ClearPathCache();
    registry.ReleasePoolsForShutdown();
}

void ResourceLifetime::BeginDestruction()
{
    ResourceRegistry& registry = m_manager;
    prepared_skinning_detail::InvalidateResourceOwner(registry.GetInstanceId());
    if (!registry.m_rendererDetached) {
        registry.m_renderer.WaitForCpuFrame();
    }
    LiveResourceManagers().erase(registry.GetInstanceId());
}

void ResourceLifetime::FinishDestruction()
{
    const ResourceRegistry& registry = m_manager;
    if (registry.m_rendererDetached) {
        return;
    }
    ReleaseAllResourceOwners();
    ReleaseOwnedResourcesForShutdown();
}

} // namespace fbzz::renderer
