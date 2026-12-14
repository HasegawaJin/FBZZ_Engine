/// @file    GraphBarrierSubmitter.cpp
/// @brief   計画したバリアの並びを、今フレームの実体のハンドルへ引いて描画器へ渡す処理。
/// @author  Hasegawa Jin
/// @date    2026-12-14
#include <Graphics/Frame/RenderGraph/GraphBarrierSubmitter.hpp>
#include <Graphics/Frame/Resources/RenderResourceRegistry.hpp>
#include <Graphics/RHI/IRenderGraphCommands.hpp>

namespace fbzz::renderer {

void GraphBarrierSubmitter::Submit(std::span<const RenderGraphBarrier> planned,
                                   const std::vector<RenderGraphResourceLifetime>& lifetimes,
                                   const RenderResourceRegistry& registry, IRenderGraphCommands& commands,
                                   ResourceManager& resources)
{
    // 計画は資源を寿命の一覧の添字で指している。名前から今フレームの実体を引き、描画器が読める形 (GraphBarrierCommand) にする。
    m_commands.clear();
    for (const RenderGraphBarrier& barrier : planned) {
        GraphBarrierCommand command{barrier.kind, barrier.before, barrier.after, {}, {}, barrier.plane, barrier.queue};

        // 加速構造の同期とキューの受け渡しは資源を指さないので、そのまま渡す。
        // 資源を指すバリアは、描画先かテクスチャの実体を引く。どちらも無ければ (この構成で束縛されなかった資源) 飛ばす。
        const bool pointsToResource = barrier.resource != RenderGraphBarrier::NO_RESOURCE && barrier.resource < lifetimes.size();
        if (pointsToResource) {
            const RenderGraphResourceLifetime& lifetime = lifetimes[barrier.resource];
            if (lifetime.desc.kind == RenderGraphResourceKind::RenderTarget) {
                command.target = registry.Target(GraphTargetId(lifetime.name));
            } else {
                command.texture = registry.Texture(GraphTextureId(lifetime.name));
            }
            if (!command.target.IsValid() && !command.texture.IsValid()) {
                continue;
            }
        }
        m_commands.push_back(command);
    }

    // 出すものが 1 本も無ければ、記録先を呼ばない (描画スレッドの代行へ空の記録を積まない)。
    if (!m_commands.empty()) {
        commands.SubmitGraphBarriers(m_commands, resources);
    }
}

} // namespace fbzz::renderer
