/// @file    RenderPassWith.hpp
/// @brief   パスが読む部品を Plan / Inputs の 2 つの構造体に書くだけで、IRenderPass の 3 つの契約を満たす基底クラス。
/// @author  Hasegawa Jin
/// @date    2026-12-07

/// @note 読む部品の宣言はパスの中の構造体 1 か所だけ。テンプレート引数の一覧・別の対応表・コピー用の関数は要らない。
/// @note   Plan   … IsEnabled と Setup が読むもの。trivially copyable な部品だけ。中身が前回と同じなら計画 (IsEnabled・Setup) を省ける。
/// @note   Inputs … Run (描画の記録) が読むもの。
/// @note 部品は const 参照のメンバーとして型だけを書く (取り出し方は PassPartSource.hpp)。例外: Inputs だけは `RenderViewResources& view` を非 const で書ける (ビュー専用の描画先の確保など)。
/// @note Plan を持たないパスは `Setup(PassBuilder&)` と (任意で) `IsEnabled()` を、Inputs を持たないパスは `Run(PassResources&, RenderPassOutputs&)` を書く。
/// @note IsEnabled を書かなければ常にグラフへ載る。Plan を持たないパスは計画を省けず (HasPlanSnapshot が false)、毎フレーム呼ばれる。
/// @note Plan を持たないパスは IsEnabled を `IsEnabled(const Inputs&)` で、Setup を `Setup(PassBuilder&, const Inputs&)` でも書ける (登録簿・シーン・パス自身の引数を読むとき)。
/// @note 別の翻訳単位でパスを作るなら、ヘッダーに FBZZ_DECLARE_PASS_WITH を、本体の .cpp に FBZZ_DEFINE_PASS_WITH を書く (末尾のマクロを参照)。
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

/// @brief Plan を持たず Inputs を持つパスが、IsEnabled(const Inputs&) を書いているか。
/// @note Plan が無いパスは計画を省かず毎フレーム IsEnabled を呼ぶので、Inputs の部品を何でも読んでよい (自身のメンバーも読める)。
template<class S>
concept HasInputsIsEnabled = !HasPlan<S> && HasInputs<S> && requires(const S& pass, const typename S::Inputs& in) {
    { pass.IsEnabled(in) } -> std::convertible_to<bool>;
};

/// @brief Plan を持たず Inputs を持つパスが、Setup(PassBuilder&, const Inputs&) を書いているか。
/// @note 申告が登録簿 (resourceRegistry)・シーンの中身・パス自身の引数など、Plan に置けないものを読むパスの形。計画を省けず毎フレーム呼ばれる。
template<class S>
concept HasInputsSetup = !HasPlan<S> && HasInputs<S>
    && requires(const S& pass, PassBuilder& builder, const typename S::Inputs& in) { pass.Setup(builder, in); };

/// @brief Plan を作って Self::Setup を呼ぶ (Plan が無いパスは Self::Setup(builder)、または Self::Setup(builder, inputs))。
/// @note SetupPass・IsPassEnabled・ExecutePass・WritePassPlanSnapshot が契約の本体。入力の型 Ctx だけが違う 2 つの基底
/// @note (ここの RenderPassWith と、Engine の scene::RenderPassWith) が同じ関数を呼ぶ。Ctx は renderer::RenderViewInputs か、それを継承した入力。
template<class Self, class Ctx>
void SetupPass(const Self& self, PassBuilder& builder, const Ctx& ctx)
{
    if constexpr (HasPlan<Self>) {
        static_assert(requires(const typename Self::Plan& plan) { self.Setup(builder, plan); },
            "Plan を持つパスは `void Setup(PassBuilder& builder, const Plan& plan) const` を public で書くこと。");
        const ViewCore core{ctx};
        pass_part_detail::NoSnapshot none;
        const typename Self::Plan plan = MakeParts<typename Self::Plan>(ctx, core, none);
        self.Setup(builder, plan);
    } else if constexpr (HasInputsSetup<Self>) {
        // Plan が無いので計画は省かれず、毎フレームここを通る。Inputs の部品を何でも読んでよい (パス自身のメンバーも読める)。
        const ViewCore core{ctx};
        pass_part_detail::NoSnapshot none;
        const typename Self::Inputs inputs = MakeParts<typename Self::Inputs>(ctx, core, none);
        self.Setup(builder, inputs);
    } else {
        static_assert(requires { self.Setup(builder); },
            "Plan を持たないパスは `void Setup(PassBuilder& builder) const` (Inputs の部品を読むなら `void Setup(PassBuilder& builder, const Inputs& in) const`) を public で書くこと。");
        static_cast<void>(ctx);
        self.Setup(builder);
    }
}

/// @brief IsEnabled を書いていれば呼び、書いていなければ true を返す。
template<class Self, class Ctx>
bool IsPassEnabled(const Self& self, const Ctx& ctx)
{
    if constexpr (HasPlanIsEnabled<Self>) {
        const ViewCore core{ctx};
        pass_part_detail::NoSnapshot none;
        const typename Self::Plan plan = MakeParts<typename Self::Plan>(ctx, core, none);
        return self.IsEnabled(plan);
    } else if constexpr (HasInputsIsEnabled<Self>) {
        const ViewCore core{ctx};
        pass_part_detail::NoSnapshot none;
        const typename Self::Inputs inputs = MakeParts<typename Self::Inputs>(ctx, core, none);
        return self.IsEnabled(inputs);
    } else if constexpr (HasBareIsEnabled<Self>) {
        static_cast<void>(ctx);
        return self.IsEnabled();
    } else {
        // IsEnabled を書いていないパスは、いつでもグラフに載る。ctx は使わない。
        static_cast<void>(ctx);
        return true;
    }
}

