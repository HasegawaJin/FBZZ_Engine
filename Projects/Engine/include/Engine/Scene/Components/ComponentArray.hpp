/// @file    ComponentArray.hpp
/// @brief   EntityID から Component へ引くスパースセット。
/// @author  Hasegawa Jin
/// @date    2026-05-21
/// @note dense 要素は小さな連続 chunk に置き、追加で既存 Component のアドレスを変えない。Remove は末尾との swap で O(1)。
/// @note Entities の Span は追加で失効し得る。削除は swap される要素の参照先を変えるため EntityID から再取得する。
#pragma once
#include <Engine/Api.hpp>
#include "Engine/Reflection/References/Entity.hpp"
#include <span>
#include <cassert>
#include <memory>
#include <utility>
#include <algorithm>
#include <vector>
#include <type_traits>
#include <cstddef>

namespace fbzz::scene {

/// @brief 新しい寿命・構造識別値を発行する。
/// @note Engine 本体で一元発行する。型・Scene・DLL を越えて再利用しない非ゼロの寿命・構造識別値。
[[nodiscard]] FBZZ_ENGINE_API uint64_t AllocateComponentLifetime();

/// @brief Component の連続ブロックを型を消して所有する共有ディレクトリ。
/// @note chunk directory を全 Component 型で共有し、型ごとの STL export 増加による import library の枯渇を防ぐ。
/// @see https://learn.microsoft.com/en-us/cpp/error-messages/tool-errors/linker-tools-error-lnk1189 LNK1189 の library member 数制限。
class ComponentChunkStorage {
public:
    using Allocation = std::unique_ptr<void, void (*)(void*)>;
    /// @brief 空のディレクトリを作る。
    FBZZ_ENGINE_API ComponentChunkStorage();
    /// @brief 所有するブロックをすべて解放する。
    FBZZ_ENGINE_API ~ComponentChunkStorage();
    /// @brief コピーは禁止する。ブロックの所有が一意でなくなるため。
    ComponentChunkStorage(const ComponentChunkStorage&) = delete;
    /// @brief コピー代入は禁止する。チャンクの所有が一意でなくなるため。
    ComponentChunkStorage& operator=(const ComponentChunkStorage&) = delete;
    /// @brief 別のディレクトリの所有物を引き取る。
    /// @param[in,out] other 移動元。
    FBZZ_ENGINE_API ComponentChunkStorage(ComponentChunkStorage&& other) noexcept;
    /// @brief 別のディレクトリの所有物を引き取り、現在の内容を捨てる。
    /// @param[in,out] other 移動元。
    /// @return 自身への参照。
    FBZZ_ENGINE_API ComponentChunkStorage& operator=(ComponentChunkStorage&& other) noexcept;
    /// @brief ブロックを末尾へ追加して所有する。
    /// @param[in] memory 追加するブロックの先頭。
    /// @param[in] deleter ブロックを解放する関数。
    /// @note 成功後だけ caller の typed owner を release する。directory 拡張の失敗時は caller が所有を維持する。
    FBZZ_ENGINE_API void Add(void* memory, void (*deleter)(void*));
    /// @brief 所有するブロックをすべて解放する。
    FBZZ_ENGINE_API void Clear();
    /// @brief 所有するブロック数を返す。
    FBZZ_ENGINE_API size_t Count() const;
    /// @brief ブロックの先頭を返す。
    /// @param[in] index ブロックの添字。
    FBZZ_ENGINE_API void* Get(size_t index) const;
private:
    std::vector<Allocation> m_chunks; ///< 各ブロックを、元の要素型に合う解放関数と一緒に所有する。
};

/// @brief EntityID から Component T を引くスパースセット。要素は chunk 単位の連続領域に置く。
/// @tparam T 保持する Component 型。
template<typename T>
class ComponentArray {
public:
    static constexpr uint32_t MAX = EntityID::INVALID_INDEX; ///< EntityID の invalid sentinel による数値表現限界。固定確保量や制作上の個体数上限ではない。

