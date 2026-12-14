/// @file    IRenderer.hpp
/// @brief   Renderer バックエンドの抽象インターフェース。用途別のインターフェース (資源の種類ごとの生成を含む) と IRayTracingDevice を束ねる。
/// @author  Hasegawa Jin
/// @date    2026-05-21
/// @note 上位レイヤーはバックエンド具象を直接参照せず、このインターフェースだけを使う。
/// @note リソース生成は ResourceManager に閉じ、描画 API は Submit / Dispatch に集約する。
/// @note 各メソッドの宣言は用途別のヘッダー (IRenderContext・IRenderGraphCommands・IPipelinePrecompiler・IRenderResourceOperations・IBufferFactory・ITextureFactory・IRenderTargetFactory・
/// @note       IShaderFactory・IPipelineStateFactory・IGpuProfiler・IRenderFrameControl・IRendererInfo) にある。どのメソッドがどれに属するかは
/// @note       ThreadedRendererCalls.hpp の表の「所属」列と一致させてある。呼び出し側は使うものだけを受け取ってよい。
#pragma once
#include <Graphics/RHI/Resources/Textures/UploadStatus.hpp>
#include "Graphics/RHI/IGpuProfiler.hpp"
#include "Graphics/RHI/IPipelinePrecompiler.hpp"
#include "Graphics/RHI/IRayTracingDevice.hpp"
#include "Graphics/RHI/IRenderContext.hpp"
#include "Graphics/RHI/IRenderFrameControl.hpp"
#include "Graphics/RHI/IRenderGraphCommands.hpp"
#include "Graphics/RHI/IRenderResourceOperations.hpp"
#include "Graphics/RHI/Resources/Buffers/IBufferFactory.hpp"
#include "Graphics/RHI/Resources/Textures/IRenderTargetFactory.hpp"
#include "Graphics/RHI/Resources/Textures/ITextureFactory.hpp"
#include "Graphics/RHI/Shaders/IShaderFactory.hpp"
#include "Graphics/RHI/State/IPipelineStateFactory.hpp"
#include "Graphics/RHI/IRendererInfo.hpp"
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <functional>
#include <string>
#include <vector>
#include "Graphics/RHI/Commands/ComputeCall.hpp"
#include "Graphics/RHI/Commands/DrawCall.hpp"
#include "Graphics/RHI/Resources/Format.hpp"
#include "Graphics/RHI/Platform/GraphicsCapabilities.hpp"
#include "Graphics/RHI/Diagnostics/GpuProfiler.hpp"
#include "Graphics/RHI/Resources/IIblBaker.hpp"
#include "Graphics/RHI/Resources/Buffers/IBuffer.hpp"
#include "Graphics/RHI/Resources/Buffers/IConstantBuffer.hpp"
#include "Graphics/RHI/Resources/Buffers/IStructuredBuffer.hpp"
#include "Graphics/RHI/State/IPipelineState.hpp"
#include "Graphics/RHI/Resources/Textures/IRenderTarget.hpp"
#include "Graphics/RHI/Shaders/IShader.hpp"
#include "Graphics/RHI/Resources/Textures/ITexture.hpp"
#include "Graphics/RHI/State/RenderState.hpp"
#include <Graphics/RHI/Resources/Format.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <Graphics/RHI/State/RenderState.hpp>
#include "Graphics/RHI/Resources/ResourceHandle.hpp"
#include "Graphics/RHI/Resources/Textures/SamplerMode.hpp"
#include <Math/LinearAlgebra/Vector4.hpp>

namespace fbzz::renderer {

/// @brief 用途別のインターフェースと、レイトレーシング用の IRayTracingDevice を継承する束ね。既存の呼び出し側と実装 (バックエンド・ThreadedRenderer) はこれを使う。
/// @note 実装はすべての仮想関数を 1 クラスで override してよい。呼び出し側は使う用途のインターフェースだけを受け取れる。
class IRenderer : public IRenderContext,
                  public IRenderGraphCommands,
                  public IPipelinePrecompiler,
                  public IRenderResourceOperations,
                  public IBufferFactory,
                  public ITextureFactory,
                  public IRenderTargetFactory,
                  public IShaderFactory,
                  public IPipelineStateFactory,
                  public IGpuProfiler,
                  public IRenderFrameControl,
                  public IRendererInfo,
                  public IRayTracingDevice {
public:
    ~IRenderer() override = default;
};

} // namespace fbzz::renderer
