/// @file    ThreadedRenderer.hpp
/// @brief   IRenderer を実装し、生産側スレッドの呼び出しを描画スレッドへ記録または同期して渡す。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include "../Geometry/PreparedSkinningBackend.hpp"
#include "ThreadedRendererCalls.hpp"
#include "ThreadedRendererResources.hpp"
#include <Graphics/Effects/Animation/PreparedSkinning.hpp>
#include <Graphics/Renderer/Commands/RenderThread.hpp>
#include <Graphics/Renderer/IRenderer.hpp>
#include <array>
#include <atomic>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <source_location>
#include <span>
#include <thread>
#include <utility>
#include <vector>

namespace fbzz::renderer {

enum class ResourceSubmitOutcome : uint8_t { UNKNOWN, SUCCESS, MIXED, REENTRY, NO_QUEUED, WORKER, SERIAL_EXHAUSTED, BUSY };
enum class EarlySubmitKind : uint8_t { CPU_SHADOW_TRANSFERS, SKINNING_READ_AHEAD };
enum class VertexBufferAccess : uint8_t { UNKNOWN, PRESERVING };
enum class OpaqueQueueOrigin : uint8_t { OTHER, RESOURCE_UPDATE, IMGUI_GPU_PREPARE, BEGIN_FRAME, GPU_PROFILER };

using CommandList = std::vector<std::function<void()>>;

/// @note Producer は idle 待ちまたは submission reservation 後だけ取得する。worker は完了通知前に返却し、既存 mutex で同期する。
class CommandStoragePool final {
public:
    CommandList Acquire()
    {
        size_t selected = 0;
        for (size_t index = 1; index < m_recycled.size(); ++index) {
            if (m_recycled[index].capacity() > m_recycled[selected].capacity()) {
                selected = index;
            }
        }
        return std::move(m_recycled[selected]);
    }
    /// @pre Capture の破棄が完了した空配列だけを渡す。
    void Recycle(CommandList&& commands)
    {
        assert(commands.empty());
        if (commands.capacity() == 0 || commands.capacity() > MAX_COMMANDS) {
            return;
        }
        size_t selected = 0;
        for (size_t index = 1; index < m_recycled.size(); ++index) {
            if (m_recycled[index].capacity() < m_recycled[selected].capacity()) {
                selected = index;
            }
        }
        if (commands.capacity() > m_recycled[selected].capacity()) {
            m_recycled[selected] = std::move(commands);
        }
    }
private:
    static constexpr size_t MAX_COMMANDS = 16384;
    std::array<CommandList, 3> m_recycled; ///< 再利用する空のコマンド列。容量の大きい順に貸し出す。
};

/// @brief 生産側スレッドの IRenderer 呼び出しを描画スレッドへ渡すファサード。
/// @note 各呼び出しの分類 (記録・同期・即時・フレーム) は ThreadedRendererCalls.hpp の表で宣言する。
/// @note 本体は分類に合う補助 (RecordCall / RecordBufferPreservingCall / SyncCall) で書き、表と食い違えばコンパイルエラーになる。
/// @note 同期 (SYNC) の呼び出しは描画スレッドの完了を待つため、呼び出した生産側スレッドが止まる。
///       フレーム中の呼び出しは、結果が不要なら記録 (RECORD) の方を選ぶ。
/// @note 資源生成・読み戻し (CreateNative*、BakeSkyLight など) は基底 ThreadedRendererResources が全て同期で転送する。
class ThreadedRenderer final : public ThreadedRendererResources {
public:
    explicit ThreadedRenderer(std::unique_ptr<IRenderer> native);
    ~ThreadedRenderer() override;

    /// 【基本の入口 (分類済みの補助と、フレーム境界・ImGui 描画が使う素の入口)】

