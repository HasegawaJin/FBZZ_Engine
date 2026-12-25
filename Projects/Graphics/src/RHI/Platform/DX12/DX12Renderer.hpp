/// @file    DX12Renderer.hpp
/// @brief   コマンド記録と GPU 資源の生成を担う IRenderer の DirectX 12 実装。
/// @author  Hasegawa Jin
/// @date    2026-07-15
///
/// @note 実装は IRenderer の境界ごとのファイルに分けてある。DX12Renderer.cpp: 生成・初期化・終了。DX12RendererFrame.cpp: フレーム境界・寸法・垂直同期。
/// @note       DX12RendererDebugPreview.cpp: デバッグ用プレビュー。DX12RendererPipelines.cpp: PSO の要求。DX12RendererResources.cpp: 資源の生成・読み戻し。
/// @note       DX12RendererProfiler.cpp: GPU 計測。DX12RendererBarriers.cpp: 描画グラフが計画したバリア。
#pragma once
#include <Graphics/Api.hpp>

#include <Graphics/RHI/IRenderer.hpp>
#include <vector>
#include <string>
#include "DX12ComputeRecorder.hpp"
#include "DX12Context.hpp"
#include "DX12DrawRecorder.hpp"
#include "DX12FrameDiagnostics.hpp"
#include "DX12GpuProfiler.hpp"
#include "DX12PipelineResolver.hpp"
#include "DX12RenderTargetState.hpp"
#include "DX12RootBindingCache.hpp"
#include "DX12RenderTargetBinder.hpp"
#include "Commands/DX12UploadArena.hpp"
#include "Commands/DX12StateTracker.hpp"

namespace fbzz::renderer {

struct BindlessIndicesConstants;

/// @brief DirectX 12 バックエンドの公開境界。IRenderer の窓口で、描画・Compute の記録と GPU 資源の生成は部品へ委ねる。
/// @note 部品: DX12Context (デバイス・キュー・同期・スワップチェーン)、DX12PipelineResolver (PSO)、DX12RenderTargetState (束縛中の描画先の記憶)、DX12RootBindingCache (ルート引数の記憶)、DX12RenderTargetBinder (描画先)、
/// @note       DX12DrawRecorder (描画命令)、DX12ComputeRecorder (Compute・非同期)、DX12FrameDiagnostics (診断)、DX12GpuProfiler (計測)。
/// @note メンバーの宣言順 (破棄は逆順): Context → アップロード領域 → PSO 解決 → 遷移追跡 → 描画先の記憶・ルート引数の記憶 → 診断 → IBL ベイカー → GPU 計測 → 記録部品。Shutdown が Flush した後、計測 → PSO → 遷移追跡 → アップロード領域 → Context の順に手放す。
class DX12Renderer final : public IRenderer {
public:
    /// @note m_iblBaker は unique_ptr<DX12IblBaker> (前方宣言のみ) を持つため、デストラクターを
    /// @note       out-of-line 化する。省くと `make_unique<DX12Renderer>()` が不完全型のデリーターを
    /// @note       インスタンス化し "can't delete an incomplete type" で失敗する。定義は DX12Renderer.cpp。
    FBZZ_GRAPHICS_API DX12Renderer();
    FBZZ_GRAPHICS_API ~DX12Renderer() override;