/// @brief Inputs を作って Self::Run を呼ぶ (Inputs が無いパスは Self::Run(resources, out))。
template<class Self, class Ctx>
void ExecutePass(Self& self, PassResources& resources, const Ctx& ctx, RenderPassOutputs& out)
{
    if constexpr (HasInputs<Self>) {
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

/// @brief Plan の各部品の中身をバイト列へ写す。部品の型は Plan のメンバーの順に並ぶ。
/// @return 必要なバイト数 (Plan が無いパスは 0)。
template<class Self, class Ctx>
size_t WritePassPlanSnapshot(const Ctx& ctx, std::span<std::byte> out)
{
    if constexpr (HasPlan<Self>) {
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

} // namespace pass_with_detail

/// @brief Plan / Inputs の 2 つの構造体から部品を自動で取り出して、Setup・IsEnabled・Run を呼ぶパスの基底クラス。
/// @tparam Self 派生するパス自身 (CRTP: 基底クラスの関数から、派生クラスの関数を virtual なしで呼ぶための書き方)。
/// @note Setup・IsEnabled・Execute は final。パスは Plan / Inputs と、Setup・IsEnabled・Run だけを書く。
/// @note Engine の scene::RenderPassWith も同じ pass_with_detail の関数を呼ぶ。Engine の入力が足す部品 (SceneViewState) は入力の基底型として取り出される。
/// @see https://en.cppreference.com/w/cpp/language/crtp Curiously Recurring Template Pattern
/// @note 毎フレームの費用は、Plan / Inputs のメンバー数だけの参照の代入。検索も確保もしない (持ち主は型ごとの番号で引く)。
template<class Self>
class RenderPassWith : public IRenderPass {
public:
    /// @brief Plan を作って Self::Setup を呼ぶ (Plan が無いパスは Self::Setup(builder))。
    void Setup(PassBuilder& builder, const RenderViewInputs& ctx) const final
    {
        pass_with_detail::SetupPass(static_cast<const Self&>(*this), builder, ctx);
    }

    /// @brief IsEnabled を書いていれば呼び、書いていなければ true を返す。
    bool IsEnabled(const RenderViewInputs& ctx) const final
    {
        return pass_with_detail::IsPassEnabled(static_cast<const Self&>(*this), ctx);
    }

    /// @brief Inputs を作って Self::Run を呼ぶ (Inputs が無いパスは Self::Run(resources, out))。
    void Execute(PassResources& resources, const RenderViewInputs& ctx, RenderPassOutputs& out) final
    {
        pass_with_detail::ExecutePass(static_cast<Self&>(*this), resources, ctx, out);
    }

    /// @brief Plan を持つパスだけ true。Plan の中身が前回と同じなら、IsEnabled と Setup を省いてよい。
    bool HasPlanSnapshot() const final { return pass_with_detail::HasPlan<Self>; }

    /// @brief Plan の各部品の中身をバイト列へ写す。部品の型は Plan のメンバーの順に並ぶ。
    /// @param[in] ctx このビューの入力。
    /// @param[out] out 書き込み先。
    /// @return 必要なバイト数 (Plan が無いパスは 0)。
    size_t WritePlanSnapshot(const RenderViewInputs& ctx, std::span<std::byte> out) const final
    {
        return pass_with_detail::WritePassPlanSnapshot<Self>(ctx, out);
    }
};

}

/// @brief パスのクラス定義の直後 (ヘッダー) に書く。別の翻訳単位が `RenderPassWith<PassClass>` の本体を作らず、本体の .cpp のものを使う。
/// @param[in] PassClass `RenderPassWith<PassClass>` を継承したパスのクラス名。
/// @param[in] ApiMacro 他のモジュールへ公開するときの、宣言用の指定 (例: FBZZ_GRAPHICS_TEMPLATE_API)。
/// @note パスを作る側 (`AddPass<PassClass>()`) が部品の型のヘッダーを読まずに済む。部品の型が .cpp の中だけにある場合もこれで書ける。
/// @see https://en.cppreference.com/w/cpp/language/class_template#Explicit_instantiation Explicit instantiation (extern template)
#define FBZZ_DECLARE_PASS_WITH(PassClass, ApiMacro) extern template class ApiMacro ::fbzz::renderer::RenderPassWith<PassClass>

/// @brief パスの本体の .cpp に、部品の型の include がそろった後で書く。`RenderPassWith<PassClass>` の Setup・IsEnabled・Execute をここで作る。
/// @param[in] PassClass `RenderPassWith<PassClass>` を継承したパスのクラス名。
/// @param[in] ApiMacro 他のモジュールへ公開するときの、本体用の指定 (例: FBZZ_GRAPHICS_API)。
#define FBZZ_DEFINE_PASS_WITH(PassClass, ApiMacro) template class ApiMacro ::fbzz::renderer::RenderPassWith<PassClass>

