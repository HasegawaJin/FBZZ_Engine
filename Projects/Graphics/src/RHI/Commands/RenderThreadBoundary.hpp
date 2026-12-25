/// @file    RenderThreadBoundary.hpp
/// @brief   描画スレッドも引く表を、記録側のスレッドが書き換えるときの境界。
/// @author  Hasegawa Jin
/// @date    2026-12-24
#pragma once
#include <Core/Util/FunctionRef.hpp>

namespace fbzz::renderer {
class IRenderContext;

/// @note Graphics の内部専用。描画スレッドが無い構成と、描画スレッド自身から呼んだときは、その場で実行できるものとして扱う。
/// @see Docs/design/render-thread.md
namespace render_thread_boundary {

/// @brief 描画スレッドが止まっている間に operation を実行する。処理中のパケットがあれば、終わるまで待つ。
/// @param[in] renderer 書き換える表を引く描画器の窓口。
/// @param[in] operation 表の書き換え。呼び出しの間だけ借りる。
/// @note 積んだだけの命令は流さない。古い実体を使う命令が残りうるので、外した実体はその後ろで壊すこと。
void RunWhileIdle(IRenderContext& renderer, util::FunctionRef<void()> operation);

/// @brief RunWhileIdle が、いま待たずに済むか。
/// @param[in] renderer 書き換える表を引く描画器の窓口。
[[nodiscard]] bool IsIdle(IRenderContext& renderer);

/// @brief 描画スレッドが空いていれば、積んだ命令をここまでで渡す。忙しければ何もせずに戻る。
/// @param[in] renderer 命令を積んだ描画器の窓口。
void PublishPendingCommands(IRenderContext& renderer);

} // namespace render_thread_boundary
} // namespace fbzz::renderer
