/// @file    TransientHeapPool.hpp
/// @brief   ビューをまたいで共有する一時資源のヒープ。ビューごとの必要量を集め、その最大の大きさのヒープを 1 組だけ持つ。
/// @author  Hasegawa Jin
/// @date    2026-12-11
/// @note ResourceManager ごとに 1 つ (ResourceLifetime::AcquireOwnedSystem)。ビュー (RenderViewResources) ではなくレンダラー側が持つ。
/// @note 共有してよい前提: Game View・Scene View・撮影など、同じグラフィックスキューへ順に提出されるビューだけが使う。
/// @note       RenderSystem は 1 つのスレッドから 1 ビューずつ呼ばれ、描画命令は同じキューへ呼ばれた順に並ぶ。
/// @note       ビューの中の一時資源はそのビューの最後のパスで死ぬので、次のビューは位置 0 から同じ領域を使い直せる。切り替えは aliasing barrier で守る。
/// @note       別キューや並列に実行するビューは共有できない。その資源は共有から外す (RenderGraphResourceDesc::allowAliasing = false)。
/// @see https://learn.microsoft.com/en-us/windows/win32/direct3d12/memory-aliasing-and-data-inheritance Memory Aliasing and Data Inheritance
#pragma once

#include <Graphics/Api.hpp>
#include <Graphics/RHI/Resources/GpuResourceOwner.hpp>
#include <Graphics/RHI/Resources/ResourceHeap.hpp>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <vector>

namespace fbzz::renderer {

class ResourceManager;

/// @brief ビューをまたいで共有するヒープの持ち主。
class TransientHeapPool final : public IGpuResourceOwner {
public:
    /// @brief 1 つのヒープの種類について、ビューが要るヒープの大きさ。
    struct Need {
        uint32_t heapClass = 0; ///< ヒープの種類 (RenderGraphAllocationInfo::heapClass)。
        uint64_t sizeBytes = 0; ///< 要る大きさ [byte]。
    };

    /// @brief ヒープの借り受け。epoch が変わったら、そのヒープへ置いた資源は作り直す。
    struct Lease {
        IResourceHeap* heap = nullptr; ///< 借りたヒープ。作れなかったときは nullptr (呼び出し側は通常の確保に倒す)。
        uint64_t epoch = 0;            ///< ヒープを作り直すたびに増える番号。
    };

    /// @brief 申告者の番号を発行する。ビューの一時資源が計画を作るたびに 1 つ受け取る。
    [[nodiscard]] FBZZ_GRAPHICS_API uint64_t Join();

    /// @brief 申告者が要るヒープの大きさを (置き換えて) 申告する。ヒープはここでは作らない (Acquire が作る)。
    /// @param[in] member Join の戻り値。
    /// @param[in] needs 種類ごとの大きさ。
    FBZZ_GRAPHICS_API void Request(uint64_t member, std::vector<Need> needs);

    /// @brief 申告を取り下げる。最後の申告者が去ったらヒープも返す。
    /// @param[in,out] resources ヒープの返却先。
    /// @param[in] member Join の戻り値。
    FBZZ_GRAPHICS_API void Leave(ResourceManager& resources, uint64_t member);

    /// @brief 種類のヒープを借りる。申告の最大の大きさと今のヒープが違えば、作り直す (前のヒープは GPU が使い終わるまで遅延解放される)。
    /// @param[in,out] resources ヒープの作成先。
    /// @param[in] heapClass ヒープの種類。
    /// @return 借りたヒープと epoch。
    [[nodiscard]] FBZZ_GRAPHICS_API Lease Acquire(ResourceManager& resources, uint32_t heapClass);

    /// @brief 申告者の数。
    [[nodiscard]] size_t MemberCount() const { return m_requests.size(); }
    /// @brief 今持っているヒープの大きさの合計 [byte]。
    [[nodiscard]] FBZZ_GRAPHICS_API uint64_t HeapBytes() const;

    /// @brief 作る資源は無い (ヒープは Acquire が作る)。
    FBZZ_GRAPHICS_API void CreateResources(ResourceManager& resources) override;
    /// @brief ヒープをすべて返す。申告は残る (次の Acquire が作り直す)。
    FBZZ_GRAPHICS_API void ReleaseResources(ResourceManager& resources) override;

private:
    /// @brief 種類ごとのヒープ 1 つ。
    struct Slot {
        uint32_t heapClass = 0;              ///< ヒープの種類。
        uint64_t builtBytes = 0;             ///< 作ったときに要求した大きさ [byte]。0 は未作成。
        uint64_t epoch = 0;                  ///< 作り直すたびに増える番号。
        std::unique_ptr<IResourceHeap> heap; ///< ヒープ本体。作れなかったときは nullptr。
    };

    /// @brief 種類について、申告の最大の大きさ [byte]。
    [[nodiscard]] uint64_t TargetBytes(uint32_t heapClass) const;
    void ReleaseAll(ResourceManager& resources);

    std::unordered_map<uint64_t, std::vector<Need>> m_requests; ///< 申告者の番号 → 申告した大きさ。
    std::vector<Slot> m_slots; ///< 種類ごとのヒープ。
    uint64_t m_nextMember = 1; ///< 次に発行する申告者の番号。
    uint64_t m_nextEpoch = 1; ///< 次に使う epoch。
};

} // namespace fbzz::renderer