    const char* GetBackendName() const override { return "DirectX 12"; }
    bool SupportsIndirectDraw() const override { return m_context.GetDrawIndexedCommandSignature() != nullptr; }
    bool SupportsMeshShaders() const override { return m_context.GetFeatures().SupportsMeshShaders(); }
    void SetCpuExecutor(IRenderer* executor) override { m_context.SetCpuExecutor(executor); }
    [[nodiscard]] FBZZ_GRAPHICS_API GraphicsCapabilities GetCapabilities() const override;
    FBZZ_GRAPHICS_API bool Init(HWND hwnd, uint32_t width, uint32_t height);
    FBZZ_GRAPHICS_API void Shutdown() override;
    FBZZ_GRAPHICS_API void BeginFrame() override;
    FBZZ_GRAPHICS_API void EndFrame() override;
    [[nodiscard]] PresentStatus GetPresentStatus() const override
    {
        return m_context.GetFrameSync().IsFailed() ? PresentStatus::FAILED : m_context.GetSwapChain().GetPresentStatus();
    }
    /// @note 生産側スレッドから呼ばれる。資源を引いて鍵を作り、作成を PSO キャッシュのワーカーへ渡すだけで、記録状態には触れない。
    FBZZ_GRAPHICS_API void PrecompileDraw(const DrawCall& call, const DrawTargetBinding& target, ResourceManager& resources) override;
    [[nodiscard]] FBZZ_GRAPHICS_API uint64_t GetLatePipelineBuildCount() const override;
    /// @note 生産側スレッドから呼ばれる。PSO キャッシュの記録だけに触れ、記録状態には触れない。
    FBZZ_GRAPHICS_API void SetPipelineCacheFile(const std::filesystem::path& path) override;
    void SetRenderWhenOccluded(bool enabled) override { m_context.GetSwapChain().SetRenderWhenOccluded(enabled); }
    void Clear(const math::Vector4& color) override { m_targets.Clear(color); }
    void ClearDepth() override { m_targets.ClearDepth(); }
    void ClearDepthRegion(uint32_t x, uint32_t y, uint32_t width, uint32_t height) override { m_targets.ClearDepthRegion(x, y, width, height); }
    FBZZ_GRAPHICS_API void SubmitGraphBarriers(std::span<const GraphBarrierCommand> barriers, ResourceManager& resources) override;
    void Submit(const DrawCall& call, ResourceManager& resources) override { (void)m_draw.TrySubmit(call, resources); }
    FBZZ_GRAPHICS_API bool RenderDebugPreview(const DrawCall& call, ResourceHandle<RenderTargetTag> target,
                            ResourceManager& resources) override;
    void Dispatch(const ComputeCall& call, ResourceManager& resources) override { (void)m_compute.TryDispatch(call, resources); }
    bool TryDispatch(const ComputeCall& call, ResourceManager& resources) override { return m_compute.TryDispatch(call, resources); }
    bool BuildAccelerationStructure(ResourceHandle<AccelerationStructureTag> handle, ResourceManager& resources) override { return m_compute.BuildAccelerationStructure(handle, resources); }
    void BeginComputeBatch() override { m_compute.BeginComputeBatch(); }
    void EndComputeBatch() override { m_compute.EndComputeBatch(); }
    FBZZ_GRAPHICS_API void Resize(uint32_t width, uint32_t height) override;
    FBZZ_GRAPHICS_API void SetVSync(bool enabled) override;
    [[nodiscard]] FBZZ_GRAPHICS_API bool GetVSync() const override;
    void SetRenderTarget(ResourceHandle<RenderTargetTag> handle, ResourceManager& resources) override { m_targets.SetRenderTarget(handle, resources); }
    bool SetRenderTargetColors(std::span<const RenderTargetColorAttachment> colors, ResourceManager& resources) override { return m_targets.SetRenderTargetColors(colors, resources); }
    [[nodiscard]] bool CanSetRenderTargetColors(std::span<const RenderTargetColorAttachment> colors, ResourceManager& resources) const override
    {
        return DX12RenderTargetBinder::CanSetRenderTargetColors(colors, resources);
    }
    void SetViewport(uint32_t x, uint32_t y, uint32_t width, uint32_t height) override { m_targets.SetViewport(x, y, width, height); }
    void SetRenderTargetFace(ResourceHandle<RenderTargetTag> rt, uint32_t face, uint32_t mip, ResourceManager& resources) override
    {
        m_targets.SetRenderTargetFace(rt, face, mip, resources);
    }
    FBZZ_GRAPHICS_API bool BakeSkyLight(ResourceHandle<RenderTargetTag>, ResourceManager&, const SkyLightBakeParams&,
                      std::unique_ptr<ITexture>&, std::unique_ptr<ITexture>&) override;
    /// @brief Editor の HDRI → DDS ベイクは DX12HdriBaker (IIblBaker 実装) を返す。
    /// @note BakeSkyLight (実行時畳み込み) とは別に、フレーム非依存で 4 DDS を焼く同期経路。
    FBZZ_GRAPHICS_API std::unique_ptr<IIblBaker> CreateIblBaker() override;
    FBZZ_GRAPHICS_API void GpuProfBeginFrame() override;
    FBZZ_GRAPHICS_API void GpuProfEndFrame() override;
    FBZZ_GRAPHICS_API void GpuProfBeginPass(const char* name) override;
    FBZZ_GRAPHICS_API void GpuProfEndPass(const char* name) override;
    FBZZ_GRAPHICS_API void GpuProfCollect() override;
    const std::vector<GpuPassProfile>& GpuProfGetResults() const override { return m_gpuProfiler.GetResults(); }
    FBZZ_GRAPHICS_API bool GpuProfBeginView(const GpuProfilerViewMetadata& metadata) override;
    FBZZ_GRAPHICS_API void GpuProfEndView() override;
    const GpuProfilerSnapshot& GpuProfGetSnapshot() const override { return m_gpuProfiler.GetSnapshot(); }
    /// @note AI 連携 (viewport.capture): Scene View RT を PNG バイト列へ読み戻す。
    FBZZ_GRAPHICS_API bool CaptureRenderTargetToPng(ResourceHandle<RenderTargetTag> rt, ResourceManager& resources,
                                  std::vector<uint8_t>& outPng,
                                  uint32_t& outWidth, uint32_t& outHeight) override;
    /// @note AI 連携 (vfx.previewMetrics): 同じ RT を HDR 線形値のまま数値評価用に読み戻す。
    FBZZ_GRAPHICS_API bool CaptureRenderTargetToLinearRGBA(ResourceHandle<RenderTargetTag> rt, ResourceManager& resources,
                                         std::vector<float>& outRgba,
                                         uint32_t& outWidth, uint32_t& outHeight) override;
    uint32_t GetWidth() const override { return m_context.GetSwapChain().GetWidth(); }
    uint32_t GetHeight() const override { return m_context.GetSwapChain().GetHeight(); }
    DX12Context& GetContext() { return m_context; }

private:
    /// @brief 定数未指定の CBV と資源未指定の b14 で共有する既定値を、当該フレームの転送領域に用意する。
    void PrepareFrameDefaultBindings();

