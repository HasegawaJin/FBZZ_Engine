/// @file    ThreadedRenderer.hpp
/// @brief   IRenderer を実装し、生産側スレッドの呼び出しを RenderCommandTransport へ記録または同期して渡す。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include "RenderCommandTransport.hpp"
#include "ThreadedRendererCalls.hpp"
#include "ThreadedRendererResources.hpp"
#include <Graphics/RHI/IRenderer.hpp>
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <source_location>
#include <span>
#include <unordered_set>
#include <utility>
#include <vector>

namespace fbzz::renderer {
struct ComputeCompositeReceipt;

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
    /// @tparam Command 引数なしで呼べる処理。RenderCommand へ置くので、大きな引数の複製を持っても命令ごとのヒープ確保は起きない。
    template<RendererCall CallId, typename Command>
    void RecordCall(Command&& command, OpaqueQueueOrigin origin = OpaqueQueueOrigin::OTHER,
        VertexBufferAccess bufferAccess = VertexBufferAccess::UNKNOWN, bool cpuShadowTransfer = false)
    {
        static_assert(KindOf(CallId) == RendererCallKind::RECORD || KindOf(CallId) == RendererCallKind::RECORD_AND_PUBLISH,
            "Only calls declared RECORD in the table may use RecordCall");
        m_transport.Record(std::forward<Command>(command), cpuShadowTransfer, origin, bufferAccess);
    }

