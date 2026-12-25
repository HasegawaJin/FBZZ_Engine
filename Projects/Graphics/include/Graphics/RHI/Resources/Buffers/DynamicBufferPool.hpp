/// @file    DynamicBufferPool.hpp
/// @brief   CPU が毎フレーム書き換える動的バッファ (頂点 / StructuredBuffer) の貸出プール。
/// @author  Hasegawa Jin
/// @date    2026-08-22
#pragma once

#include "Graphics/RHI/Resources/ResourceHandle.hpp"
#include "Graphics/RHI/Resources/ResourceManager.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>
#include <utility>

namespace fbzz::renderer {

namespace detail {

template <typename Tag> struct DynamicBufferFactory;

template <> struct DynamicBufferFactory<BufferTag> {
    static constexpr std::size_t kMinCapacity = 1024; ///< 頂点数
    static ResourceHandle<BufferTag> Create(ResourceManager& resources, std::size_t capacity,
                                            std::uint32_t stride, Where where)
    {
        return resources.Buffers().CreateVertex(nullptr, capacity * stride, stride, where);
    }
};

template <> struct DynamicBufferFactory<StructuredBufferTag> {
    /// @note 力場・スポーン・ライト配列は数本〜数百本。頂点ほど大きく刻むと使わない領域が太る。
    static constexpr std::size_t kMinCapacity = 16; ///< 要素数
    static ResourceHandle<StructuredBufferTag> Create(ResourceManager& resources, std::size_t capacity,
                                                      std::uint32_t stride, Where where)
    {
        return resources.Buffers().CreateStructured(nullptr, static_cast<std::uint32_t>(capacity), stride, where);
    }
};

struct WritableStructuredBufferFactory {
    static constexpr std::size_t kMinCapacity = 16;  ///< プールの最小容量 (要素数)。
    static ResourceHandle<StructuredBufferTag> Create(ResourceManager& resources, std::size_t capacity,
        std::uint32_t stride, Where where)
    {
        return resources.Buffers().CreateRWStructured(nullptr, static_cast<uint32_t>(capacity), stride, where);
    }
};

} // namespace detail

/// @brief 「CPU で組み直した中身を 1 フレームに何度も Submit / Dispatch する」用途のバッファ
/// @note        貸出プール。書き換えるたびに Acquire で借り直すこと (使い回し禁止)。
/// @note DX12 の Submit はコマンドリストへの記録でしかないため、1 本を使い回して同じフレーム内で
/// @note       2 回更新すると、先に記録した Draw まで後から書いた内容を読んでしまう。
/// @note GPU は CPU から最大 1 フレーム遅れて走るため、前フレームで貸したバッファを次フレームで
/// @note       貸し直すと GPU がまだ読んでいる中身を上書きする。フレームごとに貸出列を分けて回避する。
/// @note 貸出順でなく容量クラスで列を分ける。貸出順は毎フレーム変わるため、順序で仕分けると
/// @note       «一度でも大きな要求を受けた枠» が肥大したまま居座る。
template <typename Tag, typename Factory = detail::DynamicBufferFactory<Tag>>
class DynamicBufferPool {

public:
    /// @param[in] minCapacity 容量クラスの下限 (要素数)。ALLOCATION_BYTES ぶんに満たなければ、そこまで広げる。要求はこれの 2 の冪倍へ切り上げる。
    explicit DynamicBufferPool(std::size_t minCapacity = Factory::kMinCapacity)
        : m_minCapacity(minCapacity == 0 ? 1 : minCapacity) {}
    ~DynamicBufferPool() { ReleaseAll(); }
    DynamicBufferPool(const DynamicBufferPool&) = delete;
    DynamicBufferPool& operator=(const DynamicBufferPool&) = delete;
    DynamicBufferPool(DynamicBufferPool&& other) noexcept : DynamicBufferPool() { Swap(other); }
    DynamicBufferPool& operator=(DynamicBufferPool&& other) noexcept
    {
        if (this != &other) {
            ReleaseAll();
            Swap(other);
        }
        return *this;
    }