    FBZZ_GRAPHICS_API bool PrepareShaderReload() override;
    FBZZ_GRAPHICS_API std::unique_ptr<IAccelerationStructure> CreateNativeAccelerationStructure(
        const AccelerationStructureDesc&, ResourceManager&) override;
    FBZZ_GRAPHICS_API std::unique_ptr<IBuffer> CreateNativeVertexBuffer(const void*, size_t, uint32_t) override;
    FBZZ_GRAPHICS_API std::unique_ptr<IBuffer> CreateNativeGpuWritableVertexBuffer(size_t sizeBytes, uint32_t stride) override;
    FBZZ_GRAPHICS_API std::unique_ptr<IBuffer> CreateNativeIndexBuffer(const void*, uint32_t) override;
    FBZZ_GRAPHICS_API std::unique_ptr<IConstantBuffer> CreateNativeConstantBuffer(size_t) override;
    FBZZ_GRAPHICS_API std::unique_ptr<IShader> CreateNativeShader(const std::string&) override;
    FBZZ_GRAPHICS_API std::unique_ptr<IShader> LoadCompiledShader(const std::string&) override;
    FBZZ_GRAPHICS_API std::unique_ptr<ITexture> CreateNativeTexture(const std::string&) override;
    FBZZ_GRAPHICS_API std::unique_ptr<ITexture> CreateNativeTextureFromData(const uint8_t*, uint32_t, uint32_t) override;
    FBZZ_GRAPHICS_API std::unique_ptr<ITexture> CreateNativeTextureFromDataMips(const TextureMipData*, uint32_t) override;
    FBZZ_GRAPHICS_API std::unique_ptr<ITexture> CreateNativeTextureFromDataMipsAsync(const TextureMipData*, uint32_t,
                                                                   uint64_t& outUploadToken) override;
    [[nodiscard]] FBZZ_GRAPHICS_API bool CanStageTextures() const override;
    FBZZ_GRAPHICS_API std::unique_ptr<IStagedTexture> StageNativeTexture(const TextureMipData*, uint32_t) override;
    FBZZ_GRAPHICS_API std::unique_ptr<ITexture> CreateNativeTextureFromStaged(IStagedTexture&, uint64_t& outUploadToken) override;
    FBZZ_GRAPHICS_API bool IsUploadComplete(uint64_t uploadToken) const override;
    FBZZ_GRAPHICS_API UploadStatus GetUploadStatus(uint64_t uploadToken) const override;
    FBZZ_GRAPHICS_API std::unique_ptr<ITexture> CreateNativeTexture3DFromData(const uint8_t*, uint32_t, uint32_t, uint32_t) override;
    FBZZ_GRAPHICS_API std::unique_ptr<ITexture> CreateNativeTextureFromRenderTarget(IRenderTarget&, uint32_t, RenderTargetTextureKind) override;
    FBZZ_GRAPHICS_API std::unique_ptr<IPipelineState> CreateNativePipelineState(const PipelineStateDesc&) override;
    FBZZ_GRAPHICS_API std::unique_ptr<IRenderTarget> CreateNativeRenderTarget(uint32_t, uint32_t,
                                                            const RenderTargetDesc&) override;
    FBZZ_GRAPHICS_API std::unique_ptr<IRenderTarget> CreateNativeCubemapRenderTarget(uint32_t, uint32_t) override;
    FBZZ_GRAPHICS_API std::unique_ptr<ITexture> CreateNativeCubeTextureFromRenderTarget(IRenderTarget&) override;
    FBZZ_GRAPHICS_API std::unique_ptr<ITexture> CreateNativeComputeTexture(uint32_t, uint32_t) override;
    FBZZ_GRAPHICS_API std::unique_ptr<ITexture> CreateNativeComputeTexture3D(uint32_t, uint32_t, uint32_t) override;
    FBZZ_GRAPHICS_API std::unique_ptr<IResourceHeap> CreateNativeResourceHeap(const ResourceHeapDesc&) override;
    FBZZ_GRAPHICS_API std::unique_ptr<IRenderTarget> CreateNativePlacedRenderTarget(uint32_t, uint32_t, const RenderTargetDesc&,
                                                                  IResourceHeap&, uint64_t) override;
    [[nodiscard]] FBZZ_GRAPHICS_API PlacedAllocationInfo QueryNativeRenderTargetAllocation(uint32_t, uint32_t,
                                                                         const RenderTargetDesc&) const override;
    FBZZ_GRAPHICS_API std::unique_ptr<ITexture> CreateNativePlacedComputeTexture(uint32_t, uint32_t, IResourceHeap&, uint64_t) override;
    [[nodiscard]] FBZZ_GRAPHICS_API PlacedAllocationInfo QueryNativeComputeTextureAllocation(uint32_t, uint32_t) const override;
    FBZZ_GRAPHICS_API std::unique_ptr<ITexture> CreateNativeDynamicTexture(uint32_t width, uint32_t height,
                                                         DynamicTextureFormat format) override;
    FBZZ_GRAPHICS_API std::unique_ptr<IStructuredBuffer> CreateNativeStructuredBuffer(const void*, uint32_t, uint32_t) override;
    FBZZ_GRAPHICS_API std::unique_ptr<IStructuredBuffer> CreateNativeGpuLocalStructuredBuffer(
        const void*, uint32_t, uint32_t) override;
    FBZZ_GRAPHICS_API std::unique_ptr<IStructuredBuffer> CreateNativeRWStructuredBuffer(const void*, uint32_t, uint32_t) override;

