/// @file    ThreadedRendererResources.hpp
/// @brief   実行完了時に結果を返す資源生成・読み戻しを描画スレッドへ転送する。
/// @author  Hasegawa Jin
/// @date    2026-11-28
#pragma once
#include "RenderCommandTransport.hpp"
#include "ThreadedRendererCalls.hpp"
#include <Graphics/RHI/IRenderer.hpp>
#include <functional>
#include <memory>
#include <type_traits>
#include <utility>

namespace fbzz::renderer {

/// @brief 実行完了時に結果を返す資源生成・読み戻しを、RenderCommandTransport の同期で実デバイスへ転送する ThreadedRenderer の基底。
/// @note 同期処理中は入力・出力への参照が有効。描画命令のキューには参照を持ち越さない。
/// @note スレッド親和性: 全メソッドが生産側スレッドから呼ばれ、描画スレッドの完了を待つ。描画スレッド上なら直接実行する。
/// @note 表で WHILE_IDLE の生成だけは、積んだ命令を実行させず、描画スレッドが空くのを待って生産側スレッドで作る。LOCAL の準備は、何も待たずに呼んだスレッドで済ませる。
class ThreadedRendererResources : public IRenderer {
protected:
    /// @param[in] transport 同期の入口。派生クラス (ThreadedRenderer) のメンバーを借用するため、構築中は参照するだけで使わない。
    /// @param[in] native 実デバイスの IRenderer。所有を受け取る。
    ThreadedRendererResources(RenderCommandTransport& transport, std::unique_ptr<IRenderer> native)
        : m_native(std::move(native)), m_transport(transport) {}
    std::unique_ptr<IRenderer> m_native; ///< 描画スレッドで使用する実デバイスを単独所有する。

private:
    RenderCommandTransport& m_transport; ///< このファサードを持つ受け渡し口。同期呼び出しの順序を保証する。

    /// @brief 呼び出し元の計測位置を保ち、入力・出力の参照が有効な間に実デバイスで処理する。
    /// @tparam CallId 呼び出しを表す表の行。表で SYNC と宣言されていなければコンパイルエラー。
    template<RendererCall CallId, typename Method, typename... Args>
    std::invoke_result_t<Method, IRenderer&, Args&...> Call(Method method, Where caller, Args&... args) const
    {
        static_assert(KindOf(CallId) == RendererCallKind::SYNC, "Only calls declared SYNC in the table may use Call");
        return m_transport.Sync([this, method, &args...] {
            return std::invoke(method, *m_native, args...);
        }, caller);
    }

    /// @brief 描画スレッドが空いている間に、生産側のスレッドで実デバイスに作らせる。積んだだけの命令は、そのまま残る。
    /// @tparam CallId 呼び出しを表す表の行。表で WHILE_IDLE と宣言されていなければコンパイルエラー。
    /// @note 積んだ命令の列には大きなテクスチャの転送も並ぶ。ここで流すと、小さなバッファー 1 つのためにその完了までゲームが止まる。
    template<RendererCall CallId, typename Method, typename... Args>
    std::invoke_result_t<Method, IRenderer&, Args&...> CreateWhileIdle(Method method, Args&... args) const
    {
        static_assert(KindOf(CallId) == RendererCallKind::WHILE_IDLE, "Only calls declared WHILE_IDLE in the table may use CreateWhileIdle");
        if (m_transport.IsRenderThread()) {
            return std::invoke(method, *m_native, args...);
        }
        std::invoke_result_t<Method, IRenderer&, Args&...> created{};
        m_transport.RunWhileWorkerIsIdle([&] { created = std::invoke(method, *m_native, args...); });
        return created;
    }

