/// @file    DX12ContextSupport.hpp
/// @brief   DX12Context の複数の実装ファイルが共有する、結果の検査と PIX イベントの発行。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include "DX12Context.hpp"
#include <Core/Logger/Logger.hpp>
#include <pix3.h>
#include <cstdint>
#include <string>

namespace fbzz::renderer::dx12_context_detail {

/// @note GPU 用のオーバーロードは CPU スコープも記録する。CPU イベントを別に足すとスタックで重複する。
/// @see https://devblogs.microsoft.com/pix/winpixeventruntime/ Official CPU/GPU event pairing.
inline void EmitPixEvent(ID3D12GraphicsCommandList* commands, bool begin,
                  uint64_t color, const std::string& name)
{
    if (begin) {
        PIXBeginEvent(commands, color, "%s", name.c_str());
    }
    else {
        PIXEndEvent(commands);
    }
}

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
