/// @file    RenderCommand.hpp
/// @brief   描画スレッドで 1 回実行する命令の入れ物と、大きな命令の置き場。命令ごとのヒープ確保をしない。
/// @author  Hasegawa Jin
/// @date    2026-12-07
///
/// @note std::function は呼び出し対象が小さな内部領域に収まらないとき、命令ごとにヒープを確保する。DrawCall・ComputeCall を複製して持つ命令は必ず超える。
/// @note 小さな命令は入れ物の中へ、大きな命令は CommandBlockPool の固定長ブロックへ置く。ブロックは使い終わると戻して次の命令が再利用する。
#pragma once
#include <array>
#include <cassert>
#include <cstddef>
#include <memory>
#include <mutex>
#include <new>
#include <type_traits>
#include <utility>
#include <vector>

namespace fbzz::renderer {

/// @brief 大きな命令を置く固定長ブロックの置き場。大きさの区分ごとに、返されたブロックを溜めて再利用する。
/// @note スレッド親和性: Acquire は生産側スレッド (命令を積むスレッド)、Release は描画スレッド (命令を破棄するスレッド) から呼ばれる。
/// @note       2 つのスレッドが同じ区分の空きの一覧を同時に触るので、m_mutex が一覧全体を守る。
/// @note       錠は一覧の出し入れの間だけ取る。ブロックの中身 (命令) は、積んだ側から描画スレッドへパケットで渡された後は描画スレッドだけが触る。
/// @note 寿命: 置き場は、命令を持つパケットがすべて破棄された後に壊す (CommandStoragePool が RenderThread より先に宣言されている)。
class CommandBlockPool final {
public:
    /// @brief 命令が使える大きさのブロックを借りる。空きがなければ確保する。
    /// @param[in] bytes 置く命令の大きさ。
    /// @return 16 バイトに整列したブロック。区分の上限を超える大きさは、戻すときに溜めずに解放する。
    [[nodiscard]] std::unique_ptr<std::byte[]> Acquire(size_t bytes)
    {
        const size_t sizeClass = ClassOf(bytes);
        if (sizeClass < CLASS_COUNT) {
            // 空きの一覧は描画スレッドも触るので、錠を取って 1 つ取り出す。
            std::lock_guard lock(m_mutex);
            auto& free = m_free[sizeClass];
            if (!free.empty()) {
                auto block = std::move(free.back());
                free.pop_back();
                return block;
            }
        }
        return std::make_unique<std::byte[]>(sizeClass < CLASS_COUNT ? (sizeClass + 1) * GRANULE : bytes);
    }

    /// @brief 使い終わったブロックを戻す。区分の上限を超えるものと、空きが十分あるときは解放する。
    /// @param[in] block 借りたブロック。
    /// @param[in] bytes 借りるときに渡した大きさ。
    void Release(std::unique_ptr<std::byte[]> block, size_t bytes)
    {
        const size_t sizeClass = ClassOf(bytes);
        if (sizeClass >= CLASS_COUNT) {
            return;
        }
        // 空きの一覧への追加は、生産側の Acquire と同じ錠で守る。
        std::lock_guard lock(m_mutex);
        if (m_free[sizeClass].size() < MAX_FREE_PER_CLASS) {
            m_free[sizeClass].push_back(std::move(block));
        }
    }

private:
    static constexpr size_t GRANULE = 256; ///< 区分の刻み幅 [バイト]。
    static constexpr size_t CLASS_COUNT = 16; ///< 区分の数。最大 4096 バイトまで溜める。
    static constexpr size_t MAX_FREE_PER_CLASS = 8192; ///< 区分ごとに溜める空きブロックの上限。

    /// @brief 命令の大きさの区分を返す。上限を超えれば CLASS_COUNT。
    static size_t ClassOf(size_t bytes) { return bytes == 0 ? 0 : (bytes - 1) / GRANULE; }

    std::mutex m_mutex; ///< m_free を守る。生産側スレッドと描画スレッドの両方が触る。
    std::array<std::vector<std::unique_ptr<std::byte[]>>, CLASS_COUNT> m_free; ///< 区分ごとの空きブロック。
};

/// @brief 描画スレッドで 1 回実行する命令。移動だけできる。呼び出し対象が小さければ内部へ、大きければ CommandBlockPool のブロックへ置く。
/// @note 実行 (operator()) と破棄は描画スレッドで行う。ブロックの返却先 (CommandBlockPool) は命令より長く生きること。
class RenderCommand final {
public:
    static constexpr size_t INLINE_BYTES = 64; ///< 内部へ置ける呼び出し対象の最大の大きさ。std::function<void()> が入る大きさ。
    static constexpr size_t PAYLOAD_ALIGNMENT = __STDCPP_DEFAULT_NEW_ALIGNMENT__; ///< 呼び出し対象の整列の上限。ブロックは new[] が返す整列に等しい。

    RenderCommand() noexcept = default;

