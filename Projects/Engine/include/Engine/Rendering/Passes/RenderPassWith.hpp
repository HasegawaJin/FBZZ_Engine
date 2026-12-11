/// @file    RenderPassWith.hpp
/// @brief   Engine のパスが読む部品を Plan / Inputs の 2 つの構造体に書くだけで、scene::IRenderPass の契約を満たす基底クラス。
/// @author  Hasegawa Jin
/// @date    2026-12-11

/// @note Graphics の renderer::RenderPassWith と同じ書き方・同じ実装 (renderer::pass_with_detail の関数) を使う。違うのは入力の型だけ。
/// @note 入力が scene::RenderViewInputs なので、Graphics の部品 (ViewCore・RenderViewLayout・資源の持ち主・設定の節など) に加えて、
/// @note Engine の SceneViewState (Scene・物理世界・UI 設定・フレーム数・診断表示) も `const SceneViewState&` と書くだけで読める。
/// @note   Plan   … IsEnabled と Setup が読むもの。trivially copyable な部品だけ。SceneViewState は frameCount が毎フレーム変わるので Plan に置かない。
/// @note   Inputs … Run (描画の記録) が読むもの。
/// @note Plan を持たないパスは `Setup(PassBuilder&)` と、`IsEnabled()` か `IsEnabled(const Inputs&)` を書ける。計画は省かず毎フレーム呼ばれる。
/// @note 部品の型は完全な定義を include すること (パスのクラスを書くヘッダーで)。
/// @note 登録は scene::RenderPipeline::AddPass<T> が行う。Graphics の IRenderPass へ結び付ける HostPass が、結び付けた scene::RenderViewInputs を渡す。
#pragma once
#include <Engine/Rendering/Passes/IRenderPass.hpp>
#include <Engine/Rendering/Passes/RenderViewInputs.hpp>
#include <Graphics/Frame/Passes/RenderPassWith.hpp>

namespace fbzz::scene {

/// @brief Plan / Inputs の 2 つの構造体から部品を自動で取り出して、Setup・IsEnabled・Run を呼ぶ Engine のパスの基底クラス。
/// @tparam Self 派生するパス自身 (CRTP)。
/// @note Setup・IsEnabled・Execute は final。パスは Plan / Inputs と、Setup・IsEnabled・Run だけを書く。
template<class Self>
class RenderPassWith : public IRenderPass {
public:
    /// @brief Plan を作って Self::Setup を呼ぶ (Plan が無いパスは Self::Setup(builder))。
    void Setup(renderer::PassBuilder& builder, const RenderViewInputs& ctx) const final
    {
        renderer::pass_with_detail::SetupPass(static_cast<const Self&>(*this), builder, ctx);
    }

    /// @brief IsEnabled を書いていれば呼び、書いていなければ true を返す。
    bool IsEnabled(const RenderViewInputs& ctx) const final
    {
        return renderer::pass_with_detail::IsPassEnabled(static_cast<const Self&>(*this), ctx);
    }

    /// @brief Inputs を作って Self::Run を呼ぶ (Inputs が無いパスは Self::Run(resources, out))。
    void Execute(renderer::PassResources& resources, const RenderViewInputs& ctx, renderer::RenderPassOutputs& out) final
    {
        renderer::pass_with_detail::ExecutePass(static_cast<Self&>(*this), resources, ctx, out);
    }

    /// @brief Plan を持つパスだけ true。
    bool HasPlanSnapshot() const final { return renderer::pass_with_detail::HasPlan<Self>; }

    /// @brief Plan の各部品の中身をバイト列へ写す (Plan が無いパスは 0 を返す)。
    size_t WritePlanSnapshot(const RenderViewInputs& ctx, std::span<std::byte> out) const final
    {
        return renderer::pass_with_detail::WritePassPlanSnapshot<Self>(ctx, out);
    }
};

} // namespace fbzz::scene
