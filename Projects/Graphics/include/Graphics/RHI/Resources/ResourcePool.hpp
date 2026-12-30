/// @file    ResourcePool.hpp
/// @brief   世代番号付きリソーススロットプール。
/// @author  Hasegawa Jin
/// @date    2026-05-22
/// @note 任意のリソース型を slot / generation で管理する内部コンテナ。
/// @note 削除された slot を再利用しても古いハンドルが通らないようにする。
#pragma once
#include <Core/Memory/Diagnostics/MemoryDebug.hpp>
#include <Graphics/RHI/Resources/ResourceDebugName.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <cstdint>
#include <limits>
#include <memory>
#include <string_view>
#include <utility>
#include <vector>

namespace fbzz::renderer {

template<typename T, typename Tag>
class ResourcePool {
public:
    /// @note bytes は「この実体が占める GPU メモリ」。0 は «計上しない» を意味する
    /// @note (PipelineState のような状態オブジェクトや、サイズを取り出せないバックエンド)。
    ResourceHandle<Tag> Insert(std::unique_ptr<T> resource,
                               std::size_t bytes,
                               const char* debugName = "ResourcePool",
                               const char* file = "Unknown",
                               int line = 0)
    {
        if (!resource) {
            return ResourceHandle<Tag>::Null();
        }

        // ResourcePool は GPU リソースの唯一の所有者なので、ここで記録すれば各呼び出し元へ
        // 侵襲せず «返し忘れ» を見つけられる。追跡枠が尽きても (MAX_DEBUG_ALLOCATIONS)
        // プールの機能自体は成立するため戻り値は捨てる。T は IBuffer などの
        // インターフェース型で sizeof(T) は vptr 数バイトしかなく、
        // 実体の GPU メモリとは無関係なので bytes を別引数で受け取る。
        static_cast<void>(m_debug.Track(
            MakeAllocationInfo(resource.get(), bytes, debugName, file, line)));

        // どの資源も必ずここを通るので、GPU の調査道具で見分けるための既定の名前もここで付ける。
        // 論理名やパスを知っている側は、この後で上書きする。名前を持たない資源 (シェーダーなど) は対象外。
        if constexpr (requires { resource->SetDebugName(std::string_view{}); }) {
            resource->SetDebugName(MakeResourceDebugName(debugName, file, line));
        }

        uint32_t id = 0;
        if (!m_freeList.empty()) {
            id = m_freeList.back();
            m_freeList.pop_back();
        } else {
            id = static_cast<uint32_t>(m_slots.size());
            m_slots.push_back({});
        }

        Slot& slot = m_slots[id];
        slot.resource = std::move(resource);
        slot.occupied = true;
        return { id, slot.gen, m_owner };
    }

    /// @brief ハンドルが指す実体を返す。
    /// @param[in] handle 引くハンドル。
    /// @return 実体。世代が合わないなど生きていなければ nullptr。
    T* Get(ResourceHandle<Tag> handle)
    {
        if (!IsLive(handle)) {
            return nullptr;
        }
        return m_slots[handle.id].resource.get();
    }

    /// @brief ハンドルが指す実体を返す (const)。
    /// @param[in] handle 引くハンドル。
    /// @return 実体。世代が合わないなど生きていなければ nullptr。
    const T* Get(ResourceHandle<Tag> handle) const
    {
        if (!IsLive(handle)) {
            return nullptr;
        }
        return m_slots[handle.id].resource.get();
    }

    /// @note HLSL ホットリロード用: 既存スロットのリソースを新しいものに差し替える。
    /// @note Remove → Insert すると generation が上がり既存ハンドルが無効になる。Replace は
    /// @note       generation を維持したまま中身だけ入れ替えるため、シェーダーを参照する
    /// @note       Material / PipelineState を更新せずにホットスワップできる。
    void Replace(ResourceHandle<Tag> handle, std::unique_ptr<T> resource, std::size_t bytes = 0)
    {
        static_cast<void>(Exchange(handle, resource, bytes));
    }

    /// @brief Replace と同じく中身だけを入れ替え、前の実体を壊さずに返す。
    /// @param[in] handle 入れ替えるハンドル。世代は変わらない。
    /// @param[in,out] resource 新しい実体。入れ替えたら空になる。
    /// @param[in] bytes 新しい実体が占める GPU メモリ。
    /// @return 前の実体。ハンドルが生きていないか resource が空なら nullptr で、resource はそのまま残る。
    /// @note 前の実体を、記録済みの描画が終わった後に描画スレッドで壊したいときに使う。
    std::unique_ptr<T> Exchange(ResourceHandle<Tag> handle, std::unique_ptr<T>& resource, std::size_t bytes = 0)
    {
        if (!IsLive(handle) || !resource) {
            return nullptr;
        }
        Slot& slot = m_slots[handle.id];
        static_cast<void>(m_debug.Untrack(slot.resource.get()));
        static_cast<void>(m_debug.Track(
            MakeAllocationInfo(resource.get(), bytes, "ResourceReload", __FILE__, __LINE__)));
        return std::exchange(slot.resource, std::move(resource));
    }

