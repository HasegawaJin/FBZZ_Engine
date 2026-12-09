/// @file    ThreadedRenderer.hpp
/// @brief   IRenderer を実装し、生産側スレッドの呼び出しを RenderCommandTransport へ記録または同期して渡す。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include "../Geometry/PreparedSkinningBackend.hpp"
#include "RenderCommandTransport.hpp"
#include "ThreadedRendererCalls.hpp"
#include "ThreadedRendererResources.hpp"
#include <Graphics/RHI/Geometry/PreparedSkinning.hpp>
#include <Graphics/RHI/IRenderer.hpp>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <source_location>
#include <span>
#include <utility>
#include <vector>

namespace fbzz::renderer {

/// @brief 生産側スレッドの IRenderer 呼び出しを、RenderCommandTransport 経由で描画スレッドへ渡す IRenderer の代行。
/// @note 責務: 各呼び出しを表 (ThreadedRendererCalls.hpp) の分類 (記録・同期・即時・フレーム) どおりに transport へ積む。
///       補助 (RecordCall / RecordBufferPreservingCall / SyncCall) は表と食い違えばコンパイルエラーにする。
/// @note スレッド親和性: 入口は生産側スレッドから呼ぶ。同期 (SYNC) は描画スレッドの完了を待つため、フレーム中は結果が不要なら記録 (RECORD) を選ぶ。
///       m_native は描画スレッドだけが触る。m_workerFrameTimeline・m_recordedGpuViews は描画スレッド専用、m_completedGpu* は m_snapshotMutex が守る。
/// @note 所有: 実デバイスの IRenderer (基底 ThreadedRendererResources、資源生成・読み戻しは全て同期) と RenderCommandTransport を単独所有する。
class ThreadedRenderer final : public ThreadedRendererResources {
public:
    explicit ThreadedRenderer(std::unique_ptr<IRenderer> native);
    ~ThreadedRenderer() override;

    /// @brief 表で RECORD (または RECORD_AND_PUBLISH) と宣言された呼び出しを記録する。
    /// @tparam CallId 呼び出しを表す表の行。分類が合わなければコンパイルエラー。
    template<RendererCall CallId>
    void RecordCall(std::function<void()> command, OpaqueQueueOrigin origin = OpaqueQueueOrigin::OTHER,
        VertexBufferAccess bufferAccess = VertexBufferAccess::UNKNOWN, bool cpuShadowTransfer = false)
    {
        static_assert(KindOf(CallId) == RendererCallKind::RECORD || KindOf(CallId) == RendererCallKind::RECORD_AND_PUBLISH,
            "Only calls declared RECORD in the table may use RecordCall");
        m_transport.Record(std::move(command), cpuShadowTransfer, origin, bufferAccess);
    }

    /// @brief 表で RECORD_BUFFER_PRESERVING と宣言された呼び出しを記録する。
    template<RendererCall CallId>
    void RecordBufferPreservingCall(std::function<void()> command, OpaqueQueueOrigin origin = OpaqueQueueOrigin::OTHER)
    {
        static_assert(KindOf(CallId) == RendererCallKind::RECORD_BUFFER_PRESERVING,
            "Only calls declared RECORD_BUFFER_PRESERVING in the table may use RecordBufferPreservingCall");
        m_transport.RecordBufferStatePreserving(std::move(command), origin);
    }

    /// @brief 表で SYNC と宣言された呼び出しを、描画スレッドで実行して完了を待つ。
    template<RendererCall CallId, typename Function>
    auto SyncCall(Function&& function, std::source_location caller = std::source_location::current())
        -> decltype(function())
    {
        static_assert(KindOf(CallId) == RendererCallKind::SYNC, "Only calls declared SYNC in the table may use SyncCall");
        return m_transport.Sync(std::forward<Function>(function), caller);
    }

    /// 【即時 (LOCAL): 生産側の保持値で答える。描画スレッドを待たない】

    const char* GetBackendName() const override { return m_native->GetBackendName(); }
    bool SupportsIndirectDraw() const override { return m_supportsIndirectDraw; }
    bool SupportsMeshShaders() const override { return m_supportsMeshShaders; }
    bool SupportsPreparedSkinning() const noexcept;
    void Resize(uint32_t width, uint32_t height) override;
    uint32_t GetWidth() const override { return m_width; }
    uint32_t GetHeight() const override { return m_height; }
    bool GetVSync() const override { return m_vsync; }
    GraphicsCapabilities GetCapabilities() const override { return m_capabilities; }
    const std::vector<GpuPassProfile>& GpuProfGetResults() const override;
    const GpuProfilerSnapshot& GpuProfGetSnapshot() const override;
    bool IsRenderThread() const override { return m_transport.IsRenderThread(); }
    void SetRenderWaitPump(void (*pump)()) override { m_transport.SetWaitPump(pump); }

    /// 【記録 (RECORD): コマンド列へ積んで即座に返る。戻り値が要るものは固定値を返す】

