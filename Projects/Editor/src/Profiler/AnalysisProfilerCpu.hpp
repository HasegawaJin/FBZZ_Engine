/// @file    AnalysisProfilerCpu.hpp
/// @brief   CPU画面が使う有界なスコープ集計と欠測を保つ履歴投影。
/// @author  Hasegawa Jin
/// @date    2026-10-12
#pragma once
#include <Editor/Profiler/ProfilerHistory.hpp>
#include <Profiler/ProfilerCategories.hpp>
#include <Profiler/ProfilerFrameSummary.hpp>
#include <deque>
#include <limits>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace fbzz::editor::detail {

struct DerivedHistoryCursor {
    uint64_t session = 0; ///< 派生履歴を作った採取セッションの ID。
    uint64_t serial = 0; ///< 派生履歴へ反映済みの最後のフレーム通し番号。
    size_t limit = 0; ///< 派生履歴の最大フレーム数。
    bool frozen = false; ///< 履歴を固定中か。
};
struct ProfilePathId {
    uint64_t low = 0; ///< 経路 ID の下位 64 ビット。
    uint64_t high = 0; ///< 経路 ID の上位 64 ビット。
    bool operator==(const ProfilePathId&) const = default; ///< 経路 ID 同士の等値比較。
};
/// @note nameとcategoryは入力snapshotを参照する。呼出元はtreeの表示が終わるまでsnapshotを所有する。
struct AnalysisProfNode {
    const char* name = ""; ///< 計測項目名。入力スナップショットを参照する。
    ProfilerCategory category; ///< 計測項目のカテゴリ。
    std::string key; ///< 履歴の系列を識別するキー。名前・カテゴリ・色・親経路で決める。
    ProfilePathId pathId; ///< 親から辿った経路を識別する ID。
    double totalMs = 0.0; ///< 子を含む合計時間 [ms]。
    double selfMs = 0.0; ///< 子を除く自己時間 [ms]。
    bool totalAvailable = true; ///< 合計時間を測れたか。false なら totalMs は無効。
    bool selfAvailable = true; ///< 自己時間を測れたか。false なら selfMs は無効。
    int calls = 0; ///< 呼び出し回数。
    int depth = 0; ///< 木の深さ。ルートは 0。
    bool external = false; ///< ワーカーなど外部で測った時間か。メインスレッドの経過時間とは重なる。
    bool present = true; ///< 表示中のフレームに含まれるか。false は直前まで見えていた行の名残。
    std::vector<int> children; ///< 子ノードの nodes 内の番号。
};
struct AnalysisProfFlatRow {
    const char* name = ""; ///< 計測項目名。入力スナップショットを参照する。
    ProfilerCategory category; ///< 計測項目のカテゴリ。
    std::string key; ///< 履歴の系列を識別するキー。
    double totalMs = 0.0; ///< 同名の呼び出しを集約した合計時間 [ms]。
    double selfMs = 0.0; ///< 同名の呼び出しを集約した自己時間 [ms]。
    bool totalAvailable = true; ///< 合計時間を測れたか。
    bool selfAvailable = true; ///< 自己時間を測れたか。
    int calls = 0; ///< 集約した呼び出し回数。
    bool external = false; ///< ワーカーなど外部で測った時間を含むか。
    bool present = true; ///< 表示中のフレームに含まれるか。false は直前まで見えていた行の名残。
};
struct AnalysisProfTree {
    std::vector<AnalysisProfNode> nodes; ///< 全ノード。親を子より前に並べる。
    std::vector<int> roots; ///< ルートノードの nodes 内の番号。
    std::vector<AnalysisProfFlatRow> flat; ///< 同名項目を集約した平坦な一覧。
    std::vector<int> sampleNodes; ///< 標本ごとの nodes 内の番号。snapshot.samples と同じ並びで、木に入らなかった標本は -1。
    double frameMs = 0.0; ///< フレーム全体の時間 [ms]。
    bool frameTotalAvailable = true; ///< フレーム全体の時間を測れたか。
    bool complete = true; ///< 全項目を欠けなく集計できたか。
    const char* unavailableReason = nullptr; ///< 集計できなかった理由。問題が無ければ nullptr。
};
struct AnalysisProfHistory {
    struct Stat {
        double avg = 0.0; ///< 系列の平均値 [ms]。
        double peak = 0.0; ///< 系列の最大値 [ms]。
        bool available = true; ///< 統計値が有効か。
        double total = 0.0; ///< 系列の合計値 [ms]。
        size_t occurrences = 0; ///< 観測できたフレーム数。
        size_t unavailableCount = 0; ///< 測定できなかったフレーム数。
    };
    std::deque<std::unordered_map<std::string, float>> frames; ///< フレームごとの、系列キーから時間 [ms] への対応。
    std::deque<float> frameMs; ///< フレーム全体の時間 [ms]。
    std::deque<bool> completeFrames; ///< フレームを欠けなく集計できたか。
    size_t completeFrameCount = 0; ///< 欠けなく集計できたフレーム数。
    size_t retainedBytes = 0; ///< 履歴が保持しているおおよそのバイト数。
    bool budgetLimited = false; ///< 予算の制限で履歴を切り詰めたか。
    std::deque<float> elapsedMs; ///< アプリケーション側の経過時間 [ms]。
    std::deque<MainThreadBreakdown> breakdowns; ///< フレームごとの、メインスレッドの内訳。
    std::deque<std::unordered_set<std::string>> unavailableKeys; ///< フレームごとの、測定できなかった系列キーの集合。
    DerivedHistoryCursor cursor; ///< どこまで派生履歴へ反映したか。
    std::unordered_map<std::string, Stat> stats; ///< 系列キーごとの統計値。
};