    /// @note 固定長 Span と同じ対象数を保持し、chunk の境界を越えて Component の参照を返す。
    /// @brief dense 順の Component を chunk の境界を越えて走査するビュー。
    /// @tparam IS_CONST true なら const 参照で走査する。
    template<bool IS_CONST>
    class DataView {
        using Owner = std::conditional_t<IS_CONST, const ComponentArray, ComponentArray>;
        using Reference = std::conditional_t<IS_CONST, const T&, T&>;
        using Pointer = std::conditional_t<IS_CONST, const T*, T*>;
    public:
        /// @brief dense 順の添字で進む走査子。チャンクの境界で現在のチャンクを切り替える。
        struct Iterator {
            Owner* m_owner; ///< 走査する配列。非所有。
            uint32_t m_index; ///< 現在の dense 添字。
            uint32_t m_count; ///< 走査する要素数。
            Pointer m_chunk; ///< 現在のチャンクの先頭を指すポインター。範囲外では null。
            /// @brief 走査子を作る。
            /// @param[in] owner 走査する配列。
            /// @param[in] index 開始する dense 添字。
            /// @param[in] count 走査する要素数。
            Iterator(Owner* owner, uint32_t index, uint32_t count)
                : m_owner(owner), m_index(index), m_count(count),
                  m_chunk(index < count ? &owner->DenseAt(index - index % CHUNK_ELEMENTS) : nullptr) {}
            /// @brief 現在の要素の参照を返す。
            Reference operator*() const { return m_chunk[m_index % CHUNK_ELEMENTS]; }
            /// @brief 次の要素へ進む。チャンクの境目では次のチャンクへ移る。
            /// @return 自身への参照。
            Iterator& operator++() {
                ++m_index;
                if (m_index < m_count && m_index % CHUNK_ELEMENTS == 0) {
                    m_chunk = &m_owner->DenseAt(m_index);
                }
                return *this;
            }
            /// @brief 同じ配列の同じ位置か比べる。
            bool operator==(const Iterator& other) const {
                return m_owner == other.m_owner && m_index == other.m_index;
            }
        };
        /// @brief 配列の先頭から count 個を走査するビューを作る。
        /// @param[in] owner 走査する配列。
        /// @param[in] count 走査する要素数。
        DataView(Owner* owner, uint32_t count) : m_owner(owner), m_count(count) {}
        /// @brief 先頭の要素の位置を返す。
        Iterator begin() const { return {m_owner, 0, m_count}; }
        /// @brief 末尾の次の位置を返す。
        Iterator end() const { return {m_owner, m_count, m_count}; }
        /// @brief 走査する要素数を返す。
        size_t size() const { return m_count; }
        /// @brief 要素が 1 つも無いか返す。
        bool empty() const { return m_count == 0; }
        /// @brief 添字で要素を取り出す。
        /// @param[in] index dense 添字。要素数未満であること。
        /// @return 要素の参照。
        Reference operator[](size_t index) const
        {
            assert(index < m_count);
            return m_owner->DenseAt(index);
        }

    private:
        Owner* m_owner; ///< 走査する配列。非所有。
        uint32_t m_count; ///< 走査する要素数。
    };

    /// @brief 空の配列を作る。
    ComponentArray() = default;
    /// @brief コピーは禁止する。個体の寿命識別が重複するため。
    ComponentArray(const ComponentArray&) = delete;
    /// @brief コピー代入は禁止する。要素の所有が一意でなくなるため。
    ComponentArray& operator=(const ComponentArray&) = delete;
    /// @brief 別の配列の内容を引き取る。
    /// @param[in,out] other 移動元。移動後は空になる。
    ComponentArray(ComponentArray&& other) noexcept { MoveFrom(std::move(other)); }
    /// @brief 別の配列の内容を引き取る。
    /// @param[in,out] other 移動元。移動後は空になる。
    /// @return 自身への参照。
    ComponentArray& operator=(ComponentArray&& other) noexcept {
        if (this != &other) {
            MoveFrom(std::move(other));
        }
        return *this;
    }

    /// @brief 個体へ Component を追加する。
    /// @param[in] id 追加先の個体。まだ Component を持たないこと。
    /// @param[in] component 追加する値。
    void Add(EntityID id, T component) {
        assert(id.IsValid() && id.index < MAX);
        assert(m_count < MAX);
        EnsureStorage(id.index);
        assert(!Has(id));

        uint32_t di = m_count;
        DenseAt(di) = std::move(component);
        m_denseToEntity.push_back(id);
        m_lifetimes.push_back(AllocateComponentLifetime());
        m_sparseToIndex[id.index] = di;
        ++m_count;
        m_structureRevision = m_lifetimes.back();
    }

