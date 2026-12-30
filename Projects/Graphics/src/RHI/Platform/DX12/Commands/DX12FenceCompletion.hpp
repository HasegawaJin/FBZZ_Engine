/// @file    DX12FenceCompletion.hpp
/// @brief   正常完了とデバイス削除を区別して、投入済みの GPU 作業を待つ。
/// @author  Hasegawa Jin
/// @date    2026-11-28
#pragma once
#include "../DX12DeviceRemovedReport.hpp"
#include <Core/Logger/Logger.hpp>
#include <Graphics/RHI/Resources/Textures/UploadStatus.hpp>
#include <d3d12.h>
#include <wrl/client.h>

namespace fbzz::renderer {

/// @brief デバイス削除の通知値を、フェンスの正常な進行から区別する。
/// @see https://learn.microsoft.com/en-us/windows/win32/api/d3d12/nf-d3d12-id3d12fence-getcompletedvalue ID3D12Fence::GetCompletedValue
inline UploadStatus ClassifyFenceValue(uint64_t completed, uint64_t target)
{
    if (completed == UINT64_MAX) {
        return UploadStatus::FAILED;
    }
    return completed >= target ? UploadStatus::COMPLETE : UploadStatus::PENDING;
}

/// @brief 待っていたフェンスのデバイスが失われていれば、GPU がどこで止まったかをログへ出す。
inline void ReportLostFenceDevice(ID3D12Fence& fence)
{
    Microsoft::WRL::ComPtr<ID3D12Device> device;
    if (SUCCEEDED(fence.GetDevice(IID_PPV_ARGS(&device)))) {
        static_cast<void>(dred::ReportIfDeviceRemoved(device.Get(), "a submitted fence wait"));
    }
}

/// @brief Signal 済みの値を同期的に待つ。デバイス削除・待機失敗では false を返す。
/// @see https://learn.microsoft.com/en-us/windows/win32/api/d3d12/nf-d3d12-id3d12fence-seteventoncompletion ID3D12Fence::SetEventOnCompletion
inline bool WaitForSubmittedFence(ID3D12Fence& fence, uint64_t target)
{
    const auto status = ClassifyFenceValue(fence.GetCompletedValue(), target);
    if (status == UploadStatus::COMPLETE) {
        return true;
    }
    if (status == UploadStatus::FAILED) {
        ReportLostFenceDevice(fence);
        return false;
    }

    // null イベントの同期呼び出しなら、登録失敗後に未通知のイベントを待つ経路がない。
    const HRESULT result = fence.SetEventOnCompletion(target, nullptr);
    if (FAILED(result)) {
        FBZZ_LOG_ERROR("DX12: failed to wait for the submitted fence (HRESULT=0x%08X)", static_cast<unsigned>(result));
        // カーネルのイベント割り当て失敗時も、投入済みの仕事が資源に触れなくなるまで所有を保つ。
        while (ClassifyFenceValue(fence.GetCompletedValue(), target) == UploadStatus::PENDING) {
            Sleep(1);
        }
        return false;
    }
    if (ClassifyFenceValue(fence.GetCompletedValue(), target) != UploadStatus::COMPLETE) {
        ReportLostFenceDevice(fence);
        return false;
    }
    return true;
}

} // namespace fbzz::renderer
