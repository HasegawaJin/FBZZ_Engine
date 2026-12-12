/// @file    DX12FrameDiagnostics.hpp
/// @brief   DirectX 12 の描画器のフレームごとの記録件数・束縛の計測値と、その診断出力。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/RHI/Diagnostics/GpuProfiler.hpp>

#include <cstdint>

namespace fbzz::renderer {

class DX12UploadArena;

/// @brief フレームごとの記録件数と b14 束縛の計測値を持ち、フレーム終了時に警告・JSON として出す。
/// @note 描画スレッドだけが読み書きする。描画・Compute の記録部品が数え、DX12Renderer が Reset と Report を呼ぶ。
struct DX12FrameDiagnostics {
    bool bindingFusionEnabled = false; ///< 一度の走査で描画用資源の遷移と添字取得を行うか。
    bool bindingDiagnostics = false; ///< 描画用ディスクリプタ束縛の計測とログ出力を有効にするか。
    bool barrierDiagnostics = false; ///< フレームごとのバリアの数を 1 行の JSON で出すか (環境変数 FBZZ_DX12_BARRIER_DIAGNOSTICS=1)。
    uint64_t bindingDraws = 0; ///< 今フレームで描画用 b14 の準備に入った回数。
    uint64_t bindingUploads = 0; ///< 実データを持つ描画用 b14 を転送した回数。
    uint64_t emptyBindingReuses = 0; ///< 全スロットが未使用のため共通の b14 を使った回数。
    uint64_t bindingFailures = 0; ///< 描画用 b14 を束縛できなかった回数。
    uint64_t recordedDraws = 0; ///< 今フレームのグラフィクスリストへ記録した直接・間接描画命令の数。
    uint64_t recordedDispatches = 0; ///< 今フレームに TryDispatch から記録した Compute 命令の数。
    uint64_t rejectedDrawPreparations = 0; ///< 定数・添字・頂点入力の準備に失敗し記録を取りやめた描画数。
    uint64_t rejectedDispatchPreparations = 0; ///< 定数または添字の準備に失敗し記録を取りやめた Dispatch 数。
    uint64_t bindingResourceOwner = 0; ///< フレーム内の最初の描画が参照した資源管理元の ID。
    uint64_t bindingResourceFrame = 0; ///< フレーム内の最初の描画が参照した資源管理元のフレーム番号。
    bool bindingResourceCoherent = true; ///< 今までの描画が同じ管理元と資源フレームを参照しているか。
    double bindingSectionMs = 0; ///< 今フレームの描画で添字の収集と束縛に費やした時間 [ms]。

    /// @brief 環境変数から束縛の診断設定を読む。Init で 1 回だけ呼ぶ。
    void Configure();
    /// @brief フレームごとのカウンターをすべて 0 に戻す。設定 (fusion・診断の有効) は変えない。
    void ResetFrame();
    /// @brief フレーム終了時に、準備の失敗があれば警告し、診断モードなら束縛の統計を 1 行の JSON で出す。
    /// @param[in] uploadArena 使用量を読む転送領域。
    /// @param[in] frameIndex 使用量を参照する転送領域のフレームスロット番号。
    /// @param[in] physicalFrameSerial 計測ツールが追跡する物理フレーム番号。
    void Report(const DX12UploadArena& uploadArena, uint32_t frameIndex, uint64_t physicalFrameSerial) const;
    /// @brief 診断モードなら、フレームのバリアの数 (グラフ由来とグラフ外、種類ごと) を 1 行の JSON で出す。
    /// @param[in] barriers 状態の追跡 (DX12StateTracker) が数えたこのフレームの数。
    /// @param[in] physicalFrameSerial 計測ツールが追跡する物理フレーム番号。
    void ReportBarriers(const GpuBarrierStats& barriers, uint64_t physicalFrameSerial) const;
};

} // namespace fbzz::renderer
