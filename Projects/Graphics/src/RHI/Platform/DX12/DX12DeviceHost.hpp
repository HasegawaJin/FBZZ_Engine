/// @file    DX12DeviceHost.hpp
/// @brief   DXGI ファクトリーと D3D12 デバイスの作成・機能判定・検証メッセージの受け取りを担い、終了時に最後に手放す。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Api.hpp>

#include "DX12DeviceFeatures.hpp"
#include "DX12ValidationMessages.hpp"

#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

namespace fbzz::renderer {

/// @brief GPU (アダプター) の選択、デバイスの作成、機能判定、検証メッセージの受け取りをまとめる。
/// @note DX12Context が最初に初期化し、最後に終了する。ほかの部品はデバイスを借用するだけで、所有しない。
/// @note 描画スレッド専用。
class DX12DeviceHost final {
public:
    /// @brief DXGI ファクトリーと D3D12 デバイスを作り、必須の機能 (SM 6.8・bindless など) を満たすか確認する。
    /// @return 作成と検証に成功したら true。
    [[nodiscard]] FBZZ_GRAPHICS_API bool Initialize();
    /// @brief 検証メッセージの受け取りを止め、デバイスとファクトリーを手放す。冪等。
    /// @pre 他の部品が自分の GPU 資源を手放していること。
    FBZZ_GRAPHICS_API void Shutdown();

    [[nodiscard]] IDXGIFactory6* GetFactory() const { return m_factory.Get(); }
    [[nodiscard]] ID3D12Device* GetDevice() const { return m_device.Get(); }
    [[nodiscard]] const DX12DeviceFeatures& GetFeatures() const { return m_features; }

private:
    bool CreateFactory();
    bool CreateDevice();
    void LogRuntimeAndDriver();

    Microsoft::WRL::ComPtr<IDXGIFactory6> m_factory; ///< デバイスとスワップチェーンの作成元。最後に手放す。
    Microsoft::WRL::ComPtr<ID3D12Device> m_device; ///< 全部品が借用するデバイス。部品が GPU 資源を手放した後に手放す。
    DX12DeviceFeatures m_features; ///< デバイスが対応する機能の段階。
    DX12ValidationMessages m_validationMessages; ///< 検証メッセージの受け口。デバイスより先に手放す。
};

} // namespace fbzz::renderer
