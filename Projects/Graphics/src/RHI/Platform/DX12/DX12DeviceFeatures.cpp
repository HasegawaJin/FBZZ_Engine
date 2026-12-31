/// @file    DX12DeviceFeatures.cpp
/// @brief   D3D12 デバイスへの機能照会と、このエンジンが必須とする機能 (SM 6.8・bindless) の検証。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "DX12DeviceFeatures.hpp"

#include <Core/Logger/Logger.hpp>
#include <Core/Util/EnvironmentVariable.hpp>

#include <cstdlib>
#include <cstring>

namespace fbzz::renderer {

void DX12DeviceFeatures::Query(ID3D12Device* device)
{
    // この GPU / ドライバーが対応する機能の段階 (シェーダーモデル・ビューインスタンシング・DXR・メッシュシェーダー・リソースバインディング) を調べる。
    // OS/runtime は未知の Shader Model を `E_INVALIDARG` で拒否するため新しい順に照会する。
    // コンパイル可能な SM と実機で実行可能な SM は別物で、DXR パスの安全な縮退に使う。
    // シェーダーモデル (シェーダー言語の機能水準) の候補を新しい順に並べる。
    constexpr D3D_SHADER_MODEL shaderModels[] = {
        D3D_SHADER_MODEL_6_8, D3D_SHADER_MODEL_6_7, D3D_SHADER_MODEL_6_6,
        D3D_SHADER_MODEL_6_5, D3D_SHADER_MODEL_6_4, D3D_SHADER_MODEL_6_3,
        D3D_SHADER_MODEL_6_2, D3D_SHADER_MODEL_6_1, D3D_SHADER_MODEL_6_0,
        D3D_SHADER_MODEL_5_1
    };
    // 新しい順に問い合わせ、最初に成功したものが、この GPU / ドライバーが対応する最高のシェーダーモデルになる。
    for (const D3D_SHADER_MODEL candidate : shaderModels) {
        D3D12_FEATURE_DATA_SHADER_MODEL shaderModel{candidate};
        if (SUCCEEDED(device->CheckFeatureSupport(
                D3D12_FEATURE_SHADER_MODEL, &shaderModel, sizeof(shaderModel)))) {
            m_highestShaderModel = shaderModel.HighestShaderModel;
            break;
        }
    }
    /// @see https://learn.microsoft.com/en-us/windows/win32/api/d3d12/ns-d3d12-d3d12_feature_data_d3d12_options3 D3D12_FEATURE_DATA_D3D12_OPTIONS3。
    // ビューインスタンシング (1 回の描画で複数のビューへ描く機能) の対応段階 (Tier) を調べる。
    D3D12_FEATURE_DATA_D3D12_OPTIONS3 viewOptions{};
    m_viewInstancingTier = D3D12_VIEW_INSTANCING_TIER_NOT_SUPPORTED;
    if (SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS3, &viewOptions, sizeof(viewOptions)))) {
        m_viewInstancingTier = viewOptions.ViewInstancingTier;
    }

    // レイトレーシング (DXR) の対応段階を調べる。
    D3D12_FEATURE_DATA_D3D12_OPTIONS5 raytracingOptions{};
    if (SUCCEEDED(device->CheckFeatureSupport(
            D3D12_FEATURE_D3D12_OPTIONS5, &raytracingOptions, sizeof(raytracingOptions)))) {
        m_raytracingTier = raytracingOptions.RaytracingTier;
    }

    /// @see https://learn.microsoft.com/en-us/windows/win32/api/d3d12/ns-d3d12-d3d12_feature_data_d3d12_options7 MeshShaderTier.
    // メッシュシェーダー (頂点シェーダーに代わる新しいジオメトリ処理方式) の対応段階を調べる。
    D3D12_FEATURE_DATA_D3D12_OPTIONS7 meshOptions{};
    if (SUCCEEDED(device->CheckFeatureSupport(
            D3D12_FEATURE_D3D12_OPTIONS7, &meshOptions, sizeof(meshOptions)))) {
        m_meshShaderTier = meshOptions.MeshShaderTier;
    }

    // bindless (`ResourceDescriptorHeap`) は «SM 6.6 以上» と «Resource Binding Tier 3»
    // の両方が要る。片方でも欠けるとルートシグネチャの生成自体が `E_INVALIDARG` で
    // 落ちるため、フラグを立てる前に実機能力で確定させる。
    // リソースバインディング Tier (シェーダーから参照できる資源の数や自由度) を調べる。Tier 3 が bindless の条件。
    D3D12_FEATURE_DATA_D3D12_OPTIONS bindingOptions{};
    if (SUCCEEDED(device->CheckFeatureSupport(
            D3D12_FEATURE_D3D12_OPTIONS, &bindingOptions, sizeof(bindingOptions)))) {
        m_resourceBindingTier = bindingOptions.ResourceBindingTier;
        m_resourceHeapTier = bindingOptions.ResourceHeapTier;
    }

    /// @see https://learn.microsoft.com/en-us/windows/win32/api/d3d12/ns-d3d12-d3d12_feature_data_d3d12_options12 D3D12_FEATURE_DATA_D3D12_OPTIONS12 EnhancedBarriersSupported。
    // Enhanced Barriers (レイアウト・同期範囲・アクセス範囲を明示するバリア) に対応するかを調べる。古い OS・ドライバーでは照会自体が失敗するので、その場合は未対応として扱う。
    D3D12_FEATURE_DATA_D3D12_OPTIONS12 barrierOptions{};
    m_enhancedBarriersSupported = SUCCEEDED(device->CheckFeatureSupport(
        D3D12_FEATURE_D3D12_OPTIONS12, &barrierOptions, sizeof(barrierOptions))) && barrierOptions.EnhancedBarriersSupported;
    // 対応している機械でも従来のバリアへの落とし先を確かめられるよう、環境変数で従来のバリアに固定できる。
    const char* const legacyBarriers = util::ReadEnvironmentVariable("FBZZ_DX12_LEGACY_BARRIERS");
    m_legacyBarriersForced = legacyBarriers != nullptr && std::strcmp(legacyBarriers, "1") == 0;

    // GPU_UPLOAD は任意機能。未対応・照会失敗・明示的な無効化時は通常の UPLOAD へ戻す。
    /// @see https://microsoft.github.io/DirectX-Specs/d3d/D3D12GPUUploadHeaps.html D3D12 GPU Upload Heaps
    D3D12_FEATURE_DATA_D3D12_OPTIONS16 uploadOptions{};
    const char* const gpuUpload = util::ReadEnvironmentVariable("FBZZ_DX12_GPU_UPLOAD");
    const bool enabled = !gpuUpload || std::strcmp(gpuUpload, "0") != 0;
    m_useGpuUploadHeaps = enabled && SUCCEEDED(device->CheckFeatureSupport(
        D3D12_FEATURE_D3D12_OPTIONS16, &uploadOptions, sizeof(uploadOptions))) && uploadOptions.GPUUploadHeapSupported;
}

