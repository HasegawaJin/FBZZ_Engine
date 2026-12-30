/// @file    DX12CheckResult.hpp
/// @brief   DX12Context とその部品 (FrameSync・SwapChain・DescriptorHeaps・UploadQueue) が共有する、HRESULT の検査とログ。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include "DX12DeviceRemovedReport.hpp"
#include <Core/Logger/Logger.hpp>
#include <d3d12.h>

namespace fbzz::renderer::dx12_context_detail {

/// @brief HRESULT が成功かを調べ、失敗なら操作名つきでエラーログへ出す。
/// @param[in] result 検査する戻り値。
/// @param[in] operation ログへ出す操作名。
/// @return 成功なら true。
inline bool CheckResult(HRESULT result, const char* operation)
{
    if (SUCCEEDED(result)) {
        return true;
    }
    FBZZ_LOG_ERROR("DX12Context: %s failed (HRESULT=0x%08X)", operation,
                   static_cast<unsigned int>(result));
    return false;
}

/// @brief HRESULT を調べ、失敗の原因がデバイスの消失なら、GPU がどこで止まったかもログへ出す。
/// @param[in] result 検査する戻り値。
/// @param[in] operation ログへ出す操作名。
/// @param[in] device 操作に使ったデバイス。nullptr なら結果だけを調べる。
/// @return 成功なら true。
inline bool CheckResult(HRESULT result, const char* operation, ID3D12Device* device)
{
    if (CheckResult(result, operation)) {
        return true;
    }
    static_cast<void>(dred::ReportIfDeviceRemoved(device, operation));
    return false;
}

} // namespace fbzz::renderer::dx12_context_detail
