/// @file    ThreadedRendererCalls.hpp
/// @brief   ThreadedRenderer の各呼び出しが「記録」「同期」「即時」のどれかを 1 か所の表で宣言する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>

namespace fbzz::renderer {

/// @brief 生産側スレッドからの呼び出しが描画スレッドとどう関わるか。
enum class RendererCallKind : uint8_t {
    /// 描画スレッド用のコマンド列へ積んで即座に返る。CPU フレームが閉じているときだけ SYNC と同じく待つ。
    RECORD,
    /// RECORD と同じ。頂点バッファーの内容を変えないことを宣言し、バッファー状態の読み取りを妨げない。
    RECORD_BUFFER_PRESERVING,
    /// RECORD と同じ。積んだ直後に、その時点までのコマンド列を描画スレッドへ公開する。
    RECORD_AND_PUBLISH,
    /// 描画スレッドを止めて完了を待ち、結果を返す。生産側のコマンド列はその前に描画スレッドへ流れる。
    SYNC,
    /// 描画スレッドへ渡さず、生産側の保持値で答える。または try-lock で状態を見るだけで待たない。
    LOCAL,
    /// フレームの開始・終了・取消・終了処理。記録と同期を組み合わせた個別の契約を持つ。
    FRAME,
};

/// @brief 呼び出しがどのインターフェースの宣言か。IRenderer を分けた 5 つと、IRenderer の外にある入口 (IRayTracingDevice・ThreadedRenderer・RenderCommandTransport)。
enum class RendererInterface : uint8_t {
    RENDER_CONTEXT, ///< IRenderContext。描画・コンピュートの記録、描画先の束縛、PSO の要求。
    RESOURCE_FACTORY, ///< IRenderResourceFactory。資源の生成・読み戻し・資源更新の直列化。
    GPU_PROFILER, ///< IGpuProfiler。GpuProf で始まる計測。
    FRAME_CONTROL, ///< IRenderFrameControl。フレームの開始・終了・同期、寸法・垂直同期の設定。
    RENDERER_INFO, ///< IRendererInfo。名前・寸法・能力の読み取り。
    RAY_TRACING_DEVICE, ///< IRayTracingDevice。加速構造の生成・構築。IRenderer の束ねには含まれるが、5 つの用途別インターフェースの外にある。
    THREADED_ONLY, ///< IRenderer にはなく、ThreadedRenderer だけが公開する入口。
    TRANSPORT_ONLY, ///< IRenderer にはなく、RenderCommandTransport だけが公開する入口。他モジュールのフックが ThreadedRenderer::Transport() から呼ぶ。
};

/// @brief ThreadedRenderer が扱う全呼び出しの表。X(呼び出し名, RendererCallKind の値, RendererInterface の値) を 1 行ずつ並べる。
/// @note 3 列目の所属は、呼び出しを宣言するインターフェース。Tests の RendererInterfaceSplitTests が宣言との一致を確かめる。
/// @note TRANSPORT_ONLY の行は、受け渡し口 (RenderCommandTransport) が実装する。呼び出しの分類は表のとおり。
/// @note SetCpuExecutor は ThreadedRenderer が実デバイスへ結線するだけで利用者の入口ではないため、表に載せない (IRenderFrameControl に宣言)。
/// @note IRenderer の仮想関数と、IRenderer の外で ThreadedRenderer だけが公開する入口を含む。
/// @note ThreadedRendererResources の資源生成・読み戻しは全行 SYNC。`ThreadedRendererResources::Call` が同期を行う。
/// @note 並びは記録、同期、即時、フレームの順。新しい呼び出しは該当する分類へ 1 行足す。
/// @note 本体は RecordCall / SyncCall など分類に合う補助で書く。補助は表と食い違うとコンパイルエラーにする。
#define FBZZ_THREADED_RENDERER_CALLS(X) \
    X(SetRenderWhenOccluded, RECORD, FRAME_CONTROL) \
    X(Submit, RECORD, RENDER_CONTEXT) \
    X(CullDraw, RECORD, THREADED_ONLY) \
    X(Dispatch, RECORD, RENDER_CONTEXT) \
    X(BeginComputeBatch, RECORD, RENDER_CONTEXT) \
    X(EndComputeBatch, RECORD, RENDER_CONTEXT) \
    X(EndAsyncCompute, RECORD, RENDER_CONTEXT) \
    X(RequestPipeline, RECORD, RENDER_CONTEXT) \
    X(FlushPipelineRequests, RECORD, RENDER_CONTEXT) \
    X(SetVSync, RECORD, FRAME_CONTROL) \
    X(ClearDepth, RECORD, RENDER_CONTEXT) \
    X(ClearDepthRegion, RECORD, RENDER_CONTEXT) \
    X(SetViewport, RECORD, RENDER_CONTEXT) \
    X(SetRenderTargetFace, RECORD, RENDER_CONTEXT) \
    X(GpuProfBeginFrame, RECORD, GPU_PROFILER) \
    X(GpuProfEndFrame, RECORD, GPU_PROFILER) \
    X(GpuProfBeginPass, RECORD, GPU_PROFILER) \
    X(GpuProfEndPass, RECORD, GPU_PROFILER) \
    X(GpuProfEndView, RECORD, GPU_PROFILER) \
    X(GpuProfRecordView, RECORD, GPU_PROFILER) \
    X(GpuProfEndRecordedView, RECORD, GPU_PROFILER) \
    X(GpuProfCollect, RECORD, GPU_PROFILER) \
    X(RecordResourceUpdate, RECORD, RESOURCE_FACTORY) \
    X(Clear, RECORD_BUFFER_PRESERVING, RENDER_CONTEXT) \
    X(SetRenderTarget, RECORD_BUFFER_PRESERVING, RENDER_CONTEXT) \
    X(ComputeComposite, RECORD_AND_PUBLISH, THREADED_ONLY) \
    X(RenderDebugPreview, SYNC, RENDER_CONTEXT) \
    X(TryDispatch, SYNC, RENDER_CONTEXT) \
    X(TryDispatchSequence, SYNC, THREADED_ONLY) \
    X(BeginAsyncCompute, SYNC, RENDER_CONTEXT) \
    X(SetRenderTargetColors, SYNC, RENDER_CONTEXT) \
    X(GetLatePipelineBuildCount, SYNC, RENDER_CONTEXT) \
    X(BuildAccelerationStructure, SYNC, RAY_TRACING_DEVICE) \
    X(GpuProfBeginView, SYNC, GPU_PROFILER) \
    X(ExecuteResourceOperation, SYNC, RESOURCE_FACTORY) \
    X(PrepareSkinning, SYNC, THREADED_ONLY) \
    X(BakeSkyLight, SYNC, RESOURCE_FACTORY) \
    X(CreateIblBaker, SYNC, RESOURCE_FACTORY) \
    X(CaptureRenderTargetToPng, SYNC, RESOURCE_FACTORY) \
    X(CaptureRenderTargetToLinearRGBA, SYNC, RESOURCE_FACTORY) \
    X(CreateNativeVertexBuffer, SYNC, RESOURCE_FACTORY) \
    X(CreateNativeGpuWritableVertexBuffer, SYNC, RESOURCE_FACTORY) \
    X(CreateNativeIndexBuffer, SYNC, RESOURCE_FACTORY) \
    X(CreateNativeConstantBuffer, SYNC, RESOURCE_FACTORY) \
    X(CreateNativeShader, SYNC, RESOURCE_FACTORY) \
    X(CreateNativeTexture, SYNC, RESOURCE_FACTORY) \
    X(CreateNativeTextureFromData, SYNC, RESOURCE_FACTORY) \
    X(CreateNativeTextureFromDataMips, SYNC, RESOURCE_FACTORY) \
    X(CreateNativeTextureFromDataMipsAsync, SYNC, RESOURCE_FACTORY) \
    X(IsUploadComplete, SYNC, RESOURCE_FACTORY) \
    X(GetUploadStatus, SYNC, RESOURCE_FACTORY) \
    X(CreateNativeTexture3DFromData, SYNC, RESOURCE_FACTORY) \
    X(CreateNativeTextureFromRenderTarget, SYNC, RESOURCE_FACTORY) \
    X(CreateNativePipelineState, SYNC, RESOURCE_FACTORY) \
    X(CreateNativeRenderTarget, SYNC, RESOURCE_FACTORY) \
    X(CreateNativeCubemapRenderTarget, SYNC, RESOURCE_FACTORY) \
    X(CreateNativeCubeTextureFromRenderTarget, SYNC, RESOURCE_FACTORY) \
    X(CreateNativeComputeTexture, SYNC, RESOURCE_FACTORY) \
    X(CreateNativeComputeTexture3D, SYNC, RESOURCE_FACTORY) \
    X(CreateNativeDynamicTexture, SYNC, RESOURCE_FACTORY) \
    X(CreateNativeStructuredBuffer, SYNC, RESOURCE_FACTORY) \
    X(CreateNativeGpuLocalStructuredBuffer, SYNC, RESOURCE_FACTORY) \
    X(CreateNativeRWStructuredBuffer, SYNC, RESOURCE_FACTORY) \
    X(PrepareShaderReload, SYNC, RESOURCE_FACTORY) \
    X(CreateNativeAccelerationStructure, SYNC, RAY_TRACING_DEVICE) \
    X(GetBackendName, LOCAL, RENDERER_INFO) \
    X(SupportsIndirectDraw, LOCAL, RENDERER_INFO) \
    X(SupportsMeshShaders, LOCAL, RENDERER_INFO) \
    X(SupportsPreparedSkinning, LOCAL, THREADED_ONLY) \
    X(Resize, LOCAL, FRAME_CONTROL) \
    X(GetWidth, LOCAL, RENDERER_INFO) \
    X(GetHeight, LOCAL, RENDERER_INFO) \
    X(GetVSync, LOCAL, RENDERER_INFO) \
    X(GetCapabilities, LOCAL, RENDERER_INFO) \
    X(GpuProfGetResults, LOCAL, GPU_PROFILER) \
    X(GpuProfGetSnapshot, LOCAL, GPU_PROFILER) \
    X(IsRenderThread, LOCAL, RENDERER_INFO) \
    X(SetRenderWaitPump, LOCAL, FRAME_CONTROL) \
    X(TryObserveIdleReadBoundary, LOCAL, TRANSPORT_ONLY) \
    X(TryWithStableBufferStates, LOCAL, TRANSPORT_ONLY) \
    X(TrySubmitPendingCommands, LOCAL, TRANSPORT_ONLY) \
    X(BeginCpuFrame, FRAME, FRAME_CONTROL) \
    X(WaitForCpuFrame, FRAME, FRAME_CONTROL) \
    X(CancelCpuFrame, FRAME, FRAME_CONTROL) \
    X(BeginFrame, FRAME, FRAME_CONTROL) \
    X(EndFrame, FRAME, FRAME_CONTROL) \
    X(RecordFrameTail, FRAME, TRANSPORT_ONLY) \
    X(Shutdown, FRAME, FRAME_CONTROL)

/// @brief FBZZ_THREADED_RENDERER_CALLS の呼び出し名。表の並びと同じ値を持つ。
enum class RendererCall : uint16_t {
#define FBZZ_RENDERER_CALL_ENUM_ROW(name, kind, owner) name,
    FBZZ_THREADED_RENDERER_CALLS(FBZZ_RENDERER_CALL_ENUM_ROW)
#undef FBZZ_RENDERER_CALL_ENUM_ROW
};

/// @brief 表の 1 行。
struct RendererCallInfo {
    const char* name; ///< 呼び出し名。IRenderer などのメソッド名と一致する。
    RendererCallKind kind; ///< 分類。
    RendererInterface owner; ///< 呼び出しを宣言するインターフェース。
};

#define FBZZ_RENDERER_CALL_COUNT_ROW(name, kind, owner) +1
/// @brief 表の行数。
inline constexpr size_t RENDERER_CALL_COUNT = 0 FBZZ_THREADED_RENDERER_CALLS(FBZZ_RENDERER_CALL_COUNT_ROW);
#undef FBZZ_RENDERER_CALL_COUNT_ROW

/// @brief 表の全行。添字は RendererCall の値。
inline constexpr std::array<RendererCallInfo, RENDERER_CALL_COUNT> RENDERER_CALLS{{
#define FBZZ_RENDERER_CALL_INFO_ROW(name, kind, owner) {#name, RendererCallKind::kind, RendererInterface::owner},
    FBZZ_THREADED_RENDERER_CALLS(FBZZ_RENDERER_CALL_INFO_ROW)
#undef FBZZ_RENDERER_CALL_INFO_ROW
}};

/// @brief 呼び出しの分類を返す。
/// @param[in] call 表の呼び出し名。
/// @return 表で宣言された分類。
constexpr RendererCallKind KindOf(RendererCall call) noexcept
{
    return RENDERER_CALLS[static_cast<size_t>(call)].kind;
}

/// @brief 呼び出しを宣言するインターフェースを返す。
/// @param[in] call 表の呼び出し名。
/// @return 表で宣言された所属。
constexpr RendererInterface InterfaceOf(RendererCall call) noexcept
{
    return RENDERER_CALLS[static_cast<size_t>(call)].owner;
}

} // namespace fbzz::renderer
