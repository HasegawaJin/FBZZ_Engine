/// @file    PartReader.hpp
/// @brief   ビューの入力全体から部品だけを読ませる窓口 (PartReader) と、部品を読む窓口の約束 (PartWindow)。
/// @author  Hasegawa Jin
/// @date    2026-12-12
///
/// @note Features の関数は入力全体 (RenderViewInputs) を受け取らず、読む部品だけを引数に取る (Docs/design/graphics-library.md のパスの書き方)。
/// @note 入力全体を持つ側 (Engine の入口・テスト) は、部品を 1 つなら ReadPart<T>(ctx)、部品の束 (GeometryDrawParts など) ならこの窓口を渡す。
/// @note 撮影の入れ子のビュー (CaptureView) も同じ Core・Part を持つので、束を作る側はどちらの窓口からも同じ書き方で作れる。
#pragma once
#include <Graphics/Frame/Passes/PassPartSource.hpp>
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
#include <Graphics/Frame/Passes/ViewCore.hpp>

#include <concepts>

namespace fbzz::renderer {

/// @brief 部品を読む窓口の約束。共通部分を返す Core() と、部品 T を返す Part<T>() を持つこと。
/// @tparam Window 窓口の型。PartReader (主ビューの入力) と CaptureView (撮影の入力) が満たす。
/// @note 部品の束 (GeometryDrawParts) はこの約束を満たす窓口から作る。束の側は入力全体の型を知らずに済む。
template<class Window>
concept PartWindow = requires(const Window& window) {
    { window.Core() } -> std::same_as<ViewCore>;
    { window.template Part<RenderPassInputs>() } -> std::same_as<const RenderPassInputs&>;
};

/// @brief 主ビューの入力全体から、部品だけを読ませる窓口。値は持たず、入力を指すだけ。
/// @note 取り出しは ReadPart と同じ ResolvePart を通る (経路は 1 つ)。入力全体と設定の全体は外へ出さない。
/// @note 入力全体を持つ側が、関数を呼ぶ式の中で作って渡す: `ExecuteFiberPass(GeometryDrawParts{PartReader{ctx}}, out)`。
/// @see Docs/design/graphics-library.md
class PartReader {
public:
    /// @param[in] ctx このビューの入力。この窓口と、窓口から読んだ部品より長く生きること。
    explicit PartReader(const RenderViewInputs& ctx) : m_ctx(ctx) {}

    /// @return このビューの共通部分 (記録・資源・カメラ・配置・シーン入力)。
    [[nodiscard]] ViewCore Core() const { return ViewCore{m_ctx}; }

    /// @brief 入力の部品 T を読む。
    /// @tparam T 部品の型。Plan / Inputs に書ける型と同じ (入力全体・RenderPassBinding は static_assert で止まる)。
    /// @return 部品への参照。入力が生きている間だけ有効 (窓口が先に消えてもよい)。
    template<class T>
    [[nodiscard]] const T& Part() const
    {
        return ReadPart<T>(m_ctx);
    }

private:
    const RenderViewInputs& m_ctx; ///< 読み取り元の入力。非所有。
};

} // namespace fbzz::renderer
