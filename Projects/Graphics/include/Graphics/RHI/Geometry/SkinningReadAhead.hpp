/// @file    SkinningReadAhead.hpp
/// @brief   スキニング結果の読み取りを見越した、描画命令の先行提出。
/// @author  Hasegawa Jin
/// @date    2026-10-31
#pragma once
#include <Graphics/Api.hpp>
namespace fbzz::renderer {
class IRenderer;
/// @brief 描画スレッドが空いていれば、ここまでに積んだ命令を先に提出する。1 CPU フレームに 1 回だけ。
/// @param[in,out] renderer 提出先の描画デバイスの窓口。
/// @return 提出できたら true。
/// @note 後でスキニング結果の状態を読むとき、先に積んだ命令の完了を待つ時間が短くなる。
[[nodiscard]] FBZZ_GRAPHICS_API bool TryStartSkinningReadAhead(IRenderer& renderer);
} // namespace fbzz::renderer
