/// @file    DX12DeviceFeatures.hpp
/// @brief   D3D12 デバイスが対応する機能の段階 (Shader Model・DXR・Mesh Shader・Resource Binding・Resource Heap・Enhanced Barriers・View Instancing) の照会結果と、必須機能の検証。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Api.hpp>

#include <d3d12.h>

namespace fbzz::renderer {

/// @brief デバイスの機能判定をまとめた値。DX12DeviceHost がデバイス作成直後に Query し、以後は読み取り専用で共有する。
/// @note DXIL / DXR パス選択に使う実機 capability。シェーダーマクロだけで対応可否を決めない。
class DX12DeviceFeatures final {
public:
    /// @brief デバイスへ機能を照会し、各段階を記録する。
    /// @param[in] device 照会先のデバイス。
    FBZZ_GRAPHICS_API void Query(ID3D12Device* device);
    /// @brief 調べた機能をログに残し、このエンジンが必須とする機能 (SM 6.8・bindless) を満たすかを返す。
    /// @return 必須機能をすべて満たせば true。
    [[nodiscard]] FBZZ_GRAPHICS_API bool ValidateRequired() const;
    /// @brief 照会結果を未対応の状態へ戻す。
    void Reset() { *this = DX12DeviceFeatures{}; }

    D3D_SHADER_MODEL GetHighestShaderModel() const { return m_highestShaderModel; }
    D3D12_RAYTRACING_TIER GetRaytracingTier() const { return m_raytracingTier; }
    D3D12_VIEW_INSTANCING_TIER GetViewInstancingTier() const { return m_viewInstancingTier; }
    /// @brief DXGI Options7 で取得した Mesh Shader Tier。
    D3D12_MESH_SHADER_TIER GetMeshShaderTier() const { return m_meshShaderTier; }
    /// @brief リソースヒープの機能レベル。Tier 2 なら描画先・深度・バッファを 1 つのヒープへ混在して置ける (Tier 1 は種類ごとにヒープを分ける)。
    /// @note 一時資源を 1 つの大きなヒープへ置いて使い回す設計 (Design-TransientBarriers.md §1-2) の分岐に使う。今は照会してログに残すだけで、振る舞いは変えない。
    /// @see https://learn.microsoft.com/en-us/windows/win32/api/d3d12/ne-d3d12-d3d12_resource_heap_tier D3D12_RESOURCE_HEAP_TIER
    D3D12_RESOURCE_HEAP_TIER GetResourceHeapTier() const { return m_resourceHeapTier; }
    /// @brief Enhanced Barriers (レイアウト・同期範囲・アクセス範囲を明示するバリア) が使えるか。
    /// @see https://microsoft.github.io/DirectX-Specs/d3d/D3D12EnhancedBarriers.html D3D12 Enhanced Barriers
    bool SupportsEnhancedBarriers() const { return m_enhancedBarriersSupported; }
    /// @brief 初期データのある大きな頂点・索引バッファを CPU から直接 GPU メモリーへ書けるか。
    /// @note FBZZ_DX12_GPU_UPLOAD=0 の場合は対応機でも従来の UPLOAD を使う。
    [[nodiscard]] bool UsesGpuUploadHeaps() const { return m_useGpuUploadHeaps; }
    /// @brief 描画グラフのバリアを Enhanced Barriers で出すか。対応していても、環境変数 FBZZ_DX12_LEGACY_BARRIERS=1 なら従来の ResourceBarrier に落とす。
    /// @note 対応している機械で、従来のバリアへの落とし先を確かめるための切り替え。
    bool UsesEnhancedBarriers() const { return m_enhancedBarriersSupported && !m_legacyBarriersForced; }
    /// @brief Mesh Shader pipeline と bindless geometry bindings を使えるか。
    /// @note ジオメトリを ResourceDescriptorHeap 経由で読むため、Shader Model 6.6 とリソースバインディング Tier 3 が必要。
    bool SupportsMeshShaders() const {
        return m_meshShaderTier >= D3D12_MESH_SHADER_TIER_1
            && m_highestShaderModel >= D3D_SHADER_MODEL_6_6
            && m_resourceBindingTier >= D3D12_RESOURCE_BINDING_TIER_3;
    }
    bool SupportsRaytracingPipeline() const {
        return m_raytracingTier >= D3D12_RAYTRACING_TIER_1_0;
    }
    bool SupportsInlineRaytracing() const {
        return m_highestShaderModel >= D3D_SHADER_MODEL_6_5
            && m_raytracingTier >= D3D12_RAYTRACING_TIER_1_1;
    }
    /// @brief シェーダーから ResourceDescriptorHeap を直接引けるか (bindless)。
    /// @note SM 6.6 と Resource Binding Tier 3 の両方が要る。どちらかが欠ける機械では
    /// @note       ルートシグネチャへ CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED を立てられないため、
    /// @note       ディスクリプタテーブル経路へ縮退する。
    /// @see  Docs/design/bindless.md
    bool SupportsBindless() const {
        return m_highestShaderModel >= D3D_SHADER_MODEL_6_6
            && m_resourceBindingTier >= D3D12_RESOURCE_BINDING_TIER_3;
    }

private:
    D3D_SHADER_MODEL m_highestShaderModel = D3D_SHADER_MODEL_5_1; ///< 実機で実行できる最高の Shader Model。
    D3D12_RAYTRACING_TIER m_raytracingTier = D3D12_RAYTRACING_TIER_NOT_SUPPORTED; ///< DXR の機能レベル。
    D3D12_VIEW_INSTANCING_TIER m_viewInstancingTier = D3D12_VIEW_INSTANCING_TIER_NOT_SUPPORTED; ///< 初期化したアダプターのビューインスタンシング機能レベル。
    D3D12_RESOURCE_BINDING_TIER m_resourceBindingTier = D3D12_RESOURCE_BINDING_TIER_1; ///< リソースバインディングの機能レベル。
    D3D12_MESH_SHADER_TIER m_meshShaderTier = D3D12_MESH_SHADER_TIER_NOT_SUPPORTED; ///< メッシュシェーダーの機能レベル。
    D3D12_RESOURCE_HEAP_TIER m_resourceHeapTier = D3D12_RESOURCE_HEAP_TIER_1; ///< リソースヒープの機能レベル。
    bool m_enhancedBarriersSupported = false; ///< Enhanced Barriers に対応するか。
    bool m_legacyBarriersForced = false; ///< 環境変数 FBZZ_DX12_LEGACY_BARRIERS で、対応していても従来のバリアを使うよう指定されたか。
    bool m_useGpuUploadHeaps = false; ///< デバイスと実行設定がともに GPU_UPLOAD を許可するか。
};

} // namespace fbzz::renderer
