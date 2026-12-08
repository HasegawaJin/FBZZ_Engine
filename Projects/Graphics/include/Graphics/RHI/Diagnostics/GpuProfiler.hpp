/// @file    GpuProfiler.hpp
/// @brief   完了済み GPU 計測のフレーム・ビュー由来と完全性。
/// @author  Hasegawa Jin
/// @date    2026-10-01
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace fbzz::renderer {

/// @note タグは記録時の値であり、回収時の現在ビューや Plan で上書きしない。
struct GpuProfilerViewMetadata {
    uint64_t applicationFrameSerial = 0;  ///< アプリケーションフレームの通し番号。
    uint64_t viewId = 0;  ///< ビューの識別子。
    uint64_t sceneGeneration = 0;  ///< シーンの描画世代。
    uint64_t planGeneration = 0;  ///< 描画計画の世代。
    uint64_t resourceEpoch = 0;  ///< 資源管理器の世代の印。
    uint32_t width = 0;  ///< ビューの幅 [px]。
    uint32_t height = 0;  ///< ビューの高さ [px]。
    uint32_t outputId = 0;  ///< 出力先の識別子。
    uint32_t outputGeneration = 0;  ///< 出力先の世代。
    /// @brief 全項目が等しいかを比較する。
    bool operator==(const GpuProfilerViewMetadata&) const = default;
};

/// @note 非同期表示は許容 age と source serial を併記し、画像への厳密結合は maxFrameAge=0 に限定する。
/// @note 同一フレームの重複記録を区別する token は含まず、Controller の受理判定には用いない。
[[nodiscard]] inline bool IsGpuProfilerViewCompatible(const GpuProfilerViewMetadata& sample,
    const GpuProfilerViewMetadata& current, uint64_t maxFrameAge = 0)
{
    if (sample.applicationFrameSerial > current.applicationFrameSerial
        || current.applicationFrameSerial - sample.applicationFrameSerial > maxFrameAge
        || sample.planGeneration == 0) {
        return false;
    }
    auto expected = current;
    expected.applicationFrameSerial = sample.applicationFrameSerial;
    return sample == expected;
}

/// @note name/gpuMs の先頭配置を維持する。available=false の gpuMs は計測値として消費しない。
struct GpuPassProfile {
    std::string name;  ///< パス名。
    double gpuMs = 0.0;  ///< パスの GPU 時間 [ms]。
    GpuProfilerViewMetadata metadata;  ///< パスを計測したビューの情報。
    uint64_t physicalFrameSerial = 0;  ///< 計測した物理フレームの通し番号。
    uint64_t deviceEpoch = 0;  ///< 計測したデバイスの世代。
    bool available = false;  ///< GPU 時間を取得できたか。
};

/// @note 最後に完了した物理フレーム一件だけを表し、複数フレームのパスを混ぜない。
/// @note complete は要求したビュー内パス区間の完全性であり、GPU フレーム全体の測定完了ではない。
/// @note 全体・AS 準備・別キュー時間は未計測。パス時間の合計をそれらの代用にしない。
struct GpuProfilerSnapshot {
    bool supported = false;  ///< バックエンドが GPU 計測に対応しているか。
    bool available = false;  ///< 結果を取得できたか。
    bool complete = false;  ///< フレームの全パスの結果が揃ったか。
    uint64_t physicalFrameSerial = 0;  ///< 物理フレームの通し番号。
    uint64_t deviceEpoch = 0;  ///< デバイスの世代。
    uint32_t recordedPassCount = 0;  ///< 記録したパスの数。
    uint32_t droppedPassCount = 0;  ///< 上限超過などで記録できなかったパスの数。
    bool totalGpuTimeAvailable = false;  ///< フレーム全体の GPU 時間を取得できたか。
    double totalGpuMs = 0.0;  ///< フレーム全体の GPU 時間 [ms]。
    bool preparationGpuTimeAvailable = false;  ///< 準備処理の GPU 時間を取得できたか。
    bool perQueueGpuTimeAvailable = false;  ///< キューごとの GPU 時間を取得できたか。
    std::vector<GpuPassProfile> passes;  ///< パスごとの計測結果。
};

} // namespace fbzz::renderer
