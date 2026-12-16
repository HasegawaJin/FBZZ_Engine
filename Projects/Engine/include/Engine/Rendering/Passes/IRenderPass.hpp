/// @file    IRenderPass.hpp
/// @brief   Scene の入力を読む Engine のパスの基底。
/// @author  Hasegawa Jin
/// @date    2026-06-18
///
/// Name・AllowCulling・HasPlanSnapshot と、各関数の約束は Graphics の renderer::IRenderPass のまま。ここは入力の型だけを Scene 側へ広げる。
/// 具体的なパスは scene::RenderPassWith で書き、scene::RenderPipeline::AddPass<T>() で登録する。
#pragma once
#include <Engine/Rendering/Passes/RenderViewInputs.hpp>
#include <Graphics/Frame/Passes/IRenderPass.hpp>

#include <cassert>
#include <cstddef>
#include <span>

namespace fbzz::renderer { struct RenderPassOutputs; }

namespace fbzz::scene {

/// @brief Scene の入力 (scene::RenderViewInputs) を受け取るパスの基底。
/// @note 描画グラフが渡す入力は Graphics の型なので、登録時に結び付けた Scene の入力へ差し替えて呼ぶ。Graphics は Engine を知らないまま。
/// @note 計画のバイト列も結び付けた入力から作るので、Plan を書いたパスは Graphics の計画の省略に参加する。
class IRenderPass : public renderer::IRenderPass {
public:
    /// @brief このパスが読む Scene の入力を結び付ける。登録時に 1 回呼ぶ。
    /// @param[in] inputs ビューの実行が終わるまで有効な Scene の入力。
    void BindScene(const RenderViewInputs& inputs) { m_scene = &inputs; }

    /// @brief 読み書きする資源を申告する。
    /// @param[in,out] builder 読み書きの申告先。
    /// @param[in] ctx このビューの Scene の入力。
    virtual void Setup(renderer::PassBuilder& builder, const RenderViewInputs& ctx) const = 0;
    /// @brief このフレームのグラフに載せるか。
    /// @param[in] ctx このビューの Scene の入力。
    virtual bool IsEnabled(const RenderViewInputs& ctx) const = 0;
    /// @brief Plan が指す各部品の中身を、順にバイト列へ写す。
    /// @param[in] ctx このビューの Scene の入力。
    /// @param[out] out 書き込み先。足りなければ書ける所までを書く。
    /// @return 全部を書くのに必要なバイト数。
    virtual size_t WritePlanSnapshot(const RenderViewInputs& ctx, std::span<std::byte> out) const = 0;
    /// @brief 申告した名前からだけ資源を引いて、描画を記録する。
    /// @param[in,out] resources 申告済みの資源の窓口。
    /// @param[in] ctx このビューの Scene の入力。
    /// @param[in,out] out パスの出力の書き込み先。
    virtual void Execute(renderer::PassResources& resources, const RenderViewInputs& ctx, renderer::RenderPassOutputs& out) = 0;

    /// @name 描画グラフから呼ばれる入口。結び付けた Scene の入力で、同じ名前の上の関数を呼ぶ。
    /// @{
    void Setup(renderer::PassBuilder& builder, const renderer::RenderViewInputs&) const final { Setup(builder, BoundScene()); }
    bool IsEnabled(const renderer::RenderViewInputs&) const final { return IsEnabled(BoundScene()); }
    size_t WritePlanSnapshot(const renderer::RenderViewInputs&, std::span<std::byte> out) const final
    {
        return WritePlanSnapshot(BoundScene(), out);
    }
    void Execute(renderer::PassResources& resources, const renderer::RenderViewInputs&, renderer::RenderPassOutputs& out) final
    {
        Execute(resources, BoundScene(), out);
    }
    /// @}

private:
    const RenderViewInputs& BoundScene() const
    {
        assert(m_scene && "Engine のパスは scene::RenderPipeline::AddPass で登録する");
        return *m_scene;
    }

    const RenderViewInputs* m_scene = nullptr; ///< 登録から実行完了まで有効な Scene の入力。
};

} // namespace fbzz::scene
