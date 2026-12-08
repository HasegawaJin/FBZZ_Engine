/// @file    DX12ConstantBuffer.hpp
/// @brief   Submit 時点の GPU 仮想アドレスを保持する DirectX 12 定数バッファ。
/// @author  Hasegawa Jin
/// @date    2026-07-15
#pragma once
#include <Graphics/Api.hpp>

#include <Graphics/RHI/Resources/Buffers/IConstantBuffer.hpp>
#include <d3d12.h>
#include <vector>

namespace fbzz::renderer {

class DX12UploadArena;

class DX12ConstantBuffer final : public IConstantBuffer {
public:
    FBZZ_GRAPHICS_API bool Init(DX12UploadArena* arena, size_t sizeBytes);
    FBZZ_GRAPHICS_API void Update(const void* data, size_t sizeBytes) override;
    size_t GetSize() const override { return m_size; }
    /// @note 現在のフレーム用UploadArenaへCPU側の最新値を転送し、Root CBVアドレスを返す。
    FBZZ_GRAPHICS_API D3D12_GPU_VIRTUAL_ADDRESS PrepareForSubmit();

private:
    DX12UploadArena* m_arena = nullptr;  ///< 所有しないアップロードアリーナ。
    size_t m_size = 0;  ///< 定数バッファのサイズ [byte]。
    std::vector<uint8_t> m_cpuData;  ///< CPU 側の内容。
    bool m_hasData = false;  ///< 内容が書き込まれたか。

    /// @note 同一フレーム内で内容が変わっていなければ、前回配られたスライスを使い回す。
    /// @note Submit ごとに束縛中の全 CB を再確保+全域 memcpy していたため、Camera/Light/Shadow の
    /// @note       ようにパス全体で不変な CB まで毎ドロー転送していた (GBuffer で約 1.8KB/draw)。値が
    /// @note       変わっていなければ GPU 側のスライスも有効なので、アドレスだけ返せばよい。
    /// @note アリーナはフレーム開始でオフセットを巻き戻すため、必ず世代を照合すること。
    D3D12_GPU_VIRTUAL_ADDRESS m_cachedGpuAddress = 0;
    uint64_t m_cachedArenaEpoch = 0;  ///< m_cachedGpuAddress を配ったアリーナの世代。
    bool m_dirty = true;  ///< 内容が変わり、アリーナへ再配布が要るか。
};

} // namespace fbzz::renderer