    /// @brief 個体の Component を除去する。末尾要素との swap で詰める。
    /// @param[in] id 除去する個体。Component を持っていること。
    void Remove(EntityID id) {
        assert(Has(id));
        uint32_t di   = m_sparseToIndex[id.index];
        uint32_t last = m_count - 1;

        // 末尾要素を削除位置に swap して穴を埋める。O(1) だが順序は保たない。
        if (di != last) {
            DenseAt(di) = std::move(DenseAt(last));
            m_denseToEntity[di] = m_denseToEntity[last];
            m_lifetimes[di] = m_lifetimes[last];
            m_sparseToIndex[m_denseToEntity[last].index] = di;
        }

        // 論理削除だけでは末尾が所有する Script や音声の寿命が次の Add まで残る。
        DenseAt(last) = {};
        m_denseToEntity.pop_back();
        m_lifetimes.pop_back();
        m_sparseToIndex[id.index] = EMPTY;
        --m_count;
        m_structureRevision = AllocateComponentLifetime();
    }

    /// @brief 個体が Component を持つか返す。世代まで含めて照合する。
    /// @param[in] id 確認する個体。
    bool Has(EntityID id) const {
        if (!id.IsValid() || id.index >= m_sparseToIndex.size()) {
            return false;
        }
        uint32_t di = m_sparseToIndex[id.index];
        if (di == EMPTY || di >= m_count) {
            return false;
        }
        // generation を含む EntityID 全体で比較し、同じ index に再割り当てされた別 Entity を弾く。
        return m_denseToEntity[di] == id;
    }

    /// @brief 個体の Component の寿命識別値を返す。
    /// @param[in] id 対象の個体。
    /// @return 未登録・削除済みなら 0。dense の拡張・swap と配列の move では個体の寿命を保持する。
    [[nodiscard]] uint64_t GetLifetime(EntityID id) const {
        return Has(id) ? m_lifetimes[m_sparseToIndex[id.index]] : 0;
    }

    /// @brief 個体の Component の dense 配列上の添字を返す。
    /// @param[in] id 対象の個体。
    /// @pre Has(id) が true であること。
    /// @note Remove の末尾 swap で添字は変わり得る。
    [[nodiscard]] uint32_t GetDenseIndex(EntityID id) const {
        assert(Has(id));
        return m_sparseToIndex[id.index];
    }

    /// @brief 個体の Component を返す。
    /// @param[in] id 対象の個体。Component を持っていること。
    T& Get(EntityID id) {
        assert(Has(id));
        return DenseAt(m_sparseToIndex[id.index]);
    }

    /// @brief 個体の Component を返す (const 版)。
    /// @param[in] id 対象の個体。Component を持っていること。
    const T& Get(EntityID id) const {
        assert(Has(id));
        return DenseAt(m_sparseToIndex[id.index]);
    }

    /// @brief dense 順の Component の走査ビューを返す。
    DataView<false> Data() { return {this, m_count}; }
    /// @brief dense 順の Component の走査ビューを返す (const 版)。
    DataView<true> Data() const { return {this, m_count}; }
    /// @brief dense 順の EntityID 列を返す。
    std::span<const EntityID> Entities() const { return {m_denseToEntity.data(), m_count}; }

    /// @note Entity と Component の span は同じ dense 順。末尾 chunk は実要素だけを含む。
    /// @pre callback 中に追加・削除・Clear・move を行わない。
    /// @brief chunk ごとに EntityID 列と Component 列を渡して走査する。
    /// @tparam Fn (span<const EntityID>, span<T>) を受ける関数。
    /// @param[in] fn chunk ごとに呼ぶ関数。
    template<typename Fn>
    void ForEachChunk(Fn&& fn) {
        for (size_t offset = 0; offset < m_count; offset += CHUNK_ELEMENTS) {
            const size_t count = std::min(CHUNK_ELEMENTS, static_cast<size_t>(m_count) - offset);
            fn(std::span<const EntityID>{m_denseToEntity.data() + offset, count},
                std::span<T>{&DenseAt(offset), count});
        }
    }

    /// @note Entity と Component の span は同じ dense 順。末尾 chunk は実要素だけを含む。
    /// @pre callback 中に追加・削除・Clear・move を行わない。
    /// @brief chunk ごとに EntityID 列と Component 列を渡して走査する (const 版)。
    /// @tparam Fn (span<const EntityID>, span<const T>) を受ける関数。
    /// @param[in] fn chunk ごとに呼ぶ関数。
    template<typename Fn>
    void ForEachChunk(Fn&& fn) const {
        for (size_t offset = 0; offset < m_count; offset += CHUNK_ELEMENTS) {
            const size_t count = std::min(CHUNK_ELEMENTS, static_cast<size_t>(m_count) - offset);
            fn(std::span<const EntityID>{m_denseToEntity.data() + offset, count},
                std::span<const T>{&DenseAt(offset), count});
        }
    }

    /// @brief 保持している Component の数を返す。
    uint32_t Count() const { return m_count; }

