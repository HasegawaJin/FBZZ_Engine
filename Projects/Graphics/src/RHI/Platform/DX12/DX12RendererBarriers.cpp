/// @file    DX12RendererBarriers.cpp
/// @brief   DirectX 12 の描画器が、描画グラフの計画で決めたバリアの並びを資源の面ごとに出す (IRenderContext::SubmitGraphBarriers)。
/// @author  Hasegawa Jin
/// @date    2026-12-12
#include "DX12Renderer.hpp"

#include "Resources/DX12RenderTarget.hpp"
#include "Resources/DX12Texture.hpp"
#include <Graphics/RHI/Resources/ResourceManager.hpp>

namespace fbzz::renderer {
namespace {

/// @brief バリア 1 本が指す資源の面 (描画先は色の各面と深度、テクスチャは 1 枚) ごとに visit を呼ぶ。
/// @param[in] barrier 計画のバリア。
/// @param[in] resources ハンドルを実体へ引く管理器。
/// @param[in] visit (ID3D12Resource*, GraphResourcePlane) を受け取る関数。
template<typename Visit>
void ForEachPlane(const GraphBarrierCommand& barrier, ResourceManager& resources, Visit&& visit)
{
    if (auto* const target = barrier.target.IsValid() ? static_cast<DX12RenderTarget*>(resources.Get(barrier.target)) : nullptr) {
        for (uint32_t index = 0; index < target->GetColorCount(); ++index) {
            visit(target->GetColorResource(index), GraphResourcePlane::COLOR);
        }
        if (target->HasDepth()) {
            visit(target->GetDepthResource(), GraphResourcePlane::DEPTH);
        }
        return;
    }
    if (auto* const texture = barrier.texture.IsValid() ? static_cast<DX12Texture*>(resources.Get(barrier.texture)) : nullptr) {
        visit(texture->GetResource(), GraphResourcePlane::COLOR);
    }
}

/// @return index の切り替えのすぐ後に、同じ資源の中身の破棄 (DISCARD) が続くか。続くなら切り替えと一緒に初期化する。
bool FollowedByDiscard(std::span<const GraphBarrierCommand> barriers, size_t index)
{
    if (index + 1 >= barriers.size()) {
        return false;
    }
    const GraphBarrierCommand& current = barriers[index];
    const GraphBarrierCommand& next = barriers[index + 1];
    return next.kind == GraphBarrierKind::DISCARD && next.target == current.target && next.texture == current.texture;
}

} // namespace

void DX12Renderer::SubmitGraphBarriers(std::span<const GraphBarrierCommand> barriers, ResourceManager& resources)
{
    // 描画グラフが計画で決めたバリアを、パスの直前 (とグラフの最後) にまとめて出す。
    // 状態の追跡 (DX12StateTracker) へ面ごとに溜め、Enhanced Barriers が使える機械では Barrier、使えなければ ResourceBarrier の 1 回の呼び出しにする。
    // ここで状態を決めた資源は «保持中» になり、パスの中の束縛では自動の遷移を出さない。
    if (!m_context.GetFrameSync().IsFrameOpen() || barriers.empty()) {
        return;
    }
    ID3D12GraphicsCommandList* const commands = m_context.GetFrameSync().GetCommandList();
    // 束縛のたびに溜めた分 (グラフの外) を先に出し、グラフのバリアと同じ呼び出しに混ぜない (数え分けるため)。
    m_stateTracker.FlushBarriers(commands);

    for (size_t index = 0; index < barriers.size(); ++index) {
        const GraphBarrierCommand& barrier = barriers[index];
        switch (barrier.kind) {
        case GraphBarrierKind::AS_SYNC:
            // 加速構造の構築の完了待ち。資源を指さない全体の同期 1 本。
            m_stateTracker.QueueAccelerationStructureSync();
            break;
        case GraphBarrierKind::ALIASING:
            // ヒープの領域を前の持ち主から引き継ぐ。面ごとに置いた資源なので、面ごとに引き継ぐ。
            ForEachPlane(barrier, resources, [&](ID3D12Resource* resource, GraphResourcePlane) {
                m_stateTracker.QueueGraphAliasing(resource);
            });
            break;
        case GraphBarrierKind::TRANSITION: {
            // 使い方の切り替え。EXTERNAL はグラフの外へ返す (Enhanced のレイアウトで持っていれば COMMON へ戻す)。
            const bool discard = FollowedByDiscard(barriers, index);
            ForEachPlane(barrier, resources, [&](ID3D12Resource* resource, GraphResourcePlane plane) {
                if (barrier.after == GraphResourceUse::EXTERNAL) {
                    m_stateTracker.QueueGraphRelease(resource);
                    return;
                }
                m_stateTracker.QueueGraphTransition(resource, plane, barrier.after, discard);
            });
            break;
        }
        case GraphBarrierKind::DISCARD:
            // 直前の切り替えが、中身の破棄 (初期化) も一緒に引き受けている。
            break;
        }
    }
    m_stateTracker.FlushGraphBarriers(commands);
}

} // namespace fbzz::renderer