/// @brief 記録済みのスナップショットから、スコープの木と同名項目を集約した一覧を作る。
/// @param[in] snapshot 入力のスナップショット。木の表示が終わるまで呼び出し側が保持する。
/// @param[in] classify 記録からカテゴリを決める関数。nullptr なら記録が持つカテゴリと色をそのまま使う。
/// @return スコープの木。一部が欠けると complete が false で unavailableReason に理由を持つ。
/// @note 作業量の予算は、元の標本の索引と実際の集約行に使う。同名の反復の件数だけで全体を捨てない。
/// @note 履歴のキーは名前・カテゴリ・色・親の経路で決め、記述子の退役による ID の変更から独立する。
AnalysisProfTree BuildRecordedProfTree(const profiler::PerformanceSnapshot& snapshot,
    ProfilerCategory (*classify)(const profiler::ProfileRecord&) = nullptr);
/// @brief 1 フレームぶんの木を履歴へ追加する。上限や予算を超えた古いフレームは捨てる。
/// @param[in,out] history 追加先の履歴。
/// @param[in] tree 追加する木。
/// @param[in] elapsedMs アプリケーション側の経過時間 [ms]。
/// @param[in] limit 保持するフレーム数の上限。1 未満は 1 として扱う。
void PushAnalysisProfHistory(AnalysisProfHistory& history, const AnalysisProfTree& tree,
    double elapsedMs, size_t limit);
/// @brief 系列ごとの平均値と有効フラグを、欠けなく集計できたフレーム数から更新する。
/// @param[in,out] history 履歴。stats の avg と available を更新する。
void UpdateAnalysisProfStats(AnalysisProfHistory& history);
/// @brief 履歴から 1 つの系列のフレームごとの値を取り出す。
/// @param[in] history 履歴。
/// @param[in] key 系列のキー。
/// @return フレームごとの値 [ms]。不完全なフレーム、未収集の行、自己時間が測れない行は NaN。既知の行が完全なフレームで無かった場合は 0。
std::vector<float> AnalysisProfSeriesValues(const AnalysisProfHistory& history, const std::string& key);

/// @brief 選択中の履歴を、派生履歴へ未反映のフレームだけ反映する。
/// @tparam Snapshot 1 フレームのスナップショットの型。
/// @tparam Append 1 フレームを派生履歴へ追加する関数の型。
/// @tparam Reset 派生履歴を空にする関数の型。
/// @param[in] history 採取済みの履歴。
/// @param[in,out] cursor 反映済みの位置。更新する。
/// @param[in] limit 派生履歴のフレーム数の上限。
/// @param[in] append フレームを追加する関数。
/// @param[in] reset 派生履歴を空にする関数。
/// @param[in] maxFrames この呼び出しで反映するフレーム数の上限。残りは次の呼び出しが続きから反映する。固定中の履歴には使わない。
/// @return 派生履歴を更新したら true。
/// @note 同じ確定フレームを二重に計上しない。表示が遅れても、保持範囲内の未反映のフレームを一度ずつ使う。
template<class Snapshot, class Append, class Reset>
bool ProjectSelectedHistory(const ProfilerCaptureHistory<Snapshot>& history, DerivedHistoryCursor& cursor,
    size_t limit, Append append, Reset reset, size_t maxFrames = (std::numeric_limits<size_t>::max)())
{
    if (!history.selected) {
        if (cursor.session != 0) {
            reset();
            cursor = {};
            return true;
        }
        return false;
    }
    const auto& selected = *history.selected;
    if (cursor.session == selected.captureSessionId && cursor.serial == selected.applicationFrameSerial && cursor.limit == limit) {
        cursor.frozen = history.frozen;
        return false;
    }
    const bool rebuild = cursor.session != selected.captureSessionId || cursor.limit != limit || cursor.frozen ||
        history.frozen || selected.applicationFrameSerial < cursor.serial;
    if (rebuild) {
        reset();
    }
    size_t begin = history.frames.size();
    size_t count = 0;
    if (rebuild) {
        for (size_t i = history.frames.size(); i-- > 0;) {
            const auto& frame = history.frames[i];
            if (frame->captureSessionId != selected.captureSessionId || frame->applicationFrameSerial > selected.applicationFrameSerial) {
                continue;
            }
            begin = i;
            if (++count == limit) {
                break;
            }
        }
    } else {
        begin = 0;
    }
    uint64_t reachedSerial = selected.applicationFrameSerial;
    size_t appended = 0;
    for (size_t i = begin; i < history.frames.size(); ++i) {
        const auto& frame = *history.frames[i];
        if (frame.captureSessionId != selected.captureSessionId || frame.applicationFrameSerial > selected.applicationFrameSerial ||
            (!rebuild && frame.applicationFrameSerial <= cursor.serial)) {
            continue;
        }
        append(frame);
        if (++appended == maxFrames) {
            reachedSerial = frame.applicationFrameSerial;
            break;
        }
    }
    cursor = {selected.captureSessionId, reachedSerial, limit, history.frozen};
    return true;
}

} // namespace fbzz::editor::detail