    DX12Context m_context; ///< デバイス、キュー、スワップチェーンとコマンドリストの所有元。
    DX12UploadArena m_uploadArena; ///< フレームスロットごとに定数などの一時転送領域を管理する。
    DX12PipelineResolver m_pipelines; ///< PSO の鍵の決定・要求・解決と、PSO・ルートシグネチャのキャッシュ。
    DX12StateTracker m_stateTracker; ///< コマンドリストに積む資源遷移と、その前後の状態を追跡する。
    DX12RenderTargetState m_targetState; ///< 束縛中の描画先・ビューポートの記憶。
    DX12RootBindingCache m_rootBindings; ///< ルート引数の重複設定を弾く記憶とフレーム共通の既定の束縛。
    DX12FrameDiagnostics m_diagnostics; ///< 記録件数と束縛の計測値。記録部品が数え、フレーム終了で出力する。
    std::unique_ptr<class DX12IblBaker> m_iblBaker; ///< 環境光ベイクに使うバックエンド実装の所有元。
    DX12GpuProfiler m_gpuProfiler; ///< GPU タイムスタンプ計測と PIX の枠。Shutdown では Context より先に解放する。
    DX12RenderTargetBinder m_targets{m_context, m_stateTracker, m_targetState}; ///< 描画先の束縛・クリア・ビューポート。
    DX12DrawRecorder m_draw{m_context, m_uploadArena, m_pipelines, m_stateTracker, m_targetState, m_rootBindings, m_diagnostics}; ///< 描画命令の検証・束縛・記録。
    DX12ComputeRecorder m_compute{m_context, m_uploadArena, m_pipelines, m_stateTracker, m_rootBindings, m_targets, m_gpuProfiler, m_diagnostics}; ///< Compute の記録・バッチ・非同期コンピュート。
};

} // namespace fbzz::renderer