    /// @brief 表で RECORD_BUFFER_PRESERVING と宣言された呼び出しを記録する。
    template<RendererCall CallId, typename Command>
    void RecordBufferPreservingCall(Command&& command, OpaqueQueueOrigin origin = OpaqueQueueOrigin::OTHER)
    {
        static_assert(KindOf(CallId) == RendererCallKind::RECORD_BUFFER_PRESERVING,
            "Only calls declared RECORD_BUFFER_PRESERVING in the table may use RecordBufferPreservingCall");
        m_transport.RecordBufferStatePreserving(std::forward<Command>(command), origin);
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
    void Resize(uint32_t width, uint32_t height) override;
    [[nodiscard]] PresentStatus GetPresentStatus() const override { return m_presentStatus.load(std::memory_order_relaxed); }
    uint32_t GetWidth() const override { return m_width; }
    uint32_t GetHeight() const override { return m_height; }
    bool GetVSync() const override { return m_vsync; }
    GraphicsCapabilities GetCapabilities() const override { return m_capabilities; }
    const std::vector<GpuPassProfile>& GpuProfGetResults() const override;
    const GpuProfilerSnapshot& GpuProfGetSnapshot() const override;
    bool IsRenderThread() const override { return m_transport.IsRenderThread(); }
    void SetRenderWaitPump(void (*pump)()) override { m_transport.SetWaitPump(pump); }
    /// @note 実デバイスの PrecompileDraw を生産側スレッドでそのまま呼ぶ。実デバイスが生産側からの呼び出しを許す入口は、これと CanSetRenderTargetColors だけ。
    void PrecompileDraw(const DrawCall& call, const DrawTargetBinding& target, ResourceManager& resources) override;
    /// @note 実デバイスへ生産側スレッドでそのまま問い合わせる。描画先の作成後に変わらない属性だけを読むので、描画スレッドの処理中でも答えは同じ。
    [[nodiscard]] bool CanSetRenderTargetColors(std::span<const RenderTargetColorAttachment> colors, ResourceManager& resources) const override
    {
        return m_native->CanSetRenderTargetColors(colors, resources);
    }
    /// @note 実デバイスへそのまま渡す。読み書きと作成の開始は実デバイスの PSO キャッシュが錠の下で行うので、生産側から呼んでよい。
    void SetPipelineCacheFile(const std::filesystem::path& path) override { m_native->SetPipelineCacheFile(path); }

    /// 【記録 (RECORD): コマンド列へ積んで即座に返る。戻り値が要るものは固定値を返す】

    void SetRenderWhenOccluded(bool enabled) override;
    void Submit(const DrawCall& call, ResourceManager& resources) override;
    void CullDraw(const ComputeCall& compute, const DrawCall& indirect, const DrawCall& fallback,
        ResourceManager& resources, const ComputeCall* setup);
    void Dispatch(const ComputeCall& call, ResourceManager& resources) override;
    void BeginComputeBatch() override;
    void EndComputeBatch() override;
    void SetVSync(bool enabled) override;
    void ClearDepth() override;
    void ClearDepthRegion(uint32_t x, uint32_t y, uint32_t width, uint32_t height) override;
    void SubmitGraphBarriers(std::span<const GraphBarrierCommand> barriers, ResourceManager& resources) override;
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
    /// @return CanSetRenderTargetColors が受け付ける組なら、積んで true。受け付けない組は積まず、描画先を変えない。
    /// @note 束縛の完了は待たない。描画スレッド上で呼んだときだけ、その場で束縛した結果を返す。
    bool SetRenderTargetColors(std::span<const RenderTargetColorAttachment> colors, ResourceManager& resources) override;
    /// @note 記録 (RECORD_AND_PUBLISH)。描画スレッドが空いていれば、積んだ直後にその時点までのコマンド列を渡す。
    /// @param[out] receipt 描画スレッドが実行した結果を書く受領証。結果が要らなければ空。
    void ComputeComposite(const ComputeCall& compute, ResourceHandle<RenderTargetTag> target,
        const DrawCall& composite, ResourceManager& resources, std::shared_ptr<ComputeCompositeReceipt> receipt);

    /// 【同期 (SYNC): 描画スレッドを止めて完了を待つ。フレーム中の多用は避ける】

    bool RenderDebugPreview(const DrawCall& call, ResourceHandle<RenderTargetTag> target, ResourceManager& resources) override;
    bool TryDispatch(const ComputeCall& call, ResourceManager& resources) override;
    void TryDispatchSequence(std::span<const ComputeCall> calls, std::span<uint8_t> receipts,
        ResourceManager& resources, bool stopOnFailure);
    uint64_t GetLatePipelineBuildCount() const override;
    bool BuildAccelerationStructure(ResourceHandle<AccelerationStructureTag> handle, ResourceManager& resources) override;
    bool GpuProfBeginView(const GpuProfilerViewMetadata& metadata) override;
    void ExecuteResourceOperation(const std::function<void()>& operation) override;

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
    /// @brief 積む描画の組み合わせを初めて見たときだけ、実デバイスに PSO の作成を先回りさせる。描画スレッド上では何もしない。
    /// @param[in] call これから積む描画。
    /// @param[in] target その描画のときに束縛されている描画先。
    /// @param[in] resources call のハンドルを解決する管理器。
    void PrecompileSubmittedDraw(const DrawCall& call, const DrawTargetBinding& target, ResourceManager& resources);

    /// @brief 先回りの作成を始めた描画の組み合わせ。ハンドルの値だけで比べ、資源は引かない。
    struct PrecompiledDraw {
        ResourceHandle<ShaderTag> shader; ///< 描画のシェーダー。
        ResourceHandle<PipelineStateTag> state; ///< 描画の PSO 記述。
        DrawTargetBinding target; ///< 描画のときに束縛されている描画先。
        PrimitiveTopology topology = PrimitiveTopology::TRIANGLE_LIST; ///< 頂点列の組み立て方式。
        bool meshShader = false; ///< メッシュシェーダー経路か。
        const ResourceManager* resources = nullptr; ///< ハンドルを解決する管理器。
        /// @brief 全項目が等しいかを比較する。
        bool operator==(const PrecompiledDraw& other) const
        {
            return shader.id == other.shader.id && shader.gen == other.shader.gen && shader.owner == other.shader.owner
                && state.id == other.state.id && state.gen == other.state.gen && state.owner == other.state.owner
                && target.target.id == other.target.target.id && target.target.gen == other.target.target.gen
                && target.target.owner == other.target.target.owner
                && target.explicitColorCount == other.target.explicitColorCount
                && topology == other.topology && meshShader == other.meshShader && resources == other.resources;
        }
    };
    /// @brief PrecompiledDraw のハンドルの値を混ぜたハッシュ。
    struct PrecompiledDrawHash {
        size_t operator()(const PrecompiledDraw& draw) const;
    };

    /// @note 宣言順により、描画スレッドの停止 (m_transport の破棄) が以降のメンバーの破棄より後になる。
    RenderCommandTransport m_transport; ///< コマンドの記録・公開・描画スレッド・同期。ThreadedRendererResources の同期もここを通る。
    GraphicsCapabilities m_capabilities; ///< 作成時に取得した実デバイスの能力。
    bool m_supportsIndirectDraw = false; ///< 作成時に取得した間接描画の対応。
    bool m_supportsMeshShaders = false; ///< 作成時に取得したメッシュシェーダーの対応。
    uint64_t m_workerFrameTimeline = 0; ///< 描画スレッド側のフレームのタイムライン記録。描画スレッドだけが触る。
    std::atomic<PresentStatus> m_presentStatus{PresentStatus::NOT_PRESENTED}; ///< 描画スレッドが最後に終えたフレームの表示結果。
    /// @note Worker-only state spans synchronous packet splits; failed nested views suppress only their own markers.
    std::vector<bool> m_recordedGpuViews; ///< 記録済みの GPU ビューが実際に開いたか。描画スレッドだけが触る。
    uint32_t m_width = 0; ///< 生産側から見た幅。
    uint32_t m_height = 0; ///< 生産側から見た高さ。
    bool m_vsync = false; ///< 生産側から見た垂直同期の設定。
    bool m_resizePending = false; ///< 次のフレーム開始で Resize を記録する必要があるか。
    DrawTargetBinding m_boundTarget; ///< 生産側から見た、いま束縛している描画先。生産側スレッドだけが触る。
    /// @note ふるいなので、外れても描画は正しい (描画スレッドがその場で作る)。シェーダーの再読み込みで版が変わったら空にする。
    std::unordered_set<PrecompiledDraw, PrecompiledDrawHash> m_precompiledDraws; ///< 先回りの作成を始めた組み合わせ。生産側スレッドだけが触る。
    uint64_t m_precompiledShaderVersion = 0; ///< m_precompiledDraws を作ったときのシェーダーの版。
    mutable std::mutex m_snapshotMutex; ///< GPU プロファイルの完了結果を守る。
    GpuProfilerSnapshot m_completedGpuSnapshot; ///< 描画スレッドが完了時に保存した GPU スナップショット。
    std::vector<GpuPassProfile> m_completedGpuResults; ///< 描画スレッドが完了時に保存した GPU パス結果。
    mutable GpuProfilerSnapshot m_gpuSnapshot; ///< 呼び出し側へ参照で返すスナップショットの複製。
    mutable std::vector<GpuPassProfile> m_gpuResults; ///< 呼び出し側へ参照で返すパス結果の複製。
};

} // namespace fbzz::renderer