    void SetRenderWhenOccluded(bool enabled) override;
    void Submit(const DrawCall& call, ResourceManager& resources) override;
    void CullDraw(const ComputeCall& compute, const DrawCall& indirect, const DrawCall& fallback,
        ResourceManager& resources, const ComputeCall* setup);
    void Dispatch(const ComputeCall& call, ResourceManager& resources) override;
    void BeginComputeBatch() override;
    void EndComputeBatch() override;
    void EndAsyncCompute() override;
    void RequestPipeline(const PipelineRequest& request, ResourceManager& resources) override;
    void FlushPipelineRequests() override;
    void SetVSync(bool enabled) override;
    void ClearDepth() override;
    void ClearDepthRegion(uint32_t x, uint32_t y, uint32_t width, uint32_t height) override;
    void SetViewport(uint32_t x, uint32_t y, uint32_t width, uint32_t height) override;
    void SetRenderTargetFace(ResourceHandle<RenderTargetTag> target, uint32_t face, uint32_t mip, ResourceManager& resources) override;
    void GpuProfBeginFrame() override;
    void GpuProfEndFrame() override;
    void GpuProfBeginPass(const char* name) override;
    void GpuProfEndPass(const char* name) override;
    void GpuProfEndView() override;
    bool GpuProfRecordView(const GpuProfilerViewMetadata& metadata) override;
    void GpuProfEndRecordedView() override;
    void GpuProfCollect() override;
    bool RecordResourceUpdate(std::function<void()> operation) override;
    /// @note 頂点バッファーを変更しない記録 (RECORD_BUFFER_PRESERVING)。
    void Clear(const math::Vector4& color) override;
    void SetRenderTarget(ResourceHandle<RenderTargetTag> target, ResourceManager& resources) override;
    /// @note 記録 (RECORD_AND_PUBLISH)。積んだ直後に、その時点までのコマンド列を公開する。
    void ComputeComposite(const ComputeCall& compute, ResourceHandle<RenderTargetTag> target,
        const DrawCall& composite, ResourceManager& resources);

    /// 【同期 (SYNC): 描画スレッドを止めて完了を待つ。フレーム中の多用は避ける】

    bool RenderDebugPreview(const DrawCall& call, ResourceHandle<RenderTargetTag> target, ResourceManager& resources) override;
    bool TryDispatch(const ComputeCall& call, ResourceManager& resources) override;
    void TryDispatchSequence(std::span<const ComputeCall> calls, std::span<uint8_t> receipts,
        ResourceManager& resources, bool stopOnFailure);
    bool BeginAsyncCompute(ResourceManager& resources) override;
    bool SetRenderTargetColors(std::span<const RenderTargetColorAttachment> colors, ResourceManager& resources) override;
    uint64_t GetLatePipelineBuildCount() const override;
    bool BuildAccelerationStructure(ResourceHandle<AccelerationStructureTag> handle, ResourceManager& resources) override;
    bool GpuProfBeginView(const GpuProfilerViewMetadata& metadata) override;
    void ExecuteResourceOperation(const std::function<void()>& operation) override;
    std::unique_ptr<prepared_skinning_detail::NativeWork> PrepareSkinning(ResourceManager& resources,
        ResourceHandle<ShaderTag> shader, std::span<const CapturedSkinningRequest> requests,
        std::span<const math::Matrix4> matrices);

    /// 【フレーム (FRAME): 開始・終了・取消・終了処理】

    void BeginCpuFrame(uint64_t serial) override;
    /// @note 描画スレッドが空になるまで待つ。
    void WaitForCpuFrame() override;
    void CancelCpuFrame() override;
    void BeginFrame() override;
    void EndFrame() override;
    /// @note 描画スレッドで実デバイスを終了し、描画スレッドを止める。2 回目以降は何もしない。
    void Shutdown() override;

    /// @brief 他モジュールのフック (ThreadedRendererHooks.cpp) が、窓口の IRenderer から辿る受け渡し口。
    /// @note 早期送信・読み取り境界の観測・フレーム末尾の預け入れは IRenderer の契約ではないため、ここから RenderCommandTransport を直接呼ぶ。
    RenderCommandTransport& Transport() { return m_transport; }

private:
    void CloseRecordedGpuViews();

    /// @note 宣言順により、描画スレッドの停止 (m_transport の破棄) が以降のメンバーの破棄より後になる。
    RenderCommandTransport m_transport; ///< コマンドの記録・公開・描画スレッド・同期。ThreadedRendererResources の同期もここを通る。
    GraphicsCapabilities m_capabilities; ///< 作成時に取得した実デバイスの能力。
    bool m_supportsIndirectDraw = false; ///< 作成時に取得した間接描画の対応。
    bool m_supportsMeshShaders = false; ///< 作成時に取得したメッシュシェーダーの対応。
    uint64_t m_workerFrameTimeline = 0; ///< 描画スレッド側のフレームのタイムライン記録。描画スレッドだけが触る。
    /// @note Worker-only state spans synchronous packet splits; failed nested views suppress only their own markers.
    std::vector<bool> m_recordedGpuViews; ///< 記録済みの GPU ビューが実際に開いたか。描画スレッドだけが触る。
    uint32_t m_width = 0; ///< 生産側から見た幅。
    uint32_t m_height = 0; ///< 生産側から見た高さ。
    bool m_vsync = false; ///< 生産側から見た垂直同期の設定。
    bool m_resizePending = false; ///< 次のフレーム開始で Resize を記録する必要があるか。
    mutable std::mutex m_snapshotMutex; ///< GPU プロファイルの完了結果を守る。
    GpuProfilerSnapshot m_completedGpuSnapshot; ///< 描画スレッドが完了時に保存した GPU スナップショット。
    std::vector<GpuPassProfile> m_completedGpuResults; ///< 描画スレッドが完了時に保存した GPU パス結果。
    mutable GpuProfilerSnapshot m_gpuSnapshot; ///< 呼び出し側へ参照で返すスナップショットの複製。
    mutable std::vector<GpuPassProfile> m_gpuResults; ///< 呼び出し側へ参照で返すパス結果の複製。
};

} // namespace fbzz::renderer
