/// @file    DX12GpuProfiler.hpp
/// @brief   DirectX 12 の GPU タイムスタンプ計測 (クエリヒープ・読み戻し・台帳) と、パス/ビュー/フレームの PIX マーカー。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Api.hpp>

#include <Graphics/RHI/Diagnostics/GpuProfilerLedger.hpp>
#include <cstdint>
#include <d3d12.h>
#include <string>
#include <vector>
#include <wrl/client.h>
#include "DX12FrameSync.hpp"

namespace fbzz::renderer {

/// @brief GPU の区間時間を、フレームの提出フェンスに結び付けて計測する。DX12Renderer の部品の 1 つ。
/// @note 持つもの: タイムスタンプのクエリヒープ、読み戻しバッファ、GpuProfilerLedger (パスと提出フェンスの対応)、
/// @note       物理フレームの通し番号とデバイス世代、フレーム・ビュー・パスの PIX イベントのトークン。
/// @note PIX トークンを同居させる理由: パスの開始・終了は PIX スコープとタイムスタンプを同じ呼び出しで記録し、
/// @note       タイムスタンプを取れない構成でも PIX にパス名を残すため、両者の状態遷移が揃っている必要がある。
/// @note リストの記録・提出は DX12FrameSync を借用する。DX12Renderer が他の部品 (PSO 解決など) との順序を組む。
/// @note 実デバイスのクエリヒープが要るため、GPU なしの単体テストは無い (台帳の規則は GpuProfilerLedger のテストが検証する)。
/// @note 描画スレッド専用。
class DX12GpuProfiler final : private IGraphicsListObserver {
public:
    DX12GpuProfiler() = default;

    /// @brief クエリヒープと読み戻しバッファを作り、デバイスの世代を割り当てて台帳を初期化する。
    /// @param[in] device 作成に使うデバイス。借用し、Shutdown まで生存していること。
    /// @param[in] frameSync リスト・キュー・フェンスの借用元。Shutdown まで生存していること。
    /// @return 計測できる状態なら true。false でも描画は動く (台帳は非対応として初期化する)。
    FBZZ_GRAPHICS_API bool Initialize(ID3D12Device* device, DX12FrameSync& frameSync);
    /// @brief 読み戻しバッファを Unmap してヒープを手放し、台帳を非対応へ戻す。冪等。
    FBZZ_GRAPHICS_API void Shutdown();

    /// @name フレーム
    /// @{
    /// @brief 物理フレームの計測を始める。前フレームのクエリを回収し、フレーム用の PIX イベントを開く。
    /// @pre スロットのフェンス待機が済み、フレーム用リストが開いていること。
    FBZZ_GRAPHICS_API void BeginFrame();
    /// @brief 計測中なら Resolve を記録し、開いている PIX イベントを内側から閉じる。リストを閉じる前に呼ぶ。
    FBZZ_GRAPHICS_API void EndFrameRecording();
    /// @brief フレームの最終提出が済んだ後に、台帳へ提出フェンスを結び付ける。
    /// @param[in] submittedFence 最終提出のフェンス値。0 は提出なし。
    /// @param[in] barriers このフレームに出したバリアの数。完了したフレームの計測結果と一緒に公開する。
    FBZZ_GRAPHICS_API void OnFrameSubmitted(uint64_t submittedFence, const GpuBarrierStats& barriers);
    /// @brief 完了したフェンスの読み戻しを台帳へ回収する。
    FBZZ_GRAPHICS_API void Collect();
    /// @}

    /// @name パスとビュー
    /// @{
    FBZZ_GRAPHICS_API void BeginPass(const char* name);
    FBZZ_GRAPHICS_API void EndPass(const char* name);
    /// @return PIX のビューが開いていれば true (タイムスタンプを取れなくても呼び出し側はパス名を記録できる)。
    FBZZ_GRAPHICS_API bool BeginView(const GpuProfilerViewMetadata& metadata);
    FBZZ_GRAPHICS_API void EndView();
    /// @}

    [[nodiscard]] const std::vector<GpuPassProfile>& GetResults() const { return m_ledger.GetSnapshot().passes; }
    [[nodiscard]] const GpuProfilerSnapshot& GetSnapshot() const { return m_ledger.GetSnapshot(); }
    /// @return 現在のビュー名。Compute の PIX イベントにも記録する。
    [[nodiscard]] const std::string& GetViewName() const { return m_pixViewName; }
    /// @return 最後に BeginFrame で割り当てたフレームスロット。Present 後にフレームの添字が進んでも、そのフレームの診断に使える。
    [[nodiscard]] uint32_t GetFrameSlot() const { return m_frameSlot; }
    /// @return 物理フレームの通し番号。診断ログのフレーム番号に使う。
    [[nodiscard]] uint64_t GetPhysicalFrameSerial() const { return m_physicalFrameSerial; }

private:
    static constexpr uint32_t MAX_PASSES = GpuProfilerLedger::MAX_PASSES;  ///< 1 フレームで記録できるパスの上限。
    /// @brief 今の描画リストの末尾に時刻を記録する。
    void OnGraphicsListClosing() override;
    /// @brief 開き直した描画リストの先頭に時刻を記録する。
    void OnGraphicsListReopened() override;
    /// @brief 記録した GPU タイムスタンプを、フレームの最終提出で読み戻せるようにする。
    void ResolveFrameTimestamps();
    bool CreateQueryResources();

    ID3D12Device* m_device = nullptr; ///< 借用したデバイス。所有は DX12Context。
    DX12FrameSync* m_frameSync = nullptr; ///< リスト・キュー・フェンスの借用元。所有は DX12Context。
    Microsoft::WRL::ComPtr<ID3D12QueryHeap> m_queryHeap; ///< フレームスロットごとの GPU タイムスタンプを記録するヒープ。
    Microsoft::WRL::ComPtr<ID3D12Resource> m_readback; ///< クエリ結果を CPU へ読み戻すバッファ。
    uint64_t* m_mappedTimestamps = nullptr; ///< 読み戻しバッファを Map した先頭。Shutdown で Unmap する。
    uint64_t m_timestampFrequency = 0; ///< 描画キューのタイムスタンプ周波数 [Hz]。0 は計測不可。
    GpuProfilerLedger m_ledger{DX12FrameSync::FRAME_COUNT}; ///< タイムスタンプと描画パスの対応、回収に使う提出フェンスを保持する。
    uint32_t m_frameSlot = 0; ///< 計測中の物理フレームに割り当てたクエリスロット。
    uint64_t m_physicalFrameSerial = 0; ///< このデバイスで記録を始めた物理フレームの通し番号。
    uint64_t m_deviceEpoch = 0; ///< 計測結果を識別するために初期化ごとに割り当てるデバイスの世代。
    uint64_t m_passListSerial = 0; ///< パスの開始クエリを記録した描画コマンドリストの世代。
    bool m_recording = false; ///< 現在の物理フレームでタイムスタンプを記録しているか。
    bool m_submitPending = false; ///< EndFrameRecording で計測中だったため、提出後に台帳へフェンスを結び付ける必要があるか。
    uint64_t m_pixFrameToken = 0; ///< PIX フレームイベントを閉じるトークン。0 はイベントなし。
    uint64_t m_pixViewToken = 0; ///< PIX ビューイベントを閉じるトークン。0 はイベントなし。
    uint64_t m_pixPassToken = 0; ///< PIX パスイベントを閉じるトークン。0 はイベントなし。
    std::string m_pixViewName; ///< 現在のビュー名。Compute の PIX イベントにも記録する。
};

} // namespace fbzz::renderer
