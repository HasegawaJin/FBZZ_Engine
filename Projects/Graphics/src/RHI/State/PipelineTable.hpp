/// @file    PipelineTable.hpp
/// @brief   PSO を鍵ごとに 1 つ持つ表。作成中・完成・失敗の 3 状態を持ち、複数のスレッドから同時に引ける。
/// @author  Hasegawa Jin
/// @date    2026-12-10
///
/// @note 生産側スレッドが描画を積んだ時点で作成を予約 (Reserve) し、ワーカーが作って結果を書く (Complete)。
/// @note 描画スレッドは描画を記録するときに引く (Acquire)。作成中なら待ち、誰も作っていなければその場で作る。
/// @note PSO は値 (ComPtr なら参照を 1 つ足したコピー) で返し、表の要素のアドレスは外へ出さない。流れは Docs/design/graphics-library.md 6.1.2。
#pragma once
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <unordered_map>
#include <utility>

namespace fbzz::renderer {

/// @tparam Key PSO を識別する値。operator== と KeyHash を持つ。
/// @tparam KeyHash Key のハッシュ関数オブジェクト。
/// @tparam Pipeline 作成済みの PSO の保持型 (ComPtr など)。既定構築でき、コピーできること。
template<typename Key, typename KeyHash, typename Pipeline>
class PipelineTable {
public:
    /// @brief Acquire の結果。
    struct AcquireResult {
        Pipeline pipeline{}; ///< 完成した PSO。失敗なら既定値 (ComPtr なら空)。
        bool ready = false; ///< 完成した PSO を返したか。
        bool builtHere = false; ///< 誰も作っていなかったので、呼び出し側のスレッドでその場で作ったか。
        bool waited = false; ///< 他のスレッドの作成が終わるのを待ったか。
    };

    /// @brief 鍵を作成中として予約する。true なら呼び出し側が作成し、必ず Complete を呼ぶ。
    /// @param[in] key PSO の識別子。
    /// @return 新しく予約したら true。作成中・完成・失敗のどれかが既にあれば false。
    [[nodiscard]] bool Reserve(const Key& key)
    {
        std::lock_guard lock(m_mutex);
        const bool inserted = m_entries.try_emplace(key).second;
        if (inserted) {
            ++m_building;
        }
        return inserted;
    }

    /// @brief 予約した鍵の作成結果を書き、待っている Acquire・Clear を起こす。
    /// @param[in] key Reserve で予約した鍵。
    /// @param[in] succeeded 作成に成功したか。失敗した鍵は Clear まで作り直さない。
    /// @param[in] pipeline 作成した PSO。失敗なら既定値。
    void Complete(const Key& key, bool succeeded, Pipeline pipeline)
    {
        {
            std::lock_guard lock(m_mutex);
            const auto found = m_entries.find(key);
            if (found == m_entries.end() || found->second.state != State::BUILDING) {
                return;
            }
            found->second.pipeline = std::move(pipeline);
            found->second.state = succeeded ? State::READY : State::FAILED;
            --m_building;
        }
        m_changed.notify_all();
    }

    /// @brief 完成した PSO を引く。作成中なら終わるまで待ち、誰も作っていなければ build でその場で作る。
    /// @tparam Build bool(Pipeline& out)。成功なら true。失敗の記録 (ログ) は呼び出し先が行う。
    /// @param[in] key PSO の識別子。
    /// @param[in] build その場で作るときに呼ぶ関数。表の錠を持たずに呼ぶ。
    /// @return PSO と、その場で作ったか・待ったか。
    template<typename Build>
    [[nodiscard]] AcquireResult Acquire(const Key& key, Build&& build)
    {
        AcquireResult result;
        std::unique_lock lock(m_mutex);
        const auto [entry, inserted] = m_entries.try_emplace(key);
        if (inserted) {
            // 誰も予約していない。予約してから錠を外して作り、他のスレッドの Acquire はその間待たせる。
            ++m_building;
            lock.unlock();
            Pipeline created{};
            const bool succeeded = build(created);
            Complete(key, succeeded, std::move(created));
            lock.lock();
            result.builtHere = true;
        } else if (entry->second.state == State::BUILDING) {
            // ワーカーか別のスレッドが作成中。終わるまで待つ。要素のアドレスは再ハッシュでも動かないが、反復子は引き直す。
            result.waited = true;
            m_changed.wait(lock, [this, &key] {
                const auto found = m_entries.find(key);
                return found == m_entries.end() || found->second.state != State::BUILDING;
            });
        }
        const auto found = m_entries.find(key);
        if (found != m_entries.end() && found->second.state == State::READY) {
            result.pipeline = found->second.pipeline;
            result.ready = true;
        }
        return result;
    }

    /// @brief 作成中が無くなるまで待つ。
    void WaitIdle()
    {
        std::unique_lock lock(m_mutex);
        m_changed.wait(lock, [this] { return m_building == 0; });
    }

    /// @brief 作成中が無くなるまで待ってから、完成・失敗の記録をすべて捨てる。
    /// @note 捨てた PSO を参照する GPU コマンドが無いことは呼び出し側が保証する。
    void Clear()
    {
        std::unique_lock lock(m_mutex);
        m_changed.wait(lock, [this] { return m_building == 0; });
        m_entries.clear();
    }

    /// @return 作成中の件数。
    [[nodiscard]] size_t BuildingCount() const
    {
        std::lock_guard lock(m_mutex);
        return m_building;
    }

    /// @return 完成した件数。
    [[nodiscard]] size_t ReadyCount() const
    {
        std::lock_guard lock(m_mutex);
        size_t count = 0;
        for (const auto& [key, entry] : m_entries) {
            count += entry.state == State::READY ? 1u : 0u;
        }
        return count;
    }

private:
    /// @brief 鍵 1 つぶんの状態。
    enum class State : uint8_t {
        BUILDING, ///< 予約済みで作成中。
        READY,    ///< 完成した。
        FAILED,   ///< 作成に失敗した。Clear まで作り直さない。
    };
    /// @brief 表の要素。
    struct Entry {
        State state = State::BUILDING; ///< 作成の状態。
        Pipeline pipeline{}; ///< 完成した PSO。READY のときだけ有効。
    };

    mutable std::mutex m_mutex; ///< 表と作成中の件数を守る。
    std::condition_variable m_changed; ///< 作成が終わるたびに起こす。
    std::unordered_map<Key, Entry, KeyHash> m_entries; ///< 鍵ごとの状態と PSO。
    size_t m_building = 0; ///< BUILDING の件数。
};

} // namespace fbzz::renderer
