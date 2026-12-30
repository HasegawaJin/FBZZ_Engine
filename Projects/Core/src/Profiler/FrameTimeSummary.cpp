/// @file    FrameTimeSummary.cpp
/// @brief   区間の入れ子をたどり、同じ時間を二度数えずに分類へ振り分ける。
/// @author  Hasegawa Jin
/// @date    2026-12-30
#include <Core/Profiler/FrameTimeSummary.hpp>
#include <algorithm>
#include <array>
#include <string_view>
#include <vector>

namespace fbzz::profiler {
namespace {

constexpr std::string_view SCHEDULER_MAIN_WAIT = "Scheduler main wait"; ///< メインスレッドがワーカーの完了を待った時間の区間名。

/// @brief 区間名に含まれる語と、それが示す分類の組。
struct CategoryKeyword {
    std::string_view text; ///< 区間名に含まれていれば該当する語。
    FrameTimeCategory category; ///< 該当したときの分類。
};
/// @note 先に書いた語を優先する。
constexpr std::array<CategoryKeyword, 7> CATEGORY_KEYWORDS{{
    {"Input", FrameTimeCategory::INPUT},
    {"Script", FrameTimeCategory::SCENE},
    {"Transform", FrameTimeCategory::SCENE},
    {"Animator", FrameTimeCategory::SCENE},
    {"Physics", FrameTimeCategory::PHYSICS},
    {"Render", FrameTimeCategory::RENDER},
    {"Memory", FrameTimeCategory::MEMORY},
}};

/// @brief 区間名だけから分類を決める。
/// @param[in] name 区間名。
/// @return 該当する分類。どの語も含まなければ OTHER。
FrameTimeCategory ClassifyName(std::string_view name)
{
    for (const auto& keyword : CATEGORY_KEYWORDS) {
        if (name.find(keyword.text) != std::string_view::npos) {
            return keyword.category;
        }
    }
    return FrameTimeCategory::OTHER;
}

/// @brief サンプルの区間名を引く。
/// @param[in] snapshot 記述子を持つ計測結果。記述子は sampleKey の昇順に並んでいる。
/// @param[in] sampleKey 引く記述子のキー。
/// @return 区間名。snapshot の文字列を指す。見つからなければ空。
std::string_view FindName(const PerformanceSnapshot& snapshot, uint64_t sampleKey)
{
    const auto& descriptors = snapshot.descriptors;
    const auto found = std::lower_bound(descriptors.begin(), descriptors.end(), sampleKey,
        [](const PerformanceDescriptor& descriptor, uint64_t key) { return descriptor.sampleKey < key; });
    if (found == descriptors.end() || found->sampleKey != sampleKey) {
        return {};
    }
    return found->name;
}

/// @brief 親の区間の分類を引く。
/// @param[in] snapshot 計測結果。サンプルは開始順 (sampleId の昇順) に並んでいる。
/// @param[in] categories 処理済みのサンプルの分類。samples と同じ添字で引く。親は子より先に始まるので、必ず処理済みである。
/// @param[in] parentSampleId 親の sampleId。最上位は 0。
/// @return 親の分類。最上位なら OTHER。
FrameTimeCategory FindParentCategory(const PerformanceSnapshot& snapshot, const std::vector<FrameTimeCategory>& categories,
    uint64_t parentSampleId)
{
    const auto processedEnd = snapshot.samples.begin() + static_cast<std::ptrdiff_t>(categories.size());
    const auto found = std::lower_bound(snapshot.samples.begin(), processedEnd, parentSampleId,
        [](const ProfileSample& sample, uint64_t id) { return sample.sampleId < id; });
    if (found == processedEnd || found->sampleId != parentSampleId) {
        return FrameTimeCategory::OTHER;
    }
    return categories[static_cast<size_t>(found - snapshot.samples.begin())];
}

} // namespace

FrameTimeSummary SummarizeFrameTime(const PerformanceSnapshot& snapshot)
{
    FrameTimeSummary result;
    std::vector<FrameTimeCategory> categories;
    categories.reserve(snapshot.samples.size());

    const auto add = [&result](FrameTimeCategory category, double milliseconds) {
        result.categoryMs[static_cast<size_t>(category)] += milliseconds;
    };
    for (const auto& sample : snapshot.samples) {
        const bool topLevel = sample.parentSampleId == 0;
        const auto parentCategory = FindParentCategory(snapshot, categories, sample.parentSampleId);
        const auto name = FindName(snapshot, sample.sampleKey);

        // ワーカーで測った時間は、親の区間やほかのワーカーの時間と重なる。
        // メインスレッドが実際に止まっていた «完了待ち» だけを、どの区間にも入っていないときに足す。
        if (sample.sampleKind != ProfileSampleKind::TIMED_SCOPE) {
            categories.push_back(parentCategory);
            if (topLevel && name == SCHEDULER_MAIN_WAIT) {
                result.totalMs += sample.inclusiveMs;
                add(FrameTimeCategory::OTHER, sample.inclusiveMs);
            }
            continue;
        }

        // 外側の区間で分類が決まっていれば、その処理の一部として同じ分類に入れる。
        const auto category = parentCategory == FrameTimeCategory::OTHER ? ClassifyName(name) : parentCategory;
        categories.push_back(category);

        // 子の時間は親の時間に含まれる。最上位の区間だけを新しく足し、分類が変わる子は親の分類から移す。
        if (topLevel) {
            result.totalMs += sample.inclusiveMs;
            add(category, sample.inclusiveMs);
        } else if (category != parentCategory) {
            add(parentCategory, -sample.inclusiveMs);
            add(category, sample.inclusiveMs);
        }
    }

    // 時計の読み取りの誤差で、子の合計が親をわずかに超えることがある。
    for (auto& milliseconds : result.categoryMs) {
        milliseconds = (std::max)(0.0, milliseconds);
    }
    return result;
}

const char* FrameTimeCategoryName(FrameTimeCategory category)
{
    switch (category) {
    case FrameTimeCategory::INPUT:
        return "Input";
    case FrameTimeCategory::SCENE:
        return "Scene";
    case FrameTimeCategory::PHYSICS:
        return "Physics";
    case FrameTimeCategory::RENDER:
        return "Render";
    case FrameTimeCategory::MEMORY:
        return "Memory";
    case FrameTimeCategory::OTHER:
        break;
    }
    return "Other";
}

} // namespace fbzz::profiler