    /// @brief 描画スレッドを待たずに、呼んだスレッドで実デバイスを呼ぶ。
    /// @tparam CallId 呼び出しを表す表の行。表で LOCAL と宣言されていなければコンパイルエラー。
    template<RendererCall CallId, typename Method, typename... Args>
    std::invoke_result_t<Method, IRenderer&, Args&...> CallHere(Method method, Args&... args) const
    {
        static_assert(KindOf(CallId) == RendererCallKind::LOCAL, "Only calls declared LOCAL in the table may use CallHere");
        return std::invoke(method, *m_native, args...);
    }

    bool BakeSkyLight(ResourceHandle<RenderTargetTag> target, ResourceManager& resources,
        const SkyLightBakeParams& params,
        std::unique_ptr<ITexture>& irradiance, std::unique_ptr<ITexture>& prefilter) override
    {
        return Call<RendererCall::BakeSkyLight>(&IRenderResourceOperations::BakeSkyLight, Where::current(), target, resources, params, irradiance, prefilter);
    }

    std::unique_ptr<IIblBaker> CreateIblBaker() override
    {
        return Call<RendererCall::CreateIblBaker>(&IRenderResourceOperations::CreateIblBaker, Where::current());
    }

    bool CaptureRenderTargetToPng(ResourceHandle<RenderTargetTag> target, ResourceManager& resources,
        std::vector<uint8_t>& data, uint32_t& width, uint32_t& height) override
    {
        return Call<RendererCall::CaptureRenderTargetToPng>(&IRenderResourceOperations::CaptureRenderTargetToPng, Where::current(), target, resources, data, width, height);
    }

    bool CaptureRenderTargetToLinearRGBA(ResourceHandle<RenderTargetTag> target, ResourceManager& resources,
        std::vector<float>& data, uint32_t& width, uint32_t& height) override
    {
        return Call<RendererCall::CaptureRenderTargetToLinearRGBA>(&IRenderResourceOperations::CaptureRenderTargetToLinearRGBA, Where::current(), target, resources, data, width, height);
    }

    std::unique_ptr<IBuffer> CreateNativeVertexBuffer(const void* data, size_t bytes, uint32_t stride) override
    {
        return CreateWhileIdle<RendererCall::CreateNativeVertexBuffer>(&IBufferFactory::CreateNativeVertexBuffer, data, bytes, stride);
    }

    std::unique_ptr<IBuffer> CreateNativeGpuWritableVertexBuffer(size_t bytes, uint32_t stride) override
    {
        return CreateWhileIdle<RendererCall::CreateNativeGpuWritableVertexBuffer>(&IBufferFactory::CreateNativeGpuWritableVertexBuffer, bytes, stride);
    }

    std::unique_ptr<IBuffer> CreateNativeIndexBuffer(const void* data, uint32_t count) override
    {
        return CreateWhileIdle<RendererCall::CreateNativeIndexBuffer>(&IBufferFactory::CreateNativeIndexBuffer, data, count);
    }

    std::unique_ptr<IConstantBuffer> CreateNativeConstantBuffer(size_t bytes) override
    {
        return CreateWhileIdle<RendererCall::CreateNativeConstantBuffer>(&IBufferFactory::CreateNativeConstantBuffer, bytes);
    }

    std::unique_ptr<IShader> CreateNativeShader(const std::string& path) override
    {
        return Call<RendererCall::CreateNativeShader>(&IShaderFactory::CreateNativeShader, Where::current(), path);
    }

    std::unique_ptr<IShader> LoadCompiledShader(const std::string& path) override
    {
        return CallHere<RendererCall::LoadCompiledShader>(&IShaderFactory::LoadCompiledShader, path);
    }

    std::unique_ptr<ITexture> CreateNativeTexture(const std::string& path) override
    {
        return Call<RendererCall::CreateNativeTexture>(&ITextureFactory::CreateNativeTexture, Where::current(), path);
    }

    std::unique_ptr<ITexture> CreateNativeTextureFromData(const uint8_t* data, uint32_t width, uint32_t height) override
    {
        return Call<RendererCall::CreateNativeTextureFromData>(&ITextureFactory::CreateNativeTextureFromData, Where::current(), data, width, height);
    }

