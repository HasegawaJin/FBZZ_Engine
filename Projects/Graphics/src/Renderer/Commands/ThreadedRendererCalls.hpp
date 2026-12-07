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

/// @brief ThreadedRenderer が扱う全呼び出しの表。X(呼び出し名, RendererCallKind の値) を 1 行ずつ並べる。
/// @note IRenderer の仮想関数と、IRenderer の外で ThreadedRenderer だけが公開する入口を含む。
/// @note ThreadedRendererResources の資源生成・読み戻しは全行 SYNC。`ThreadedRendererResources::Call` が同期を行う。
/// @note 並びは記録、同期、即時、フレームの順。新しい呼び出しは該当する分類へ 1 行足す。
/// @note 本体は RecordCall / SyncCall など分類に合う補助で書く。補助は表と食い違うとコンパイルエラーにする。
#define FBZZ_THREADED_RENDERER_CALLS(X) \
    X(SetRenderWhenOccluded, RECORD) \
    X(Submit, RECORD) \
    X(CullDraw, RECORD) \
    X(Dispatch, RECORD) \
    X(BeginComputeBatch, RECORD) \
    X(EndComputeBatch, RECORD) \
    X(EndAsyncCompute, RECORD) \
    X(RequestPipeline, RECORD) \
    X(FlushPipelineRequests, RECORD) \
    X(SetVSync, RECORD) \
    X(ClearDepth, RECORD) \
    X(ClearDepthRegion, RECORD) \
    X(SetViewport, RECORD) \
    X(SetRenderTargetFace, RECORD) \
    X(GpuProfBeginFrame, RECORD) \
    X(GpuProfEndFrame, RECORD) \
    X(GpuProfBeginPass, RECORD) \
    X(GpuProfEndPass, RECORD) \
    X(GpuProfEndView, RECORD) \
    X(GpuProfRecordView, RECORD) \
    X(GpuProfEndRecordedView, RECORD) \
    X(GpuProfCollect, RECORD) \
    X(RecordResourceUpdate, RECORD) \
    X(Clear, RECORD_BUFFER_PRESERVING) \
    X(SetRenderTarget, RECORD_BUFFER_PRESERVING) \
    X(ComputeComposite, RECORD_AND_PUBLISH) \
    X(RenderDebugPreview, SYNC) \
    X(TryDispatch, SYNC) \
    X(TryDispatchSequence, SYNC) \
    X(BeginAsyncCompute, SYNC) \
    X(SetRenderTargetColors, SYNC) \
    X(GetLatePipelineBuildCount, SYNC) \
    X(BuildAccelerationStructure, SYNC) \
    X(GpuProfBeginView, SYNC) \
    X(ExecuteResourceOperation, SYNC) \
    X(PrepareSkinning, SYNC) \
    X(BakeSkyLight, SYNC) \
    X(CreateIblBaker, SYNC) \
    X(CaptureRenderTargetToPng, SYNC) \
    X(CaptureRenderTargetToLinearRGBA, SYNC) \
    X(CreateNativeVertexBuffer, SYNC) \
    X(CreateNativeGpuWritableVertexBuffer, SYNC) \
    X(CreateNativeIndexBuffer, SYNC) \
    X(CreateNativeConstantBuffer, SYNC) \
    X(CreateNativeShader, SYNC) \
    X(CreateNativeTexture, SYNC) \
    X(CreateNativeTextureFromData, SYNC) \
    X(CreateNativeTextureFromDataMips, SYNC) \
    X(CreateNativeTextureFromDataMipsAsync, SYNC) \
    X(IsUploadComplete, SYNC) \
    X(GetUploadStatus, SYNC) \
    X(CreateNativeTexture3DFromData, SYNC) \
    X(CreateNativeTextureFromRenderTarget, SYNC) \
    X(CreateNativePipelineState, SYNC) \
    X(CreateNativeRenderTarget, SYNC) \
    X(CreateNativeCubemapRenderTarget, SYNC) \
    X(CreateNativeCubeTextureFromRenderTarget, SYNC) \
    X(CreateNativeComputeTexture, SYNC) \
    X(CreateNativeComputeTexture3D, SYNC) \
    X(CreateNativeDynamicTexture, SYNC) \
    X(CreateNativeStructuredBuffer, SYNC) \
    X(CreateNativeGpuLocalStructuredBuffer, SYNC) \
    X(CreateNativeRWStructuredBuffer, SYNC) \
    X(PrepareShaderReload, SYNC) \
    X(CreateNativeAccelerationStructure, SYNC) \
    X(GetBackendName, LOCAL) \
    X(SupportsIndirectDraw, LOCAL) \
    X(SupportsMeshShaders, LOCAL) \
    X(SupportsPreparedSkinning, LOCAL) \
    X(Resize, LOCAL) \
    X(GetWidth, LOCAL) \
    X(GetHeight, LOCAL) \
    X(GetVSync, LOCAL) \
    X(GetCapabilities, LOCAL) \
    X(GpuProfGetResults, LOCAL) \
    X(GpuProfGetSnapshot, LOCAL) \
    X(IsRenderThread, LOCAL) \
    X(SetRenderWaitPump, LOCAL) \
    X(TryObserveIdleReadBoundary, LOCAL) \
    X(TryWithStableBufferStates, LOCAL) \
    X(TrySubmitPendingCommands, LOCAL) \
    X(BeginCpuFrame, FRAME) \
    X(WaitForCpuFrame, FRAME) \
    X(CancelCpuFrame, FRAME) \
    X(BeginFrame, FRAME) \
    X(EndFrame, FRAME) \
    X(RecordFrameTail, FRAME) \
    X(Shutdown, FRAME)

/// @brief FBZZ_THREADED_RENDERER_CALLS の呼び出し名。表の並びと同じ値を持つ。
enum class RendererCall : uint16_t {
#define FBZZ_RENDERER_CALL_ENUM_ROW(name, kind) name,
    FBZZ_THREADED_RENDERER_CALLS(FBZZ_RENDERER_CALL_ENUM_ROW)
#undef FBZZ_RENDERER_CALL_ENUM_ROW
};

/// @brief 表の 1 行。
struct RendererCallInfo {
    const char* name; ///< 呼び出し名。IRenderer などのメソッド名と一致する。
    RendererCallKind kind; ///< 分類。
};

#define FBZZ_RENDERER_CALL_COUNT_ROW(name, kind) +1
/// @brief 表の行数。
inline constexpr size_t RENDERER_CALL_COUNT = 0 FBZZ_THREADED_RENDERER_CALLS(FBZZ_RENDERER_CALL_COUNT_ROW);
#undef FBZZ_RENDERER_CALL_COUNT_ROW

/// @brief 表の全行。添字は RendererCall の値。
inline constexpr std::array<RendererCallInfo, RENDERER_CALL_COUNT> RENDERER_CALLS{{
#define FBZZ_RENDERER_CALL_INFO_ROW(name, kind) {#name, RendererCallKind::kind},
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

} // namespace fbzz::renderer
