/// @file    DX12StructuredBuffer.hpp
/// @brief   StructuredBuffer / RWStructuredBuffer のDirectX 12実装。
/// @author  Hasegawa Jin
/// @date    2026-07-15
#pragma once
#include <Graphics/Api.hpp>

#include <Graphics/RHI/Resources/Buffers/IStructuredBuffer.hpp>
#include <d3d12.h>
#include <wrl/client.h>

namespace fbzz::renderer {

class DX12Context;
class DX12StateTracker;

/// @brief DX12StructuredBuffer の置き場所と更新方法の種類。
enum class DX12StructuredBufferKind {
    UPLOAD,             ///< CPU が毎フレーム書き換える UPLOAD ヒープのバッファ。Map したままにする。
    GPU_LOCAL_READ_ONLY, ///< 作成後は変わらない DEFAULT ヒープの読み取り専用バッファ。
    READ_WRITE,         ///< コンピュートシェーダーが書き込める DEFAULT ヒープのバッファ (UAV あり)。
};

class DX12StructuredBuffer final : public IStructuredBuffer {
public:
    FBZZ_GRAPHICS_API ~DX12StructuredBuffer() override;
    FBZZ_GRAPHICS_API bool Init(DX12Context* context, DX12StateTracker* tracker, const void* data,
              uint32_t elementCount, uint32_t stride, DX12StructuredBufferKind kind);
    FBZZ_GRAPHICS_API void Update(const void* data, size_t sizeBytes) override;
    FBZZ_GRAPHICS_API bool UpdateRegion(const void* data, size_t sizeBytes, size_t offsetBytes) override;
    FBZZ_GRAPHICS_API bool UpdateRows(const void* data, size_t rowBytes, size_t rowCount,
        size_t destinationPitch, size_t offsetBytes) override;
    uint32_t GetElementCount() const override { return m_elementCount; }
    uint32_t GetStride() const override { return m_stride; }
    size_t GetSize() const override { return static_cast<size_t>(m_elementCount) * m_stride; }
    ID3D12Resource* GetResource() const { return m_resource.Get(); }
    FBZZ_GRAPHICS_API D3D12_CPU_DESCRIPTOR_HANDLE GetSrv() const;
    FBZZ_GRAPHICS_API D3D12_CPU_DESCRIPTOR_HANDLE GetUav() const;

    /// @brief 永続 bindless ディスクリプタの添字 (SRV)。初回呼び出しで確保して発行する。
    /// @note 遅延発行の理由と GPU 実行中に書ける理由は DX12Texture::GetBindlessIndex と同じ。
    /// @see  Docs/design/bindless.md
    FBZZ_GRAPHICS_API uint32_t GetBindlessIndex() const override;

    /// @brief UAV 側の永続 bindless 添字。読み取り専用で作られたバッファは INVALID を返す。
    FBZZ_GRAPHICS_API uint32_t GetBindlessUavIndex() const override;
    FBZZ_GRAPHICS_API void SetDebugName(std::string_view name) override;

private:
    DX12StateTracker* m_tracker = nullptr;  ///< 所有しないリソース状態トラッカー。
    DX12Context* m_context = nullptr;  ///< 所有しない DX12 コンテキスト。
    Microsoft::WRL::ComPtr<ID3D12Resource> m_resource;  ///< GPU 側のバッファ資源。
    uint32_t m_srvCpuIndex = INVALID_BINDLESS_INDEX;  ///< SRV の CPU 側記述子の番号。
    uint32_t m_uavCpuIndex = INVALID_BINDLESS_INDEX;  ///< UAV の CPU 側記述子の番号。
    uint8_t* m_mapped = nullptr;  ///< CPU から直接書けるときのマップ済みアドレス。
    uint32_t m_elementCount = 0;  ///< 要素数。
    uint32_t m_stride = 0;  ///< 要素 1 個のバイト数。
    bool m_readWrite = false;  ///< GPU から書き込めるか。
    /// @note DEFAULT Heap 上の immutable SRV。生成時の upload 後は CPU Update を受け付けない。
    bool m_gpuLocalReadOnly = false;
    /// @note 下の 2 つの mutable は、bindless 添字を初回参照まで確保しない遅延初期化のキャッシュ。
    /// @note       確保後の添字は資源の寿命の間変わらないので、const の GetBindless*Index が返す値は呼び出しごとに変わらない。
    /// @note       描画スレッド専用 (スロットの確保元 DX12DescriptorHeaps がスレッド安全でないため)。
    mutable uint32_t m_bindlessIndex = INVALID_BINDLESS_INDEX; ///< 永続 bindless 枠 (SRV)。初回参照で確保する。
    mutable uint32_t m_bindlessUavIndex = INVALID_BINDLESS_INDEX;  ///< 永続 bindless 枠 (UAV)。初回参照で確保する。
};

} // namespace fbzz::renderer
