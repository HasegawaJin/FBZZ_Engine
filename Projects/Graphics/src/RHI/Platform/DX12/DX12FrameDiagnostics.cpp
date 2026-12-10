/// @file    DX12FrameDiagnostics.cpp
/// @brief   DirectX 12 の描画器のフレームごとの記録件数・束縛の計測値と、その診断出力。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "DX12FrameDiagnostics.hpp"

#include "Commands/DX12UploadArena.hpp"
#include <Core/Logger/Logger.hpp>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace fbzz::renderer {

void DX12FrameDiagnostics::Configure()
{
    // 環境変数から、リソース束縛 (シェーダーへ渡す資源の設定) の診断オプションを読む。
    // 開発中に性能や挙動を調べるためのスイッチで、通常は何も設定しなくてよい。
    // 既定では束縛の走査をまとめる最適化 (fusion) を有効、診断出力を無効にする。
    bindingFusionEnabled = true;
    bindingDiagnostics = false;
    if (const char* mode = std::getenv("FBZZ_DX12_BINDING_SCAN_FUSION")) {
        bindingFusionEnabled = std::strcmp(mode, "1") == 0;
    }
    if (const char* diagnostic = std::getenv("FBZZ_DX12_BINDLESS_INDICES_DIAGNOSTICS")) {
        bindingDiagnostics = std::strcmp(diagnostic, "1") == 0;
    }
    if (std::getenv("FBZZ_DX12_BINDING_SCAN_FUSION") || bindingDiagnostics) {
        std::fprintf(stderr, "DX12_BINDING_SCAN_CONFIG fused=%u diagnostic=%u\n",
            static_cast<unsigned>(bindingFusionEnabled), static_cast<unsigned>(bindingDiagnostics));
    }
}
void DX12FrameDiagnostics::ResetFrame()
{
    // フレームごとの診断カウンター (描画数・転送数・失敗数など) をすべて 0 に戻す。
    bindingDraws = 0;
    bindingUploads = 0;
    emptyBindingReuses = 0;
    bindingFailures = 0;
    rejectedDrawPreparations = 0;
    rejectedDispatchPreparations = 0;
    recordedDraws = 0;
    recordedDispatches = 0;
    bindingResourceOwner = 0;
    bindingResourceFrame = 0;
    bindingResourceCoherent = true;
    bindingSectionMs = 0;
}
void DX12FrameDiagnostics::Report(const DX12UploadArena& uploadArena, uint32_t frameIndex, uint64_t physicalFrameSerial) const
{
    // フレーム終了時に診断情報を出す。アップロード領域の不足などの失敗があれば警告し、診断モードなら束縛の統計を 1 行の JSON で出す。
    const auto usage = uploadArena.GetFrameUsage(frameIndex);
    // アップロード領域が足りず確保に失敗した、または描画・ディスパッチの準備を断ったフレームでは、原因調査のために数値を警告に出す。
    const bool hasPreparationFailures = usage.failedAllocations != 0
        || rejectedDrawPreparations != 0 || rejectedDispatchPreparations != 0;
    if (hasPreparationFailures) {
        FBZZ_LOG_WARN("DX12 Upload: recordedDraws=%llu recordedDispatches=%llu rejectedDraws=%llu "
                      "rejectedDispatches=%llu failedAllocations=%zu "
                      "failedRequestBytes=%zu largestFailedRequestBytes=%zu usedBytes=%zu committedBytes=%zu",
                      static_cast<unsigned long long>(recordedDraws), static_cast<unsigned long long>(recordedDispatches),
                      static_cast<unsigned long long>(rejectedDrawPreparations),
                      static_cast<unsigned long long>(rejectedDispatchPreparations), usage.failedAllocations,
                      usage.failedRequestBytes, usage.largestFailedRequestBytes, usage.usedBytes, usage.committedBytes);
    }
    // 診断モードでなければここまで。
    if (!bindingDiagnostics) {
        return;
    }

    // 計測ツールが追跡するフレーム番号と、束縛の訪問・再利用・転送量を一行に出す。
    std::fprintf(stderr, "DX12_BINDING_SCAN_JSON {\"frame\":%llu,\"resourceOwner\":%llu,"
        "\"observedResourceFrame\":%llu,\"resourceCoherent\":%s,\"fused\":%s,\"visits\":%llu,"
        "\"uploads\":%llu,\"emptyReuses\":%llu,\"failures\":%llu,\"bindingSectionMs\":%.9f,"
        "\"uploadPagesUsed\":%zu,\"uploadResidentPages\":%zu,\"uploadUsedBytes\":%zu,"
        "\"uploadCommittedBytes\":%zu,\"failedAllocations\":%zu,\"failedRequestBytes\":%zu,"
        "\"recordedDraws\":%llu,\"recordedDispatches\":%llu,\"rejectedDraws\":%llu,\"rejectedDispatches\":%llu}\n",
        static_cast<unsigned long long>(physicalFrameSerial), static_cast<unsigned long long>(bindingResourceOwner),
        static_cast<unsigned long long>(bindingResourceFrame), bindingResourceCoherent ? "true" : "false",
        bindingFusionEnabled ? "true" : "false", static_cast<unsigned long long>(bindingDraws),
        static_cast<unsigned long long>(bindingUploads), static_cast<unsigned long long>(emptyBindingReuses),
        static_cast<unsigned long long>(bindingFailures), bindingSectionMs, usage.pagesUsed, usage.residentPages,
        usage.usedBytes, usage.committedBytes, usage.failedAllocations, usage.failedRequestBytes,
        static_cast<unsigned long long>(recordedDraws), static_cast<unsigned long long>(recordedDispatches),
        static_cast<unsigned long long>(rejectedDrawPreparations),
        static_cast<unsigned long long>(rejectedDispatchPreparations));
}

} // namespace fbzz::renderer
