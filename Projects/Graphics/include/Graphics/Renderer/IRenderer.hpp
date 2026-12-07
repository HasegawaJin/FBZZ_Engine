/// @file    IRenderer.hpp
/// @brief   Renderer バックエンドの抽象インターフェース。用途別の 5 つのインターフェースと IRayTracingDevice を束ねる。
/// @author  Hasegawa Jin
/// @date    2026-05-21
/// @note 上位レイヤーはバックエンド具象を直接参照せず、このインターフェースだけを使う。
/// @note リソース生成は ResourceManager に閉じ、描画 API は Submit / Dispatch に集約する。
/// @note 各メソッドの宣言は用途別のヘッダー (IRenderContext・IRenderResourceFactory・IGpuProfiler・
/// @note       IRenderFrameControl・IRendererInfo) にある。どのメソッドがどれに属するかは
/// @note       ThreadedRendererCalls.hpp の表の「所属」列と一致させてある。呼び出し側は使うものだけを受け取ってよい。
#pragma once
#include <Graphics/Renderer/Resources/Textures/UploadStatus.hpp>
#include "Graphics/Renderer/IGpuProfiler.hpp"
#include "Graphics/Renderer/IRayTracingDevice.hpp"
#include "Graphics/Renderer/IRenderContext.hpp"
#include "Graphics/Renderer/IRenderFrameControl.hpp"
#include "Graphics/Renderer/IRenderResourceFactory.hpp"
#include "Graphics/Renderer/IRendererInfo.hpp"
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <functional>
#include <string>
#include <vector>
#include "Graphics/Renderer/Commands/ComputeCall.hpp"
#include "Graphics/Renderer/Commands/DrawCall.hpp"
#include "Graphics/Renderer/Resources/Format.hpp"
#include "Graphics/Renderer/Platform/GraphicsCapabilities.hpp"
#include "Graphics/Renderer/Diagnostics/GpuProfiler.hpp"
#include "Graphics/Renderer/View/Lighting/IIblBaker.hpp"
#include "Graphics/Renderer/Resources/Buffers/IBuffer.hpp"
#include "Graphics/Renderer/Resources/Buffers/IConstantBuffer.hpp"
#include "Graphics/Renderer/Resources/Buffers/IStructuredBuffer.hpp"
#include "Graphics/Renderer/State/IPipelineState.hpp"
#include "Graphics/Renderer/Resources/Textures/IRenderTarget.hpp"
#include "Graphics/Renderer/Shaders/IShader.hpp"
#include "Graphics/Renderer/Resources/Textures/ITexture.hpp"
#include "Graphics/Renderer/State/RenderState.hpp"
#include "Graphics/Renderer/State/PipelineRequest.hpp"
#include "Graphics/Renderer/Resources/ResourceHandle.hpp"
#include "Graphics/Renderer/Resources/Textures/SamplerMode.hpp"
#include <Math/LinearAlgebra/Vector4.hpp>

namespace fbzz::renderer {

/// @brief 用途別の 5 つのインターフェースと、レイトレーシング用の IRayTracingDevice を継承する束ね。既存の呼び出し側と実装 (バックエンド・ThreadedRenderer) はこれを使う。
/// @note 実装は 5 つの仮想関数をすべて 1 クラスで override してよい。呼び出し側は使う用途のインターフェースだけを受け取れる。
class IRenderer : public IRenderContext,
                  public IRenderResourceFactory,
                  public IGpuProfiler,
                  public IRenderFrameControl,
                  public IRendererInfo,
                  public IRayTracingDevice {
public:
    ~IRenderer() override = default;
};

} // namespace fbzz::renderer