    /// @brief stride バイトの要素を count 個ぶん収められるバッファを 1 つ貸し出す。
    /// @return 確保に失敗した場合は無効ハンドル。返したバッファの持ち主はプールで、借り手は
    /// @note         Release しないこと。
    /// @note 同じフレーム内で呼ぶたびに別のバッファを返し、直前 kFramesInFlight - 1 フレームに
    /// @note       貸したバッファも返さない。
    /// @note where は既定のまま渡すこと。バッファの発生位置が «この Acquire» ではなく
    /// @note       «どのパスのプールか» として記録される。
    [[nodiscard]] ResourceHandle<Tag> Acquire(ResourceManager& resources,
                                              std::size_t count,
                                              std::uint32_t stride,
                                              Where where = Where::current())
    {
        if (count == 0 || stride == 0) {
            return {};
        }

        // 別 Manager へ移る場合は旧所有者へ返す。世代は見ない。
        // Reset をまたいだ作り直しは、持ち主が自分の ReleaseResources から ReleaseAll(resources) を呼んで済ませる。
        // 持ち主を持たないプールは Reset をまたいで使わないこと (旧世代のハンドルをそのまま貸し出す)。
        if (m_ownerId != resources.GetInstanceId()) {
            ReleaseAll();
            m_ownerId = resources.GetInstanceId();
        }
        // フレーム単位で巻き戻すのは、エディタが 1 フレームで Scene View と Game View を
        // 続けて描くため。パス単位で戻すと 2 つのビューが同じバッファを共有してしまう。
        if (m_frame != resources.Lifetime().FrameStamp()) {
            m_frame = resources.Lifetime().FrameStamp();
            m_lane  = static_cast<std::size_t>(m_frame % kFramesInFlight);
            for (Bucket& bucket : m_buckets) {
                bucket.next = 0;
            }
        }

        // 2 の冪倍へ切り上げて確保し、要素数が少し増えるたびに再確保が走るのを避ける。
        // 確保の単位より細かい段は、メモリーを減らさずに列だけを分ける。画面に映る数が変わるたびに別の列へ移り、描画の途中で作り直しが続く。
        std::size_t capacity = (std::max)(m_minCapacity, ALLOCATION_BYTES / stride);
        while (capacity < count) {
            capacity *= 2;
        }

        Bucket& bucket = BucketFor(capacity, stride);
        std::vector<ResourceHandle<Tag>>& lane = bucket.lanes[m_lane];
        if (bucket.next >= lane.size()) {
            const ResourceHandle<Tag> handle = Factory::Create(resources, capacity, stride, where);
            if (!handle.IsValid()) {
                return {};
            }
            lane.push_back(handle);
        }
        return lane[bucket.next++];
    }

    /// @brief 抱えているバッファをすべて返す。持ち主の ReleaseResources とシャットダウンで呼ぶ。
    /// @note 作成元の Manager が既に無ければ返さずに捨てる (Manager の終了が実体を畳む)。
    ///       返す先に古い世代のハンドルが残っていても、世代の違うハンドルの Release は何もしない。
    void ReleaseAll()
    {
        if (auto* resources = ResourceLifetime::FindOwner(m_ownerId)) {
            for (Bucket& bucket : m_buckets) {
                for (auto& lane : bucket.lanes) {
                    for (ResourceHandle<Tag> handle : lane) {
                        if (handle.IsValid()) {
                            resources->Release(handle);
                        }
                    }
                }
            }
        }
        m_buckets.clear();
        m_frame = UINT64_MAX;
        m_ownerId = 0;
    }

    /// @brief 持ち主の ReleaseResources から呼ぶ版。
    /// @param[in] resources 持ち主が受け取った Manager (記録済みの作成元と同じはずで、返す先には使わない)。
    /// @note 呼び手の現在の Manager ではなく、記録済みの作成元へ返す。
    void ReleaseAll(ResourceManager& resources)
    {
        static_cast<void>(resources);
        ReleaseAll();
    }

    /// @brief 一時シーンを描く前の本数を、容量・ストライド・フレームの貸出列ごとに控える。
    void MarkCapacity()
    {
        for (auto& bucket : m_buckets) {
            for (size_t i = 0; i < kFramesInFlight; ++i) {
                bucket.retained[i] = bucket.lanes[i].size();
            }
        }
    }

