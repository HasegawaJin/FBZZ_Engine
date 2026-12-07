/// @file    DX12CheckResult.hpp
/// @brief   DX12Context とその部品 (FrameSync・SwapChain・DescriptorHeaps・UploadQueue) が共有する、HRESULT の検査とログ。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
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
    FBZZ_LOG_ERROR("DX12Context: %s に失敗しました (HRESULT=0x%08X)", operation,
                   static_cast<unsigned int>(result));
    return false;
}

} // namespace fbzz::renderer::dx12_context_detail
