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

/// @brief バリア 1 本が指す面の D3D12 の資源ごとに visit を呼ぶ。描画先の色の面は色の各面 (MRT) の資源、深度の面は深度の資源、テクスチャは 1 枚。
/// @param[in] barrier 計画のバリア。
/// @param[in] resources ハンドルを実体へ引く管理器。
/// @param[in] visit (ID3D12Resource*) を受け取る関数。
/// @note この描画器は描画先の色と深度を別々の D3D12 の資源として作るので、面の切り替えはその資源の全サブリソースへの切り替えになる (従来の ALL_SUBRESOURCES、Enhanced の全範囲)。深度の資源のステンシルも深度の面に含む。
/// @see https://learn.microsoft.com/en-us/windows/win32/direct3d12/subresources Subresources (plane slices)
template<typename Visit>
void ForEachResourceOfPlane(const GraphBarrierCommand& barrier, ResourceManager& resources, Visit&& visit)
{
    if (auto* const target = barrier.target.IsValid() ? static_cast<DX12RenderTarget*>(resources.Get(barrier.target)) : nullptr) {
        if (barrier.plane == GraphResourcePlane::DEPTH) {
            if (target->HasDepth()) {
                visit(target->GetDepthResource());
            }
            return;
        }
        for (uint32_t index = 0; index < target->GetColorCount(); ++index) {
            visit(target->GetColorResource(index));
        }
        return;
    }
    if (auto* const texture = barrier.texture.IsValid() ? static_cast<DX12Texture*>(resources.Get(barrier.texture)) : nullptr) {
        visit(texture->GetResource());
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
    return next.kind == GraphBarrierKind::DISCARD && next.target == current.target && next.texture == current.texture
        && next.plane == current.plane;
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
            // ヒープの領域を前の持ち主から引き継ぐ。面ごとに置いた資源なので、計画も面ごとに引き継ぐ。
            ForEachResourceOfPlane(barrier, resources, [&](ID3D12Resource* resource) {
                m_stateTracker.QueueGraphAliasing(resource);
            });
            break;
        case GraphBarrierKind::TRANSITION: {
            // 使い方の切り替え。EXTERNAL はグラフの外へ返す (Enhanced のレイアウトで持っていれば COMMON へ戻す)。
            const bool discard = FollowedByDiscard(barriers, index);
            ForEachResourceOfPlane(barrier, resources, [&](ID3D12Resource* resource) {
                if (barrier.after == GraphResourceUse::EXTERNAL) {
                    m_stateTracker.QueueGraphRelease(resource);
                    return;
                }
                m_stateTracker.QueueGraphTransition(resource, barrier.plane, barrier.after, discard);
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