    std::unique_ptr<ITexture> CreateNativeTextureFromDataMips(const TextureMipData* data, uint32_t count) override
    {
        return Call<RendererCall::CreateNativeTextureFromDataMips>(&ITextureFactory::CreateNativeTextureFromDataMips, Where::current(), data, count);
    }

    std::unique_ptr<ITexture> CreateNativeTextureFromDataMipsAsync(const TextureMipData* data, uint32_t count, uint64_t& token) override
    {
        return Call<RendererCall::CreateNativeTextureFromDataMipsAsync>(&ITextureFactory::CreateNativeTextureFromDataMipsAsync, Where::current(), data, count, token);
    }

    bool CanStageTextures() const override
    {
        return CallHere<RendererCall::CanStageTextures>(&ITextureFactory::CanStageTextures);
    }

    std::unique_ptr<IStagedTexture> StageNativeTexture(const TextureMipData* data, uint32_t count) override
    {
        return CallHere<RendererCall::StageNativeTexture>(&ITextureFactory::StageNativeTexture, data, count);
    }

    std::unique_ptr<ITexture> CreateNativeTextureFromStaged(IStagedTexture& staged, uint64_t& token) override
    {
        return Call<RendererCall::CreateNativeTextureFromStaged>(&ITextureFactory::CreateNativeTextureFromStaged, Where::current(), staged, token);
    }

    bool IsUploadComplete(uint64_t token) const override
    {
        return Call<RendererCall::IsUploadComplete>(&ITextureFactory::IsUploadComplete, Where::current(), token);
    }

    UploadStatus GetUploadStatus(uint64_t token) const override
    {
        return Call<RendererCall::GetUploadStatus>(&ITextureFactory::GetUploadStatus, Where::current(), token);
    }

    std::unique_ptr<ITexture> CreateNativeTexture3DFromData(const uint8_t* data, uint32_t width, uint32_t height, uint32_t depth) override
    {
        return Call<RendererCall::CreateNativeTexture3DFromData>(&ITextureFactory::CreateNativeTexture3DFromData, Where::current(), data, width, height, depth);
    }

    std::unique_ptr<ITexture> CreateNativeTextureFromRenderTarget(IRenderTarget& target, uint32_t index, RenderTargetTextureKind kind) override
    {
        return Call<RendererCall::CreateNativeTextureFromRenderTarget>(&ITextureFactory::CreateNativeTextureFromRenderTarget, Where::current(), target, index, kind);
    }

    std::unique_ptr<IPipelineState> CreateNativePipelineState(const PipelineStateDesc& desc) override
    {
        return Call<RendererCall::CreateNativePipelineState>(&IPipelineStateFactory::CreateNativePipelineState, Where::current(), desc);
    }

    std::unique_ptr<IRenderTarget> CreateNativeRenderTarget(uint32_t width, uint32_t height, const RenderTargetDesc& desc) override
    {
        return Call<RendererCall::CreateNativeRenderTarget>(&IRenderTargetFactory::CreateNativeRenderTarget, Where::current(), width, height, desc);
    }

    std::unique_ptr<IRenderTarget> CreateNativeCubemapRenderTarget(uint32_t size, uint32_t mips) override
    {
        return Call<RendererCall::CreateNativeCubemapRenderTarget>(&IRenderTargetFactory::CreateNativeCubemapRenderTarget, Where::current(), size, mips);
    }

    std::unique_ptr<ITexture> CreateNativeCubeTextureFromRenderTarget(IRenderTarget& target) override
    {
        return Call<RendererCall::CreateNativeCubeTextureFromRenderTarget>(&ITextureFactory::CreateNativeCubeTextureFromRenderTarget, Where::current(), target);
    }

    std::unique_ptr<ITexture> CreateNativeComputeTexture(uint32_t width, uint32_t height) override
    {
        return Call<RendererCall::CreateNativeComputeTexture>(&ITextureFactory::CreateNativeComputeTexture, Where::current(), width, height);
    }

