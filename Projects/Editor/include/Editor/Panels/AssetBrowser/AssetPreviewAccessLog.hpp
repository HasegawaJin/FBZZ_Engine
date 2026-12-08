/// @file    AssetPreviewAccessLog.hpp
/// @brief   サムネイルキャッシュの使用順 (LRU) と、アセットの変更が及ぶキャッシュキーの判定。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Core/Util/FileSystem.hpp>
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace fbzz::editor::assetthumbnail {

/// @brief プレビューのキャッシュキー (アセットパス) を使用順に並べて控え、上限を超えたら最も古いものを選ぶ。
/// @note GPU 資源の解放は呼び出し側 (AssetThumbnailService) が行う。ここはキーの順序だけを持つので ImGui も GPU も要らない。
class AssetPreviewAccessLog {
public:
    /// @brief キーを「いま使った」ものとして記録する。
    /// @param[in] path     使ったキー。
    /// @param[in] capacity 同時に控えるキーの上限。新しいキーで上限に達しているときだけ追い出す。
    /// @return 追い出すべき最も古いキー。追い出しが無ければ空。返したキーはログからも取り除く。
    [[nodiscard]] std::optional<std::string> Touch(const std::string& path, std::size_t capacity)
    {
        std::optional<std::string> evicted;
        if (!m_serials.contains(path) && m_serials.size() >= capacity && !m_serials.empty()) {
            const auto oldest = std::min_element(m_serials.begin(), m_serials.end(),
                [](const auto& left, const auto& right) { return left.second < right.second; });
            evicted = oldest->first;
            m_serials.erase(oldest);
        }
        m_serials[path] = ++m_nextSerial;
        return evicted;
    }

    /// @brief キーをログから取り除く。無ければ何もしない。
    /// @param[in] path 取り除くキー。
    void Erase(const std::string& path) { m_serials.erase(path); }

    /// @brief 全キーを取り除く。通し番号は進めたまま残す。
    void Clear() { m_serials.clear(); }

    /// @brief キーが控えられているか。
    /// @param[in] path 調べるキー。
    [[nodiscard]] bool Contains(const std::string& path) const { return m_serials.contains(path); }

    /// @brief 控えているキーの数。
    [[nodiscard]] std::size_t Size() const { return m_serials.size(); }

    /// @brief 条件に合うキーをすべて取り除く。
    /// @param[in] shouldRemove キーを受け取り、取り除くなら true を返す関数。
    /// @return 取り除いたキーの数。
    template<typename Predicate>
    std::size_t EraseIf(Predicate shouldRemove)
    {
        std::size_t removed = 0;
        for (auto it = m_serials.begin(); it != m_serials.end();) {
            if (shouldRemove(it->first)) {
                it = m_serials.erase(it);
                ++removed;
            } else {
                ++it;
            }
        }
        return removed;
    }

    /// @brief アセット 1 つの変更で作り直すべきキーを、ログの中から選ぶ。
    /// @param[in] changedPath 変更があったアセットまたはフォルダーのパス。区切りは / と \ のどちらでもよい。
    /// @return changedPath と同じパス、その配下のパス、changedPath + "::" で始まる仮想サブアセットのキー。順序は不定。
    [[nodiscard]] std::vector<std::string> KeysAffectedBy(const std::string& changedPath) const
    {
        std::vector<std::string> affected;
        const std::string normalized = util::FileSystem::NormalizePathSeparators(changedPath);
        for (const auto& [key, serial] : m_serials) {
            const std::string candidate = util::FileSystem::NormalizePathSeparators(key);
            if (util::FileSystem::SamePathText(candidate, normalized) ||
                util::FileSystem::IsChildPathText(candidate, normalized) ||
                candidate.starts_with(normalized + "::")) {
                affected.push_back(key);
            }
        }
        return affected;
    }

private:
    std::unordered_map<std::string, uint64_t> m_serials; ///< キーごとの最後の使用順。大きいほど新しい。
    uint64_t m_nextSerial = 0; ///< 使用のたびに進める通し番号。
};

} // namespace fbzz::editor::assetthumbnail
