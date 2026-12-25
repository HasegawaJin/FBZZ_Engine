/// @file    ProfilerFrameSummary.hpp
/// @brief   選んだフレームの時間の内訳と、遅れの原因の判定。画面の描画から独立した計算だけを置く。
/// @author  Hasegawa Jin
/// @date    2026-12-23
#pragma once
#include <Profiler/ProfilerCategories.hpp>
#include <Profiler/ProfilerGroups.hpp>
#include <array>
#include <cstddef>
#include <deque>
#include <optional>
#include <vector>

namespace fbzz::editor::detail {

struct AnalysisProfTree;

/// @brief メインスレッドの経過時間を、重複なく分類ごとに分けた内訳。
/// @note 並列に走ったシステムの時間は経過時間と重なるため、分類へ足さず workerMs に分ける。
struct MainThreadBreakdown {
    std::array<double, PROFILER_CATEGORY_COUNT> categoryMs{}; ///< 分類ごとの、メインスレッドが使った時間 [ms]。
    double elapsedMs = 0.0; ///< フレームの開始から終了までの経過時間 [ms]。
    double unattributedMs = 0.0; ///< 計測区間の外、または自己時間を確定できなかった時間 [ms]。
    double workerMs = 0.0; ///< ワーカーで並列に走ったシステムの時間の合計 [ms]。経過時間とは重なる。
    bool available = false; ///< 内訳を求められたか。

    /// @brief 分類の時間を返す。
    /// @param[in] id カテゴリ。
    [[nodiscard]] double Of(ProfilerCategoryId id) const { return categoryMs[static_cast<size_t>(id)]; }
    /// @brief 待ちを除いた、メインスレッドが処理に使った時間 [ms] を返す。
    [[nodiscard]] double WorkMs() const;
};

/// @brief スコープの木から、メインスレッドの内訳を求める。
/// @param[in] tree 1 フレームぶんの木。
/// @param[in] elapsedMs フレームの経過時間 [ms]。
/// @return 内訳。木が空、または経過時間が無効なら available が false。
[[nodiscard]] MainThreadBreakdown BreakDownMainThread(const AnalysisProfTree& tree, double elapsedMs);

/// @brief 大分類 1 つの時間を、その中の区分ごとに分けた内訳。
struct GroupBreakdown {
    std::array<double, PROFILER_GROUP_COUNT> groupMs{}; ///< 区分ごとの、メインスレッドが使った時間 [ms]。
    double otherMs = 0.0; ///< どの区分にも入らない時間 [ms]。

    /// @brief 区分の時間を返す。
    /// @param[in] id 区分。
    [[nodiscard]] double Of(ProfilerGroupId id) const { return groupMs[static_cast<size_t>(id)]; }
};

/// @brief 大分類 1 つの時間を、区分ごとに分ける。合計は BreakDownMainThread の同じ分類の時間と一致する。
/// @param[in] tree 1 フレームぶんの木。
/// @param[in] category 分ける大分類。
[[nodiscard]] GroupBreakdown BreakDownGroups(const AnalysisProfTree& tree, ProfilerCategoryId category);

/// @brief フレームごとの内訳から、分類ごとの中央値を求める。「普段の時間」として比較に使う。
/// @param[in] frames 内訳の履歴。available でないものは無視する。
/// @return 分類ごとの中央値。使えるフレームが無ければ available が false。
/// @note 平均ではなく中央値を使う。調べたい重いフレーム自身が基準を押し上げないようにするため。
[[nodiscard]] MainThreadBreakdown MedianBreakdown(const std::deque<MainThreadBreakdown>& frames);

/// @brief 有限な値の中央値を求める。
/// @param[in] values 対象の値。NaN (未計測) は無視する。
/// @return 中央値。有限な値が無ければ空。偶数個のときは小さい側の値。
[[nodiscard]] std::optional<double> FiniteMedian(std::vector<float> values);

/// @brief 判定に使うフレームの時間。
struct ProfilerFrameTimes {
    std::optional<double> intervalMs; ///< 前のフレームの開始からの実測間隔 [ms]。最初のフレームでは無い。
    double cpuElapsedMs = 0.0; ///< メインスレッドの経過時間 [ms]。待ちを含む。
    double cpuWaitMs = 0.0; ///< cpuElapsedMs のうち、他の完了を待っていた時間 [ms]。
    std::optional<double> gpuMs; ///< 描画キューの実行時間 [ms]。測れていなければ空。
    double budgetMs = 0.0; ///< 目標フレーム時間 [ms]。

    /// @brief 画面に出す代表のフレーム時間 [ms]。実測間隔があればそれを使う。
    [[nodiscard]] double FrameMs() const { return intervalMs.value_or(cpuElapsedMs); }
};

/// @brief フレームが目標に収まらなかった原因。
enum class FrameBottleneck {
    WITHIN_BUDGET, ///< 目標に収まっている。
    CPU,           ///< メインスレッドの処理だけで目標を超えた。
    GPU,           ///< GPU の実行だけで目標を超えた。
    CPU_AND_GPU,   ///< 両方がそれぞれ目標を超えた。
    WAITING,       ///< どちらも目標内だが、待ちやフレーム間隔の調整で延びた。
    UNKNOWN,       ///< CPU は目標内で、GPU の時間が無く判定できない。
};

/// @note 計測の揺れで判定が点滅しないよう、目標のこの割合までは収まったとみなす。
inline constexpr double FRAME_BUDGET_TOLERANCE = 1.05;

/// @brief フレームの時間から、遅れの原因を判定する。
/// @param[in] times フレームの時間。
/// @return 判定結果。
[[nodiscard]] FrameBottleneck JudgeFrame(const ProfilerFrameTimes& times);

/// @brief 普段より最も時間が増えた分類。
struct CategoryChange {
    ProfilerCategoryId id = ProfilerCategoryId::OTHERS; ///< 対象の分類。
    double currentMs = 0.0; ///< 選んだフレームの時間 [ms]。
    double baselineMs = 0.0; ///< 普段の時間 [ms]。
    bool increased = false; ///< 普段より明らかに増えたか。false なら、単に最も重い分類。
};

/// @brief 普段より最も増えた分類を探す。明らかな増加が無ければ、最も重い分類を返す。
/// @param[in] current 選んだフレームの内訳。
/// @param[in] baseline 普段の内訳。
/// @param[in] budgetMs 目標フレーム時間 [ms]。その 1/20 未満の増加は揺れとして扱う。
/// @return 該当する分類。待ちは結果であって原因ではないため対象にしない。内訳が無ければ空。
[[nodiscard]] std::optional<CategoryChange> FindLargestChange(const MainThreadBreakdown& current,
    const MainThreadBreakdown& baseline, double budgetMs);

/// @brief しきい値を超えた区間ごとに、最も重いフレームを 1 つ選ぶ。
/// @param[in] frameMs フレーム時間の列 [ms]。NaN は区切りとして扱う。
/// @param[in] thresholdMs 重いとみなす時間 [ms]。
/// @param[in] maxCount 返す件数の上限。
/// @return frameMs の添字。重い順。連続して超えたフレームは 1 件にまとめる。
[[nodiscard]] std::vector<size_t> FindHeavyFrames(const std::vector<float>& frameMs, double thresholdMs, size_t maxCount);

} // namespace fbzz::editor::detail