    /// @brief 描画スレッドで function を実行し、完了を待って結果を返す。描画スレッド上なら直接実行する。
    /// @note 呼び出しの分類は SyncCall の方で表と照合する。ここは ImGui 描画とフレーム終了処理が使う素の入口。
    template<typename Function>
    auto Sync(Function&& function, std::source_location caller = std::source_location::current()) -> decltype(function());

    /// @brief command を描画スレッド用のコマンド列へ積む。CPU フレームが閉じていれば同期へ切り替える。
    /// @param[in] command 描画スレッドで実行する処理。
    /// @param[in] cpuShadowTransfer CPU 側の影転送なら true。早期送信の可否に使う。
    /// @param[in] opaqueOrigin 診断ラベルの由来。送信の可否には使わない。
    /// @param[in] bufferAccess 頂点バッファーを変更しないと宣言するなら PRESERVING。
    void Record(std::function<void()> command, bool cpuShadowTransfer = false,
        OpaqueQueueOrigin opaqueOrigin = OpaqueQueueOrigin::OTHER,
        VertexBufferAccess bufferAccess = VertexBufferAccess::UNKNOWN);

    /// @brief 頂点バッファーを変更しない命令を積む。
    void RecordBufferStatePreserving(std::function<void()> command, OpaqueQueueOrigin origin = OpaqueQueueOrigin::OTHER);

    /// @brief 表で RECORD (または RECORD_AND_PUBLISH) と宣言された呼び出しを記録する。
    /// @tparam CallId 呼び出しを表す表の行。分類が合わなければコンパイルエラー。
    template<RendererCall CallId>
    void RecordCall(std::function<void()> command, OpaqueQueueOrigin origin = OpaqueQueueOrigin::OTHER,
        VertexBufferAccess bufferAccess = VertexBufferAccess::UNKNOWN, bool cpuShadowTransfer = false)
    {
        static_assert(KindOf(CallId) == RendererCallKind::RECORD || KindOf(CallId) == RendererCallKind::RECORD_AND_PUBLISH,
            "表で RECORD と宣言された呼び出しだけが RecordCall を使える");
        Record(std::move(command), cpuShadowTransfer, origin, bufferAccess);
    }

    /// @brief 表で RECORD_BUFFER_PRESERVING と宣言された呼び出しを記録する。
    template<RendererCall CallId>
    void RecordBufferPreservingCall(std::function<void()> command, OpaqueQueueOrigin origin = OpaqueQueueOrigin::OTHER)
    {
        static_assert(KindOf(CallId) == RendererCallKind::RECORD_BUFFER_PRESERVING,
            "表で RECORD_BUFFER_PRESERVING と宣言された呼び出しだけが RecordBufferPreservingCall を使える");
        RecordBufferStatePreserving(std::move(command), origin);
    }

