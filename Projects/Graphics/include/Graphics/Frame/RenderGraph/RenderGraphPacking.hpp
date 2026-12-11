/// @file    RenderGraphPacking.hpp
/// @brief   一時資源の寿命の区間から、ヒープ上の位置 (オフセット) を決める純粋な計算。GPU もデバイスも使わない。
/// @author  Hasegawa Jin
/// @date    2026-12-11
/// @note 形や大きさが違っても、使う期間が重ならない資源は同じ領域を使い回す。大きい資源から順に、寿命が重なる資源を避けた最も低い空き位置へ置く貪欲法。
/// @note 区間グラフの彩色と同じ考え方で、計測では「同時に生きている量の下限」と一致した (Scratch/ReadabilityAudit/Measure-TransientBarriers.md)。
/// @see https://learn.microsoft.com/en-us/windows/win32/direct3d12/memory-aliasing-and-data-inheritance Memory Aliasing and Data Inheritance (置いた資源の切り替えに aliasing barrier が要る)
/// @see https://learn.microsoft.com/en-us/windows/win32/api/d3d12/nf-d3d12-id3d12device-createplacedresource ID3D12Device::CreatePlacedResource (HeapOffset は資源の位置の単位の倍数)
#pragma once

#include <Graphics/Api.hpp>
#include <Graphics/Frame/RenderGraph/RenderGraphTypes.hpp>

#include <cstdint>
#include <vector>

namespace fbzz::renderer {

/// @brief D3D12 が配置リソースに要求する位置の単位 (64 KiB)。MSAA のテクスチャは 4 MiB。
inline constexpr uint64_t PLACEMENT_ALIGNMENT_DEFAULT = 64ull * 1024ull;
/// @brief MSAA のテクスチャの位置の単位 (4 MiB)。
inline constexpr uint64_t PLACEMENT_ALIGNMENT_MSAA = 4ull * 1024ull * 1024ull;

/// @brief 詰める資源 1 つの入力。
struct TransientPackItem {
    int firstPass = 0; ///< 最初に使うパスの実行順内の位置。
    int lastPass = 0; ///< 最後に使うパスの実行順内の位置。同じ位置のパスで使う資源どうしは重なる。
    uint64_t sizeBytes = 0; ///< 置くのに要る大きさ [byte]。
    uint64_t alignment = PLACEMENT_ALIGNMENT_DEFAULT; ///< 位置を揃える単位 [byte]。
    uint32_t heapClass = 0; ///< 置けるヒープの種類。違う種類とは同じヒープに置かない。
    bool exclusive = false; ///< true なら寿命によらず誰とも領域を共有しない。
};

/// @brief 詰めた結果の 1 資源ぶん。
struct TransientPackPlacement {
    uint32_t heap = 0; ///< PackResult::heaps の添字。
    uint64_t offset = 0; ///< ヒープの先頭からの位置 [byte]。alignment の倍数。
    bool sharesMemory = false; ///< 領域が寿命の重ならない別の資源と重なるか。
};

/// @brief 詰めた結果。
struct TransientPackResult {
    std::vector<TransientPackPlacement> placements; ///< 入力と同じ並びの配置。
    std::vector<RenderGraphHeapLayout> heaps; ///< ヒープの種類ごとの大きさ。heapClass の昇順。
};

/// @brief 寿命の区間からヒープ上の位置を決める。同じ入力なら必ず同じ結果になる。
/// @param[in] items 詰める資源。並びは結果の placements と同じ。
/// @return 位置と、ヒープの種類ごとの大きさ。
/// @note 大きい順 (同じ大きさなら使い始めの早い順、それも同じなら入力の順) に置き、寿命が重なる配置済みの資源を避けた最も低い位置を取る。
[[nodiscard]] FBZZ_GRAPHICS_API TransientPackResult PackTransientItems(const std::vector<TransientPackItem>& items);

/// @brief 詰めた結果が正しいか調べる。寿命が重なる 2 つの資源が、ヒープ上の同じ領域を使っていないか、位置が単位の倍数か、ヒープに収まるか。
/// @param[in] items 詰めた資源。
/// @param[in] result PackTransientItems の結果。
/// @return 矛盾が無ければ true。
/// @note デバッグビルドでは計画のたびに呼んで assert する。テストでも使う。
[[nodiscard]] FBZZ_GRAPHICS_API bool VerifyTransientPacking(const std::vector<TransientPackItem>& items,
                                                           const TransientPackResult& result);

/// @brief 資源の形から、GPU を使わずに置く大きさを見積もる。
/// @param[in] desc 資源の形。
/// @return 色と深度の各面を 64 KiB の倍数に切り上げて足した大きさ。種類は全部同じヒープ (heapClass 0) に置ける扱い。
/// @note 実デバイスは GetResourceAllocationInfo の結果を使う (テクスチャのタイル配置で、これより大きくなることがある)。この見積もりは、デバイスを持たないテストと、問い合わせが無い描画器の既定。
[[nodiscard]] FBZZ_GRAPHICS_API RenderGraphAllocationInfo EstimateAllocation(const RenderGraphResourceDesc& desc);

/// @brief 値を単位の倍数へ切り上げる。
/// @param[in] value 切り上げる値。
/// @param[in] alignment 単位。0 は 1 として扱う。
[[nodiscard]] constexpr uint64_t AlignUpBytes(uint64_t value, uint64_t alignment)
{
    const uint64_t unit = alignment == 0 ? 1 : alignment;
    return (value + unit - 1) / unit * unit;
}

} // namespace fbzz::renderer
