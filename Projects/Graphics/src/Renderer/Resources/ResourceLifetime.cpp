/// @file    ResourceLifetime.cpp
/// @brief   ResourceLifetime の実装: 持ち主の登録、Reset、世代の印、描画先の切り離しと終了時の解放、生存 Manager の台帳。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note 持ち主 (IGpuResourceOwner) への通知は「逆順で解放 → 全資源の破棄と世代の更新 → 登録順で作成」。
/// @see Docs/design/graphics-library.md 6.1.1 GPU 資源の寿命（持ち主が作成と解放を持つ）
#include <Graphics/Renderer/Resources/ResourceLifetime.hpp>
#include "../Geometry/PreparedSkinningBackend.hpp"
#include <Core/Logger/Logger.hpp>
#include <Graphics/Renderer/IRenderer.hpp>
#include <Graphics/Renderer/Resources/ResourceManager.hpp>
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

void ResourceLifetime::PrepareRendererShutdown()
{
    if (m_rendererDetached) {
        return;
    }
    ResourceRegistry& registry = m_manager;
    prepared_skinning_detail::InvalidateResourceOwner(registry.GetInstanceId());
    registry.m_renderer.WaitForCpuFrame();
    ReleaseAllResourceOwners();
    ReleaseOwnedResourcesForShutdown();
    m_rendererDetached = true;
}

void ResourceLifetime::Reset()
{
    prepared_skinning_detail::InvalidateResourceOwner(m_manager.GetInstanceId());
    // 持ち主へ先に解放を通知する。ハンドルが有効なうちに返させ、旧い実体を持ち越させない。
    ReleaseAllResourceOwners();
    // 所有リソースを全て手放し、ResourceHandle の gen を進めて旧ハンドルを無効化する。
    // 描画状態も破棄し、旧デバイスのハンドルやビュー履歴を次の描画へ持ち越さない。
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

void ResourceLifetime::ReleaseOwnedResourcesForShutdown()
{
    ResourceRegistry& registry = m_manager;
    if (!registry.m_renderer.IsRenderThread()) {
        registry.m_renderer.ExecuteResourceOperation([&] { ReleaseOwnedResourcesForShutdown(); });
        return;
    }
    // 付随表 (メッシュレット・描画状態・色と深度の表・シェーダーのキャッシュ) → テクスチャのパスキャッシュ → プールの順。
    // キャッシュは自分のハンドルをプールから返すので、プールを先に畳むと二重に返す。
    registry.ReleaseSideTablesForShutdown();
    m_manager.m_textureCache.Clear();
    registry.ReleasePoolsForShutdown();
}

bool ResourceLifetime::CanReleaseHandleOwnedBy(uint64_t owner) const
{
    return owner == m_manager.GetInstanceId() && !m_rendererDetached;
}

bool ResourceLifetime::IsOnRenderThread() const
{
    const ResourceRegistry& registry = m_manager;
    return registry.m_renderer.IsRenderThread();
}

void ResourceLifetime::RunOnRenderThread(const std::function<void()>& operation)
{
    ResourceRegistry& registry = m_manager;
    registry.m_renderer.ExecuteResourceOperation(operation);
}

void ResourceLifetime::BeginDestruction()
{
    ResourceRegistry& registry = m_manager;
    prepared_skinning_detail::InvalidateResourceOwner(registry.GetInstanceId());
    if (!m_rendererDetached) {
        registry.m_renderer.WaitForCpuFrame();
    }
    LiveResourceManagers().erase(registry.GetInstanceId());
}

void ResourceLifetime::FinishDestruction()
{
    if (m_rendererDetached) {
        return;
    }
    ReleaseAllResourceOwners();
    ReleaseOwnedResourcesForShutdown();
}

} // namespace fbzz::renderer
