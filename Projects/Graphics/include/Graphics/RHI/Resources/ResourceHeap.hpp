/// @file    ResourceHeap.hpp
/// @brief   GPU メモリのヒープ (資源を置く大きな領域) の記述と、配置リソース (placed resource) の大きさの問い合わせ結果。
/// @author  Hasegawa Jin
/// @date    2026-12-11
/// @note レンダーグラフが一時資源を寿命で詰めるときに使う。ヒープ 1 つに複数の資源を置き、寿命の重ならない資源どうしが同じ場所を使い回す。
/// @note 実体を持たないバックエンド (テスト用の偽の描画器など) は NullResourceHeap で動く。その場合、配置リソースは通常の確保に倒れる。
/// @see https://learn.microsoft.com/en-us/windows/win32/api/d3d12/ne-d3d12-d3d12_resource_heap_tier D3D12_RESOURCE_HEAP_TIER (Tier 1 は資源の種類ごとにヒープを分ける)
/// @see https://learn.microsoft.com/en-us/windows/win32/direct3d12/memory-aliasing-and-data-inheritance Memory Aliasing and Data Inheritance
#pragma once

#include <cstdint>

namespace fbzz::renderer {

/// @brief ヒープに置ける資源の種類。D3D12 の Resource Heap Tier 1 は種類ごとにヒープを分ける。Tier 2 は ALL で 1 つにまとめられる。
enum class ResourceHeapKind : uint8_t {
    ALL, ///< どの資源も置ける (Tier 2)。
    RT_DS_TEXTURES, ///< 描画先・深度のテクスチャだけ (Tier 1)。
    NON_RT_DS_TEXTURES, ///< 描画先・深度でないテクスチャだけ。UAV で書くテクスチャなど (Tier 1)。
    BUFFERS, ///< バッファーだけ (Tier 1)。
};

/// @brief 作るヒープの記述。
struct ResourceHeapDesc {
    uint64_t sizeBytes = 0; ///< ヒープの大きさ [byte]。
    ResourceHeapKind kind = ResourceHeapKind::ALL; ///< 置ける資源の種類。
    const char* name = "ResourceHeap"; ///< デバッグ用の名前。
};

/// @brief 配置リソース 1 つが、ヒープ上で要る大きさと位置の単位。デバイスにしか分からない (GetResourceAllocationInfo の結果)。
struct PlacedAllocationInfo {
    uint64_t sizeBytes = 0; ///< 要る大きさ [byte]。0 は「このバックエンドは答えられない」。
    uint64_t alignment = 0; ///< 置く位置の単位 [byte]。
    ResourceHeapKind kind = ResourceHeapKind::ALL; ///< 置くヒープの種類。
};

/// @brief GPU メモリのヒープ。配置リソースの置き場。
class IResourceHeap {
public:
    virtual ~IResourceHeap() = default;
    /// @brief ヒープの大きさ [byte]。
    [[nodiscard]] virtual uint64_t GetSizeBytes() const = 0;
    /// @brief 置ける資源の種類。
    [[nodiscard]] virtual ResourceHeapKind GetKind() const = 0;
    /// @brief このヒープが実際に GPU メモリを確保しているか。false (NullResourceHeap) なら、置いた資源は通常の確保に倒れている。
    [[nodiscard]] virtual bool BacksMemory() const { return true; }
};

/// @brief 実体を持たないヒープ。ヒープを持たないバックエンドの既定。大きさと種類を覚えるだけ。
class NullResourceHeap final : public IResourceHeap {
public:
    explicit NullResourceHeap(const ResourceHeapDesc& desc) : m_desc(desc) {}
    [[nodiscard]] uint64_t GetSizeBytes() const override { return m_desc.sizeBytes; }
    [[nodiscard]] ResourceHeapKind GetKind() const override { return m_desc.kind; }
    [[nodiscard]] bool BacksMemory() const override { return false; }

private:
    ResourceHeapDesc m_desc; ///< 作るときに渡された記述。
};

} // namespace fbzz::renderer
