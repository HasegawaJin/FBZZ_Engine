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
    /// RECORD と同じ。積んだ直後に描画スレッドが空いていれば、その時点までのコマンド列を渡す。処理中なら待たずに列へ残し、次の送信で一緒に渡す。
    RECORD_AND_PUBLISH,
    /// 描画スレッドを止めて完了を待ち、結果を返す。生産側のコマンド列はその前に描画スレッドへ流れる。
    SYNC,
    /// 渡し済みのパケットが終わるのを待ち、生産側のスレッドで実デバイスを呼ぶ。積んだだけの命令は流さない。コマンドリストも、積んだ命令の結果も使わない生成だけが選べる。
    WHILE_IDLE,
    /// 描画スレッドへ渡さず、生産側の保持値か、作成後に変わらない属性で答える。または try-lock で状態を見るだけで待たない。
    /// 描画スレッドが使う表に触れず、デバイスやファイルだけを使う準備も、ここに入る。
    LOCAL,
    /// フレームの開始・終了・取消・終了処理。記録と同期を組み合わせた個別の契約を持つ。
    FRAME,
};

/// @brief 呼び出しがどのインターフェースの宣言か。IRenderer を分けた 12 個 (IRenderContext・IRenderGraphCommands・IPipelinePrecompiler・IRenderResourceOperations・5 つの資源の種類ごとの生成・IGpuProfiler・IRenderFrameControl・IRendererInfo) と、IRenderer の外にある入口 (IRayTracingDevice・ThreadedRenderer・RenderCommandTransport)。
enum class RendererInterface : uint8_t {
    RENDER_CONTEXT, ///< IRenderContext。描画パスが使う、描画・コンピュートの記録と描画先の束縛。
    RENDER_GRAPH_COMMANDS, ///< IRenderGraphCommands。描画グラフの仕組みがパスの境界で記録する、計画したバリアと撮影のプレビュー。
    PIPELINE_PRECOMPILER, ///< IPipelinePrecompiler。PSO の先回りの作成と、間に合わなかった数の診断。
    RESOURCE_OPERATIONS, ///< IRenderResourceOperations。資源の読み戻し・空の畳み込み・資源更新の直列化。
    BUFFER_FACTORY, ///< IBufferFactory。頂点・インデックス・定数・構造化バッファの生成。
    TEXTURE_FACTORY, ///< ITextureFactory。テクスチャの生成と非同期転送の完了判定。
    RENDER_TARGET_FACTORY, ///< IRenderTargetFactory。描画先の生成。
    SHADER_FACTORY, ///< IShaderFactory。シェーダーの生成とホットリロード前の準備。
    PIPELINE_STATE_FACTORY, ///< IPipelineStateFactory。パイプライン状態の生成。
    GPU_PROFILER, ///< IGpuProfiler。GpuProf で始まる計測。
    FRAME_CONTROL, ///< IRenderFrameControl。フレームの開始・終了・同期、寸法・垂直同期の設定。
    RENDERER_INFO, ///< IRendererInfo。名前・寸法・能力の読み取り。
    RAY_TRACING_DEVICE, ///< IRayTracingDevice。加速構造の生成・構築。IRenderer の束ねには含まれるが、用途別インターフェースの外にある。
    THREADED_ONLY, ///< IRenderer にはなく、ThreadedRenderer だけが公開する入口。
    TRANSPORT_ONLY, ///< IRenderer にはなく、RenderCommandTransport だけが公開する入口。他モジュールのフックが ThreadedRenderer::Transport() から呼ぶ。
};