    /// @brief 一時シーンの描画が終わった境界で、各貸出列に追加された末尾だけを返す。
    /// @param[in,out] resources 作成元の管理器。印を付けた後に新設された列は全て返す。
    void RestoreCapacity(ResourceManager& resources)
    {
        if (m_ownerId != resources.GetInstanceId()) {
            return;
        }
        for (auto& bucket : m_buckets) {
            for (size_t i = 0; i < kFramesInFlight; ++i) {
                auto& lane = bucket.lanes[i];
                while (lane.size() > bucket.retained[i]) {
                    resources.Release(lane.back());
                    lane.pop_back();
                }
            }
            bucket.next = 0;
        }
        m_frame = UINT64_MAX;
    }

    /// @brief 抱えている本数 (診断用)。
    [[nodiscard]] std::size_t GetBufferCount() const
    {
        std::size_t count = 0;
        for (const Bucket& bucket : m_buckets) {
            for (const auto& lane : bucket.lanes) {
                count += lane.size();
            }
        }
        return count;
    }

    /// @brief 貸出列の本数。GPU が追いかけているフレーム数より 1 本多く持つ。
    /// @note 2 本でなく 3 本なのは、resources.Lifetime().FrameStamp() がレンダラーの GPU フレームと 1:1 ではない
    /// @note       ため (ウィンドウが隠れている間は BeginFrame が開かず frameCount だけ進む)。1 本余分に
    /// @note       持てば、列の周期と GPU フレームがずれても書く列は読み終わっている。
    static constexpr std::size_t kFramesInFlight = 3;

    /// @brief バッファー 1 つが実際に占めるメモリーの単位 [byte]。これより小さく作っても、占める量は変わらない。
    /// @see https://learn.microsoft.com/en-us/windows/win32/direct3d12/uploading-resources#buffer-alignment
    static constexpr std::size_t ALLOCATION_BYTES = 64 * 1024;

private:
    void Swap(DynamicBufferPool& other) noexcept
    {
        m_buckets.swap(other.m_buckets);
        std::swap(m_minCapacity, other.m_minCapacity);
        std::swap(m_frame, other.m_frame);
        std::swap(m_lane, other.m_lane);
        std::swap(m_ownerId, other.m_ownerId);
    }

    /// @brief 同じ «容量 × stride» のバッファを並べた列。next はこのフレームで何本貸したか。
    struct Bucket {
        std::size_t   capacity = 0; ///< 要素数
        std::uint32_t stride   = 0;  ///< 要素 1 個のバイト数。
        std::size_t   next     = 0;  ///< 次に使うレーンの位置。
        std::array<std::vector<ResourceHandle<Tag>>, kFramesInFlight> lanes;  ///< フレームインフライトごとのバッファの列。
        std::array<std::size_t, kFramesInFlight> retained{}; ///< 一時実行開始時に各列にあった本数。
    };

    [[nodiscard]] Bucket& BucketFor(std::size_t capacity, std::uint32_t stride)
    {
        for (Bucket& bucket : m_buckets) {
            if (bucket.capacity == capacity && bucket.stride == stride) {
                return bucket;
            }
        }
        // 容量は下限の 2 の冪倍なので種類は高々十数個。線形探索で足りる。
        m_buckets.push_back(Bucket{ capacity, stride, 0, {} });
        return m_buckets.back();
    }

    std::vector<Bucket> m_buckets;
    std::size_t         m_minCapacity  = Factory::kMinCapacity;
    std::uint64_t       m_frame        = UINT64_MAX;
    std::size_t         m_lane         = 0;
    std::uint64_t       m_ownerId      = 0; ///< バッファを借りた Manager のインスタンス ID。0 は未借用。
};

using DynamicVertexBufferPool     = DynamicBufferPool<BufferTag>;
using DynamicStructuredBufferPool = DynamicBufferPool<StructuredBufferTag>;
using DynamicRWStructuredBufferPool = DynamicBufferPool<StructuredBufferTag, detail::WritableStructuredBufferFactory>;

} // namespace fbzz::renderer