bool DX12DeviceFeatures::ValidateRequired() const
{
    // 調べた機能をログに残し、このエンジンが必須とする機能 (SM 6.8・bindless) を満たさなければ false を返す。
    // シェーダーモデルの値は上位 4 ビットが主、下位 4 ビットが副のバージョン (0x68 なら 6.8)。ログ表示用に分ける。
    const unsigned int shaderModelMajor = (static_cast<unsigned int>(m_highestShaderModel) >> 4u) & 0xFu;
    const unsigned int shaderModelMinor = static_cast<unsigned int>(m_highestShaderModel) & 0xFu;
    FBZZ_LOG_INFO("DX12Context: Shader Model %u.%u / DXR Tier %u.%u / Inline RayQuery=%s",
                  shaderModelMajor, shaderModelMinor,
                  static_cast<unsigned int>(m_raytracingTier) / 10u,
                  static_cast<unsigned int>(m_raytracingTier) % 10u,
                  SupportsInlineRaytracing() ? "supported" : "unsupported");
    FBZZ_LOG_INFO("DX12Context: Resource Binding Tier %u / Bindless=%s",
                  static_cast<unsigned int>(m_resourceBindingTier),
                  SupportsBindless() ? "supported" : "unsupported (descriptor-table path only)");
    FBZZ_LOG_INFO("DX12Context: Mesh Shader Tier %u / MeshShaders=%s",
                  static_cast<unsigned int>(m_meshShaderTier),
                  SupportsMeshShaders() ? "supported" : "unsupported");
    // 一時資源のヒープの置き方 (Tier) と、描画グラフのバリアの出し方 (Enhanced Barriers か従来のバリアか) を残す。
    const char* const barrierMode = UsesEnhancedBarriers() ? "supported (used)"
        : (m_enhancedBarriersSupported ? "supported (legacy forced by FBZZ_DX12_LEGACY_BARRIERS)" : "unsupported (legacy ResourceBarrier)");
    FBZZ_LOG_INFO("DX12Context: Resource Heap Tier %u / Enhanced Barriers=%s / Mesh GPU_UPLOAD=%s",
                  static_cast<unsigned int>(m_resourceHeapTier), barrierMode, UsesGpuUploadHeaps() ? "enabled" : "disabled");
    // このエンジンのシェーダーは SM 6.8 を前提にしているため、満たさない GPU / ドライバーでは起動を止める。
    if (m_highestShaderModel < D3D_SHADER_MODEL_6_8) {
        FBZZ_LOG_ERROR("DX12Context: this engine requires DXC / SM 6.8. "
                       "It cannot start on this GPU / driver (DirectX 11 support ended in v1.0)");
        return false;
    }
    // マテリアルシェーダーは `ResourceDescriptorHeap` を `FBZZ_TEX2D` 経由で無条件に引く。
    // 非対応のまま起動を許すと、原因が見えない «何も貼られていない» 描画になるため、
    // 起動時に不足を名指しして止める。
    // bindless が使えない環境では起動を止める。理由は上のコメントのとおり、原因の見えない描画不良になるため。
    if (!SupportsBindless()) {
        FBZZ_LOG_ERROR("DX12Context: this engine requires bindless (Resource Binding Tier 3). "
                       "This GPU / driver supports up to Tier %u (Docs/design/bindless.md)",
                       static_cast<unsigned int>(m_resourceBindingTier));
        return false;
    }
    return true;
}

} // namespace fbzz::renderer
