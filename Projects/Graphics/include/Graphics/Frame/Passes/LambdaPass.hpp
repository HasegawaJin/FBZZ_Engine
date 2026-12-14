/// @file    LambdaPass.hpp
/// @brief   ラムダ式で書かれたパスを IRenderPass の契約へ載せるアダプター。
/// @author  Hasegawa Jin
/// @date    2026-12-14
#pragma once
#include <Graphics/Frame/Passes/IRenderPass.hpp>
#include <Graphics/Frame/RenderGraph/PassBuilder.hpp>
#include <Graphics/Frame/RenderGraph/RenderGraphTypes.hpp>

#include <functional>
#include <string>
#include <string_view>
#include <utility>

namespace fbzz::renderer {

/// @brief ラムダ式で書かれたパスを IRenderPass の契約へ載せるアダプター。RenderPipeline::AddRawPass が作る。
/// @note 使い手はテストの観測用のパスだけ。描画パスはラムダで登録しない (AgentLint の raw-pass-registration が止める)。
/// @note ラムダ登録だと申告が登録側に残って本体から離れ、実際に Terrain / DeferredLighting で «読んでいるのに申告していない» が起きたため。
/// @note 申告は本体の隣 (RenderPassWith の Setup) へ置く。名前や読み書きの先が実行時に決まるパスも、引数を持つ型付きのパスで書ける
/// @note (CustomPostProcessPass・SelectionOutlinePass)。
class LambdaPass final : public IRenderPass {
public:
    /// @brief 申告した資源から実体を引く本体。
    using PassFn = std::function<void(PassResources&)>;
    /// @brief 申告を書く関数。型付きのパスの Setup と同じ PassBuilder を受けるので、資源は種別つきの ID で申告する。空なら何も申告しない。
    using SetupFn = std::function<void(PassBuilder&)>;

    /// @param[in] name パス名。グラフ・プロファイラー・パスの上書きで使う。
    /// @param[in] setup 申告を書く関数。空なら何も申告しない。
    /// @param[in] fn 本体。空ならパスは無効 (IsEnabled が false) になる。
    /// @param[in] allowCulling 出力へ寄与しないときに刈ってよいか。
    LambdaPass(std::string_view name, SetupFn setup, PassFn fn, bool allowCulling)
        : m_name(name), m_setup(std::move(setup)), m_fn(std::move(fn)), m_allowCulling(allowCulling) {}

    /// @brief «引数なし» の本体 (テストの観測用のパスなど、資源を引かないもの) を受ける入口。
    LambdaPass(std::string_view name, SetupFn setup, RenderGraphExecuteFn fn, bool allowCulling)
        : LambdaPass(name, std::move(setup), PassFn{ [fn = std::move(fn)](PassResources&) { fn(); } }, allowCulling) {}

    std::string_view Name() const override { return m_name; }

    void Setup(PassBuilder& builder, const RenderViewInputs&) const override
    {
        // 申告の関数が渡されていれば、それに申告を書かせる。
        if (m_setup) {
            m_setup(builder);
        }
    }

    bool IsEnabled(const RenderViewInputs&) const override { return static_cast<bool>(m_fn); }
    bool AllowCulling() const override { return m_allowCulling; }

    void Execute(PassResources& resources, const RenderViewInputs&, RenderPassOutputs&) override { m_fn(resources); }

private:
    std::string m_name; ///< グラフ登録とパス上書きに使う名前の所有文字列。
    SetupFn     m_setup; ///< 外部から登録されたパスの申告を書く関数。空なら何も申告しない。
    PassFn      m_fn; ///< パス実行時に呼び出す処理本体。
    bool        m_allowCulling = true; ///< 出力から到達しない場合にパスを省略できるかどうか。
};

} // namespace fbzz::renderer