/// @brief ThreadedRenderer が扱う全呼び出しの表。X(呼び出し名, RendererCallKind の値, RendererInterface の値) を 1 行ずつ並べる。
/// @note 3 列目の所属は、呼び出しを宣言するインターフェース。Tests の RendererInterfaceSplitTests が宣言との一致を確かめる。
/// @note TRANSPORT_ONLY の行は、受け渡し口 (RenderCommandTransport) が実装する。呼び出しの分類は表のとおり。
/// @note SetCpuExecutor は ThreadedRenderer が実デバイスへ結線するだけで利用者の入口ではないため、表に載せない (IRenderFrameControl に宣言)。
/// @note IRenderer の仮想関数と、IRenderer の外で ThreadedRenderer だけが公開する入口を含む。
/// @note ThreadedRendererResources の資源生成・読み戻しは SYNC・WHILE_IDLE・LOCAL のどれか。`ThreadedRendererResources` の `Call`・`CreateWhileIdle`・`CallHere` が行う。
/// @note 並びは記録、同期、空き待ち、即時、フレームの順。新しい呼び出しは該当する分類へ 1 行足す。
/// @note 本体は RecordCall / SyncCall など分類に合う補助で書く。補助は表と食い違うとコンパイルエラーにする。
#define FBZZ_THREADED_RENDERER_CALLS(X) \
    X(SetRenderWhenOccluded, RECORD, FRAME_CONTROL) \
    X(Submit, RECORD, RENDER_CONTEXT) \
    X(CullDraw, RECORD, THREADED_ONLY) \
    X(Dispatch, RECORD, RENDER_CONTEXT) \
    X(BeginComputeBatch, RECORD, RENDER_CONTEXT) \
    X(EndComputeBatch, RECORD, RENDER_CONTEXT) \
    X(SetVSync, RECORD, FRAME_CONTROL) \
    X(ClearDepth, RECORD, RENDER_CONTEXT) \
    X(ClearDepthRegion, RECORD, RENDER_CONTEXT) \
    X(SubmitGraphBarriers, RECORD, RENDER_GRAPH_COMMANDS) \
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
    X(RecordResourceUpdate, RECORD, RESOURCE_OPERATIONS) \
    X(Clear, RECORD_BUFFER_PRESERVING, RENDER_CONTEXT) \
    X(SetRenderTarget, RECORD_BUFFER_PRESERVING, RENDER_CONTEXT) \
    X(SetRenderTargetColors, RECORD_BUFFER_PRESERVING, RENDER_CONTEXT) \
    X(ComputeComposite, RECORD_AND_PUBLISH, THREADED_ONLY) \
    X(RenderDebugPreview, SYNC, RENDER_GRAPH_COMMANDS) \
    X(TryDispatch, SYNC, RENDER_CONTEXT) \
    X(TryDispatchSequence, SYNC, THREADED_ONLY) \
    X(GetLatePipelineBuildCount, SYNC, PIPELINE_PRECOMPILER) \
    X(BuildAccelerationStructure, SYNC, RAY_TRACING_DEVICE) \
    X(GpuProfBeginView, SYNC, GPU_PROFILER) \
    X(ExecuteResourceOperation, SYNC, RESOURCE_OPERATIONS) \
    X(BakeSkyLight, SYNC, RESOURCE_OPERATIONS) \
    X(CreateIblBaker, SYNC, RESOURCE_OPERATIONS) \
    X(CaptureRenderTargetToPng, SYNC, RESOURCE_OPERATIONS) \
    X(CaptureRenderTargetToLinearRGBA, SYNC, RESOURCE_OPERATIONS) \
    X(CreateNativeShader, SYNC, SHADER_FACTORY) \
    X(CreateNativeTexture, SYNC, TEXTURE_FACTORY) \
    X(CreateNativeTextureFromData, SYNC, TEXTURE_FACTORY) \
    X(CreateNativeTextureFromDataMips, SYNC, TEXTURE_FACTORY) \
    X(CreateNativeTextureFromDataMipsAsync, SYNC, TEXTURE_FACTORY) \
    X(CreateNativeTextureFromStaged, SYNC, TEXTURE_FACTORY) \
    X(IsUploadComplete, SYNC, TEXTURE_FACTORY) \
    X(GetUploadStatus, SYNC, TEXTURE_FACTORY) \
    X(CreateNativeTexture3DFromData, SYNC, TEXTURE_FACTORY) \
    X(CreateNativeTextureFromRenderTarget, SYNC, TEXTURE_FACTORY) \
    X(CreateNativePipelineState, SYNC, PIPELINE_STATE_FACTORY) \
    X(CreateNativeRenderTarget, SYNC, RENDER_TARGET_FACTORY) \
    X(CreateNativeCubemapRenderTarget, SYNC, RENDER_TARGET_FACTORY) \
    X(CreateNativeCubeTextureFromRenderTarget, SYNC, TEXTURE_FACTORY) \
    X(CreateNativeComputeTexture, SYNC, TEXTURE_FACTORY) \
    X(CreateNativeComputeTexture3D, SYNC, TEXTURE_FACTORY) \
    X(CreateNativeResourceHeap, SYNC, RENDER_TARGET_FACTORY) \
    X(CreateNativePlacedRenderTarget, SYNC, RENDER_TARGET_FACTORY) \
    X(CreateNativePlacedComputeTexture, SYNC, TEXTURE_FACTORY) \
    X(CreateNativeGpuLocalStructuredBuffer, SYNC, BUFFER_FACTORY) \
    X(CreateNativeRWStructuredBuffer, SYNC, BUFFER_FACTORY) \
    X(PrepareShaderReload, SYNC, SHADER_FACTORY) \
    X(CreateNativeAccelerationStructure, SYNC, RAY_TRACING_DEVICE) \
    X(CreateNativeVertexBuffer, WHILE_IDLE, BUFFER_FACTORY) \
    X(CreateNativeGpuWritableVertexBuffer, WHILE_IDLE, BUFFER_FACTORY) \
    X(CreateNativeIndexBuffer, WHILE_IDLE, BUFFER_FACTORY) \
    X(CreateNativeConstantBuffer, WHILE_IDLE, BUFFER_FACTORY) \
    X(CreateNativeStructuredBuffer, WHILE_IDLE, BUFFER_FACTORY) \
    X(CreateNativeDynamicTexture, WHILE_IDLE, TEXTURE_FACTORY) \
    X(GetBackendName, LOCAL, RENDERER_INFO) \
    X(SupportsIndirectDraw, LOCAL, RENDERER_INFO) \
    X(SupportsMeshShaders, LOCAL, RENDERER_INFO) \
    X(Resize, LOCAL, FRAME_CONTROL) \
    X(GetPresentStatus, LOCAL, FRAME_CONTROL) \
    X(GetWidth, LOCAL, RENDERER_INFO) \
    X(GetHeight, LOCAL, RENDERER_INFO) \
    X(GetVSync, LOCAL, RENDERER_INFO) \
    X(GetCapabilities, LOCAL, RENDERER_INFO) \
    X(GpuProfGetResults, LOCAL, GPU_PROFILER) \
    X(GpuProfGetSnapshot, LOCAL, GPU_PROFILER) \
    X(IsRenderThread, LOCAL, RENDERER_INFO) \
    X(SetRenderWaitPump, LOCAL, FRAME_CONTROL) \
    X(PrecompileDraw, LOCAL, PIPELINE_PRECOMPILER) \
    X(LoadCompiledShader, LOCAL, SHADER_FACTORY) \
    X(CanStageTextures, LOCAL, TEXTURE_FACTORY) \
    X(StageNativeTexture, LOCAL, TEXTURE_FACTORY) \
    X(QueryNativeRenderTargetAllocation, LOCAL, RENDER_TARGET_FACTORY) \
    X(QueryNativeComputeTextureAllocation, LOCAL, TEXTURE_FACTORY) \
    X(CanSetRenderTargetColors, LOCAL, RENDER_CONTEXT) \
    X(SetPipelineCacheFile, LOCAL, FRAME_CONTROL) \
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
