/// @file    ValidationMessageFilter.cpp
/// @brief   検証メッセージの繰り返しの数え上げ。
/// @author  Hasegawa Jin
/// @date    2026-12-30
#include "ValidationMessageFilter.hpp"

namespace fbzz::renderer {

ValidationMessageFilter::Decision ValidationMessageFilter::Accept(int id, std::string_view text)
{
    const std::lock_guard lock(m_mutex);
    Entry& entry = m_entries[id];
    ++entry.total;

    // 番号ごとの上限に達したら、本文が新しくても出さない。本文の表もこれ以上増えない。
    if (entry.shown >= SAME_ID_LIMIT) {
        return Decision::COUNT_ONLY;
    }
    auto found = entry.shownByText.find(text);
    if (found == entry.shownByText.end()) {
        found = entry.shownByText.emplace(std::string(text), 0u).first;
    }
    if (found->second >= SAME_TEXT_LIMIT) {
        return Decision::COUNT_ONLY;
    }

    ++found->second;
    ++entry.shown;
    const bool isLast = found->second == SAME_TEXT_LIMIT || entry.shown == SAME_ID_LIMIT;
    return isLast ? Decision::SHOW_LAST : Decision::SHOW;
}

std::vector<ValidationMessageFilter::Suppressed> ValidationMessageFilter::TakeSuppressed()
{
    const std::lock_guard lock(m_mutex);
    std::vector<Suppressed> result;
    for (const auto& [id, entry] : m_entries) {
        if (entry.total > entry.shown) {
            result.push_back({id, entry.total, entry.shown});
        }
    }
    m_entries.clear();
    return result;
}

} // namespace fbzz::renderer
