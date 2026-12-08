/// @file    AssetPreviewRetryPolicy.hpp
/// @brief   サムネイル生成が失敗したときの再試行の間隔と回数の規則 (時刻を引数で受ける純粋な判定)。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <cstdint>

namespace fbzz::editor::assetthumbnail {

/// @brief 一括投入直後の失敗はたいてい「まだ書き込みが終わっていない」だけで、数百 ms 後に成功する。
/// @note 1 回で打ち切ると再起動まで直らず、無限に試すと壊れた素材で毎フレーム Assimp / WIC を回す。
inline constexpr uint32_t PREVIEW_MAX_RETRIES = 10;
/// @brief 失敗してから次の再試行までの待ち時間 [s]。
inline constexpr double PREVIEW_RETRY_INTERVAL_SECONDS = 0.5;

/// @brief 失敗後の再試行の状態。
/// @note 一括で素材を入れた直後は書き込み途中でプレビュー生成が失敗しうる。1 回の失敗で確定させると
/// @note 素材が正常になってもサムネイルが出ないままになるため、間隔を空けて有限回だけ焼き直す。
struct PreviewRetry {
    uint32_t count = 0; ///< サムネイルの失敗後に再生成を試した回数。
    double   nextTime = 0.0; ///< 次の再生成を許可する時刻 [s]。ImGui の時刻と同じ時計で測る。
};

/// @brief 今このプレビューの生成を試してよいか。
/// @param[in] failed 直近の試行が失敗したか。
/// @param[in] retry  再試行の状態。
/// @param[in] now    現在時刻 [s]。retry.nextTime と同じ時計。
/// @return 失敗していなければ true。失敗していれば、回数が上限未満で待ち時間を過ぎているときだけ true。
[[nodiscard]] constexpr bool CanRetryPreview(bool failed, const PreviewRetry& retry, double now)
{
    if (!failed) {
        return true;
    }
    return retry.count < PREVIEW_MAX_RETRIES && now >= retry.nextTime;
}

/// @brief 失敗を記録し、次の再試行の時刻を進める。
/// @param[out]    failed 失敗フラグ。true になる。
/// @param[in,out] retry  再試行の状態。回数を 1 増やし、次の時刻を now + 待ち時間にする。
/// @param[in]     now    現在時刻 [s]。
constexpr void RecordPreviewFailure(bool& failed, PreviewRetry& retry, double now)
{
    failed = true;
    retry.nextTime = now + PREVIEW_RETRY_INTERVAL_SECONDS;
    ++retry.count;
}

/// @brief 成功を記録し、失敗と再試行の状態を初期化する。
/// @param[out] failed 失敗フラグ。false になる。
/// @param[out] retry  再試行の状態。初期値に戻る。
constexpr void RecordPreviewSuccess(bool& failed, PreviewRetry& retry)
{
    failed = false;
    retry = {};
}

} // namespace fbzz::editor::assetthumbnail
