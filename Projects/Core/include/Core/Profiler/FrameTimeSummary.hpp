/// @file    FrameTimeSummary.hpp
/// @brief   1 フレームの計測結果を、重複なく合計とカテゴリ別の時間へまとめる。
/// @author  Hasegawa Jin
/// @date    2026-12-30
#pragma once
#include <Core/Api.hpp>
#include <Core/Profiler/Profiler.hpp>
#include <array>
#include <cstddef>
#include <cstdint>

namespace fbzz::profiler {

/// @brief ゲーム画面の簡易表示で使う、時間の大まかな分類。
enum class FrameTimeCategory : uint8_t {
    INPUT,   ///< 入力の取得と操作の割り当て。
    SCENE,   ///< スクリプト・Transform・アニメーション。
    PHYSICS, ///< 物理。
    RENDER,  ///< 描画の準備と記録。
    MEMORY,  ///< メモリの管理。
    OTHER,   ///< どの分類にも当たらないもの。
};
inline constexpr size_t FRAME_TIME_CATEGORY_COUNT = 6; ///< FrameTimeCategory の数。

/// @brief 1 フレームの時間の内訳。計測の誤差を除き、categoryMs の合計は totalMs に一致する。
struct FrameTimeSummary {
    double totalMs = 0.0; ///< 最上位の区間の合計 [ms]。入れ子の区間は親に含まれるので足さない。
    std::array<double, FRAME_TIME_CATEGORY_COUNT> categoryMs{}; ///< 分類ごとの時間 [ms]。FrameTimeCategory の値で引く。

    /// @brief 分類の時間 [ms] を返す。
    /// @param[in] category 分類。
    [[nodiscard]] double Of(FrameTimeCategory category) const { return categoryMs[static_cast<size_t>(category)]; }
};

/// @brief 計測結果を、メインスレッドが使った時間の合計とカテゴリ別の時間へまとめる。
/// @param[in] snapshot 1 フレームの計測結果。
/// @return 時間の内訳。計測結果が無ければすべて 0。
/// @note 区間の時間は子の区間を含む。全区間を足すと、入れ子の深さだけ同じ時間を重ねて数えてしまう。
/// @note 分類は、名前で決まる最も外側の区間に合わせる。内側の区間は、その処理の一部として同じ分類に入れる。
/// @note ワーカーで測った時間はメインスレッドの時間と重なるため足さない。
[[nodiscard]] FBZZ_CORE_API FrameTimeSummary SummarizeFrameTime(const PerformanceSnapshot& snapshot);

/// @brief 分類の表示名を返す。
/// @param[in] category 分類。
[[nodiscard]] FBZZ_CORE_API const char* FrameTimeCategoryName(FrameTimeCategory category);

} // namespace fbzz::profiler