    /// @brief dense ID 列の構造識別値を返す。
    /// @note dense ID 列の構造識別値。値の直接編集では変わらない。0 は未変更または move 後の空配列だけに使う。
    [[nodiscard]] uint64_t GetStructureRevision() const { return m_structureRevision; }

    /// @brief すべての Component を破棄して空にする。
    void Clear() {
        const bool changed = m_count != 0;
        for (uint32_t i = 0; i < m_count; ++i) {
            DenseAt(i) = {};
        }
        m_denseToEntity.clear();
        m_lifetimes.clear();
        ResetSparse();
        m_count = 0;
        if (changed) {
            m_structureRevision = AllocateComponentLifetime();
        }
    }

private:
    /// @brief dense 添字が未割り当てであることを示す値。
    static constexpr uint32_t EMPTY = 0xFFFFFFFFu;
    static constexpr size_t CHUNK_ELEMENTS = 64; ///< 確保の粒度だけを定める。必要な chunk を追加でき、Component 件数を制限しない。

    /// @brief dense 添字の要素を返す。
    /// @param[in] index dense 配列上の添字。
    T& DenseAt(size_t index) { return static_cast<T*>(m_chunks.Get(index / CHUNK_ELEMENTS))[index % CHUNK_ELEMENTS]; }
    /// @brief dense 添字の要素を返す (const 版)。
    /// @param[in] index dense 配列上の添字。
    const T& DenseAt(size_t index) const { return static_cast<const T*>(m_chunks.Get(index / CHUNK_ELEMENTS))[index % CHUNK_ELEMENTS]; }

    /// @brief chunk を解放する関数。ChunkStorage の deleter として渡す。
    /// @param[in] memory chunk の先頭。
    /// @note 型を消した所有権を元の配列 owner に戻し、全要素の destructor と配列解放を実行する。
    static void ReleaseChunk(void* memory) { std::unique_ptr<T[]> owner(static_cast<T*>(memory)); }

    /// @brief 追加に備えて sparse 配列と chunk を確保する。
    /// @param[in] entityIndex 追加する個体の index。
    /// @note dense は実要素数、sparse は到達した Entity index に応じて確保し、未使用型は確保しない。
    void EnsureStorage(uint32_t entityIndex) {
        const size_t sparseSize = static_cast<size_t>(entityIndex) + 1;
        if (m_sparseToIndex.size() < sparseSize) {
            m_sparseToIndex.resize(sparseSize, EMPTY);
        }
        if (m_count / CHUNK_ELEMENTS >= m_chunks.Count()) {
            auto chunk = std::make_unique<T[]>(CHUNK_ELEMENTS);
            m_chunks.Add(chunk.get(), &ReleaseChunk);
            chunk.release();
        }
    }

    /// @brief sparse 配列をすべて空へ戻す。
    void ResetSparse() {
        std::fill(m_sparseToIndex.begin(), m_sparseToIndex.end(), EMPTY);
    }

    /// @brief 確保済みバッファごと引き取る。要素単位のコピーが不要になり move も安くなる。
    /// @param[in,out] other 移動元。移動後は空になる。
    void MoveFrom(ComponentArray&& other) {
        m_chunks = std::move(other.m_chunks);
        m_denseToEntity = std::move(other.m_denseToEntity);
        m_lifetimes = std::move(other.m_lifetimes);
        m_sparseToIndex = std::move(other.m_sparseToIndex);
        m_count         = other.m_count;
        m_structureRevision = other.m_structureRevision;
        other.m_count   = 0;
        other.m_structureRevision = 0;
        other.m_chunks.Clear();
        other.m_denseToEntity.clear();
        other.m_lifetimes.clear();
        other.m_sparseToIndex.clear();
    }

    ComponentChunkStorage m_chunks; ///< 一定個数ずつまとめて確保し、コンポーネントが増えても既存のブロックを動かさずに済む。
    std::vector<EntityID> m_denseToEntity; ///< 格納位置から持ち主を引く表。削除の穴を末尾の要素で埋めるとき、その持ち主の逆引きも更新する。
    std::vector<uint64_t> m_lifetimes; ///< 追加のたびに新しい識別値を持たせ、同じ個体に付け直したコンポーネントを古い参照と区別する。
    std::vector<uint32_t> m_sparseToIndex; ///< 個体の番号から現在の格納位置を引く表。コンポーネントを持たない個体には EMPTY を置く。
    uint32_t m_count = 0; ///< 確保したブロックのうち、先頭から何要素までが使用中かを表す。
    uint64_t m_structureRevision = 0; ///< 並びに依存するキャッシュが、前回の参照以降に追加・削除があったか判定するための値。
};

} // namespace fbzz::scene
