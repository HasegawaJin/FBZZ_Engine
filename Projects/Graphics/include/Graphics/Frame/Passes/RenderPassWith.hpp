/// @file    RenderPassWith.hpp
/// @brief   パスが読む部品を Plan / Inputs の 2 つの構造体に書くだけで、IRenderPass の 3 つの契約を満たす基底クラス。
/// @author  Hasegawa Jin
/// @date    2026-12-07

/// @note 読む部品の宣言はパスの中の構造体 1 か所だけ。テンプレート引数の一覧・別の対応表・コピー用の関数は要らない。
/// @note   Plan   … IsEnabled と Setup が読むもの。trivially copyable な部品だけ。中身が前回と同じなら計画 (IsEnabled・Setup) を省ける。
/// @note   Inputs … Run (描画の記録) が読むもの。
/// @note 部品は const 参照のメンバーとして型だけを書く。取り出し方は PassPartSource.hpp を参照。
/// @note Plan を持たないパスは `Setup(PassBuilder&)` と (任意で) `IsEnabled()` を、Inputs を持たないパスは `Run(PassResources&, RenderPassOutputs&)` を書く。
/// @note IsEnabled を書かなければ常にグラフへ載る。Plan を持たないパスは計画を省けず (HasPlanSnapshot が false)、毎フレーム呼ばれる。
/// @note 書き方の例は Scratch/ReadabilityAudit/Design-InputsNarrowing.md の 8-2 と 8-6。
#pragma once
#include <Graphics/Frame/Passes/IRenderPass.hpp>
#include <Graphics/Frame/Passes/PassPartSource.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
#include <Graphics/Frame/Passes/ViewCore.hpp>

#include <concepts>
#include <cstddef>
#include <span>

namespace fbzz::renderer {

namespace pass_with_detail {

/// @brief パス S が Plan 構造体を持つか。
template<class S>
concept HasPlan = requires { typename S::Plan; };

/// @brief パス S が Inputs 構造体を持つか。
template<class S>
concept HasInputs = requires { typename S::Inputs; };

/// @brief Plan を持つパスが、IsEnabled(const Plan&) を書いているか。
template<class S>
concept HasPlanIsEnabled = HasPlan<S> && requires(const S& pass, const typename S::Plan& plan) {
    { pass.IsEnabled(plan) } -> std::convertible_to<bool>;
};

/// @brief Plan を持たないパスが、引数なしの IsEnabled() を書いているか。
template<class S>
concept HasBareIsEnabled = !HasPlan<S> && requires(const S& pass) {
    { pass.IsEnabled() } -> std::convertible_to<bool>;
};

} // namespace pass_with_detail

/// @brief Plan / Inputs の 2 つの構造体から部品を自動で取り出して、Setup・IsEnabled・Run を呼ぶパスの基底クラス。
/// @tparam Self 派生するパス自身 (CRTP: 基底クラスの関数から、派生クラスの関数を virtual なしで呼ぶための書き方)。
/// @note Setup・IsEnabled・Execute は final。パスは Plan / Inputs と、Setup・IsEnabled・Run だけを書く。
/// @see https://en.cppreference.com/w/cpp/language/crtp Curiously Recurring Template Pattern
/// @note 毎フレームの費用は、Plan / Inputs のメンバー数だけの参照の代入。検索も確保もしない (持ち主は型ごとの番号で引く)。
template<class Self>
class RenderPassWith : public IRenderPass {
public:
    /// @brief Plan を作って Self::Setup を呼ぶ (Plan が無いパスは Self::Setup(builder))。
    void Setup(PassBuilder& builder, const RenderViewInputs& ctx) const final
    {
        const Self& self = static_cast<const Self&>(*this);
        if constexpr (pass_with_detail::HasPlan<Self>) {
            static_assert(requires(const typename Self::Plan& plan) { self.Setup(builder, plan); },
                "Plan を持つパスは `void Setup(PassBuilder& builder, const Plan& plan) const` を public で書くこと。");
            const ViewCore core{ctx};
            pass_part_detail::NoSnapshot none;
            const typename Self::Plan plan = MakeParts<typename Self::Plan>(ctx, core, none);
            self.Setup(builder, plan);
        } else {
            static_assert(requires { self.Setup(builder); },
                "Plan を持たないパスは `void Setup(PassBuilder& builder) const` を public で書くこと。");
            self.Setup(builder);
        }
    }

    /// @brief IsEnabled を書いていれば Plan を作って呼び、書いていなければ true を返す。
    bool IsEnabled(const RenderViewInputs& ctx) const final
    {
        const Self& self = static_cast<const Self&>(*this);
        if constexpr (pass_with_detail::HasPlanIsEnabled<Self>) {
            const ViewCore core{ctx};
            pass_part_detail::NoSnapshot none;
            const typename Self::Plan plan = MakeParts<typename Self::Plan>(ctx, core, none);
            return self.IsEnabled(plan);
        } else if constexpr (pass_with_detail::HasBareIsEnabled<Self>) {
            return self.IsEnabled();
        } else {
            // IsEnabled を書いていないパスは、いつでもグラフに載る。ctx は使わない。
            static_cast<void>(ctx);
            return true;
        }
    }

    /// @brief Inputs を作って Self::Run を呼ぶ (Inputs が無いパスは Self::Run(resources, out))。
    void Execute(PassResources& resources, const RenderViewInputs& ctx, RenderPassOutputs& out) final
    {
        Self& self = static_cast<Self&>(*this);
        if constexpr (pass_with_detail::HasInputs<Self>) {
            static_assert(requires(const typename Self::Inputs& in) { self.Run(resources, in, out); },
                "Inputs を持つパスは `void Run(PassResources& resources, const Inputs& in, RenderPassOutputs& out)` を public で書くこと。");
            const ViewCore core{ctx};
            pass_part_detail::NoSnapshot none;
            const typename Self::Inputs inputs = MakeParts<typename Self::Inputs>(ctx, core, none);
            self.Run(resources, inputs, out);
        } else {
            static_assert(requires { self.Run(resources, out); },
                "Inputs を持たないパスは `void Run(PassResources& resources, RenderPassOutputs& out)` を public で書くこと。");
            static_cast<void>(ctx);
            self.Run(resources, out);
        }
    }

    /// @brief Plan を持つパスだけ true。Plan の中身が前回と同じなら、IsEnabled と Setup を省いてよい。
    bool HasPlanSnapshot() const final { return pass_with_detail::HasPlan<Self>; }

    /// @brief Plan の各部品の中身をバイト列へ写す。部品の型は Plan のメンバーの順に並ぶ。
    /// @param[in] ctx このビューの入力。
    /// @param[out] out 書き込み先。
    /// @return 必要なバイト数 (Plan が無いパスは 0)。
    size_t WritePlanSnapshot(const RenderViewInputs& ctx, std::span<std::byte> out) const final
    {
        if constexpr (pass_with_detail::HasPlan<Self>) {
            // Plan を作る途中で、部品を 1 つ取り出すたびに SnapshotWriter が中身を写していく。作った Plan そのものは使わない。
            const ViewCore core{ctx};
            pass_part_detail::SnapshotWriter writer{out};
            static_cast<void>(MakeParts<typename Self::Plan>(ctx, core, writer));
            return writer.Needed();
        } else {
            static_cast<void>(ctx);
            static_cast<void>(out);
            return 0;
        }
    }
};

}
