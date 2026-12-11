/// @file    DX12StateTracker.cpp
/// @brief   バインド地点で必要な Transition Barrier を溜め込み、まとめて発行する。
/// @author  Hasegawa Jin
/// @date    2026-07-15
#include "DX12StateTracker.hpp"

namespace fbzz::renderer {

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
    // 未発行の遷移も破棄し、同じアドレスに再登録された資源へ適用しない。
    std::erase_if(m_pendingBarriers, [resource](const D3D12_RESOURCE_BARRIER& barrier) {
        return barrier.Type == D3D12_RESOURCE_BARRIER_TYPE_TRANSITION
            && barrier.Transition.pResource == resource;
    });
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
    // リソースを requiredState へ切り替えるバリアを保留リストへ積む (まだ GPU へは出さない)。
    // 複数の切り替えを溜めてから 1 回の ResourceBarrier で出すと GPU への命令が減る。
    if (!resource) {
        return;
    }
    // 現在の状態を調べる。未登録なら COMMON (どの用途にも使える初期状態) とみなす。
    const auto found = m_states.find(resource);
    const D3D12_RESOURCE_STATES current = found != m_states.end()
        ? found->second : D3D12_RESOURCE_STATE_COMMON;
    // すでに目的の状態ならバリアは要らない。
    if (current == requiredState) {
        return;
    }

    // 同じ Flush までに A→B→C と要求される場合、B への遷移を別バリアとして残すと
    // D3D12 は同一 ResourceBarrier 呼び出し内の重複サブリソース遷移として警告する。
    // GPU は Flush 前にはまだ遷移していないため、最初の StateBefore から最後の
    // StateAfter へ 1 本に畳み込めば記録順と実際の状態が一致する。
    for (auto it = m_pendingBarriers.begin(); it != m_pendingBarriers.end(); ++it) {
        if (it->Type != D3D12_RESOURCE_BARRIER_TYPE_TRANSITION ||
            it->Transition.pResource != resource ||
            it->Transition.Subresource != D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES) {
            continue;
        }

        it->Transition.StateAfter = requiredState;
        if (it->Transition.StateBefore == requiredState) {
            m_pendingBarriers.erase(it);
        }
        m_states[resource] = requiredState;
        return;
    }

    // 新しい遷移バリアを作る。ALL_SUBRESOURCES は、ミップや配列スライスを含む全部をまとめて切り替える指定。
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = resource;
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    barrier.Transition.StateBefore = current;
    barrier.Transition.StateAfter = requiredState;
    // 同一バッチ内で同じリソースが複数回 Queue されても、m_states を即座に更新しておけば
    // 次の呼び出しは "既に requiredState" として自然に重複除去される。
    m_pendingBarriers.push_back(barrier);
    m_states[resource] = requiredState;
}

void DX12StateTracker::QueueTransitionAllToCommon()
{
    // 追跡中のすべてのリソースを COMMON 状態へ戻すバリアを積む。
    // 別のキュー (非同期コンピュートなど) へ資源を渡す前に使い、どちらのキューからも触れる状態にそろえる。
    // 先に既存の遷移を確定し、元から保留されていた資源の記録順を維持する。
    // 保留中のバリアのうち、行き先が COMMON になるものを書き換え、不要になったもの (COMMON から COMMON) を取り除く。
    // 残すものを配列の前へ詰めていく。
    size_t retained = 0;
    for (auto& barrier : m_pendingBarriers) {
        auto& transition = barrier.Transition;
        const auto found = m_states.find(transition.pResource);
        if (found != m_states.end() && found->second != D3D12_RESOURCE_STATE_COMMON
            && found->second != D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE) {
            found->second = D3D12_RESOURCE_STATE_COMMON;
            transition.StateAfter = D3D12_RESOURCE_STATE_COMMON;
            if (transition.StateBefore == D3D12_RESOURCE_STATE_COMMON) {
                continue;
            }
        }
        m_pendingBarriers[retained++] = barrier;
    }
    m_pendingBarriers.resize(retained);
    // 保留バリアに載っていなかったリソースも、COMMON でなければ COMMON へ戻すバリアを足す。
    for (auto& [resource, state] : m_states) {
        // AS storage must never leave AS state, including across the async-compute handoff.
        /// @see https://microsoft.github.io/DirectX-Specs/d3d/Raytracing.html#acceleration-structure-memory-restrictions AS state restrictions
        if (state == D3D12_RESOURCE_STATE_COMMON
            || state == D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE) {
            continue;
        }
        D3D12_RESOURCE_BARRIER barrier{};
        barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        barrier.Transition = {resource, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
            state, D3D12_RESOURCE_STATE_COMMON};
        m_pendingBarriers.push_back(barrier);
        state = D3D12_RESOURCE_STATE_COMMON;
    }
}

void DX12StateTracker::FlushBarriers(ID3D12GraphicsCommandList* commands)
{
    // 溜めたバリアを 1 回の ResourceBarrier でコマンドリストへ記録し、保留リストを空にする。
    // バリアは GPU に「この資源の用途を切り替えるので、前の作業が終わってから次を始めて」と伝える命令。
    // 描画や転送など、資源を使う命令の直前に呼ぶ。
    if (!commands || m_pendingBarriers.empty()) {
        return;
    }
    commands->ResourceBarrier(static_cast<UINT>(m_pendingBarriers.size()), m_pendingBarriers.data());
    m_pendingBarriers.clear();
}

void DX12StateTracker::RegisterPlaced(ID3D12Resource* resource, ID3D12Heap* heap, uint64_t offset, uint64_t sizeBytes)
{
    // 置いた資源は未活性で登録する。状態は COMMON (最初の ActivateAliased までは何も出さないので、どの状態でもよい)。
    if (!resource) {
        return;
    }
    m_states[resource] = D3D12_RESOURCE_STATE_COMMON;
    m_placed[resource] = PlacedInfo{heap, offset, offset + sizeBytes, false};
}

void DX12StateTracker::ActivateAliased(ID3D12GraphicsCommandList* commands, ID3D12Resource* resource)
{
    // 切り替え前の資源に対する遷移を先に確定してから、aliasing barrier で「これからこの資源を使う」と GPU へ伝える。
    const auto placed = m_placed.find(resource);
    if (!commands || placed == m_placed.end()) {
        return;
    }
    FlushBarriers(commands);
    // 同じヒープで範囲が重なる別の資源は、この切り替えで中身が失われる。未活性にして、以後バリアを出さない。
    for (auto& [other, info] : m_placed) {
        if (other != resource && info.heap == placed->second.heap && info.begin < placed->second.end
            && placed->second.begin < info.end) {
            info.active = false;
            m_states[other] = D3D12_RESOURCE_STATE_COMMON;
        }
    }
    // pResourceBefore を nullptr にすると «どの資源からでも切り替わる» の意味になる。
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_ALIASING;
    barrier.Aliasing.pResourceBefore = nullptr;
    barrier.Aliasing.pResourceAfter = resource;
    commands->ResourceBarrier(1, &barrier);
    placed->second.active = true;
    // 切り替え直後の状態は規定されていないので、初期状態 (COMMON) として扱い、使う側が必要な状態へ遷移させる。
    m_states[resource] = D3D12_RESOURCE_STATE_COMMON;
}

void DX12StateTracker::Clear()
{
    // 追跡中の状態と保留バリアをすべて捨てる。
    m_placed.clear();
    m_states.clear();
    m_pendingBarriers.clear();
}

} // namespace fbzz::renderer
