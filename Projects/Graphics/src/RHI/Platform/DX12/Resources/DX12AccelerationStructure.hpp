/// @file    DX12AccelerationStructure.hpp
/// @brief   不変の DXR 加速構造を保持し、DIRECT キューに構築を記録する。
/// @author  Hasegawa Jin
/// @date    2026-09-30
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/RHI/Resources/AccelerationStructure.hpp>
#include <d3d12.h>
#include <wrl/client.h>

namespace fbzz::renderer {

class DX12Context;
class DX12StateTracker;
class DX12UploadArena;
class ResourceManager;

class DX12AccelerationStructure final : public IAccelerationStructure {
public:
    FBZZ_GRAPHICS_API ~DX12AccelerationStructure() override;
    FBZZ_GRAPHICS_API bool Init(DX12Context& context, DX12StateTracker& tracker,
              const AccelerationStructureDesc& desc, ResourceManager& resources);
    FBZZ_GRAPHICS_API bool Build(ID3D12GraphicsCommandList4& commands, DX12UploadArena& arena,
               ResourceManager& resources);
    AccelerationStructureKind GetKind() const override { return m_desc.kind; }
    size_t GetSize() const override { return m_size; }
    bool IsBuilt() const override { return m_built; }
    FBZZ_GRAPHICS_API uint32_t GetBindlessIndex() const override;
    FBZZ_GRAPHICS_API void SetDebugName(std::string_view name) override;
    ID3D12Resource* GetResource() const { return m_result.Get(); }

private:
    FBZZ_GRAPHICS_API bool ResolveGeometry(ResourceManager& resources, DX12UploadArena* arena,
                         std::vector<D3D12_RAYTRACING_GEOMETRY_DESC>& geometry) const;
    FBZZ_GRAPHICS_API bool ResolveInstances(ResourceManager& resources,
                          std::vector<D3D12_RAYTRACING_INSTANCE_DESC>& instances,
                          bool requireBuilt) const;
    AccelerationStructureDesc m_desc;  ///< 構築時に渡された記述。
    DX12Context* m_context = nullptr;  ///< 所有しない DX12 コンテキスト。
    DX12StateTracker* m_tracker = nullptr;  ///< 所有しないリソース状態トラッカー。
    Microsoft::WRL::ComPtr<ID3D12Resource> m_result;  ///< 加速構造の結果バッファ。
    Microsoft::WRL::ComPtr<ID3D12Resource> m_scratch;  ///< 構築に使う作業用バッファ。
    /// @note A TLAS owns references to its BLAS storage through the last TLAS use fence.
    std::vector<Microsoft::WRL::ComPtr<ID3D12Resource>> m_bottomLevels;
    uint32_t m_bindlessIndex = UINT32_MAX;  ///< bindless の SRV 番号。
    size_t m_size = 0;  ///< 結果バッファのサイズ [byte]。
    bool m_built = false;  ///< 構築済みか。
};

}