    /// @brief 呼び出し対象を受け取って置く。
    /// @param[in] blocks 大きな呼び出し対象のブロックを借りる置き場。
    /// @param[in] callable 引数なしで呼べる処理。
    template<typename Callable>
        requires (!std::is_same_v<std::remove_cvref_t<Callable>, RenderCommand>)
    RenderCommand(CommandBlockPool& blocks, Callable&& callable)
    {
        using Target = std::decay_t<Callable>;
        static_assert(alignof(Target) <= PAYLOAD_ALIGNMENT, "命令の整列が置き場の整列を超えている");
        m_ops = OpsFor<Target>();
        if constexpr (FitsInline<Target>) {
            // 小さな命令は入れ物の中へ直接作る。確保は起きない。
            std::construct_at(reinterpret_cast<Target*>(m_inline), std::forward<Callable>(callable));
        } else {
            // 大きな命令 (DrawCall の複製など) は、置き場から借りたブロックへ作る。
            m_blocks = &blocks;
            m_blockBytes = sizeof(Target);
            m_block = blocks.Acquire(m_blockBytes);
            std::construct_at(reinterpret_cast<Target*>(m_block.get()), std::forward<Callable>(callable));
        }
    }

    RenderCommand(const RenderCommand&) = delete;
    RenderCommand& operator=(const RenderCommand&) = delete;

    RenderCommand(RenderCommand&& other) noexcept { MoveFrom(other); }

    RenderCommand& operator=(RenderCommand&& other) noexcept
    {
        if (this != &other) {
            Reset();
            MoveFrom(other);
        }
        return *this;
    }

    ~RenderCommand() { Reset(); }

    /// @brief 命令を実行する。空の命令は呼べない。
    void operator()()
    {
        assert(m_ops);
        m_ops->invoke(Payload());
    }

    /// @brief 実行できる命令を持っているか。
    explicit operator bool() const noexcept { return m_ops != nullptr; }

private:
    /// @brief 型ごとの操作表。呼び出し・内部領域の間の移動・破棄の 3 つ。
    struct Operations {
        void (*invoke)(void* payload); ///< 呼び出し対象を呼ぶ。
        void (*relocate)(void* from, void* to) noexcept; ///< 内部領域の呼び出し対象を別の内部領域へ移して元を破棄する。ブロックの命令は使わない。
        void (*destroy)(void* payload) noexcept; ///< 呼び出し対象を破棄する。
    };

    /// @brief 内部領域へ置けるか。移動で例外を投げない小さな型だけ。
    template<typename Target>
    static constexpr bool FitsInline = sizeof(Target) <= INLINE_BYTES && std::is_nothrow_move_constructible_v<Target>;

    template<typename Target>
    static const Operations* OpsFor() noexcept
    {
        static constexpr Operations operations{
            [](void* payload) { (*static_cast<Target*>(payload))(); },
            [](void* from, void* to) noexcept {
                std::construct_at(static_cast<Target*>(to), std::move(*static_cast<Target*>(from)));
                std::destroy_at(static_cast<Target*>(from));
            },
            [](void* payload) noexcept { std::destroy_at(static_cast<Target*>(payload)); }};
        return &operations;
    }

    /// @brief 呼び出し対象の置き場所。ブロックがあればブロック、なければ内部領域。
    void* Payload() noexcept { return m_block ? static_cast<void*>(m_block.get()) : static_cast<void*>(m_inline); }

    /// @brief 他の命令の中身を奪う。呼び出し先は空であること。
    void MoveFrom(RenderCommand& other) noexcept
    {
        m_ops = std::exchange(other.m_ops, nullptr);
        if (!m_ops) {
            return;
        }
        if (other.m_block) {
            // ブロックの命令はブロックの持ち主を移すだけで、呼び出し対象には触れない。
            m_block = std::move(other.m_block);
            m_blocks = std::exchange(other.m_blocks, nullptr);
            m_blockBytes = std::exchange(other.m_blockBytes, 0);
        } else {
            m_ops->relocate(other.m_inline, m_inline);
        }
    }

    /// @brief 呼び出し対象を破棄し、ブロックがあれば置き場へ返す。
    void Reset() noexcept
    {
        if (!m_ops) {
            return;
        }
        m_ops->destroy(Payload());
        if (m_block) {
            m_blocks->Release(std::move(m_block), m_blockBytes);
        }
        m_ops = nullptr;
        m_blocks = nullptr;
        m_blockBytes = 0;
    }

    const Operations* m_ops = nullptr; ///< 呼び出し対象の型の操作表。空の命令は nullptr。
    CommandBlockPool* m_blocks = nullptr; ///< ブロックの返却先。内部領域の命令では nullptr。
    size_t m_blockBytes = 0; ///< ブロックへ置いた呼び出し対象の大きさ。返却の区分に使う。
    std::unique_ptr<std::byte[]> m_block; ///< 大きな呼び出し対象を置いたブロック。内部領域の命令では空。
    alignas(PAYLOAD_ALIGNMENT) std::byte m_inline[INLINE_BYTES]; ///< 小さな呼び出し対象を置く内部領域。
};

} // namespace fbzz::renderer
