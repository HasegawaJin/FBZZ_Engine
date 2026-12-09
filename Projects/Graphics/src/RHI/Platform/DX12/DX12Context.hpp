/// @file    DX12Context.hpp
/// @brief   DirectX 12 のデバイスと機能判定を持ち、フレーム同期・スワップチェーン・記述子ヒープ・アップロードの部品を組み立てる。
/// @author  Hasegawa Jin
/// @date    2026-07-15
#pragma once
#include <Graphics/Api.hpp>

#include <cstdint>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>
#include "DX12DescriptorHeaps.hpp"
#include "DX12FrameSync.hpp"
#include "DX12SwapChain.hpp"
#include "DX12UploadQueue.hpp"

namespace fbzz::renderer {

class IRenderer;

/// @brief DX12Renderer と各 DX12 サブシステムが共有する GPU 実行コンテキスト。
/// @note Device の所有・機能判定 (Shader Model・DXR・Mesh Shader・bindless)・間接描画のコマンドシグネチャを持ち、
/// @note       次の 4 つの部品を所有して初期化と終了の順序を一箇所に集約する。部品へはアクセサーで直接触る (転送関数は持たない)。
/// @note       DX12FrameSync: キュー・フレームのフェンス・コマンドリストの記録段階・遅延解放・非同期コンピュート・PIX イベント。
/// @note       DX12SwapChain: スワップチェーン・バックバッファ・深度バッファ・Present・リサイズの保留。
/// @note       DX12DescriptorHeaps: SRV ヒープ・永続 bindless の枠・CPU 専用の記述子。
/// @note       DX12UploadQueue: テクスチャ・バッファの転送・コピーキュー・転送資源の保持。
/// @note 複数の部品にまたがる手順だけをここに残す: BeginFrame / EndFrame / Resize。
/// @note 初期化の順序: Factory/Device → FrameSync (DIRECT キュー・リスト・フェンス・コンピュートキュー) → SwapChain
/// @note       (スワップチェーンは DIRECT キューを要る) → DescriptorHeaps → UploadQueue (コピーキュー・アリーナ) → コマンドシグネチャ。
/// @note 終了の順序: PIX スコープを閉じる → FrameSync を Flush (記録中のリストを除く提出済みの仕事の完了を待つ)
/// @note       → UploadQueue → DescriptorHeaps → SwapChain → FrameSync (キュー・フェンス) → コマンドシグネチャ → Device → Factory。
/// @note       GPU 資源はフェンスを待ち切ってから手放す。Device を最後に手放し、検証メッセージの回収とライブオブジェクトの報告をその前後で行う。
/// @note コピー・ムーブ不可 (部品が互いを借用するため)。
class DX12Context final {
public:
    DX12Context() = default;
    FBZZ_GRAPHICS_API ~DX12Context();
    DX12Context(const DX12Context&) = delete;
    DX12Context& operator=(const DX12Context&) = delete;

    FBZZ_GRAPHICS_API bool Initialize(HWND hwnd, uint32_t width, uint32_t height);
    FBZZ_GRAPHICS_API void Shutdown();
    /// @brief フレームの記録を始める。遮蔽中・休止中・Reset 失敗では false。
    FBZZ_GRAPHICS_API bool BeginFrame();
    /// @return Query Resolve を含む最後の描画提出の Signal 値。未提出・失敗では 0。
    /// @see https://learn.microsoft.com/en-us/windows/win32/direct3d12/fence-based-resource-management Fence-Based Resource Management
    FBZZ_GRAPHICS_API uint64_t EndFrame();
    /// @brief バックバッファの寸法を変える。フレーム記録中なら次の BeginFrame へ保留する。
    FBZZ_GRAPHICS_API void Resize(uint32_t width, uint32_t height);

    /// @name 部品
    /// @{
    [[nodiscard]] DX12FrameSync& GetFrameSync() { return m_frameSync; }
    [[nodiscard]] const DX12FrameSync& GetFrameSync() const { return m_frameSync; }
    [[nodiscard]] DX12SwapChain& GetSwapChain() { return m_swapChain; }
    [[nodiscard]] const DX12SwapChain& GetSwapChain() const { return m_swapChain; }
    [[nodiscard]] DX12DescriptorHeaps& GetDescriptors() { return m_descriptors; }
    [[nodiscard]] const DX12DescriptorHeaps& GetDescriptors() const { return m_descriptors; }
    [[nodiscard]] DX12UploadQueue& GetUploads() { return m_uploads; }
    [[nodiscard]] const DX12UploadQueue& GetUploads() const { return m_uploads; }
    /// @}

