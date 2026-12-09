/// @file    PreparedSkinning.cpp
/// @brief   所有済み計算列の公開寿命と登録済み native factory の選択を扱う。
/// @author  Hasegawa Jin
/// @date    2026-10-16
#include <Graphics/RHI/Geometry/PreparedSkinning.hpp>
#include "PreparedSkinningBackend.hpp"
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Graphics/RHI/IRenderer.hpp>
#include <array>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <utility>
#include <vector>

namespace fbzz::renderer {
namespace prepared_skinning_detail {
namespace {
// 描画 API ごとに登録される、スキニング (骨の動きに合わせて頂点を変形する処理) の準備関数の記録。
struct BackendEntry {
    IRenderer* native = nullptr;  ///< 対象のネイティブレンダラー (非所有)。
    NativeFactory factory = nullptr;  ///< ネイティブの作業を作る関数。
};
struct BackendRegistry {
    std::mutex mutex;  ///< 登録簿を保護するミューテックス。
    std::array<BackendEntry, 16> entries;  ///< 登録済みのバックエンド。
};
// 登録済みバックエンドの表を返す。最初の呼び出しで作られる。
BackendRegistry& Backends()
{
    static BackendRegistry registry;
    return registry;
}
// スキニング結果を持つ「所有者」(リソース管理ごとに 1 つ) の弱参照の表。所有者が消えたかどうかを見分けられるように weak_ptr で持つ。
struct OwnerRegistry {
    std::mutex mutex;  ///< 登録簿を保護するミューテックス。
    std::array<std::weak_ptr<ResourceOwner>, 64> entries;  ///< 所有者の弱参照。
};
// 所有者の表を返す。最初の呼び出しで作られる。
OwnerRegistry& Owners()
{
    static OwnerRegistry registry;
    return registry;
}
} // namespace

// リソース管理に対応する所有者を返す。既にあれば共有し、なければ空きを探して新しく作る。表が一杯なら空を返す。
// 所有者は世代 (リセット回数) と生存フラグを持ち、リソース管理がリセットされた後の古いスキニング結果を見分けるために使う。
std::shared_ptr<ResourceOwner> AcquireResourceOwner(const ResourceManager& resources)
{
    auto& registry = Owners();
    std::lock_guard lock(registry.mutex);
    std::weak_ptr<ResourceOwner>* empty = nullptr;
    for (auto& entry : registry.entries) {
        auto owner = entry.lock();
        if (owner && owner->instance == resources.GetInstanceId() && owner->epoch.IsCurrent(resources)
            && owner->alive.load(std::memory_order_acquire)) {
            return owner;
        }
        if ((!owner || !owner->alive.load(std::memory_order_acquire)) && !empty) {
            empty = &entry;
        }
    }
    if (!empty) {
        return {};
    }
    auto owner = std::make_shared<ResourceOwner>();
    owner->instance = resources.GetInstanceId();
    owner->epoch = resources.Lifetime().CurrentEpoch();
    *empty = owner;
    return owner;
}

// 指定したリソース管理に対応する所有者を「死んだ」と印付ける。以降、その所有者に結び付いたスキニング結果は使われない。
// リセットや終了の前に呼び、GPU が古いリソースを触らないようにする。
void InvalidateResourceOwner(uint64_t instance)
{
    auto& registry = Owners();
    std::lock_guard lock(registry.mutex);
    for (auto& entry : registry.entries) {
        if (auto owner = entry.lock(); owner && owner->instance == instance) {
            owner->alive.store(false, std::memory_order_release);
        }
    }
}

// 描画 API 側が、自分用のスキニング準備関数を登録する。同じ描画器が登録済みなら上書きし、なければ空きに入れる。
void RegisterBackend(IRenderer& native, NativeFactory factory)
{
    auto& registry = Backends();
    std::lock_guard lock(registry.mutex);
    for (auto& entry : registry.entries) {
        if (entry.native == &native || !entry.native) {
            entry = {&native, factory};
            return;
        }
    }
}

// 描画器の登録を外す。描画器が壊れる前に呼ぶ。
void UnregisterBackend(IRenderer& native)
{
    auto& registry = Backends();
    std::lock_guard lock(registry.mutex);
    for (auto& entry : registry.entries) {
        if (entry.native == &native) {
            entry = {};
        }
    }
}

// その描画器に、スキニング準備関数が登録されているかを返す。
bool HasRegisteredBackend(const IRenderer& native) noexcept
{
    auto& registry = Backends();
    std::lock_guard lock(registry.mutex);
    for (const auto& entry : registry.entries) {
        if (entry.native == &native) {
            return entry.factory != nullptr;
        }
    }
    return false;
}

// 描画器に対応する準備関数を表から探し (ロックは探す間だけ)、見つかればスキニングの GPU 作業を準備して返す。なければ nullptr。
std::unique_ptr<NativeWork> PrepareExactNative(IRenderer& native, ResourceManager& resources, ResourceHandle<ShaderTag> shader,
    std::span<const CapturedSkinningRequest> requests, std::span<const math::Matrix4> matrices)
{
    NativeFactory factory = nullptr;
    {
        auto& registry = Backends();
        std::lock_guard lock(registry.mutex);
        for (const auto& entry : registry.entries) {
            if (entry.native == &native) {
                factory = entry.factory;
                break;
            }
        }
    }
    return factory ? factory(native, resources, shader, requests, matrices) : nullptr;
}

// 準備した GPU 作業を、呼び出し側が持ち歩ける引換券 (ticket) に包む。作業が無ければ空を返す。
std::shared_ptr<PreparedSkinningTicket> TicketFactory::Make(std::unique_ptr<NativeWork> native)
{
    if (!native) {
        return {};
    }
    return std::make_shared<PreparedSkinningTicket>(PreparedSkinningTicket::ConstructionKey{}, std::move(native));
}
// リソース管理が、この描画器の窓口 (facade) を使っていて、かつ切り離されていないかを確かめる。
bool TicketFactory::MatchesFacade(const ResourceManager& resources, const IRenderer& facade)
{
    return resources.UsesRenderer(facade) && !resources.Lifetime().IsRendererDetached();
}
} // namespace prepared_skinning_detail

// 引換券を作る。ConstructionKey は、TicketFactory 以外が勝手に作れないようにするための鍵。
PreparedSkinningTicket::PreparedSkinningTicket(ConstructionKey, std::unique_ptr<prepared_skinning_detail::NativeWork> native)
    : m_native(std::move(native)) {}
PreparedSkinningTicket::~PreparedSkinningTicket() = default;
// 準備した GPU 作業を提出する。成功すれば true。例外は投げない。
bool PreparedSkinningTicket::Submit() noexcept
{
    return m_native && m_native->Submit();
}
// 引換券があれば提出する。空の引換券なら false。
bool SubmitPreparedSkinning(const std::shared_ptr<PreparedSkinningTicket>& ticket) noexcept
{
    return ticket && ticket->Submit();
}
// この作業が書き込む出力 (どのメッシュのどの範囲か) の一覧を返す。
std::span<const PreparedSkinningWrite> PreparedSkinningTicket::Writes() const noexcept
{
    return m_native->writes;
}
// row 行目の出力先が、今も有効なリソースかを返す。リソースが作り直されていれば false。
bool PreparedSkinningTicket::IsWriteCurrent(uint32_t row) const noexcept
{
    return m_native && m_native->OutputResource(row) != nullptr;
}
// この作業を準備したリソース管理の ID を返す。
uint64_t PreparedSkinningTicket::ResourceInstance() const noexcept
{
    return m_native->instance;
}
// この作業を準備した時点のリソースの世代を返す。
ResourceEpoch PreparedSkinningTicket::GetResourceEpoch() const noexcept
{
    return m_native->epoch;
}
// この作業を準備した時点のフレーム番号を返す。
uint64_t PreparedSkinningTicket::ResourceFrame() const noexcept
{
    return m_native->frame;
}

// 要求に応じた GPU スキニングを使うか。環境変数 FBZZ_GPU_SKINNING_DEMAND が "1" のときだけ有効 (既定は無効)。
bool GpuSkinningDemandEnabled() noexcept
{
    const char* value = std::getenv("FBZZ_GPU_SKINNING_DEMAND");
    return value && std::strcmp(value, "1") == 0;
}

// この描画器とリソース管理の組み合わせで、スキニングの事前準備が使えるかを返す。
bool SupportsCapturedSkinning(const IRenderer& renderer, const ResourceManager& resources) noexcept
{
    return prepared_skinning_detail::TicketFactory::MatchesFacade(resources, renderer)
        && prepared_skinning_detail::SupportsViaFacade(renderer);
}

// 描画データから取り込んだスキニング要求を、GPU 作業として準備して引換券にする。使えない条件なら空を返す。
// 要求は 256 件、行列は 65536 個までに制限し、極端に大きい入力で GPU メモリや時間を使い切らないようにしている。
std::shared_ptr<PreparedSkinningTicket> PrepareCapturedSkinning(IRenderer& renderer, ResourceManager& resources,
    ResourceHandle<ShaderTag> shader, std::span<const CapturedSkinningRequest> requests, std::span<const math::Matrix4> matrices)
{
    if (!GpuSkinningDemandEnabled() || !prepared_skinning_detail::TicketFactory::MatchesFacade(resources, renderer)
        || requests.empty() || requests.size() > 256 || matrices.empty() || matrices.size() > 65536) {
        return {};
    }
    // 呼び出し元の配列は関数を出ると無効になりうるので、準備する作業が使う分を自前のコピーに取る。
    const std::vector<CapturedSkinningRequest> ownedRequests(requests.begin(), requests.end());
    const std::vector<math::Matrix4> ownedMatrices(matrices.begin(), matrices.end());
    auto native = prepared_skinning_detail::PrepareViaFacade(renderer, resources, shader, ownedRequests, ownedMatrices);
    return prepared_skinning_detail::TicketFactory::Make(std::move(native));
}
} // namespace fbzz::renderer
