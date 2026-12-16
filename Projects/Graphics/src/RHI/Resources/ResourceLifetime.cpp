/// @file    ResourceLifetime.cpp
/// @brief   ResourceLifetime の実装: 持ち主の登録、Reset、世代の印、描画先の切り離しと終了時の解放、生存 Manager の台帳。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note 持ち主 (IGpuResourceOwner) への通知は「逆順で解放 → 全資源の破棄と世代の更新 → 登録順で作成」。
/// @see Docs/design/graphics-library.md 6.1.1 GPU 資源の寿命（持ち主が作成と解放を持つ）
#include <Graphics/RHI/Resources/ShaderEpoch.hpp>
#include <Graphics/RHI/Resources/ResourceLifetime.hpp>
#include "../Geometry/PreparedSkinningBackend.hpp"
#include <Core/Logger/Logger.hpp>
#include <Graphics/RHI/IRenderer.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <algorithm>
#include <mutex>
#include <utility>

namespace fbzz::renderer {

namespace {
// プログラム終了時の static 変数の破棄順は不定。台帳が先に壊れた後でも、安全に「持ち主なし」と答えられるようにする目印。
bool s_managerRegistryAlive = true; ///< 台帳が生きているか。静的破棄の後に FindOwner が呼ばれても台帳へ触れないための印。
struct ManagerRegistry {
    std::unordered_map<uint64_t, ResourceManager*> instances; ///< インスタンス ID から生存中の Manager を引く表。非所有。
    ~ManagerRegistry() { s_managerRegistryAlive = false; }
};
/// @note GPU ハンドルを保持せず、終了した Manager の非所有参照を引かないための描画スレッド専用台帳。
// 生きているリソース管理の台帳を返す。持ち主の ID から管理を引くのに使う。
std::unordered_map<uint64_t, ResourceManager*>& LiveResourceManagers()
{
    static ManagerRegistry registry;
    return registry.instances;
}
} // namespace

// リソースの寿命管理を始める。自分の管理を台帳へ登録し、登録簿から自分へ通知が届くようにつなぐ。
ResourceLifetime::ResourceLifetime(ResourceManager& manager)
    : m_manager(manager)
{
    LiveResourceManagers().emplace(manager.GetInstanceId(), &manager);
    // 登録簿が返却の通知を届けられるよう、この部品を結び付ける。
    ResourceRegistry& registry = manager;
    registry.m_lifetime = this;
}

// 寿命管理を終える。登録簿から自分への接続を外す。
ResourceLifetime::~ResourceLifetime()
{
    // 持ち主 (m_ownedSystems) の破棄より前に外す。以後の返却は通知先が無いので何も起きない。
    ResourceRegistry& registry = m_manager;
    registry.m_lifetime = nullptr;
}

// ハンドルに入っている持ち主の ID から、そのリソースを作ったリソース管理を探す。見つからなければ nullptr。
// ハンドルを持つ側 (OwnedResource など) が、管理を直接知らなくても解放できるようにするための逆引き。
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

// 現在の世代 (管理の ID とリセット回数の組) を返す。Reset すると世代が進み、古いハンドルや記録を見分けられる。
ResourceEpoch ResourceLifetime::CurrentEpoch() const
{
    return ResourceEpoch(m_manager.GetInstanceId(), m_resetVersion);
}

// この世代が、渡されたリソース管理の現在の世代と同じかを返す。
bool ResourceEpoch::IsCurrent(const ResourceManager& resources) const
{
    return *this == resources.Lifetime().CurrentEpoch();
}
ShaderEpoch ShaderEpoch::Current(const ResourceManager& manager)
{
    // 資源の世代とシェーダーの版を、同じ時点の値でひと組にする。
    return {manager.Lifetime().CurrentEpoch(), manager.Shaders().Version()};
}


// 描画器が切り離され、GPU を触れない状態かを返す。終了処理が済んだ後に true になる。
bool ResourceLifetime::IsRendererDetached() const
{
    const ResourceRegistry& registry = m_manager;
    return registry.m_rendererDetached;
}

// 描画器を止める前の後片付け。GPU が使い終わるのを待ってから、持ち主と所有リソースをすべて解放する。
// 一度実行したら切り離し済みの印を立て、2 回目以降は何もしない。
void ResourceLifetime::PrepareRendererShutdown()
{
    ResourceRegistry& registry = m_manager;
    if (registry.m_rendererDetached) {
        return;
    }
    prepared_skinning_detail::InvalidateResourceOwner(registry.GetInstanceId());
    // CPU が進めたフレームを GPU が使い終わるまで待つ。まだ GPU が使っているリソースを解放すると、画面が壊れたり落ちたりする。
    registry.m_renderer.WaitForCpuFrame();
    ReleaseAllResourceOwners();
    ReleaseOwnedResourcesForShutdown();
    registry.m_rendererDetached = true;
}

// 描画デバイスの作り直しなどに伴い、リソースをいったんすべて破棄して作り直す。
// 持ち主へ「解放」→全リソース破棄と世代更新→「再作成」の順に通知する。
void ResourceLifetime::Reset()
{
    prepared_skinning_detail::InvalidateResourceOwner(m_manager.GetInstanceId());
    // 持ち主へ先に解放を通知する。ハンドルが有効なうちに返させ、旧い実体を持ち越させない。
    ReleaseAllResourceOwners();
    // 所有リソースを全て手放し、ResourceHandle の gen を進めて旧ハンドルを無効化する。
    // ビューの描画状態は上の ReleaseResources で持ち主が返し済みなので、旧デバイスのハンドルやビュー履歴は残らない。
    ReleaseOwnedResourcesForShutdown();
    ++m_resetVersion;
    // リセットの記録をログに残す。世代 (version) で、どのリセット以降のものかを追える。
    FBZZ_LOG_INFO("ResourceManager: reset renderer resources (version=%llu)",
                  static_cast<unsigned long long>(m_resetVersion));
    // 新しい世代の資源を登録順に作り直す。通知中に持ち主が増えても今回の対象には含めない。
    const std::vector<IGpuResourceOwner*> owners = m_resourceOwners;
    for (IGpuResourceOwner* owner : owners) {
        owner->CreateResources(m_manager);
    }
}

// リソースの持ち主 (GPU リソースを作って持つ側) を登録し、すぐにリソースを作らせる。二重登録は無視する。
void ResourceLifetime::RegisterResourceOwner(IGpuResourceOwner& owner)
{
    if (std::find(m_resourceOwners.begin(), m_resourceOwners.end(), &owner) != m_resourceOwners.end()) {
        return;
    }
    m_resourceOwners.push_back(&owner);
    owner.CreateResources(m_manager);
}

// 持ち主の登録を外し、持っているリソースを返させる。登録されていなければ何もしない。
void ResourceLifetime::UnregisterResourceOwner(IGpuResourceOwner& owner)
{
    const auto found = std::find(m_resourceOwners.begin(), m_resourceOwners.end(), &owner);
    if (found == m_resourceOwners.end()) {
        return;
    }
    m_resourceOwners.erase(found);
    owner.ReleaseResources(m_manager);
}

/// @brief 持ち主の型ごとの通し番号を返す。番号の表はこの 1 か所だけが持つので、DLL をまたいでも同じ型は同じ番号になる。
size_t OwnedSystemSlotOf(std::type_index type)
{
    // 複数のスレッドが、それぞれ別の ResourceManager のために初めて呼ぶことがある。表は 1 つを共有するので mutex で守る。
    // 守る対象は slots の読み書きだけで、呼ばれる回数は「型の数 × モジュールの数」だけなので、毎フレームの費用にはならない。
    static std::mutex mutex;
    static std::unordered_map<std::type_index, size_t> slots;
    const std::lock_guard<std::mutex> lock(mutex);
    // 無ければ現在の個数を新しい番号にする (0, 1, 2 ... と連番になる)。
    return slots.try_emplace(type, slots.size()).first->second;
}

// 仕組みの所有権を管理が引き取り、持ち主としても登録する。管理の破棄と一緒に仕組みも片付く。
void ResourceLifetime::AdoptOwnedSystem(std::type_index key, size_t slot, std::unique_ptr<IGpuResourceOwner> system)
{
    IGpuResourceOwner& owner = *system;
    m_ownedSystems[key] = std::move(system);
    // 登録 (CreateResources) の中で別の持ち主が引かれても壊れないよう、索引は登録より先に埋める。
    if (slot >= m_ownedBySlot.size()) {
        m_ownedBySlot.resize(slot + 1, nullptr);
    }
    m_ownedBySlot[slot] = &owner;
    RegisterResourceOwner(owner);
}

// 登録されている全持ち主に、リソースの解放を通知する。
void ResourceLifetime::ReleaseAllResourceOwners()
{
    // 登録の逆順で返す。後から作った持ち主が先に作った持ち主の資源を使っていても壊れない。
    const std::vector<IGpuResourceOwner*> owners = m_resourceOwners;
    for (auto it = owners.rbegin(); it != owners.rend(); ++it) {
        (*it)->ReleaseResources(m_manager);
    }
}

// レンダーターゲットが解放されたことを、全持ち主へ知らせる。持ち主は、それを参照するキャッシュなどを破棄する。
void ResourceLifetime::NotifyRenderTargetReleased(ResourceHandle<RenderTargetTag> target)
{
    // 通知先が自分の資源を返すと再入するが、登録の増減は無いので添字で走査してよい (コピーを作らない)。
    for (size_t index = 0; index < m_resourceOwners.size(); ++index) {
        m_resourceOwners[index]->OnRenderTargetReleased(target);
    }
}

// 管理が所有するリソースをすべて手放す。描画スレッド以外から呼ばれたら、描画スレッドへ処理を依頼して実行させる。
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

// 管理の破棄の前半。結び付きを切り、GPU の使用が終わるのを待ち、台帳から自分を外す。
void ResourceLifetime::BeginDestruction()
{
    ResourceRegistry& registry = m_manager;
    prepared_skinning_detail::InvalidateResourceOwner(registry.GetInstanceId());
    if (!registry.m_rendererDetached) {
        registry.m_renderer.WaitForCpuFrame();
    }
    LiveResourceManagers().erase(registry.GetInstanceId());
}

// 管理の破棄の後半。まだ描画器につながっていれば、持ち主と所有リソースをすべて解放する。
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