    std::unique_ptr<IResourceHeap> CreateNativeResourceHeap(const ResourceHeapDesc& desc) override
    {
        return Call<RendererCall::CreateNativeResourceHeap>(&IRenderTargetFactory::CreateNativeResourceHeap, Where::current(), desc);
    }

    std::unique_ptr<IRenderTarget> CreateNativePlacedRenderTarget(uint32_t width, uint32_t height, const RenderTargetDesc& desc,
                                                                   IResourceHeap& heap, uint64_t offset) override
    {
        return Call<RendererCall::CreateNativePlacedRenderTarget>(&IRenderTargetFactory::CreateNativePlacedRenderTarget, Where::current(), width, height, desc, heap, offset);
    }

    PlacedAllocationInfo QueryNativeRenderTargetAllocation(uint32_t width, uint32_t height, const RenderTargetDesc& desc) const override
    {
        return CallHere<RendererCall::QueryNativeRenderTargetAllocation>(&IRenderTargetFactory::QueryNativeRenderTargetAllocation, width, height, desc);
    }

    std::unique_ptr<ITexture> CreateNativePlacedComputeTexture(uint32_t width, uint32_t height, IResourceHeap& heap, uint64_t offset) override
    {
        return Call<RendererCall::CreateNativePlacedComputeTexture>(&ITextureFactory::CreateNativePlacedComputeTexture, Where::current(), width, height, heap, offset);
    }

    PlacedAllocationInfo QueryNativeComputeTextureAllocation(uint32_t width, uint32_t height) const override
    {
        return CallHere<RendererCall::QueryNativeComputeTextureAllocation>(&ITextureFactory::QueryNativeComputeTextureAllocation, width, height);
    }

    std::unique_ptr<ITexture> CreateNativeComputeTexture3D(uint32_t width, uint32_t height, uint32_t depth) override
    {
        return Call<RendererCall::CreateNativeComputeTexture3D>(&ITextureFactory::CreateNativeComputeTexture3D, Where::current(), width, height, depth);
    }

    std::unique_ptr<ITexture> CreateNativeDynamicTexture(uint32_t width, uint32_t height, DynamicTextureFormat format) override
    {
        return CreateWhileIdle<RendererCall::CreateNativeDynamicTexture>(&ITextureFactory::CreateNativeDynamicTexture, width, height, format);
    }

    std::unique_ptr<IStructuredBuffer> CreateNativeStructuredBuffer(const void* data, uint32_t count, uint32_t stride) override
    {
        return CreateWhileIdle<RendererCall::CreateNativeStructuredBuffer>(&IBufferFactory::CreateNativeStructuredBuffer, data, count, stride);
    }

    std::unique_ptr<IStructuredBuffer> CreateNativeGpuLocalStructuredBuffer(const void* data, uint32_t count, uint32_t stride) override
    {
        return Call<RendererCall::CreateNativeGpuLocalStructuredBuffer>(&IBufferFactory::CreateNativeGpuLocalStructuredBuffer, Where::current(), data, count, stride);
    }

    std::unique_ptr<IStructuredBuffer> CreateNativeRWStructuredBuffer(const void* data, uint32_t count, uint32_t stride) override
    {
        return Call<RendererCall::CreateNativeRWStructuredBuffer>(&IBufferFactory::CreateNativeRWStructuredBuffer, Where::current(), data, count, stride);
    }

    bool PrepareShaderReload() override
    {
        return Call<RendererCall::PrepareShaderReload>(&IShaderFactory::PrepareShaderReload, Where::current());
    }

    std::unique_ptr<IAccelerationStructure> CreateNativeAccelerationStructure(const AccelerationStructureDesc& desc, ResourceManager& resources) override
    {
        return Call<RendererCall::CreateNativeAccelerationStructure>(&IRayTracingDevice::CreateNativeAccelerationStructure, Where::current(), desc, resources);
    }
};
} // namespace fbzz::renderer