    /// @brief 表で SYNC と宣言された呼び出しを、描画スレッドで実行して完了を待つ。
    template<RendererCall CallId, typename Function>
    auto SyncCall(Function&& function, std::source_location caller = std::source_location::current())
        -> decltype(function())
    {
        static_assert(KindOf(CallId) == RendererCallKind::SYNC, "表で SYNC と宣言された呼び出しだけが SyncCall を使える");
        return Sync(std::forward<Function>(function), caller);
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
    bool IsRenderThread() const override { return m_thread.IsCurrentThread(); }
    void SetRenderWaitPump(void (*pump)()) override { m_thread.SetWaitPump(pump); }
    /// @brief 実行中の同期がなく描画スレッドが空のときだけ、読み取り境界の番号を得る。待たない。
    bool TryObserveIdleReadBoundary(uint64_t& submission, uint64_t& revision);
    /// @brief 頂点バッファーの状態が安定している間だけ read を呼ぶ。条件が揃わなければ待たずに false。
    bool TryWithStableBufferStates(void (*read)(void*), void* context);
    /// @brief 溜まった記録を早期に描画スレッドへ公開する。ロックが取れなければ待たずに結果で返す。
    ResourceSubmitOutcome TrySubmitPendingCommands(EarlySubmitKind kind);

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
    /// @brief フレーム末尾へ回す操作を預ける。CPU フレームが閉じていれば false。
    bool RecordFrameTail(std::function<void()> operation);
    /// @note 描画スレッドを止めて実デバイスを終了する。
    void Shutdown() override;

private:
    void CloseRecordedGpuViews();
    void ExecuteAndWait(std::function<void()> operation);
    bool SubmitCommands();
    void WaitForSubmissionSlot();
    void Flush();

    /// @note 宣言順により worker の Stop/join が storage 破棄より先になる。
    CommandStoragePool m_commandStorage; ///< 送信済みコマンド列の容量を再利用する。
    RenderThread m_thread; ///< 実デバイスを動かす描画スレッド。
    GraphicsCapabilities m_capabilities; ///< 作成時に取得した実デバイスの能力。
    bool m_supportsIndirectDraw = false; ///< 作成時に取得した間接描画の対応。
    bool m_supportsMeshShaders = false; ///< 作成時に取得したメッシュシェーダーの対応。
    CommandList m_commands; ///< 未送信のコマンド列。m_commandsMutex で守る。
    CommandList m_frameTailOperations; ///< EndFrame まで同期操作へ渡さない遅延描画命令。
    uint64_t m_applicationSerial = 0; ///< BeginCpuFrame で受けたアプリケーション側のフレーム番号。
    uint64_t m_workerFrameTimeline = 0; ///< 描画スレッド側のフレームのタイムライン記録。
    /// @note Worker-only state spans synchronous packet splits; failed nested views suppress only their own markers.
    std::vector<bool> m_recordedGpuViews; ///< 記録済みの GPU ビューが実際に開いたか。描画スレッドだけが触る。
    uint64_t m_submissionSerial = 0; ///< 最後に送信したパケットの番号。
    std::atomic<uint64_t> m_bufferReadRevision{0}; ///< 呼び出しのたびに進む、バッファー読み取りの版。
    const std::thread::id m_producerThread = std::this_thread::get_id(); ///< 生産側スレッド。
    uint32_t m_width = 0; ///< 生産側から見た幅。
    uint32_t m_height = 0; ///< 生産側から見た高さ。
    bool m_vsync = false; ///< 生産側から見た垂直同期の設定。
    bool m_cpuFrameOpen = false; ///< BeginCpuFrame から EndFrame までの間か。
    bool m_resourceUpdatesOnly = true; ///< 未送信のコマンドが CPU 影転送だけか。
    bool m_pendingBufferMutation = false; ///< 未送信のパケットが頂点バッファーを変更し得るか。
    uint64_t m_bufferMutationSerial = 0; ///< 頂点バッファーを変更し得る最新の送信番号。
    uint64_t m_skinningReadAheadSerial = 0; ///< 早期送信したスキニングのパケット番号。
    bool m_synchronousActive = false; ///< 同期処理の実行中か。
    bool m_resizePending = false; ///< 次のフレーム開始で Resize を記録する必要があるか。
    bool m_shutdown = false; ///< Shutdown 済みか。
    std::mutex m_commandsMutex; ///< コマンド列と送信状態を守る。
    std::recursive_mutex m_executionMutex; ///< 同期と送信の順序を守る。
    mutable std::mutex m_snapshotMutex; ///< GPU プロファイルの完了結果を守る。
    GpuProfilerSnapshot m_completedGpuSnapshot; ///< 描画スレッドが完了時に保存した GPU スナップショット。
    std::vector<GpuPassProfile> m_completedGpuResults; ///< 描画スレッドが完了時に保存した GPU パス結果。
    mutable GpuProfilerSnapshot m_gpuSnapshot; ///< 呼び出し側へ参照で返すスナップショットの複製。
    mutable std::vector<GpuPassProfile> m_gpuResults; ///< 呼び出し側へ参照で返すパス結果の複製。
};

} // namespace fbzz::renderer