    /// @note Context と同じ寿命の非所有 executor。native 資源の同期更新を描画スレッドへ橋渡しする。
    void SetCpuExecutor(IRenderer* executor) { m_cpuExecutor = executor; }
    [[nodiscard]] IRenderer* GetCpuExecutor() const { return m_cpuExecutor; }

    ID3D12Device* GetDevice() const { return m_device.Get(); }

    /// @name 機能判定
    /// @{
    /// @note DXIL / DXR パス選択に使う実機 capability。シェーダーマクロだけで対応可否を決めない。
    D3D_SHADER_MODEL GetHighestShaderModel() const { return m_highestShaderModel; }
    D3D12_RAYTRACING_TIER GetRaytracingTier() const { return m_raytracingTier; }
    D3D12_VIEW_INSTANCING_TIER GetViewInstancingTier() const { return m_viewInstancingTier; }
    /// @brief DXGI Options7 で取得した Mesh Shader Tier。
    D3D12_MESH_SHADER_TIER GetMeshShaderTier() const { return m_meshShaderTier; }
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
    /// @brief Indexed ExecuteIndirect command signature を作成できたか。
    ID3D12CommandSignature* GetDrawIndexedCommandSignature() const { return m_drawIndexedCommandSignature.Get(); }
    /// @brief Mesh ExecuteIndirect command signature を作成できたか。
    ID3D12CommandSignature* GetDispatchMeshCommandSignature() const { return m_dispatchMeshCommandSignature.Get(); }
    /// @}

private:
    bool CreateFactoryAndDevice();
    bool CreateFactory();
    bool CreateDevice();
    void LogRuntimeAndDriver();
    void QueryFeatureSupport();
    bool ValidateRequiredFeatures();
    void ConfigureInfoQueue();
    void CreateCommandSignatures();
    /// @brief 描画キューの仕事が完了した資源・転送・bindless 枠の返却を回収する。
    void RetireCompletedWork();
    /// @brief 描画キューを空にしてから、スワップチェーンのバッファを新しい寸法で作り直す。
    [[nodiscard]] bool ApplyResize(uint32_t width, uint32_t height);

    /// @note 宣言順 = 初期化順。破棄はこの逆順だが、通常の終了は Shutdown が上の「終了の順序」で行う。
    Microsoft::WRL::ComPtr<IDXGIFactory6> m_factory; ///< デバイスとスワップチェーンの作成元。最後に手放す。
    Microsoft::WRL::ComPtr<ID3D12Device> m_device; ///< 全部品が借用するデバイス。部品が GPU 資源を手放した後に手放す。
    IRenderer* m_cpuExecutor = nullptr; ///< native 資源の同期更新を描画スレッドへ橋渡しする非所有 executor。
    D3D_SHADER_MODEL m_highestShaderModel = D3D_SHADER_MODEL_5_1; ///< 実機で実行できる最高の Shader Model。
    D3D12_RAYTRACING_TIER m_raytracingTier = D3D12_RAYTRACING_TIER_NOT_SUPPORTED; ///< DXR の機能レベル。
    D3D12_VIEW_INSTANCING_TIER m_viewInstancingTier = D3D12_VIEW_INSTANCING_TIER_NOT_SUPPORTED; ///< 初期化したアダプターのビューインスタンシング機能レベル。
    D3D12_RESOURCE_BINDING_TIER m_resourceBindingTier = D3D12_RESOURCE_BINDING_TIER_1; ///< リソースバインディングの機能レベル。
    D3D12_MESH_SHADER_TIER m_meshShaderTier = D3D12_MESH_SHADER_TIER_NOT_SUPPORTED; ///< メッシュシェーダーの機能レベル。
    DX12FrameSync m_frameSync; ///< キュー・フェンス・記録段階。SwapChain・DescriptorHeaps・UploadQueue が借用する。
    DX12SwapChain m_swapChain; ///< バックバッファと Present。
    DX12DescriptorHeaps m_descriptors; ///< SRV ヒープと bindless の枠。
    DX12UploadQueue m_uploads; ///< テクスチャ・バッファの転送。
    Microsoft::WRL::ComPtr<ID3D12CommandSignature> m_drawIndexedCommandSignature; ///< Indexed の ExecuteIndirect 用シグネチャ。
    Microsoft::WRL::ComPtr<ID3D12CommandSignature> m_dispatchMeshCommandSignature; ///< メッシュ ExecuteIndirect 用シグネチャ。
};

} // namespace fbzz::renderer
