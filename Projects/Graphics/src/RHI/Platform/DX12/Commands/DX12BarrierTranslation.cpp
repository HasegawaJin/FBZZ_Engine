/// @file    DX12BarrierTranslation.cpp
/// @brief   API に依らないバリアの形を、D3D12 の従来の状態と Enhanced Barriers の値へ変換する。
/// @author  Hasegawa Jin
/// @date    2026-12-12
#include "DX12BarrierTranslation.hpp"

namespace fbzz::renderer {
namespace {

/// 読み取りだけを表す状態の集まり。これらの組み合わせは、含む読み取りの使い方を遷移なしで満たす。
constexpr D3D12_RESOURCE_STATES READ_ONLY_STATES = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE
    | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_DEPTH_READ | D3D12_RESOURCE_STATE_COPY_SOURCE;

/// 全サブリソース (全ミップ・全配列・全プレーン) を指す範囲。IndexOrFirstMipLevel を 0xffffffff にすると «全部» の意味になる。
constexpr D3D12_BARRIER_SUBRESOURCE_RANGE ALL_SUBRESOURCES{0xffffffffu, 0, 0, 0, 0, 0};

} // namespace

D3D12_RESOURCE_STATES LegacyStateOf(GraphResourceUse use, GraphResourcePlane plane, GraphQueue queue)
{
    // 計画の使い方を、従来のバリアが使う資源の状態へ読み替える。
    switch (use) {
    case GraphResourceUse::RENDER_TARGET:
        return plane == GraphResourcePlane::DEPTH ? D3D12_RESOURCE_STATE_DEPTH_WRITE : D3D12_RESOURCE_STATE_RENDER_TARGET;
    case GraphResourceUse::SHADER_READ:
        // コンピュートキューだけが触る面は、ピクセル以外の読み取りにする。コンピュートキューはピクセルの読み取りを含む状態から切り替えられないため。
        if (queue == GraphQueue::ASYNC_COMPUTE) {
            return D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        }
        // 計画はどのシェーダー段階が読むかを知らないので、ピクセルとそれ以外の両方の読み取りにする (描画もコンピュートも遷移なしで読める)。
        return D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    case GraphResourceUse::UNORDERED_ACCESS:
        return D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    case GraphResourceUse::UNDEFINED:
    case GraphResourceUse::EXTERNAL:
        break;
    }
    return D3D12_RESOURCE_STATE_COMMON;
}

std::optional<GraphResourceUse> UseOfLegacyState(D3D12_RESOURCE_STATES state)
{
    // 束縛が求める状態を、計画の使い方へ読み替える。描画先と深度の書き込みは描画先、読み取りはシェーダーの読み取り。
    if (state == D3D12_RESOURCE_STATE_RENDER_TARGET || state == D3D12_RESOURCE_STATE_DEPTH_WRITE) {
        return GraphResourceUse::RENDER_TARGET;
    }
    if (state == D3D12_RESOURCE_STATE_UNORDERED_ACCESS) {
        return GraphResourceUse::UNORDERED_ACCESS;
    }
    const D3D12_RESOURCE_STATES shaderReads = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    if (state != D3D12_RESOURCE_STATE_COMMON && (state & ~shaderReads) == 0) {
        return GraphResourceUse::SHADER_READ;
    }
    return std::nullopt;
}

bool SatisfiesState(D3D12_RESOURCE_STATES current, D3D12_RESOURCE_STATES required)
{
    // 同じ状態ならそのまま使える。
    if (current == required) {
        return true;
    }
    // 読み取りの状態どうしは組み合わせられる。今の状態が求められた読み取りをすべて含んでいれば、遷移しなくてよい。
    const bool readOnly = (current & ~READ_ONLY_STATES) == 0 && (required & ~READ_ONLY_STATES) == 0;
    return readOnly && required != D3D12_RESOURCE_STATE_COMMON && (current & required) == required;
}

D3D12_BARRIER_SYNC ToBarrierSync(GraphSync sync)
{
    switch (sync) {
    case GraphSync::RENDER_TARGET:
        return D3D12_BARRIER_SYNC_RENDER_TARGET;
    case GraphSync::DEPTH_STENCIL:
        return D3D12_BARRIER_SYNC_DEPTH_STENCIL;
    case GraphSync::ALL_SHADING:
        return D3D12_BARRIER_SYNC_ALL_SHADING;
    case GraphSync::ALL:
        break;
    }
    return D3D12_BARRIER_SYNC_ALL;
}

D3D12_BARRIER_ACCESS ToBarrierAccess(GraphAccess access)
{
    switch (access) {
    case GraphAccess::NO_ACCESS:
        return D3D12_BARRIER_ACCESS_NO_ACCESS;
    case GraphAccess::RENDER_TARGET:
        return D3D12_BARRIER_ACCESS_RENDER_TARGET;
    case GraphAccess::DEPTH_STENCIL_WRITE:
        return D3D12_BARRIER_ACCESS_DEPTH_STENCIL_WRITE;
    case GraphAccess::SHADER_RESOURCE:
        return D3D12_BARRIER_ACCESS_SHADER_RESOURCE;
    case GraphAccess::UNORDERED_ACCESS:
        return D3D12_BARRIER_ACCESS_UNORDERED_ACCESS;
    case GraphAccess::COMMON:
        break;
    }
    // ACCESS_COMMON (0) は «レイアウトが許すどのアクセスでもよい»。グラフの外へ返すときの後のアクセスに使う。
    return D3D12_BARRIER_ACCESS_COMMON;
}

D3D12_BARRIER_LAYOUT ToBarrierLayout(GraphLayout layout)
{
    switch (layout) {
    case GraphLayout::UNDEFINED:
        return D3D12_BARRIER_LAYOUT_UNDEFINED;
    case GraphLayout::RENDER_TARGET:
        return D3D12_BARRIER_LAYOUT_RENDER_TARGET;
    case GraphLayout::DEPTH_STENCIL_WRITE:
        return D3D12_BARRIER_LAYOUT_DEPTH_STENCIL_WRITE;
    case GraphLayout::SHADER_RESOURCE:
        return D3D12_BARRIER_LAYOUT_SHADER_RESOURCE;
    case GraphLayout::UNORDERED_ACCESS:
        return D3D12_BARRIER_LAYOUT_UNORDERED_ACCESS;
    case GraphLayout::COMMON:
        break;
    }
    return D3D12_BARRIER_LAYOUT_COMMON;
}

D3D12_TEXTURE_BARRIER MakeTextureBarrier(ID3D12Resource* resource, const GraphBarrierScope& before,
    const GraphBarrierScope& after, bool discard)
{
    // 前の範囲 (待つ処理・書き戻すアクセス・今の並べ方) と後の範囲 (待たせる処理・使うアクセス・次の並べ方) を 1 本のバリアに書く。
    D3D12_TEXTURE_BARRIER barrier{};
    barrier.SyncBefore = ToBarrierSync(before.sync);
    barrier.SyncAfter = ToBarrierSync(after.sync);
    barrier.AccessBefore = ToBarrierAccess(before.access);
    barrier.AccessAfter = ToBarrierAccess(after.access);
    barrier.LayoutBefore = ToBarrierLayout(before.layout);
    barrier.LayoutAfter = ToBarrierLayout(after.layout);
    barrier.pResource = resource;
    barrier.Subresources = ALL_SUBRESOURCES;
    // 前の中身を捨てて圧縮の情報を初期化する。UNDEFINED からの遷移でだけ意味を持つ (従来の DiscardResource に当たる)。
    barrier.Flags = (discard && before.layout == GraphLayout::UNDEFINED) ? D3D12_TEXTURE_BARRIER_FLAG_DISCARD
                                                                         : D3D12_TEXTURE_BARRIER_FLAG_NONE;
    return barrier;
}

std::array<D3D12_GLOBAL_BARRIER, ALIASING_SYNC_BARRIERS> MakeAliasingSync()
{
    // 前の持ち主が何であっても、それまでの全処理の完了を待ち、書き込み (描画先・深度・UAV) を書き戻してから切り替える。
    // 書き込みのアクセスは 1 本のバリアに 1 種類しか書けない (組み合わせると記録が拒まれる) ので、種類ごとに 1 本ずつ並べる。
    // 後のアクセスも同じ種類にする (前の書き込みを書き戻してから、次の同じ種類の書き込みを始めさせる)。深度の書き込みは後を NO_ACCESS にすると記録が拒まれる。
    // 引き継ぐ資源の使い方は、続くテクスチャのバリアが UNDEFINED から決める。
    std::array<D3D12_GLOBAL_BARRIER, ALIASING_SYNC_BARRIERS> barriers{};
    const std::array<D3D12_BARRIER_ACCESS, ALIASING_SYNC_BARRIERS> writes{D3D12_BARRIER_ACCESS_RENDER_TARGET,
        D3D12_BARRIER_ACCESS_DEPTH_STENCIL_WRITE, D3D12_BARRIER_ACCESS_UNORDERED_ACCESS};
    for (size_t index = 0; index < barriers.size(); ++index) {
        barriers[index].SyncBefore = D3D12_BARRIER_SYNC_ALL;
        barriers[index].SyncAfter = D3D12_BARRIER_SYNC_ALL;
        barriers[index].AccessBefore = writes[index];
        barriers[index].AccessAfter = writes[index];
    }
    return barriers;
}

D3D12_GLOBAL_BARRIER MakeAccelerationStructureSync()
{
    // 構築 (BUILD) が加速構造へ書き終えるのを、レイの追跡 (コンピュートのレイ問い合わせ・DXR) と次の構築 (TLAS が BLAS を読む) に待たせる。
    D3D12_GLOBAL_BARRIER barrier{};
    barrier.SyncBefore = D3D12_BARRIER_SYNC_BUILD_RAYTRACING_ACCELERATION_STRUCTURE;
    barrier.SyncAfter = D3D12_BARRIER_SYNC_BUILD_RAYTRACING_ACCELERATION_STRUCTURE | D3D12_BARRIER_SYNC_COMPUTE_SHADING
        | D3D12_BARRIER_SYNC_RAYTRACING;
    barrier.AccessBefore = D3D12_BARRIER_ACCESS_RAYTRACING_ACCELERATION_STRUCTURE_WRITE;
    barrier.AccessAfter = D3D12_BARRIER_ACCESS_RAYTRACING_ACCELERATION_STRUCTURE_READ;
    return barrier;
}

} // namespace fbzz::renderer
