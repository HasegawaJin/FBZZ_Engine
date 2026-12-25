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

/// @brief 1 フレームに出したバリアの、種類ごとの数。
/// @note バリア 1 本は資源の面 1 つ分。呼び出し回数はまとめて出した回数 (ResourceBarrier または Barrier)。
struct GpuBarrierTally {
    uint32_t transitions = 0; ///< 状態 (レイアウト) の切り替え。
    uint32_t aliasing = 0; ///< ヒープの同じ領域を使う別の資源への切り替え。Enhanced Barriers では切り替えのあるパスごとに全体の同期 1 本。
    uint32_t uav = 0; ///< UAV の書き込みの順序づけと、加速構造の構築の完了待ち。
    uint32_t discards = 0; ///< 領域を引き継いだ描画先・深度の中身の破棄 (初期化)。
    uint32_t calls = 0; ///< バリアを出した API の呼び出し回数。

    /// @brief 全項目が等しいかを比較する。
    bool operator==(const GpuBarrierTally&) const = default;
};

/// @brief 1 フレームのバリアの数。描画グラフが計画で決めたものと、グラフの外で状態の追跡が決めたものを分けて数える。
struct GpuBarrierStats {
    bool available = false; ///< バックエンドが数えたか。
    bool enhanced = false; ///< Enhanced Barriers で出したか。false は従来の ResourceBarrier。
    GpuBarrierTally graph; ///< 描画グラフの計画から出したもの。
    GpuBarrierTally outside; ///< グラフの外 (UI・ImGui・アップロード・グラフの外のパス) で、束縛のたびに状態の追跡が出したもの。
    uint32_t undeclaredUses = 0; ///< グラフが状態を決めている資源を、計画と違う使い方で束縛した回数 (申告漏れ)。0 であること。
};

/// @note 最後に完了した物理フレーム一件だけを表し、複数フレームのパスを混ぜない。
/// @note complete は要求したビュー内パス区間の完全性であり、GPU フレーム全体の測定完了ではない。
/// @note totalGpuMs は描画キューのコマンドリストの実行時間の合計で、パスの外 (ImGui・転送) も含む。リスト間の待ちと別キューは含まない。
/// @note AS 準備・別キュー時間は未計測。パス時間の合計をそれらの代用にしない。
struct GpuProfilerSnapshot {
    bool supported = false;  ///< バックエンドが GPU 計測に対応しているか。
    bool available = false;  ///< 結果を取得できたか。
    bool complete = false;  ///< フレームの全パスの結果が揃ったか。
    uint64_t physicalFrameSerial = 0;  ///< 物理フレームの通し番号。
    uint64_t deviceEpoch = 0;  ///< デバイスの世代。
    uint32_t recordedPassCount = 0;  ///< 記録したパスの数。
    uint32_t droppedPassCount = 0;  ///< 上限超過などで記録できなかったパスの数。
    bool totalGpuTimeAvailable = false;  ///< 描画キューの実行時間の合計を取得できたか。
    double totalGpuMs = 0.0;  ///< 描画キューがこのフレームの実行に使った時間 [ms]。
    bool preparationGpuTimeAvailable = false;  ///< 準備処理の GPU 時間を取得できたか。
    bool perQueueGpuTimeAvailable = false;  ///< キューごとの GPU 時間を取得できたか。
    std::vector<GpuPassProfile> passes;  ///< パスごとの計測結果。
    GpuBarrierStats barriers;  ///< このフレームに出したバリアの数。
};

} // namespace fbzz::renderer
