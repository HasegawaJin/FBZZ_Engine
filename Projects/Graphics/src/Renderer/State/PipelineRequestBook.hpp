/// @file    PipelineRequestBook.hpp
/// @brief   PSO の要求・一括作成・探索・遅延作成の検出を持つ、バックエンド非依存の台帳。
/// @author  Hasegawa Jin
/// @date    2026-12-07
///
/// @note 描画スレッドだけが触る。要求 (Request) → 切れ目の一括作成 (Flush) → 描画中の探索 (Find) の順で使い、
/// @note 描画中に作る旧経路 (FindOrBuildNow) は件数をパス名別に数えて、移行が済んでいないパスを見つけられるようにする。
#pragma once
#include <memory>
#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace fbzz::renderer {

/// @tparam Key PSO を識別する値。operator== と KeyHash を持つ。
/// @tparam KeyHash Key のハッシュ関数オブジェクト。
/// @tparam Payload 作成に要る入力 (シェーダー参照など)。要求から Flush まで保持する。
/// @tparam Pipeline 作成済み PSO の保持型 (ComPtr など)。値として保持し、既定構築できること。
template<typename Key, typename KeyHash, typename Payload, typename Pipeline>
class PipelineRequestBook {
public:
    /// @brief Request の結果。
    enum class RequestResult : uint8_t {
        QUEUED,         ///< 新しく作成待ちに入れた。
        ALREADY_READY,  ///< 作成済みなので何もしない。
        ALREADY_QUEUED, ///< 同じ要求が作成待ちにある。
        KNOWN_FAILURE,  ///< 以前に作成が失敗した鍵。再試行しない。
    };

    /// @brief Flush の結果。
    struct FlushReport {
        uint32_t built = 0;  ///< 作成に成功した件数。
        uint32_t failed = 0; ///< 作成に失敗した件数。
        uint32_t skipped = 0; ///< 待っている間に作成済みになっていた件数。
    };

    /// @brief 描画中に作る旧経路の結果。
    struct BuildNowResult {
        const Pipeline* pipeline = nullptr; ///< 得られた PSO。作れなければ nullptr。
        bool built = false; ///< この呼び出しで作成を試みたか。
        bool firstLateBuildForLabel = false; ///< このラベルで最初の遅延作成か。警告を 1 回だけ出すために使う。
    };

    /// @brief PSO を作成待ちへ登録する。
    /// @param[in] key PSO の識別子。
    /// @param[in] payload 作成に使う入力。Flush まで保持する。
    /// @return 登録の結果。
    RequestResult Request(const Key& key, const Payload& payload)
    {
        if (m_ready.contains(key)) {
            return RequestResult::ALREADY_READY;
        }
        if (m_failed.contains(key)) {
            return RequestResult::KNOWN_FAILURE;
        }
        if (!m_queuedKeys.insert(key).second) {
            return RequestResult::ALREADY_QUEUED;
        }
        m_queue.emplace_back(key, payload);
        return RequestResult::QUEUED;
    }

    /// @brief 作成待ちをすべて作る。
    /// @tparam Build bool(const Key&, const Payload&, Pipeline& out)。成功なら true、失敗の記録 (ログ) は呼び出し先が行う。
    /// @param[in] build 1 件を作る関数。
    /// @return 作成・失敗・省略の件数。
    template<typename Build>
    FlushReport Flush(Build&& build)
    {
        FlushReport report;
        for (const auto& [key, payload] : m_queue) {
            if (m_ready.contains(key)) {
                ++report.skipped;
                continue;
            }
            Pipeline created{};
            if (build(key, payload, created)) {
                m_ready.emplace(key, std::move(created));
                ++report.built;
            } else {
                m_failed.insert(key);
                ++report.failed;
            }
        }
        m_queue.clear();
        m_queuedKeys.clear();
        m_totalFlushBuilt += report.built;
        return report;
    }

    /// @brief 作成済みの PSO を探す。作らない。
    /// @param[in] key PSO の識別子。
    /// @return 作成済みなら PSO への参照。未準備または失敗済みなら nullptr。
    [[nodiscard]] const Pipeline* Find(const Key& key) const
    {
        const auto found = m_ready.find(key);
        return found == m_ready.end() ? nullptr : std::addressof(found->second);
    }

    /// @brief 探して無ければその場で作る旧経路。作った場合は label 別に数える。
    /// @tparam Build Flush と同じ形の作成関数。
    /// @param[in] key PSO の識別子。
    /// @param[in] payload 作成に使う入力。
    /// @param[in] build 1 件を作る関数。
    /// @param[in] label 作成の呼び出し元を示すパス名。空文字は「パス外」として数える。
    /// @return 得られた PSO と、作成を試みたかどうか。
    template<typename Build>
    BuildNowResult FindOrBuildNow(const Key& key, const Payload& payload, Build&& build, std::string_view label)
    {
        BuildNowResult result;
        if (const Pipeline* found = Find(key)) {
            result.pipeline = found;
            return result;
        }
        if (m_failed.contains(key)) {
            return result;
        }
        result.built = true;
        ++m_lateBuildTotal;
        uint32_t& labelCount = m_lateBuildByLabel[std::string(label)];
        result.firstLateBuildForLabel = labelCount == 0;
        ++labelCount;
        Pipeline created{};
        if (!build(key, payload, created)) {
            m_failed.insert(key);
            return result;
        }
        const auto inserted = m_ready.emplace(key, std::move(created));
        result.pipeline = &inserted.first->second;
        return result;
    }

    /// @brief すべての作成済み・待ち・失敗の記録を捨てる。遅延作成の件数は残す。
    void Clear()
    {
        m_ready.clear();
        m_failed.clear();
        m_queue.clear();
        m_queuedKeys.clear();
    }

    /// @return 作成待ちの件数。
    [[nodiscard]] size_t QueuedCount() const { return m_queue.size(); }
    /// @return 作成済みの件数。
    [[nodiscard]] size_t ReadyCount() const { return m_ready.size(); }
    /// @return 作成に失敗して再試行しない鍵の件数。
    [[nodiscard]] size_t FailedCount() const { return m_failed.size(); }
    /// @return 描画中の旧経路で作った累計件数。
    [[nodiscard]] uint64_t LateBuildTotal() const { return m_lateBuildTotal; }
    /// @return Flush で作った累計件数。
    [[nodiscard]] uint64_t FlushBuiltTotal() const { return m_totalFlushBuilt; }
    /// @return 旧経路で作った件数のパス名別の内訳。
    [[nodiscard]] const std::map<std::string, uint32_t>& LateBuildByLabel() const { return m_lateBuildByLabel; }
    /// @brief 遅延作成の件数を 0 に戻す。
    void ResetLateBuildStats()
    {
        m_lateBuildTotal = 0;
        m_lateBuildByLabel.clear();
    }

private:
    std::unordered_map<Key, Pipeline, KeyHash> m_ready; ///< 作成済みの PSO。
    std::unordered_set<Key, KeyHash> m_failed; ///< 作成に失敗した鍵。同じ失敗を毎フレーム繰り返さない。
    std::vector<std::pair<Key, Payload>> m_queue; ///< 作成待ち。要求された順。
    std::unordered_set<Key, KeyHash> m_queuedKeys; ///< 作成待ちの重複判定用の鍵。
    uint64_t m_lateBuildTotal = 0; ///< 描画中の旧経路で作った累計件数。
    uint64_t m_totalFlushBuilt = 0; ///< Flush で作った累計件数。
    std::map<std::string, uint32_t> m_lateBuildByLabel; ///< 旧経路で作った件数のパス名別の内訳。
};

} // namespace fbzz::renderer
