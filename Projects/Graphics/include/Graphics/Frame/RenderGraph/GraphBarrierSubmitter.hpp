/// @file    GraphBarrierSubmitter.hpp
/// @brief   計画したバリアの並びを、今フレームの実体のハンドルへ引いて描画器へ渡す。
/// @author  Hasegawa Jin
/// @date    2026-12-14
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Frame/RenderGraph/RenderGraphTypes.hpp>
#include <Graphics/RHI/Commands/GraphBarrier.hpp>

#include <span>
#include <vector>

namespace fbzz::renderer {

class IRenderGraphCommands;
class RenderResourceRegistry;
class ResourceManager;

/// @brief 計画のバリア (資源を寿命の一覧の添字で指す) を、描画器が読める形 (実体のハンドルを持つ GraphBarrierCommand) にして渡す。
/// @note RenderPipeline が 1 つ持ち、パスの直前とグラフの最後に呼ぶ。変換先の並びは容量を残して使い回し、毎フレームの確保を避ける。
/// @see Docs/design/render-graph.md «バリアの事前計算»
class GraphBarrierSubmitter {
public:
    /// @brief 計画のバリアの並びを、今フレームの実体へ引いて記録する。
    /// @param[in] planned 計画のバリア (RenderGraphExecutionReport の passBarriers の 1 つか exitBarriers)。
    /// @param[in] lifetimes 計画の資源の寿命の一覧。バリアの resource はこの添字。
    /// @param[in] registry 論理名 → 今フレームの実体の登録簿。履歴の入れ替えなどで実体はフレームごとに変わるので毎回引く。
    /// @param[in,out] commands 記録先。
    /// @param[in] resources ハンドルの解決元。
    /// @note 実体の無い資源 (この構成で束縛されなかったもの) のバリアは飛ばす。並びが空なら記録先を呼ばない。
    FBZZ_GRAPHICS_API void Submit(std::span<const RenderGraphBarrier> planned,
                                  const std::vector<RenderGraphResourceLifetime>& lifetimes,
                                  const RenderResourceRegistry& registry, IRenderGraphCommands& commands,
                                  ResourceManager& resources);

private:
    std::vector<GraphBarrierCommand> m_commands; ///< 実体へ引いたバリアの並び。容量を残して毎フレームの確保を避ける。
};

} // namespace fbzz::renderer
