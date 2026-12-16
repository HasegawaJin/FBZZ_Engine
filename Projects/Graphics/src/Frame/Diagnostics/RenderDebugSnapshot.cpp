/// @file    RenderDebugSnapshot.cpp
/// @brief   最後に描いたビューの診断値の保管。
/// @author  Hasegawa Jin
/// @date    2026-05-28
#include <Graphics/Frame/Diagnostics/RenderDebugSnapshot.hpp>
#include <utility>

namespace fbzz::renderer {

namespace {

// 最後に保存された診断値。書くのも読むのもメインスレッドなので、錠は持たない。
RenderDebugSnapshot s_lastRenderDebugSnapshot;

} // namespace

const RenderDebugSnapshot& LastRenderDebugSnapshot()
{
    return s_lastRenderDebugSnapshot;
}

// 描画側が、ビューを描き終えるたびに最新の値を置く。表示側は次の UI の更新でこの値を読む。
void StoreRenderDebugSnapshot(RenderDebugSnapshot snapshot)
{
    s_lastRenderDebugSnapshot = std::move(snapshot);
}

} // namespace fbzz::renderer
