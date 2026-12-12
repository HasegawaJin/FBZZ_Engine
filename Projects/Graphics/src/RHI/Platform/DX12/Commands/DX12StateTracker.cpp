/// @file    DX12StateTracker.cpp
/// @brief   バインド地点で必要な Transition Barrier を溜め込み、まとめて発行する。描画グラフが計画したバリアも同じ列から出す。
/// @author  Hasegawa Jin
/// @date    2026-07-15
#include "DX12StateTracker.hpp"

#include "DX12BarrierTranslation.hpp"

#include <Core/Logger/Logger.hpp>

#include <array>
#include <wrl/client.h>

namespace fbzz::renderer {
namespace {

/// @brief グラフの外へ返すときの «後» の範囲。全段階を待たせ、COMMON レイアウトが許すどのアクセスでもよい。
constexpr GraphBarrierScope RETURN_TO_COMMON_SCOPE{GraphSync::ALL, GraphAccess::COMMON, GraphLayout::COMMON};

} // namespace

void DX12StateTracker::Register(ID3D12Resource* resource, D3D12_RESOURCE_STATES initialState)
{
    // リソースを追跡対象に加え、現在の状態を記録する。
    // D3D12 のリソースには「状態」(例: 書き込み先・シェーダーで読む) があり、用途を切り替えるたびにバリアを入れる必要がある。
    // このクラスは各リソースの今の状態を覚えておき、必要なバリアだけを作る。
    if (resource) {
        m_states[resource] = initialState;
    }
}

void DX12StateTracker::Remove(ID3D12Resource* resource)
{
    // リソースが解放されるときに追跡をやめる。
    m_states.erase(resource);
    m_placed.erase(resource);
    m_holds.erase(resource);
    m_reportedUndeclared.erase(resource);
    // 未発行の遷移・破棄も捨て、同じアドレスに再登録された資源へ適用しない。
    std::erase_if(m_pending.legacy, [resource](const D3D12_RESOURCE_BARRIER& barrier) {
        return barrier.Type == D3D12_RESOURCE_BARRIER_TYPE_TRANSITION
            && barrier.Transition.pResource == resource;
    });
    std::erase_if(m_pending.textures, [resource](const D3D12_TEXTURE_BARRIER& barrier) { return barrier.pResource == resource; });
    std::erase(m_pending.discards, resource);
}

void DX12StateTracker::Transition(ID3D12GraphicsCommandList* commands, ID3D12Resource* resource,
                                  D3D12_RESOURCE_STATES requiredState)
{
    // リソースを requiredState へ切り替え、その場でバリアをコマンドリストへ発行する。
    // 溜めずにすぐ切り替えたいとき用。
    if (!commands || !resource) {
        return;
    }
    // まず必要なバリアを保留リストへ積み、直後にまとめて発行する。
    QueueTransition(resource, requiredState);
    FlushBarriers(commands);
}

void DX12StateTracker::QueueTransition(ID3D12Resource* resource, D3D12_RESOURCE_STATES requiredState)
{
    // 束縛のときに、リソースを requiredState へ切り替えるバリアを保留リストへ積む (まだ GPU へは出さない)。
    // 複数の切り替えを溜めてから 1 回の ResourceBarrier で出すと GPU への命令が減る。
    if (!resource) {
        return;
    }
    // グラフが状態を決めている資源は、計画の状態のまま使えるなら何もしない (二重に遷移させない)。
    // 使えなければ申告に無い使い方なので記録に残し、保持を外してから従来どおり遷移させる (絵は壊さない)。
    if (const auto hold = m_holds.find(resource); hold != m_holds.end()) {
        if (SatisfiesState(m_states[resource], requiredState)) {
            return;
        }
        // パスが書くと申告した資源は、パスの中で読み書きを切り替えてよい (ブルームの段のように、書いた段を次の Dispatch が読む)。
        // パスの中の順序はグラフに見えないので、ここで切り替え、保持は続ける。次のパスの前の計画のバリアが、ここで決めた状態から切り替える。
        if (hold->second.passWrites && SwitchWithinPass(resource, hold->second, requiredState)) {
            return;
        }
        const GraphHold released = hold->second;
        ReportUndeclaredUse(resource, released, requiredState);
        ReleaseHold(resource, released);
    }
    // 現在の状態を調べる。未登録なら COMMON (どの用途にも使える初期状態) とみなす。
    const auto found = m_states.find(resource);
    const D3D12_RESOURCE_STATES current = found != m_states.end()
        ? found->second : D3D12_RESOURCE_STATE_COMMON;
    QueueLegacyTransition(resource, current, requiredState);
}

void DX12StateTracker::QueueLegacyTransition(ID3D12Resource* resource, D3D12_RESOURCE_STATES current,
                                             D3D12_RESOURCE_STATES required)
{
    // 今の状態で使えるならバリアは要らない (同じ状態か、読み取りの組み合わせが求める読み取りを含む)。
    if (SatisfiesState(current, required)) {
        return;
    }

    // 同じ Flush までに A→B→C と要求される場合、B への遷移を別バリアとして残すと
    // D3D12 は同一 ResourceBarrier 呼び出し内の重複サブリソース遷移として警告する。
    // GPU は Flush 前にはまだ遷移していないため、最初の StateBefore から最後の
    // StateAfter へ 1 本に畳み込めば記録順と実際の状態が一致する。
    for (auto it = m_pending.legacy.begin(); it != m_pending.legacy.end(); ++it) {
        if (it->Type != D3D12_RESOURCE_BARRIER_TYPE_TRANSITION ||
            it->Transition.pResource != resource ||
            it->Transition.Subresource != D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES) {
            continue;
        }

        it->Transition.StateAfter = required;
        if (it->Transition.StateBefore == required) {
            m_pending.legacy.erase(it);
        }
        m_states[resource] = required;
        return;
    }

    // 新しい遷移バリアを作る。ALL_SUBRESOURCES は、ミップや配列スライスを含む全部をまとめて切り替える指定。
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = resource;
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    barrier.Transition.StateBefore = current;
    barrier.Transition.StateAfter = required;
    // 同一バッチ内で同じリソースが複数回 Queue されても、m_states を即座に更新しておけば
    // 次の呼び出しは "既に required" として自然に重複除去される。
    m_pending.legacy.push_back(barrier);
    m_states[resource] = required;
}

bool DX12StateTracker::SwitchWithinPass(ID3D12Resource* resource, GraphHold& hold, D3D12_RESOURCE_STATES required)
{
    // 束縛が求める状態を計画の使い方へ読み替えられなければ、パスの中の切り替えとして扱わない (呼び出し側が保持を外す)。
    const auto use = UseOfLegacyState(required);
    if (!use) {
        return false;
    }
    // Enhanced のレイアウトで持っている資源は Enhanced Barrier で、従来の状態の資源は従来の遷移で切り替える (同じ資源へ種類を混ぜない)。
    if (hold.enhanced) {
        m_pending.textures.push_back(MakeTextureBarrier(resource, ScopeOfUse(hold.use, hold.plane), ScopeOfUse(*use, hold.plane), false));
        m_states[resource] = LegacyStateOf(*use, hold.plane);
    } else {
        QueueLegacyTransition(resource, m_states[resource], required);
    }
    hold.use = *use;
    return true;
}

void DX12StateTracker::ReleaseHold(ID3D12Resource* resource, const GraphHold& hold)
{
    // グラフの保持を外し、以後はグラフの外 (束縛のたびの遷移) が状態を決める。
    m_holds.erase(resource);
    if (!hold.enhanced) {
        return;
    }
    // Enhanced Barriers のレイアウトにある資源へ従来のバリアを出すには、先に COMMON へ戻して書き込みを書き戻す決まり。
    /// @see https://microsoft.github.io/DirectX-Specs/d3d/D3D12EnhancedBarriers.html#interop-with-legacy-resourcebarrier D3D12 Enhanced Barriers: Interop with legacy ResourceBarrier
    m_pending.textures.push_back(MakeTextureBarrier(resource, ScopeOfUse(hold.use, hold.plane), RETURN_TO_COMMON_SCOPE, false));
    m_states[resource] = D3D12_RESOURCE_STATE_COMMON;
}

void DX12StateTracker::ReportUndeclaredUse(ID3D12Resource* resource, const GraphHold& hold, D3D12_RESOURCE_STATES required)
{
    // 計画が決めた使い方と違う束縛は、パスの申告 (Setup) が実際の使い方と食い違っている印。数えて、資源ごとに 1 度だけ記録に残す。
    ++m_stats.undeclaredUses;
    if (!m_reportedUndeclared.insert(resource).second) {
        return;
    }
    FBZZ_LOG_WARN("DX12StateTracker: graph resource %p is bound as state 0x%X, but the plan left it in use %u (plane %u). Check the pass declaration.",
        static_cast<void*>(resource), static_cast<unsigned>(required), static_cast<unsigned>(hold.use),
        static_cast<unsigned>(hold.plane));
}

void DX12StateTracker::QueueTransitionAllToCommon()
{
    // 追跡中のすべてのリソースを COMMON 状態へ戻すバリアを積む。
    // 別のキュー (非同期コンピュートなど) へ資源を渡す前に使い、どちらのキューからも触れる状態にそろえる。
    // グラフの保持はすべて外す。次にグラフの計画が使い方を決めるとき、COMMON から切り替え直す。
    while (!m_holds.empty()) {
        const auto hold = m_holds.begin();
        ReleaseHold(hold->first, hold->second);
    }
    // 先に既存の遷移を確定し、元から保留されていた資源の記録順を維持する。
    // 保留中のバリアのうち、行き先が COMMON になるものを書き換え、不要になったもの (COMMON から COMMON) を取り除く。
    // 残すものを配列の前へ詰めていく。
    size_t retained = 0;
    for (auto& barrier : m_pending.legacy) {
        auto& transition = barrier.Transition;
        const auto found = barrier.Type == D3D12_RESOURCE_BARRIER_TYPE_TRANSITION ? m_states.find(transition.pResource) : m_states.end();
        if (found != m_states.end() && found->second != D3D12_RESOURCE_STATE_COMMON
            && found->second != D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE) {
            found->second = D3D12_RESOURCE_STATE_COMMON;
            transition.StateAfter = D3D12_RESOURCE_STATE_COMMON;
            if (transition.StateBefore == D3D12_RESOURCE_STATE_COMMON) {
                continue;
            }
        }
        m_pending.legacy[retained++] = barrier;
    }
    m_pending.legacy.resize(retained);
    // 保留バリアに載っていなかったリソースも、COMMON でなければ COMMON へ戻すバリアを足す。
    for (auto& [resource, state] : m_states) {
        // 加速構造は、非同期コンピュートへの受け渡しを含めて加速構造の状態から出してはならない。
        /// @see https://microsoft.github.io/DirectX-Specs/d3d/Raytracing.html#acceleration-structure-memory-restrictions AS state restrictions
        if (state == D3D12_RESOURCE_STATE_COMMON
            || state == D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE) {
            continue;
        }
        D3D12_RESOURCE_BARRIER barrier{};
        barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        barrier.Transition = {resource, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
            state, D3D12_RESOURCE_STATE_COMMON};
        m_pending.legacy.push_back(barrier);
        state = D3D12_RESOURCE_STATE_COMMON;
    }
}

void DX12StateTracker::FlushBarriers(ID3D12GraphicsCommandList* commands)
{
    // 束縛のたびに溜めたバリアを発行する。描画や転送など、資源を使う命令の直前に呼ぶ。
    Flush(commands, m_stats.outside);
}

void DX12StateTracker::FlushGraphBarriers(ID3D12GraphicsCommandList* commands)
{
    // グラフの計画から溜めたバリアを発行する。パスの直前とグラフの最後に呼ぶ。
    Flush(commands, m_stats.graph);
}

void DX12StateTracker::Flush(ID3D12GraphicsCommandList* commands, GpuBarrierTally& tally)
{
    // 溜めたバリアをコマンドリストへ記録し、保留リストを空にする。
    // バリアは GPU に「この資源の用途を切り替えるので、前の作業が終わってから次を始めて」と伝える命令。
    if (!commands || m_pending.Empty()) {
        return;
    }
    // Enhanced Barriers を先に出す。COMMON へ戻すバリアのあとに、同じ資源への従来のバリアが続くことがあるため。
    FlushEnhanced(commands, tally);
    // 従来のバリアを 1 回の ResourceBarrier でまとめて出す。aliasing barrier は同じ呼び出しの中で、その資源の遷移より前に並んでいる。
    if (!m_pending.legacy.empty()) {
        for (const auto& barrier : m_pending.legacy) {
            tally.transitions += barrier.Type == D3D12_RESOURCE_BARRIER_TYPE_TRANSITION ? 1u : 0u;
            tally.aliasing += barrier.Type == D3D12_RESOURCE_BARRIER_TYPE_ALIASING ? 1u : 0u;
            tally.uav += barrier.Type == D3D12_RESOURCE_BARRIER_TYPE_UAV ? 1u : 0u;
        }
        commands->ResourceBarrier(static_cast<UINT>(m_pending.legacy.size()), m_pending.legacy.data());
        ++tally.calls;
        m_pending.legacy.clear();
    }
    // 領域を引き継いだ描画先・深度の中身を捨てて初期化する。遷移で描画先 (深度の書き込み) になったあとでないと捨てられない。
    for (ID3D12Resource* const resource : m_pending.discards) {
        commands->DiscardResource(resource, nullptr);
        ++tally.discards;
    }
    m_pending.discards.clear();
}

void DX12StateTracker::FlushEnhanced(ID3D12GraphicsCommandList* commands, GpuBarrierTally& tally)
{
    // 全体の同期 (領域の引き継ぎ・加速構造) と、テクスチャのバリアを、それぞれ 1 つのグループにして 1 回の Barrier で出す。
    // グループは並べた順に処理されるので、全体の同期 (前の持ち主の完了待ち) がテクスチャの切り替えより先に効く。
    /// @see https://microsoft.github.io/DirectX-Specs/d3d/D3D12EnhancedBarriers.html#barrier-ordering D3D12 Enhanced Barriers: Barrier Ordering
    std::array<D3D12_GLOBAL_BARRIER, ALIASING_SYNC_BARRIERS + 1> globals{};
    UINT globalCount = 0;
    if (m_pending.aliasingSync) {
        for (const D3D12_GLOBAL_BARRIER& barrier : MakeAliasingSync()) {
            globals[globalCount++] = barrier;
            ++tally.aliasing;
        }
    }
    if (m_pending.accelerationSync) {
        globals[globalCount++] = MakeAccelerationStructureSync();
        ++tally.uav;
    }
    m_pending.aliasingSync = false;
    m_pending.accelerationSync = false;
    if (globalCount == 0 && m_pending.textures.empty()) {
        return;
    }
    // Barrier は ID3D12GraphicsCommandList7 にしか無い。Enhanced Barriers を使うと決めた機械では必ず取れる。
    Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList7> enhancedCommands;
    if (FAILED(commands->QueryInterface(IID_PPV_ARGS(&enhancedCommands)))) {
        FBZZ_LOG_ERROR("DX12StateTracker: ID3D12GraphicsCommandList7 is unavailable; enhanced barriers were dropped.");
        m_pending.textures.clear();
        return;
    }
    std::array<D3D12_BARRIER_GROUP, 2> groups{};
    UINT groupCount = 0;
    if (globalCount != 0) {
        groups[groupCount].Type = D3D12_BARRIER_TYPE_GLOBAL;
        groups[groupCount].NumBarriers = globalCount;
        groups[groupCount].pGlobalBarriers = globals.data();
        ++groupCount;
    }
    if (!m_pending.textures.empty()) {
        groups[groupCount].Type = D3D12_BARRIER_TYPE_TEXTURE;
        groups[groupCount].NumBarriers = static_cast<UINT32>(m_pending.textures.size());
        groups[groupCount].pTextureBarriers = m_pending.textures.data();
        ++groupCount;
    }
    for (const auto& barrier : m_pending.textures) {
        const bool uavOrder = barrier.LayoutBefore == D3D12_BARRIER_LAYOUT_UNORDERED_ACCESS
            && barrier.LayoutAfter == D3D12_BARRIER_LAYOUT_UNORDERED_ACCESS;
        tally.uav += uavOrder ? 1u : 0u;
        tally.transitions += uavOrder ? 0u : 1u;
        tally.discards += (barrier.Flags & D3D12_TEXTURE_BARRIER_FLAG_DISCARD) != 0 ? 1u : 0u;
    }
    enhancedCommands->Barrier(groupCount, groups.data());
    ++tally.calls;
    m_pending.textures.clear();
}

void DX12StateTracker::RecordUavBarriers(ID3D12GraphicsCommandList* commands, std::span<ID3D12Resource* const> writtenResources)
{
    // UAV バリアは、同じ資源への書き込みどうしの順序を守る (前の Dispatch が書き終わるまで、次の Dispatch に読ませない)。
    // Enhanced Barriers のレイアウトで持っているテクスチャには、同じ意味の Enhanced Barrier (UAV → UAV) を出す。
    if (!commands || writtenResources.empty()) {
        return;
    }
    const GraphBarrierScope uavScope = ScopeOfUse(GraphResourceUse::UNORDERED_ACCESS, GraphResourcePlane::COLOR);
    for (ID3D12Resource* const resource : writtenResources) {
        const auto hold = m_holds.find(resource);
        if (hold != m_holds.end() && hold->second.enhanced) {
            m_pending.textures.push_back(MakeTextureBarrier(resource, uavScope, uavScope, false));
            continue;
        }
        D3D12_RESOURCE_BARRIER barrier{};
        barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
        barrier.UAV.pResource = resource;
        m_pending.legacy.push_back(barrier);
    }
    Flush(commands, m_stats.outside);
}

void DX12StateTracker::RegisterPlaced(ID3D12Resource* resource, ID3D12Heap* heap, uint64_t offset, uint64_t sizeBytes)
{
    // 置いた資源は未活性で登録する。状態は COMMON (最初の QueueGraphAliasing までは何も出さないので、どの状態でもよい)。
    if (!resource) {
        return;
    }
    m_states[resource] = D3D12_RESOURCE_STATE_COMMON;
    m_placed[resource] = PlacedInfo{heap, offset, offset + sizeBytes, false};
}

void DX12StateTracker::QueueGraphAliasing(ID3D12Resource* resource)
{
    // ヒープの領域を、前の持ち主 (同じビューの別の資源・別のビューの資源) からこの資源へ切り替える。
    const auto placed = m_placed.find(resource);
    if (placed == m_placed.end()) {
        return;
    }
    // 同じヒープで範囲が重なる別の資源は、この切り替えで中身が失われる。未活性にして保持も外し、以後バリアを出さない。
    for (auto& [other, info] : m_placed) {
        if (other != resource && info.heap == placed->second.heap && info.begin < placed->second.end
            && placed->second.begin < info.end) {
            info.active = false;
            m_states[other] = D3D12_RESOURCE_STATE_COMMON;
            m_holds.erase(other);
        }
    }
    placed->second.active = true;
    // 切り替え直後の中身とレイアウトは未定義。続く QueueGraphTransition が UNDEFINED から最初の使い方へ切り替える。
    m_states[resource] = D3D12_RESOURCE_STATE_COMMON;
    m_holds[resource] = GraphHold{GraphResourceUse::UNDEFINED, GraphResourcePlane::COLOR, m_enhanced, false};
    if (m_enhanced) {
        // Enhanced Barriers には aliasing barrier が無い。全体の同期で前の持ち主を待ち、UNDEFINED からの遷移で引き継ぐ。
        m_pending.aliasingSync = true;
        return;
    }
    // pResourceBefore を nullptr にすると «どの資源からでも切り替わる» の意味になる。
    /// @see https://learn.microsoft.com/en-us/windows/win32/direct3d12/memory-aliasing-and-data-inheritance Memory Aliasing and Data Inheritance
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_ALIASING;
    barrier.Aliasing.pResourceBefore = nullptr;
    barrier.Aliasing.pResourceAfter = resource;
    m_pending.legacy.push_back(barrier);
}

void DX12StateTracker::QueueGraphTransition(ID3D12Resource* resource, GraphResourcePlane plane, GraphResourceUse after,
                                            bool discard)
{
    // 計画の使い方へ切り替え、以後は束縛のときの自動の遷移を出さない (保持中にする)。
    if (!resource) {
        return;
    }
    const auto found = m_holds.find(resource);
    const GraphHold hold = found != m_holds.end() ? found->second : GraphHold{};
    const D3D12_RESOURCE_STATES current = m_states.contains(resource) ? m_states[resource] : D3D12_RESOURCE_STATE_COMMON;
    const D3D12_RESOURCE_STATES required = LegacyStateOf(after, plane);

    // Enhanced Barriers を使うのは、領域を引き継いだ直後 (UNDEFINED) か、Enhanced のレイアウトで持っている資源だけ。
    // 従来の状態にある資源 (グラフの外から取り込んだもの・非同期コンピュートで COMMON へ戻したもの) は従来のバリアで切り替え、同じ資源へ種類を混ぜない。
    const bool fromUndefined = found != m_holds.end() && hold.use == GraphResourceUse::UNDEFINED;
    const bool enhanced = m_enhanced && (hold.enhanced || fromUndefined);
    if (enhanced) {
        const GraphBarrierScope before = ScopeOfUse(hold.use, plane);
        const GraphBarrierScope next = ScopeOfUse(after, plane);
        if (before != next) {
            m_pending.textures.push_back(MakeTextureBarrier(resource, before, next, discard));
        }
    } else {
        QueueLegacyTransition(resource, current, required);
        if (discard) {
            m_pending.discards.push_back(resource);
        }
    }
    m_states[resource] = required;
    const bool passWrites = after == GraphResourceUse::RENDER_TARGET || after == GraphResourceUse::UNORDERED_ACCESS;
    m_holds[resource] = GraphHold{after, plane, enhanced, passWrites};
}

void DX12StateTracker::QueueGraphRelease(ID3D12Resource* resource)
{
    // グラフの最後に、外とやり取りする資源を返す。従来の状態で持っていた資源はそのまま (状態はここで追っている)。
    const auto found = m_holds.find(resource);
    if (found == m_holds.end()) {
        return;
    }
    const GraphHold hold = found->second;
    ReleaseHold(resource, hold);
}

void DX12StateTracker::QueueAccelerationStructureSync()
{
    // 加速構造の構築の完了を、後の読み (レイの追跡・TLAS の構築) に待たせる。何本構築していても 1 本で足りる。
    if (m_enhanced) {
        m_pending.accelerationSync = true;
        return;
    }
    // 従来のバリアでは、資源を指さない UAV バリアが «すべての UAV 書き込み (加速構造の構築を含む) の完了待ち» になる。
    /// @see https://microsoft.github.io/DirectX-Specs/d3d/Raytracing.html#synchronizing-acceleration-structure-memory-writesreads Synchronizing acceleration structure memory writes/reads
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    barrier.UAV.pResource = nullptr;
    m_pending.legacy.push_back(barrier);
}

void DX12StateTracker::Clear()
{
    // 追跡中の状態と保留バリアをすべて捨てる。
    m_placed.clear();
    m_states.clear();
    m_holds.clear();
    m_reportedUndeclared.clear();
    m_pending = PendingBarriers{};
}

} // namespace fbzz::renderer
