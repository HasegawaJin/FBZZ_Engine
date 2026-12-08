/// @file    PerformanceFramePublication.hpp
/// @brief   確定フレームと旧 API 向けの遅延生成ビュー。
/// @author  Hasegawa Jin
/// @date    2026-11-21

#pragma once
#include <Core/Profiler/Profiler.hpp>

namespace fbzz::profiler::detail {

class PerformanceDescriptorTable;

/// @brief 確定したフレームの結果と、そこから引く記述子を公開用に保持する。
/// @note 記述子は公開用の添字へ詰め直し、登録表を整理しても前フレームの結果を読めるようにする。
class PerformanceFramePublication {
public:
    /// @brief 公開中のフレームと旧 API 向けレコードを破棄し、収集状態だけを設定する。
    /// @param[in] recording 収集中なら true。
    /// @param[in] captureSessionId 収集セッションの ID。
    void Reset(bool recording, uint64_t captureSessionId);
    /// @brief 収集セッションが変わったら Reset し、同じなら収集状態だけを更新する。
    /// @param[in] recording 収集中なら true。
    /// @param[in] captureSessionId 収集セッションの ID。
    void UpdateSession(bool recording, uint64_t captureSessionId);
    [[nodiscard]] ProfileSnapshot& SampleStorage() { return m_snapshot; }
    /// @brief フレームの確定時に、収集条件と参照された記述子を公開用へ反映する。
    /// @param[in] filter このフレームで使った収集条件。
    /// @param[in] table 記述子の元になる登録表。
    void FinishFrame(const PerformanceCaptureFilter& filter, const PerformanceDescriptorTable& table);

    [[nodiscard]] const PerformanceSnapshot& Snapshot() const { return m_snapshot; }
    [[nodiscard]] uint64_t LastFrameIndex() const { return m_lastFrameIndex; }
    /// @brief 旧 API 向けのレコードを終了順で返す。最初の参照時に組み立てる。
    /// @return 正常に閉じ、名前と分類を参照できる区間だけのレコード。次のフレーム確定まで有効。
    [[nodiscard]] const std::vector<ProfileRecord>& LegacyRecords();

private:
    /// @brief 今フレームで参照された記述子だけを公開配列へ詰め、サンプルの添字を公開用へ置き換える。
    /// @param[in] table 記述子の元になる登録表。
    void PublishDescriptors(const PerformanceDescriptorTable& table);
    /// @brief 公開する記述子の配列を更新する。同じ並びなら前フレームの配列をそのまま使う。
    /// @param[in] registeredDescriptors 登録表の記述子。ID の昇順。
    void UpdateDescriptorStorage(const std::vector<PerformanceDescriptor>& registeredDescriptors);

    PerformanceSnapshot m_snapshot; ///< 現在公開しているフレームのサンプル・記述子・収集状態。
    std::vector<PerformanceDescriptor> m_previousDescriptors; ///< 再公開時に前フレームの文字列を移すための一時領域。
    std::vector<uint32_t> m_sampleDescriptorIndices; ///< サンプル配列の添字から引く公開記述子の添字。
    std::vector<uint32_t> m_publishedIndexByDescriptor; ///< 登録表の添字から引く公開記述子の添字。未公開は無効値。
    std::vector<ProfileRecord> m_legacyRecords; ///< 旧 API 向けに完了順で生成したレコード。文字列は m_snapshot を参照する。
    std::vector<uint32_t> m_sampleIndicesByCompletion; ///< 完了順から引く m_snapshot.samples の添字。
    uint64_t m_lastFrameIndex = 0; ///< 最後に確定した計測フレームの通し番号。
    bool m_legacyRecordsDirty = false; ///< 次の旧 API の参照時にレコードを組み立てる場合に true。
};

}