    /// @brief スロットから実体を取り出して返す。スロットは Remove と同じく世代を進めて空ける。
    /// @note 別スロットで作った実体を既存ハンドルへ移す (Replace へ渡す) ときに使う。
    std::unique_ptr<T> Take(ResourceHandle<Tag> handle)
    {
        if (!IsLive(handle)) {
            return nullptr;
        }
        Slot& slot = m_slots[handle.id];
        static_cast<void>(m_debug.Untrack(slot.resource.get()));
        std::unique_ptr<T> taken = std::move(slot.resource);
        slot.occupied = false;
        slot.gen = (slot.gen == (std::numeric_limits<uint32_t>::max)()) ? 1u : slot.gen + 1u;
        m_freeList.push_back(handle.id);
        return taken;
    }

    /// @brief 実体を破棄してスロットを再利用へ回す。
    /// @param[in] handle 破棄するハンドル。生きていなければ何もしない。
    void Remove(ResourceHandle<Tag> handle)
    {
        if (!IsLive(handle)) {
            return;
        }

        Slot& slot = m_slots[handle.id];
        static_cast<void>(m_debug.Untrack(slot.resource.get()));
        slot.resource.reset();
        slot.occupied = false;
        // generation を進めて、同じ id を再利用しても古いハンドルが IsLive を通過しないようにする。
        // 0 に戻すと ResourceHandle のデフォルト値 (gen=0) と衝突するため 1 に巻き戻す。
        slot.gen = (slot.gen == (std::numeric_limits<uint32_t>::max)()) ? 1u : slot.gen + 1u;
        m_freeList.push_back(handle.id);
    }

    /// @brief 生きている資源の数をデバッグ用に返す。
    [[nodiscard]] std::size_t GetLiveDebugCount() const
    {
        return m_debug.GetLiveCount();
    }

    /// @brief 生きている資源のデバッグ情報を集める。
    /// @param[in,out] out 情報の追加先。
    void CollectLiveDebugInfo(std::vector<core::AllocationInfo>& out) const
    {
        m_debug.CollectLive(out);
    }

    /// @brief 生きている資源の合計バイト数をデバッグ用に返す。
    [[nodiscard]] std::size_t GetLiveDebugBytes() const
    {
        return m_debug.GetLiveBytes();
    }

    /// @brief 終了時にすべての実体を返却済みとして破棄する。
    void ReleaseOwnedForShutdown()
    {
        // Remove() と同じく Untrack → reset の順。ここを通ったスロットは «意図して
        // 返した» ものなので終了時のログには残らない。残っているものだけが
        // «誰も返さなかった» リソース。
        m_freeList.clear();
        for (uint32_t id = 0; id < static_cast<uint32_t>(m_slots.size()); ++id) {
            Slot& slot = m_slots[id];
            if (slot.occupied) {
                static_cast<void>(m_debug.Untrack(slot.resource.get()));
                slot.resource.reset();
                slot.occupied = false;
                slot.gen = (slot.gen == (std::numeric_limits<uint32_t>::max)()) ? 1u : slot.gen + 1u;
                if (id != 0) {
                    m_freeList.push_back(id);
                }
            }
        }
    }

    /// @brief このプールが発行するハンドルの所有元を決める。ResourceRegistry が構築時に一度だけ呼ぶ。
    /// @param[in] owner ResourceManager のインスタンス ID。ハンドルの owner と照合する。
    void SetOwner(uint64_t owner)
    {
        m_owner = owner;
    }

    /// @brief ハンドルが今このプールで生きているかを返す。所有元・添字・世代がすべて一致したときだけ真。
    [[nodiscard]] bool IsLive(ResourceHandle<Tag> handle) const
    {
        if (!handle.IsValid() || handle.owner != m_owner) {
            return false;
        }
        if (handle.id >= m_slots.size()) {
            return false;
        }
        const Slot& slot = m_slots[handle.id];
        return slot.occupied && slot.gen == handle.gen;
    }

private:
    uint64_t m_owner = 0; ///< ハンドルをこのプールの所有元と照合する識別番号。

    static core::AllocationInfo MakeAllocationInfo(const T* pointer,
                                                   std::size_t bytes,
                                                   const char* debugName,
                                                   const char* file,
                                                   int line)
    {
        core::AllocationInfo info;
        info.pointer       = const_cast<T*>(pointer);
        info.size          = bytes;
        info.alignment     = alignof(T);
        info.tag           = core::MemoryTag::RENDERER;
        info.allocatorName = debugName;
        info.file          = file;
        info.line          = line;
        return info;
    }

    struct Slot {
        std::unique_ptr<T> resource; ///< 空でなければ、このスロットが唯一所有する GPU 資源。
        uint32_t gen = 1; ///< スロットを再利用した際に以前のハンドルを拒否する世代。0 は未設定ハンドルに予約する。
        bool occupied = false; ///< スロットが現在有効なハンドルに割り当てられているかどうか。
    };

    /// @note id = 0 は «無効ハンドル» 用の番兵。中身は常に空のまま。
    /// @note Slot は unique_ptr を持つのでコピーできない (初期化子リストは要素をコピーする)。
    /// @note       そのため初期化子リストではなく個数指定で 1 つ値初期化する。
    std::vector<Slot> m_slots = std::vector<Slot>(1); ///< ハンドル ID で引く格納先。ID 0 は無効ハンドル用に予約する。
    std::vector<uint32_t> m_freeList; ///< 次の Insert で再利用できる m_slots の添字列。
    core::MemoryDebug m_debug; ///< スロットが所有する GPU 資源の容量と確保元を追跡する台帳。
};

} // namespace fbzz::renderer
